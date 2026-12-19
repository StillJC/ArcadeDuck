// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_security.h"

#include "util/state_wrapper.h"

#include "common/error.h"
#include "common/log.h"

#include "fmt/format.h"

#include <algorithm>
#include <cstring>

Log_SetChannel(KonamiSystem573Security);

namespace KonamiSystem573 {
namespace {

[[nodiscard]] constexpr u8 RotateLeft8(u8 value, u32 count)
{
  count &= 7;
  return static_cast<u8>((value << count) | (value >> ((8 - count) & 7)));
}

[[nodiscard]] constexpr u8 RotateRight8(u8 value, u32 count)
{
  return RotateLeft8(value, (8 - (count & 7)) & 7);
}

// Copies into the image and reports whether anything changed.
bool StoreBytes(u8* destination, std::span<const u8> source)
{
  if (std::memcmp(destination, source.data(), source.size()) == 0)
    return false;

  std::memcpy(destination, source.data(), source.size());
  return true;
}

bool FillBytes(u8* destination, size_t count, u8 value)
{
  bool changed = false;
  for (size_t i = 0; i < count; i++)
  {
    changed |= (destination[i] != value);
    destination[i] = value;
  }
  return changed;
}

} // namespace

u8 ComputeOneWireCRC(std::span<const u8> data)
{
  u8 crc = 0;
  for (u8 byte : data)
  {
    for (u32 bit = 0; bit < 8; bit++)
    {
      const bool mix = ((crc ^ byte) & 1) != 0;
      crc >>= 1;
      if (mix)
        crc ^= 0x8c;
      byte >>= 1;
    }
  }
  return crc;
}

bool IsValidDS2401Serial(const DS2401Serial& serial)
{
  std::array<u8, 7> transmitted;
  for (u32 i = 0; i < transmitted.size(); i++)
    transmitted[i] = serial[7 - i];

  return serial[7] == 0x01 && ComputeOneWireCRC(transmitted) == serial[0];
}

// ---------------------------------------------------------------------------------------------------------
// DS2401
// ---------------------------------------------------------------------------------------------------------

void DS2401::Initialize(const DS2401Serial& serial, u64 ticks_per_second, std::string_view name)
{
  m_name = name;
  for (u32 i = 0; i < m_rom.size(); i++)
    m_rom[i] = serial[7 - i];

  m_ticks_per_second = ticks_per_second;
  Reset();
}

void DS2401::Reset()
{
  m_phase = Phase::Idle;
  m_host_low = false;
  m_fall_time = 0;
  m_presence_start = 0;
  m_presence_end = 0;
  m_command = 0;
  m_bit_count = 0;
  m_rom_bit = 0;
  m_slot_low = false;
  m_slot_end = 0;
}

void DS2401::Settle(u64 now)
{
  if (m_phase == Phase::Presence && now >= m_presence_end)
  {
    m_phase = Phase::Command;
    m_command = 0;
    m_bit_count = 0;
  }
}

void DS2401::SetHostDrive(bool pull_low, u64 now)
{
  Settle(now);
  if (pull_low == m_host_low)
    return;

  m_host_low = pull_low;
  if (pull_low)
  {
    m_fall_time = now;

    // Every falling edge in the data phase opens a read slot; a 0 bit holds the line low for a while.
    if (m_phase == Phase::ReadROM)
    {
      const bool bit = ((m_rom[m_rom_bit >> 3] >> (m_rom_bit & 7)) & 1) != 0;
      m_slot_low = !bit;
      m_slot_end = now + MicrosecondsToTicks(READ_LOW_US);
      if (++m_rom_bit == 64)
        m_phase = Phase::Idle;
    }
    return;
  }

  const u64 low_time = now - m_fall_time;
  if (low_time >= MicrosecondsToTicks(RESET_LOW_US))
  {
    m_phase = Phase::Presence;
    m_presence_start = now + MicrosecondsToTicks(PRESENCE_DELAY_US);
    m_presence_end = m_presence_start + MicrosecondsToTicks(PRESENCE_LOW_US);
    m_slot_low = false;
    m_command = 0;
    m_bit_count = 0;
    DEV_LOG("{} reset pulse of {} ticks", m_name, low_time);
    return;
  }

  if (m_phase != Phase::Command)
    return;

  const bool bit = low_time < MicrosecondsToTicks(WRITE_ONE_MAX_US);
  m_command = static_cast<u8>((m_command >> 1) | (bit ? 0x80 : 0x00));
  if (++m_bit_count < 8)
    return;

  if (m_command == COMMAND_READ_ROM || m_command == COMMAND_READ_ROM_LEGACY)
  {
    m_phase = Phase::ReadROM;
    m_rom_bit = 0;
    DEV_LOG("{} Read ROM (command 0x{:02X})", m_name, m_command);
  }
  else
  {
    // Other ROM commands (search, match, skip) are not used by the console; ignore until the next reset.
    DEV_LOG("{} ignoring ROM command 0x{:02X}", m_name, m_command);
    m_phase = Phase::Idle;
  }
}

bool DS2401::ReadLine(u64 now)
{
  Settle(now);

  bool low = m_host_low;
  if (m_phase == Phase::Presence && now >= m_presence_start && now < m_presence_end)
    low = true;
  if (m_slot_low && now < m_slot_end)
    low = true;
  return !low;
}

// ---------------------------------------------------------------------------------------------------------
// Serial front end
// ---------------------------------------------------------------------------------------------------------

void SecureSerialDevice::ResetBus()
{
  // The security latch powers up as zero, which selects the device (CS is active low).
  m_selected = true;
  m_reset_line = false;
  m_clock = false;
  m_data_in = false;
  m_pulled_low = false;
  m_phase = Phase::Idle;
  m_shift = 0;
  m_bit_count = 0;
  m_pending_ack = false;
  OnStop();
}

void SecureSerialDevice::SetChipSelect(bool level)
{
  const bool selected = !level;
  if (selected == m_selected)
    return;

  m_selected = selected;
  EndTransaction();
}

void SecureSerialDevice::SetReset(bool level)
{
  const bool rising = !m_reset_line && level;
  m_reset_line = level;
  if (!rising || !m_selected)
    return;

  OnStop();
  m_pulled_low = false;
  m_phase = Phase::ResponseToReset;
  m_response_byte = 0;
  m_response_bit = 0;
}

void SecureSerialDevice::SetClock(bool level)
{
  if (level == m_clock)
    return;

  m_clock = level;
  if (!m_selected)
    return;

  if (level)
    ClockRising();
  else
    ClockFalling();
}

void SecureSerialDevice::SetData(bool level)
{
  const bool previous = m_data_in;
  m_data_in = level;
  if (!m_selected || !m_clock || previous == level)
    return;

  if (previous)
    Start();
  else if (StopEndsTransaction())
    EndTransaction();
}

void SecureSerialDevice::Start()
{
  m_pulled_low = false;
  m_shift = 0;
  m_bit_count = 0;
  EnterDirection(OnStart());
}

void SecureSerialDevice::EndTransaction()
{
  m_pulled_low = false;
  m_phase = Phase::Idle;
  OnStop();
}

void SecureSerialDevice::EnterDirection(Direction direction)
{
  switch (direction)
  {
    case Direction::Receive:
      m_phase = Phase::Receive;
      m_shift = 0;
      m_bit_count = 0;
      break;

    case Direction::Transmit:
      m_phase = Phase::PrimeTransmit;
      break;

    case Direction::Hold:
      m_phase = Phase::Hold;
      break;
  }
}

void SecureSerialDevice::BeginTransmitByte()
{
  m_transmit_byte = GetTransmitByte();
  m_transmit_bit = 0;
  m_pulled_low = (m_transmit_byte & 0x80) == 0;
  m_phase = Phase::Transmit;
}

void SecureSerialDevice::ClockRising()
{
  switch (m_phase)
  {
    case Phase::Receive:
      m_shift = static_cast<u8>((m_shift << 1) | (m_data_in ? 1 : 0));
      if (++m_bit_count == 8)
      {
        m_pending_ack = OnReceivedByte(m_shift);
        m_phase = Phase::AckPrepare;
      }
      break;

    case Phase::MasterAck:
      m_after_master_ack = OnTransmitAcknowledge(!m_data_in);
      break;

    default:
      break;
  }
}

void SecureSerialDevice::ClockFalling()
{
  switch (m_phase)
  {
    case Phase::AckPrepare:
      m_pulled_low = m_pending_ack;
      m_phase = Phase::Ack;
      break;

    case Phase::Ack:
      m_pulled_low = false;
      if (GetDirection() == Direction::Transmit)
        BeginTransmitByte();
      else
        EnterDirection(GetDirection());
      break;

    case Phase::PrimeTransmit:
      BeginTransmitByte();
      break;

    case Phase::Transmit:
      if (++m_transmit_bit < 8)
      {
        m_pulled_low = ((m_transmit_byte >> (7 - m_transmit_bit)) & 1) == 0;
      }
      else
      {
        m_pulled_low = false;
        m_phase = Phase::MasterAck;
      }
      break;

    case Phase::MasterAck:
      m_pulled_low = false;
      if (m_after_master_ack == Direction::Transmit)
        BeginTransmitByte();
      else
        EnterDirection(m_after_master_ack);
      break;

    case Phase::ResponseToReset:
    {
      const std::span<const u8, 4> response = GetResponseToReset();
      const u8 byte = response[m_response_byte];
      const u32 shift = (m_response_order == ResponseOrder::LSBFirstRepeating) ? m_response_bit : (7 - m_response_bit);
      m_pulled_low = ((byte >> shift) & 1) == 0;

      if (++m_response_bit == 8)
      {
        m_response_bit = 0;
        if (++m_response_byte == response.size())
        {
          m_response_byte = 0;
          if (m_response_order == ResponseOrder::MSBFirstOnce)
            m_phase = Phase::ResponseDone;
        }
      }
      break;
    }

    case Phase::ResponseDone:
      m_pulled_low = false;
      m_phase = Phase::Idle;
      break;

    default:
      break;
  }
}

// ---------------------------------------------------------------------------------------------------------
// X76F041
// ---------------------------------------------------------------------------------------------------------

namespace {

// Command groups (bits 7-5 of the command byte).
constexpr u8 X041_GROUP_MASK = 0xe0;
constexpr u8 X041_GROUP_WRITE = 0x00;
constexpr u8 X041_GROUP_READ = 0x20;
constexpr u8 X041_GROUP_WRITE_CONFIG_PASSWORD = 0x40;
constexpr u8 X041_GROUP_READ_CONFIG_PASSWORD = 0x60;
constexpr u8 X041_GROUP_CONFIGURATION = 0x80;

// Operation selected by the address byte of a configuration command.
constexpr u8 X041_CONFIG_PROGRAM_WRITE_PASSWORD = 0x00;
constexpr u8 X041_CONFIG_PROGRAM_READ_PASSWORD = 0x10;
constexpr u8 X041_CONFIG_PROGRAM_CONFIG_PASSWORD = 0x20;
constexpr u8 X041_CONFIG_RESET_WRITE_PASSWORD = 0x30;
constexpr u8 X041_CONFIG_RESET_READ_PASSWORD = 0x40;
constexpr u8 X041_CONFIG_PROGRAM_REGISTERS = 0x50;
constexpr u8 X041_CONFIG_READ_REGISTERS = 0x60;
constexpr u8 X041_CONFIG_MASS_PROGRAM = 0x70;
constexpr u8 X041_CONFIG_MASS_ERASE = 0x80;

constexpr u8 X041_ACK_POLL = 0xc0;

// Configuration register CR.
constexpr u8 X041_CR_RETRY_ENABLE = 0x04;
constexpr u8 X041_CR_RETRY_RESET = 0x08;
constexpr u8 X041_CR_LOCKOUT_MASK = 0xc0;
constexpr u8 X041_CR_LOCKOUT_DENY_ALL = 0x80;

// Per-sector access nibble of BCR1/BCR2.
constexpr u8 X041_BCR_WRITE_PASSWORD = 0x08;
constexpr u8 X041_BCR_READ_PASSWORD = 0x04;
constexpr u8 X041_BCR_READ_ONLY = 0x02;
constexpr u8 X041_BCR_PROGRAM_ONLY = 0x01;

} // namespace

X76F041::X76F041() : SecureSerialDevice(ResponseOrder::LSBFirstRepeating)
{
}

void X76F041::LoadImage(std::span<const u8> image)
{
  std::memcpy(m_image.data(), image.data(), m_image.size());
  m_phase = Phase::Idle;
  m_password_accepted = false;
  ResetBus();
  ClearDirty();
}

void X76F041::OnStop()
{
  m_phase = Phase::Idle;
  m_index = 0;
  m_password_accepted = false;
}

SecureSerialDevice::Direction X76F041::OnStart()
{
  m_index = 0;
  if (m_phase == Phase::Idle)
    m_phase = Phase::Command;
  else if (m_phase == Phase::ReadArray)
    m_phase = Phase::Address; // a restart while reading selects a new address with the same command

  return GetDirection();
}

SecureSerialDevice::Direction X76F041::GetDirection() const
{
  switch (m_phase)
  {
    case Phase::ReadArray:
    case Phase::ReadRegisters:
      return Direction::Transmit;

    case Phase::Idle:
      return Direction::Hold;

    default:
      return Direction::Receive;
  }
}

u32 X76F041::PasswordOffsetForAccess() const
{
  switch (m_command & X041_GROUP_MASK)
  {
    case X041_GROUP_WRITE:
      return WRITE_PASSWORD_OFFSET;
    case X041_GROUP_READ:
      return READ_PASSWORD_OFFSET;
    case X041_GROUP_CONFIGURATION:
      if (m_address == X041_CONFIG_PROGRAM_WRITE_PASSWORD)
        return WRITE_PASSWORD_OFFSET;
      if (m_address == X041_CONFIG_PROGRAM_READ_PASSWORD)
        return READ_PASSWORD_OFFSET;
      return CONFIG_PASSWORD_OFFSET;
    default:
      return CONFIG_PASSWORD_OFFSET;
  }
}

u32 X76F041::ArrayIndex(u32 running) const
{
  // Bit 0 of the command is address bit 8. The low seven bits count within a 128-byte sector and wrap there.
  const u32 base = (static_cast<u32>(m_command & 1) << 8) | m_address;
  return (base & 0x180) | ((base + running) & 0x7f);
}

u8 X76F041::SectorControl() const
{
  u8 control = Reg((m_command & 1) ? REG_BCR2 : REG_BCR1);
  if (m_address & 0x80)
    control >>= 4;
  return control & 0x0f;
}

bool X76F041::RetryLimitReached() const
{
  return (Reg(REG_CR) & X041_CR_RETRY_ENABLE) != 0 && Reg(REG_RC) >= Reg(REG_RR);
}

bool X76F041::AcceptAddress(u8 address)
{
  m_address = address;
  m_index = 0;
  DEV_LOG("X76F041 command 0x{:02X} address 0x{:02X}", m_command, address);

  const u8 group = m_command & X041_GROUP_MASK;
  const bool locked = RetryLimitReached();
  if (locked && (Reg(REG_CR) & X041_CR_LOCKOUT_MASK) == X041_CR_LOCKOUT_DENY_ALL)
  {
    DEV_LOG("X76F041 command 0x{:02X} refused: retry limit reached", m_command);
    m_phase = Phase::Idle;
    return false;
  }

  if (group == X041_GROUP_CONFIGURATION)
  {
    // Resetting a password or erasing the whole device is the recovery path, so it needs no password.
    if (address == X041_CONFIG_RESET_WRITE_PASSWORD || address == X041_CONFIG_RESET_READ_PASSWORD ||
        address == X041_CONFIG_MASS_PROGRAM || address == X041_CONFIG_MASS_ERASE)
    {
      BeginAuthorised();
    }
    else
    {
      m_phase = Phase::Password;
    }
    return true;
  }

  if (locked)
  {
    DEV_LOG("X76F041 array access refused: retry limit reached");
    m_phase = Phase::Idle;
    return false;
  }

  const u8 control = SectorControl();
  const bool read_blocked =
    (control & (X041_BCR_READ_ONLY | X041_BCR_PROGRAM_ONLY)) == (X041_BCR_READ_ONLY | X041_BCR_PROGRAM_ONLY);
  const bool write_blocked = (control & X041_BCR_READ_ONLY) != 0;
  if ((group == X041_GROUP_READ && read_blocked) || (group == X041_GROUP_WRITE && write_blocked))
  {
    DEV_LOG("X76F041 command 0x{:02X} address 0x{:02X} refused by the sector control", m_command, address);
    m_phase = Phase::Idle;
    return false;
  }

  if ((group == X041_GROUP_WRITE && (control & X041_BCR_WRITE_PASSWORD) == 0) ||
      (group == X041_GROUP_READ && (control & X041_BCR_READ_PASSWORD) == 0))
  {
    BeginAuthorised();
  }
  else
  {
    m_phase = Phase::Password;
  }
  return true;
}

void X76F041::BeginAuthorised()
{
  if ((Reg(REG_CR) & X041_CR_RETRY_RESET) != 0 && Reg(REG_RC) != 0)
  {
    Reg(REG_RC) = 0;
    MarkDirty();
  }

  m_index = 0;
  switch (m_command & X041_GROUP_MASK)
  {
    case X041_GROUP_WRITE:
      m_phase = Phase::WritePage;
      break;
    case X041_GROUP_WRITE_CONFIG_PASSWORD:
      m_phase = Phase::WriteStream;
      break;
    case X041_GROUP_READ:
    case X041_GROUP_READ_CONFIG_PASSWORD:
      m_phase = Phase::ReadArray;
      break;
    case X041_GROUP_CONFIGURATION:
      switch (m_address)
      {
        case X041_CONFIG_PROGRAM_WRITE_PASSWORD:
        case X041_CONFIG_PROGRAM_READ_PASSWORD:
        case X041_CONFIG_PROGRAM_CONFIG_PASSWORD:
          m_phase = Phase::ProgramPassword;
          break;
        case X041_CONFIG_RESET_WRITE_PASSWORD:
        case X041_CONFIG_RESET_READ_PASSWORD:
          m_phase = Phase::ClearPassword;
          break;
        case X041_CONFIG_PROGRAM_REGISTERS:
          m_phase = Phase::WriteRegisters;
          break;
        case X041_CONFIG_READ_REGISTERS:
          m_phase = Phase::ReadRegisters;
          break;
        case X041_CONFIG_MASS_PROGRAM:
        case X041_CONFIG_MASS_ERASE:
          m_phase = Phase::MassFill;
          break;
        default:
          m_phase = Phase::Idle;
          break;
      }
      break;
    default:
      m_phase = Phase::Idle;
      break;
  }
}

void X76F041::ProcessPasswordFinished()
{
  const u8* expected = &m_image[PasswordOffsetForAccess()];
  m_password_accepted = std::memcmp(expected, m_buffer.data(), PASSWORD_SIZE) == 0;
  if (!m_password_accepted && (Reg(REG_CR) & X041_CR_RETRY_ENABLE) != 0 && Reg(REG_RC) != 0xff)
  {
    Reg(REG_RC)++;
    MarkDirty();
  }

  DEV_LOG("X76F041 password for command 0x{:02X}/0x{:02X} {}", m_command, m_address,
          m_password_accepted ? "accepted" : "rejected");
  m_phase = Phase::VerifyPassword;
  m_index = 0;
}

bool X76F041::CommitPage()
{
  // In a program-only sector a page may only add bits.
  if ((SectorControl() & (X041_BCR_READ_ONLY | X041_BCR_PROGRAM_ONLY)) == X041_BCR_PROGRAM_ONLY)
  {
    for (u32 i = 0; i < PAGE_SIZE; i++)
    {
      if ((m_image[ARRAY_OFFSET + ArrayIndex(i)] & ~m_buffer[i]) != 0)
        return false;
    }
  }

  for (u32 i = 0; i < PAGE_SIZE; i++)
  {
    u8& cell = m_image[ARRAY_OFFSET + ArrayIndex(i)];
    if (cell != m_buffer[i])
    {
      cell = m_buffer[i];
      MarkDirty();
    }
  }
  return true;
}

bool X76F041::OnReceivedByte(u8 value)
{
  switch (m_phase)
  {
    case Phase::Command:
      m_command = value;
      m_phase = Phase::Address;
      return true;

    case Phase::Address:
      return AcceptAddress(value);

    case Phase::Password:
      m_buffer[m_index++] = value;
      if (m_index == PASSWORD_SIZE)
        ProcessPasswordFinished();
      return true;

    case Phase::VerifyPassword:
      if (value != X041_ACK_POLL || !m_password_accepted)
        return false;
      BeginAuthorised();
      return true;

    case Phase::WritePage:
      m_buffer[m_index++] = value;
      if (m_index < PAGE_SIZE)
        return true;
      m_index = 0;
      return CommitPage();

    case Phase::WriteStream:
    {
      u8& cell = m_image[ARRAY_OFFSET + ArrayIndex(m_index++)];
      if (cell != value)
      {
        cell = value;
        MarkDirty();
      }
      return true;
    }

    case Phase::WriteRegisters:
    {
      u8& reg = Reg(static_cast<u8>(m_index));
      m_index = (m_index + 1) & 7;
      if (reg != value)
      {
        reg = value;
        MarkDirty();
      }
      return true;
    }

    case Phase::ProgramPassword:
      // The new password is sent twice and only taken if both copies agree.
      m_buffer[m_index++] = value;
      if (m_index < 2 * PASSWORD_SIZE)
        return true;
      m_index = 0;
      if (std::memcmp(&m_buffer[0], &m_buffer[PASSWORD_SIZE], PASSWORD_SIZE) != 0)
        return false;
      if (StoreBytes(&m_image[PasswordOffsetForAccess()], std::span<const u8>(m_buffer.data(), PASSWORD_SIZE)))
        MarkDirty();
      return true;

    case Phase::ClearPassword:
    {
      const u32 offset = (m_address == X041_CONFIG_RESET_WRITE_PASSWORD) ? WRITE_PASSWORD_OFFSET : READ_PASSWORD_OFFSET;
      if (FillBytes(&m_image[offset], PASSWORD_SIZE, 0x00))
        MarkDirty();
      return true;
    }

    case Phase::MassFill:
    {
      // Mass program clears and mass erase sets every bit of the array, the passwords and the registers.
      const u8 fill = (m_address == X041_CONFIG_MASS_ERASE) ? 0xff : 0x00;
      if (FillBytes(&m_image[WRITE_PASSWORD_OFFSET], m_image.size() - WRITE_PASSWORD_OFFSET, fill))
        MarkDirty();
      return true;
    }

    default:
      return false;
  }
}

u8 X76F041::GetTransmitByte()
{
  if (m_phase == Phase::ReadRegisters)
    return Reg(static_cast<u8>(m_index & 7));

  return m_image[ARRAY_OFFSET + ArrayIndex(m_index)];
}

SecureSerialDevice::Direction X76F041::OnTransmitAcknowledge(bool acknowledged)
{
  if (!acknowledged)
    return Direction::Hold;

  m_index++;
  return Direction::Transmit;
}

// ---------------------------------------------------------------------------------------------------------
// X76F100
// ---------------------------------------------------------------------------------------------------------

namespace {

constexpr u8 X100_COMMAND_WRITE = 0x80;
constexpr u8 X100_COMMAND_READ = 0x81;
constexpr u8 X100_COMMAND_CHANGE_WRITE_PASSWORD = 0xfc;
constexpr u8 X100_COMMAND_CHANGE_READ_PASSWORD = 0xfe;
constexpr u8 X100_ACK_POLL = 0x55;
constexpr u8 X100_MAX_FAILED_ATTEMPTS = 8;

} // namespace

X76F100::X76F100() : SecureSerialDevice(ResponseOrder::LSBFirstRepeating)
{
}

void X76F100::LoadImage(std::span<const u8> image)
{
  std::memcpy(m_image.data(), image.data(), m_image.size());
  m_failed_attempts = 0;
  ResetBus();
  ClearDirty();
}

void X76F100::OnStop()
{
  m_phase = Phase::Idle;
  m_index = 0;
  m_password_accepted = false;
}

bool X76F100::IsReadCommand() const
{
  return (m_command & 0xe1) == X100_COMMAND_READ;
}

std::span<const u8> X76F100::SelectedPassword() const
{
  return std::span<const u8>(&m_image[IsReadCommand() ? READ_PASSWORD_OFFSET : WRITE_PASSWORD_OFFSET], 8);
}

SecureSerialDevice::Direction X76F100::OnStart()
{
  // A START only begins a command from the idle state. In the middle of a command it merely restarts the
  // byte count, which lets the host repeat the acknowledge poll.
  m_index = 0;
  if (m_phase == Phase::Idle)
    m_phase = Phase::Command;

  return GetDirection();
}

SecureSerialDevice::Direction X76F100::GetDirection() const
{
  switch (m_phase)
  {
    case Phase::ReadArray:
      return Direction::Transmit;

    case Phase::Idle:
      return Direction::Hold;

    default:
      return Direction::Receive;
  }
}

bool X76F100::OnReceivedByte(u8 value)
{
  switch (m_phase)
  {
    case Phase::Command:
      m_command = value;
      m_phase = Phase::Password;
      m_index = 0;
      return true;

    case Phase::Password:
      m_buffer[m_index++] = value;
      if (m_index == m_buffer.size())
      {
        m_password_accepted = std::memcmp(SelectedPassword().data(), m_buffer.data(), m_buffer.size()) == 0;
        if (!m_password_accepted && ++m_failed_attempts >= X100_MAX_FAILED_ATTEMPTS)
        {
          // Too many wrong passwords destroy the contents.
          DEV_LOG("X76F100 retry limit reached, erasing");
          FillBytes(&m_image[WRITE_PASSWORD_OFFSET], m_image.size() - WRITE_PASSWORD_OFFSET, 0x00);
          MarkDirty();
          m_failed_attempts = 0;
        }

        DEV_LOG("X76F100 password for command 0x{:02X} {}", m_command, m_password_accepted ? "accepted" : "rejected");
        m_phase = Phase::VerifyPassword;
        m_index = 0;
      }
      return true;

    case Phase::VerifyPassword:
      if (value != X100_ACK_POLL || !m_password_accepted)
        return false;

      m_failed_attempts = 0;
      m_index = 0;
      if ((m_command & 0x81) == X100_COMMAND_READ)
        m_phase = Phase::ReadArray;
      else if ((m_command & 0x81) == X100_COMMAND_WRITE)
        m_phase = Phase::WriteBlock;
      else
        m_phase = Phase::Idle;
      return true;

    case Phase::WriteBlock:
      m_buffer[m_index++] = value;
      if (m_index < m_buffer.size())
        return true;

      m_index = 0;
      if (m_command == X100_COMMAND_CHANGE_WRITE_PASSWORD)
      {
        if (StoreBytes(&m_image[WRITE_PASSWORD_OFFSET], m_buffer))
          MarkDirty();
      }
      else if (m_command == X100_COMMAND_CHANGE_READ_PASSWORD)
      {
        if (StoreBytes(&m_image[READ_PASSWORD_OFFSET], m_buffer))
          MarkDirty();
      }
      else
      {
        const u32 first = static_cast<u32>((m_command >> 1) & 0x0f) * BLOCK_SIZE;
        for (u32 i = 0; i < BLOCK_SIZE && (first + i) < ARRAY_SIZE; i++)
        {
          u8& cell = m_image[ARRAY_OFFSET + first + i];
          if (cell != m_buffer[i])
          {
            cell = m_buffer[i];
            MarkDirty();
          }
        }
      }
      return true;

    default:
      return false;
  }
}

u8 X76F100::GetTransmitByte()
{
  const u32 offset = static_cast<u32>((m_command >> 1) & 0x0f) * BLOCK_SIZE + m_index;
  return (offset < ARRAY_SIZE) ? m_image[ARRAY_OFFSET + offset] : 0x00;
}

SecureSerialDevice::Direction X76F100::OnTransmitAcknowledge(bool acknowledged)
{
  if (!acknowledged)
    return Direction::Hold;

  m_index++;
  return Direction::Transmit;
}

// ---------------------------------------------------------------------------------------------------------
// ZS01
// ---------------------------------------------------------------------------------------------------------

namespace {

constexpr u8 ZS01_COMMAND_READ = 0x01;
constexpr u8 ZS01_COMMAND_DATA_SCRAMBLED = 0x04;
constexpr u32 ZS01_BLOCK_COUNT = ZS01::ARRAY_SIZE / ZS01::BLOCK_SIZE;

// One stage of the ZS01 scrambler is described by a key byte: the low five bits are added and the top three
// bits give a bit rotation. The first key byte is added once before the stages.
[[nodiscard]] u8 ScrambleByte(u8 value, std::span<const u8, 8> key)
{
  u8 x = static_cast<u8>(key[0] + value);
  for (u32 stage = 1; stage < 8; stage++)
    x = static_cast<u8>(RotateLeft8(x, key[stage] >> 5) + (key[stage] & 0x1f));
  return x;
}

[[nodiscard]] u8 UnscrambleByte(u8 value, std::span<const u8, 8> key)
{
  u8 x = value;
  for (u32 stage = 7; stage >= 1; stage--)
    x = RotateRight8(static_cast<u8>(x - (key[stage] & 0x1f)), key[stage] >> 5);
  return static_cast<u8>(x - key[0]);
}

} // namespace

u16 ZS01::ComputeCRC(std::span<const u8> data)
{
  u16 crc = 0xffff;
  for (const u8 byte : data)
  {
    crc ^= static_cast<u16>(byte) << 8;
    for (u32 bit = 0; bit < 8; bit++)
      crc = static_cast<u16>((crc & 0x8000) ? ((crc << 1) ^ 0x1021) : (crc << 1));
  }
  return static_cast<u16>(~crc);
}

void ZS01::EncryptFrame(std::span<u8> frame, std::span<const u8, 8> key)
{
  // Each byte is chained to the scrambled byte after it; the last byte is chained to 0xff.
  u8 previous = 0xff;
  for (size_t i = frame.size(); i-- > 0;)
  {
    frame[i] = ScrambleByte(static_cast<u8>(frame[i] ^ previous), key);
    previous = frame[i];
  }
}

void ZS01::DecryptFrame(std::span<u8> frame, std::span<const u8, 8> key)
{
  u8 previous = 0xff;
  for (size_t i = frame.size(); i-- > 0;)
  {
    const u8 scrambled = frame[i];
    frame[i] = static_cast<u8>(UnscrambleByte(scrambled, key) ^ previous);
    previous = scrambled;
  }
}

void ZS01::DecryptPayload(std::span<u8> payload, std::span<const u8, 8> key, u8 seed)
{
  // Payload data is chained in the opposite direction to the frame.
  u8 previous = seed;
  for (u8& byte : payload)
  {
    const u8 scrambled = byte;
    byte = static_cast<u8>(UnscrambleByte(scrambled, key) ^ previous);
    previous = scrambled;
  }
}

ZS01::ZS01() : SecureSerialDevice(ResponseOrder::MSBFirstOnce)
{
}

void ZS01::LoadImage(std::span<const u8> image, const std::optional<DS2401Serial>& serial)
{
  std::memcpy(m_image.data(), image.data(), m_image.size());
  m_serial = serial;
  m_response_key.fill(0);
  m_payload_seed = 0;
  ResetBus();
  ClearDirty();
}

void ZS01::OnStop()
{
  m_phase = Phase::Idle;
  m_index = 0;
}

SecureSerialDevice::Direction ZS01::OnStart()
{
  m_index = 0;
  if (m_phase == Phase::Idle)
    m_phase = Phase::Command;

  // A START while a response is pending offers the response again from its first byte.
  return GetDirection();
}

SecureSerialDevice::Direction ZS01::GetDirection() const
{
  switch (m_phase)
  {
    case Phase::Command:
      return Direction::Receive;
    case Phase::Response:
      return Direction::Transmit;
    default:
      return Direction::Hold;
  }
}

bool ZS01::OnReceivedByte(u8 value)
{
  if (m_phase != Phase::Command)
    return false;

  m_command[m_index++] = value;
  if (m_index == FRAME_SIZE)
  {
    ProcessFrame();
    m_phase = Phase::Response;
    m_index = 0;
  }
  return true;
}

u8 ZS01::GetTransmitByte()
{
  return m_response[m_index];
}

SecureSerialDevice::Direction ZS01::OnTransmitAcknowledge(bool acknowledged)
{
  if (!acknowledged)
    return Direction::Hold;

  if (++m_index >= FRAME_SIZE)
  {
    m_phase = Phase::Command;
    m_index = 0;
    return Direction::Receive;
  }
  return Direction::Transmit;
}

void ZS01::ProcessFrame()
{
  const std::span<const u8, 8> command_key(&m_image[COMMAND_KEY_OFFSET], 8);
  const std::span<const u8, 8> data_key(&m_image[DATA_KEY_OFFSET], 8);
  u8& retry_limit = m_image[REGISTERS_OFFSET + REG_RR];
  u8& retry_count = m_image[REGISTERS_OFFSET + REG_RC];

  std::array<u8, FRAME_SIZE> frame = m_command;
  DecryptFrame(frame, command_key);
  if ((frame[0] & ZS01_COMMAND_DATA_SCRAMBLED) != 0)
    DecryptPayload(std::span<u8>(&frame[2], BLOCK_SIZE), data_key, m_payload_seed);

  const u16 expected_crc = ComputeCRC(std::span<const u8>(frame.data(), 10));
  const u16 frame_crc = static_cast<u16>((frame[10] << 8) | frame[11]);

  std::array<u8, FRAME_SIZE> response{};
  if (expected_crc == frame_crc)
  {
    if (retry_count != 0)
    {
      retry_count = 0;
      MarkDirty();
    }

    const u8 block = frame[1];
    const std::span<const u8> payload(&frame[2], BLOCK_SIZE);
    response[0] = STATUS_OK;

    if ((frame[0] & ZS01_COMMAND_READ) != 0)
    {
      u8* const out = &response[2];
      if (block == BLOCK_SERIAL_ALT || block == BLOCK_SERIAL_OR_ERASE)
      {
        if (m_serial.has_value())
        {
          for (u32 i = 0; i < BLOCK_SIZE; i++)
            out[i] = (*m_serial)[7 - i];
        }
        else
        {
          response[0] = STATUS_ERROR;
        }
      }
      else if (block == BLOCK_REGISTERS)
      {
        std::memcpy(out, &m_image[REGISTERS_OFFSET], BLOCK_SIZE);
      }
      else if (block < ZS01_BLOCK_COUNT)
      {
        std::memcpy(out, &m_image[ARRAY_OFFSET + block * BLOCK_SIZE], BLOCK_SIZE);
      }

      // The scrambling key of the response is chosen by the host in the payload of its read.
      std::memcpy(m_response_key.data(), payload.data(), BLOCK_SIZE);
    }
    else
    {
      bool changed = false;
      if (block == BLOCK_SERIAL_OR_ERASE)
      {
        changed |= FillBytes(&m_image[DATA_KEY_OFFSET], BLOCK_SIZE, 0x00);
        changed |= FillBytes(&m_image[ARRAY_OFFSET], ARRAY_SIZE, 0x00);
      }
      else if (block == BLOCK_REGISTERS)
      {
        changed |= StoreBytes(&m_image[REGISTERS_OFFSET], payload);
      }
      else if (block == BLOCK_DATA_KEY)
      {
        changed |= StoreBytes(&m_image[DATA_KEY_OFFSET], payload);
      }
      else if (block < ZS01_BLOCK_COUNT)
      {
        changed |= StoreBytes(&m_image[ARRAY_OFFSET + block * BLOCK_SIZE], payload);
      }

      if (changed)
        MarkDirty();
    }

    DEV_LOG("ZS01 {} block 0x{:02X} command 0x{:02X} status 0x{:02X}",
            (frame[0] & ZS01_COMMAND_READ) ? "read" : "write", block, frame[0], response[0]);
  }
  else
  {
    response[0] = STATUS_ERROR;
    if (retry_count != 0xff)
      retry_count++;
    MarkDirty();

    DEV_LOG("ZS01 frame CRC mismatch (0x{:04X} vs 0x{:04X}), failure {}/{}", expected_crc, frame_crc, retry_count,
            retry_limit);
    if (retry_count >= retry_limit)
    {
      // Too many bad frames destroy the contents and the data key.
      FillBytes(&m_image[DATA_KEY_OFFSET], BLOCK_SIZE, 0x00);
      FillBytes(&m_image[ARRAY_OFFSET], ARRAY_SIZE, 0x00);
    }
  }

  // The byte that seeds scrambled payloads in the next command is the second byte of this response.
  m_payload_seed = response[1];

  const u16 response_crc = ComputeCRC(std::span<const u8>(response.data(), 10));
  response[10] = static_cast<u8>(response_crc >> 8);
  response[11] = static_cast<u8>(response_crc);
  EncryptFrame(response, m_response_key);
  m_response = response;
}

// ---------------------------------------------------------------------------------------------------------
// Cassette
// ---------------------------------------------------------------------------------------------------------

Cassette::Cassette() = default;
Cassette::~Cassette() = default;
Cassette::Cassette(Cassette&&) noexcept = default;
Cassette& Cassette::operator=(Cassette&&) noexcept = default;

bool Cassette::IsCompatibleImage(SecurityDeviceType type, std::span<const u8> image)
{
  return type != SecurityDeviceType::None && image.size() == GetSecurityImageSize(type);
}

bool Cassette::Initialize(SecurityDeviceType type, std::span<const u8> image, const std::optional<DS2401Serial>& serial,
                          u64 ticks_per_second, Error* error, std::string_view name)
{
  m_type = SecurityDeviceType::None;
  m_memory.reset();
  m_serial.reset();
  m_latch = 0;

  if (type == SecurityDeviceType::None)
    return true;

  if (!IsCompatibleImage(type, image))
  {
    Error::SetStringFmt(error, "Security cassette image is {} bytes, expected {}.", image.size(),
                        GetSecurityImageSize(type));
    return false;
  }

  switch (type)
  {
    case SecurityDeviceType::X76F041:
    {
      auto device = std::make_unique<X76F041>();
      device->LoadImage(image);
      m_memory = std::move(device);
      break;
    }
    case SecurityDeviceType::X76F100:
    {
      auto device = std::make_unique<X76F100>();
      device->LoadImage(image);
      m_memory = std::move(device);
      break;
    }
    case SecurityDeviceType::ZS01:
    {
      auto device = std::make_unique<ZS01>();
      device->LoadImage(image, serial);
      m_memory = std::move(device);
      break;
    }
    default:
      return false;
  }

  if (serial.has_value())
  {
    m_serial = std::make_unique<DS2401>();
    m_serial->Initialize(*serial, ticks_per_second, fmt::format("{} DS2401", name));
  }

  m_type = type;
  Reset();
  return true;
}

void Cassette::Reset()
{
  m_latch = 0;
  if (m_memory)
  {
    m_memory->ResetBus();
    if (m_type == SecurityDeviceType::ZS01)
      m_memory->SetData(true); // the control register powers up as zero, which leaves the inverted line high
  }
  if (m_serial)
    m_serial->Reset();
}

void Cassette::WriteLatch(u16 value, u64 now)
{
  const u16 changed = static_cast<u16>(value ^ m_latch);
  m_latch = value;

  if (m_memory)
  {
    // The pins change in bit order: SDA, SCL, CS, RST.
    if ((changed & LATCH_SDA) != 0 && m_type != SecurityDeviceType::ZS01)
      m_memory->SetData((value & LATCH_SDA) != 0);
    if ((changed & LATCH_SCL) != 0)
      m_memory->SetClock((value & LATCH_SCL) != 0);
    if ((changed & LATCH_CS) != 0)
      m_memory->SetChipSelect((value & LATCH_CS) != 0);
    if ((changed & LATCH_RST) != 0)
      m_memory->SetReset((value & LATCH_RST) != 0);
  }

  if (m_serial && (changed & LATCH_ONE_WIRE) != 0)
    m_serial->SetHostDrive((value & LATCH_ONE_WIRE) != 0, now);
}

void Cassette::WriteZS01Data(bool level)
{
  if (m_memory && m_type == SecurityDeviceType::ZS01)
    m_memory->SetData(level);
}

bool Cassette::ReadData() const
{
  return m_memory ? m_memory->GetData() : true;
}

bool Cassette::ReadSerialLine(u64 now)
{
  if (m_serial)
    return m_serial->ReadLine(now);

  // With no DS2401 on the line the pull-up leaves it high unless the host pulls it low.
  return (m_latch & LATCH_ONE_WIRE) == 0;
}

std::span<const u8> Cassette::GetImage() const
{
  return m_memory ? m_memory->GetImage() : std::span<const u8>();
}

bool Cassette::IsDirty() const
{
  return m_memory && m_memory->IsDirty();
}

void Cassette::ClearDirty()
{
  if (m_memory)
    m_memory->ClearDirty();
}

bool IsSameCassetteIdentity(SecurityDeviceType type, std::span<const u8> saved, std::span<const u8> original)
{
  const u32 size = GetSecurityImageSize(type);
  if (size == 0 || saved.size() != size || original.size() != size)
    return false;

  // The response to reset opens every image and never changes; the ZS01 command key follows it and is fixed too.
  const size_t fixed_bytes = (type == SecurityDeviceType::ZS01) ? ZS01::DATA_KEY_OFFSET : 4;
  return std::memcmp(saved.data(), original.data(), fixed_bytes) == 0;
}

namespace {

template<typename Enum>
bool DoEnum(StateWrapper& sw, Enum* value, Enum last)
{
  u8 raw = static_cast<u8>(*value);
  sw.Do(&raw);
  if (sw.IsReading())
  {
    if (raw > static_cast<u8>(last))
      return false;
    *value = static_cast<Enum>(raw);
  }
  return true;
}

} // namespace

bool DS2401::DoState(StateWrapper& sw)
{
  if (!DoEnum(sw, &m_phase, Phase::ReadROM))
    return false;
  sw.Do(&m_host_low);
  sw.Do(&m_fall_time);
  sw.Do(&m_presence_start);
  sw.Do(&m_presence_end);
  sw.Do(&m_command);
  sw.Do(&m_bit_count);
  sw.Do(&m_rom_bit);
  sw.Do(&m_slot_low);
  sw.Do(&m_slot_end);

  // The command phase receives eight bits and the ROM phase sends 64; both phases end when their count is reached.
  return !sw.HasError() &&
         (!sw.IsReading() || (m_bit_count <= 8 && m_rom_bit <= 64 && (m_phase != Phase::Command || m_bit_count < 8) &&
                              (m_phase != Phase::ReadROM || m_rom_bit < 64)));
}

bool SecureSerialDevice::DoState(StateWrapper& sw)
{
  sw.Do(&m_selected);
  sw.Do(&m_reset_line);
  sw.Do(&m_clock);
  sw.Do(&m_data_in);
  sw.Do(&m_pulled_low);
  if (!DoEnum(sw, &m_phase, Phase::ResponseDone))
    return false;
  sw.Do(&m_shift);
  sw.Do(&m_bit_count);
  sw.Do(&m_pending_ack);
  sw.Do(&m_transmit_byte);
  sw.Do(&m_transmit_bit);
  if (!DoEnum(sw, &m_after_master_ack, Direction::Hold))
    return false;
  sw.Do(&m_response_byte);
  sw.Do(&m_response_bit);
  // The response to reset counters wrap as they reach the end of a bit or of the response.
  if (sw.HasError() || (sw.IsReading() && (m_bit_count > 8 || m_transmit_bit > 8 || m_response_byte >= 4 ||
                                           m_response_bit >= 8 || (m_phase == Phase::Receive && m_bit_count == 8) ||
                                           (m_phase == Phase::Transmit && m_transmit_bit == 8))))
  {
    return false;
  }
  return DoDeviceState(sw);
}

bool X76F041::DoDeviceState(StateWrapper& sw)
{
  if (!DoEnum(sw, &m_phase, Phase::MassFill))
    return false;
  sw.Do(&m_command);
  sw.Do(&m_address);
  sw.Do(&m_index);
  sw.Do(&m_password_accepted);
  sw.DoArray(m_buffer.data(), m_buffer.size());
  if (sw.HasError())
    return false;

  // Receiving phases fill the buffer; array transfers wrap inside their sector, so any running count is valid there.
  if (sw.IsReading())
  {
    switch (m_phase)
    {
      case Phase::Password:
      case Phase::WritePage:
        return m_index < PAGE_SIZE;
      case Phase::ProgramPassword:
        return m_index < 2 * PASSWORD_SIZE;
      case Phase::WriteRegisters:
        return m_index < 8;
      default:
        break;
    }
  }
  return true;
}

bool X76F100::DoDeviceState(StateWrapper& sw)
{
  if (!DoEnum(sw, &m_phase, Phase::WriteBlock))
    return false;
  sw.Do(&m_command);
  sw.Do(&m_index);
  sw.Do(&m_password_accepted);
  sw.Do(&m_failed_attempts);
  sw.DoArray(m_buffer.data(), m_buffer.size());
  if (sw.HasError())
    return false;

  // A read continues past the end of the array, which reads as zero, so only the receiving phases are limited.
  return !sw.IsReading() || ((m_phase != Phase::Password && m_phase != Phase::WriteBlock) || m_index < m_buffer.size());
}

bool ZS01::DoDeviceState(StateWrapper& sw)
{
  if (!DoEnum(sw, &m_phase, Phase::Response))
    return false;
  sw.Do(&m_index);
  sw.DoArray(m_command.data(), m_command.size());
  sw.DoArray(m_response.data(), m_response.size());
  sw.DoArray(m_response_key.data(), m_response_key.size());
  sw.Do(&m_payload_seed);
  return !sw.HasError() && (!sw.IsReading() || m_index < FRAME_SIZE);
}

bool Cassette::DoState(StateWrapper& sw)
{
  bool has_memory = (m_memory != nullptr);
  bool has_serial = (m_serial != nullptr);
  sw.Do(&has_memory);
  sw.Do(&has_serial);
  sw.Do(&m_latch);
  if (sw.HasError() || has_memory != (m_memory != nullptr) || has_serial != (m_serial != nullptr))
    return false;
  if (m_memory && !m_memory->DoState(sw))
    return false;
  if (m_serial && !m_serial->DoState(sw))
    return false;
  return !sw.HasError();
}

} // namespace KonamiSystem573
