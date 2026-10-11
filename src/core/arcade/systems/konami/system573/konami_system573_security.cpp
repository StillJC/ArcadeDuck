// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_security.h"

#include "common/error.h"
#include "common/log.h"

#include <algorithm>
#include <cstring>

Log_SetChannel(KonamiSystem573Security);

namespace KonamiSystem573 {
namespace {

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

} // namespace KonamiSystem573
