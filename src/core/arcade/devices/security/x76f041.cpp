// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only
//
// Behavior of the command set, password handling and data array addressing follows MAME's x76f041 device,
// BSD-3-Clause, copyright-holders smf. See THIRD-PARTY-LICENSES.txt.

#include "core/arcade/devices/security/x76f041.h"

#include "util/state_wrapper.h"

#include "common/log.h"

#include <algorithm>
#include <cstring>

Log_SetChannel(X76F041);

namespace X76F041 {
namespace {

// The five command groups in the top three bits of the first byte; bit 0 selects array pair 0/1.
constexpr u32 COMMAND_MASK = 0xE0;
constexpr u32 COMMAND_WRITE = 0x00;
constexpr u32 COMMAND_READ = 0x20;
constexpr u32 COMMAND_WRITE_USE_CONFIGURATION_PASSWORD = 0x40;
constexpr u32 COMMAND_READ_USE_CONFIGURATION_PASSWORD = 0x60;
constexpr u32 COMMAND_CONFIGURATION = 0x80;

// Configuration command, selected by the address byte.
constexpr u32 CONFIGURATION_PROGRAM_WRITE_PASSWORD = 0x00;
constexpr u32 CONFIGURATION_PROGRAM_READ_PASSWORD = 0x10;
constexpr u32 CONFIGURATION_PROGRAM_CONFIGURATION_PASSWORD = 0x20;
constexpr u32 CONFIGURATION_RESET_WRITE_PASSWORD = 0x30;
constexpr u32 CONFIGURATION_RESET_READ_PASSWORD = 0x40;
constexpr u32 CONFIGURATION_PROGRAM_CONFIGURATION_REGISTERS = 0x50;
constexpr u32 CONFIGURATION_READ_CONFIGURATION_REGISTERS = 0x60;
constexpr u32 CONFIGURATION_MASS_PROGRAM = 0x70;
constexpr u32 CONFIGURATION_MASS_ERASE = 0x80;

constexpr u32 CONFIG_BCR1 = 0;
constexpr u32 CONFIG_BCR2 = 1;
constexpr u32 CONFIG_CR = 2;
constexpr u32 CONFIG_RR = 3;
constexpr u32 CONFIG_RC = 4;

// Configuration register: retry counter behavior.
constexpr u8 CR_RETRY_COUNTER_ENABLE = 0x04;
constexpr u8 CR_RETRY_COUNTER_RESET = 0x08;
constexpr u8 CR_UNAUTHORIZED_ACCESS_MASK = 0xC0;
constexpr u8 CR_DENY_ALL_COMMANDS = 0x80;

// Array control register: one nibble per half of the array pair.
constexpr u32 BCR_X = 8; // Write needs the write password
constexpr u32 BCR_Y = 4; // Read needs the read password
constexpr u32 BCR_Z = 2; // Read/write lock
constexpr u32 BCR_T = 1; // Program only

constexpr u8 VERIFY_PASSWORD_COMMAND = 0xC0;

} // namespace

bool Chip::Initialize(const u8* image, size_t size)
{
  if (size != IMAGE_SIZE)
    return false;

  std::memcpy(m_response_to_reset.data(), image, RESPONSE_TO_RESET_SIZE);
  image += RESPONSE_TO_RESET_SIZE;
  std::memcpy(m_write_password.data(), image, PASSWORD_SIZE);
  image += PASSWORD_SIZE;
  std::memcpy(m_read_password.data(), image, PASSWORD_SIZE);
  image += PASSWORD_SIZE;
  std::memcpy(m_configuration_password.data(), image, PASSWORD_SIZE);
  image += PASSWORD_SIZE;
  std::memcpy(m_configuration_registers.data(), image, CONFIGURATION_REGISTER_COUNT);
  image += CONFIGURATION_REGISTER_COUNT;
  std::memcpy(m_data.data(), image, DATA_SIZE);

  Reset();
  return true;
}

void Chip::Reset()
{
  m_cs_high = false;
  m_scl = false;
  m_sda_in = false;
  m_sda_out = false;
  m_state = State::Stop;
  m_shift = 0;
  m_bit = 0;
  m_byte = 0;
  m_command = 0;
  m_address = 0;
  m_password_matched = false;
  m_write_buffer.fill(0);
  m_password_temp.fill(0);
}

void Chip::SetChipSelectLine(bool high)
{
  // Either edge of chip select ends whatever command was in progress.
  if (m_cs_high != high)
  {
    m_state = State::Stop;
    if (high)
      m_sda_out = false;
  }

  m_cs_high = high;
}

bool Chip::GetDataOutLine() const
{
  // An unselected chip does not drive SDA, so the pulled-up bus reads high.
  return m_cs_high ? true : m_sda_out;
}

Chip::Password& Chip::CurrentPassword()
{
  switch (m_command & COMMAND_MASK)
  {
    case COMMAND_WRITE:
      return m_write_password;

    case COMMAND_READ:
      return m_read_password;

    case COMMAND_CONFIGURATION:
      if (m_address == CONFIGURATION_PROGRAM_WRITE_PASSWORD)
        return m_write_password;
      if (m_address == CONFIGURATION_PROGRAM_READ_PASSWORD)
        return m_read_password;
      return m_configuration_password;

    default:
      return m_configuration_password;
  }
}

u32 Chip::DataOffset() const
{
  // A transfer wraps inside its own 128 byte array.
  const u32 block_offset = ((m_command & 1) << 8) + m_address;
  return (block_offset & 0x180) | ((block_offset + m_byte) & 0x7F);
}

u8 Chip::ArrayControlRegister() const
{
  u32 bcr = m_configuration_registers[(m_command & 1) ? CONFIG_BCR2 : CONFIG_BCR1];
  if (m_address & 0x80)
    bcr >>= 4;
  return static_cast<u8>(bcr);
}

void Chip::PasswordAccepted()
{
  if (m_configuration_registers[CONFIG_CR] & CR_RETRY_COUNTER_RESET)
    m_configuration_registers[CONFIG_RC] = 0;

  // The host normally sends START before the verify command, which also clears the byte count. Without it the count
  // would still be at the end of the password.
  m_byte = 0;

  switch (m_command & COMMAND_MASK)
  {
    case COMMAND_WRITE:
      m_state = State::WriteData;
      break;
    case COMMAND_READ:
    case COMMAND_READ_USE_CONFIGURATION_PASSWORD:
      m_state = State::ReadData;
      break;
    case COMMAND_WRITE_USE_CONFIGURATION_PASSWORD:
      m_state = State::ConfigurationWriteData;
      break;
    case COMMAND_CONFIGURATION:
      switch (m_address)
      {
        case CONFIGURATION_PROGRAM_WRITE_PASSWORD:
          m_state = State::ProgramWritePassword;
          m_byte = 0;
          break;
        case CONFIGURATION_PROGRAM_READ_PASSWORD:
          m_state = State::ProgramReadPassword;
          m_byte = 0;
          break;
        case CONFIGURATION_PROGRAM_CONFIGURATION_PASSWORD:
          m_state = State::ProgramConfigurationPassword;
          m_byte = 0;
          break;
        case CONFIGURATION_RESET_WRITE_PASSWORD:
          m_state = State::ResetWritePassword;
          break;
        case CONFIGURATION_RESET_READ_PASSWORD:
          m_state = State::ResetReadPassword;
          break;
        case CONFIGURATION_PROGRAM_CONFIGURATION_REGISTERS:
          m_state = State::WriteConfigurationRegisters;
          m_byte = 0;
          break;
        case CONFIGURATION_READ_CONFIGURATION_REGISTERS:
          m_state = State::ReadConfigurationRegisters;
          m_byte = 0;
          break;
        case CONFIGURATION_MASS_PROGRAM:
          m_state = State::MassProgram;
          break;
        case CONFIGURATION_MASS_ERASE:
          m_state = State::MassErase;
          break;
        default:
          break;
      }
      break;
  }
}

void Chip::CommandAddressReceived()
{
  m_address = m_shift;
  DEV_LOG("[X76F041] command 0x{:02X} address 0x{:02X}", m_command, m_address);

  const u8 cr = m_configuration_registers[CONFIG_CR];
  const bool retries_exhausted =
    (cr & CR_RETRY_COUNTER_ENABLE) != 0 && m_configuration_registers[CONFIG_RR] == m_configuration_registers[CONFIG_RC];
  const auto reject = [this]() {
    DEV_LOG("[X76F041] unauthorized access rejected");
    m_state = State::Stop;
    m_sda_out = true;
    m_byte = 0;
  };

  if (retries_exhausted && (cr & CR_UNAUTHORIZED_ACCESS_MASK) == CR_DENY_ALL_COMMANDS)
  {
    reject();
    return;
  }

  if ((m_command & COMMAND_MASK) == COMMAND_CONFIGURATION)
  {
    // Configuration commands do not depend on the array control registers.
    if (m_address == CONFIGURATION_RESET_WRITE_PASSWORD || m_address == CONFIGURATION_RESET_READ_PASSWORD ||
        m_address == CONFIGURATION_MASS_PROGRAM || m_address == CONFIGURATION_MASS_ERASE)
    {
      PasswordAccepted();
    }
    else
    {
      m_state = State::LoadPassword;
      m_byte = 0;
    }
    return;
  }

  if (retries_exhausted)
  {
    // Only configuration commands remain.
    reject();
    return;
  }

  const u32 bcr = ArrayControlRegister();
  const u32 group = m_command & COMMAND_MASK;
  if ((group == COMMAND_READ && (bcr & BCR_Z) != 0 && (bcr & BCR_T) != 0) ||
      (group == COMMAND_WRITE && (bcr & BCR_Z) != 0))
  {
    DEV_LOG("[X76F041] command not allowed by array control 0x{:X}", bcr);
    m_state = State::Stop;
    m_sda_out = true;
    m_byte = 0;
  }
  else if ((group == COMMAND_WRITE && (bcr & BCR_X) == 0) || (group == COMMAND_READ && (bcr & BCR_Y) == 0))
  {
    DEV_LOG("[X76F041] password not required (array control 0x{:X})", bcr);
    PasswordAccepted();
  }
  else
  {
    m_state = State::LoadPassword;
    m_byte = 0;
  }
}

void Chip::ProgramPassword(Password& target)
{
  m_password_temp[m_byte++] = static_cast<u8>(m_shift);
  if (m_byte != m_password_temp.size())
    return;

  // The new password has to be sent twice.
  if (std::memcmp(&m_password_temp[0], &m_password_temp[PASSWORD_SIZE], PASSWORD_SIZE) == 0)
    std::memcpy(target.data(), m_password_temp.data(), PASSWORD_SIZE);
  else
    m_sda_out = true;

  m_password_temp.fill(0);
  m_byte = 0;
}

void Chip::ClockInByteComplete()
{
  // The ninth clock acknowledges the byte unless processing it says otherwise.
  m_sda_out = false;

  switch (m_state)
  {
    case State::LoadCommand:
      m_command = m_shift;
      DEV_LOG("[X76F041] command byte 0x{:02X}", m_command);
      m_state = State::LoadAddress;
      break;

    case State::LoadAddress:
      CommandAddressReceived();
      break;

    case State::LoadPassword:
      m_write_buffer[m_byte++] = static_cast<u8>(m_shift);
      if (m_byte == m_write_buffer.size())
      {
        m_state = State::VerifyPassword;

        // The comparison is made here rather than at the verify command, since the verify ACK is polled repeatedly
        // and that would count a single bad password many times against the retry counter.
        m_password_matched = std::memcmp(CurrentPassword().data(), m_write_buffer.data(), PASSWORD_SIZE) == 0;
        DEV_LOG("[X76F041] password {}", m_password_matched ? "accepted" : "rejected");
        if (!m_password_matched && (m_configuration_registers[CONFIG_CR] & CR_RETRY_COUNTER_ENABLE))
          m_configuration_registers[CONFIG_RC]++;
      }
      break;

    case State::VerifyPassword:
      if (m_shift == VERIFY_PASSWORD_COMMAND)
      {
        if (m_password_matched)
          PasswordAccepted();
        else
          m_sda_out = true;
      }
      break;

    case State::WriteData:
      m_write_buffer[m_byte++] = static_cast<u8>(m_shift);
      if (m_byte == m_write_buffer.size())
      {
        const u32 bcr = ArrayControlRegister();
        if ((bcr & (BCR_Z | BCR_T)) == BCR_T)
        {
          // A program-only array can have bits set but not cleared.
          for (m_byte = 0; m_byte < m_write_buffer.size(); m_byte++)
          {
            if (m_write_buffer[m_byte] < m_data[DataOffset()])
            {
              DEV_LOG("[X76F041] write would clear bits of a program-only array");
              m_sda_out = true;
              break;
            }
          }

          if (m_sda_out)
          {
            m_byte = 0;
            break;
          }
        }

        for (m_byte = 0; m_byte < m_write_buffer.size(); m_byte++)
          m_data[DataOffset()] = m_write_buffer[m_byte];
        m_byte = 0;
        DEV_LOG("[X76F041] data page written");
      }
      break;

    case State::ConfigurationWriteData:
      // Configuration writes are not limited to a whole page.
      m_data[DataOffset()] = static_cast<u8>(m_shift);
      m_byte++;
      break;

    case State::WriteConfigurationRegisters:
      m_configuration_registers[m_byte++] = static_cast<u8>(m_shift);
      if (m_byte == m_configuration_registers.size())
        m_byte = 0;
      break;

    case State::ProgramWritePassword:
      ProgramPassword(m_write_password);
      break;

    case State::ProgramReadPassword:
      ProgramPassword(m_read_password);
      break;

    case State::ProgramConfigurationPassword:
      ProgramPassword(m_configuration_password);
      break;

    case State::ResetWritePassword:
      m_write_password.fill(0);
      break;

    case State::ResetReadPassword:
      m_read_password.fill(0);
      break;

    case State::MassProgram:
    case State::MassErase:
    {
      const u8 fill = m_state == State::MassErase ? 0xFF : 0x00;
      m_data.fill(fill);
      m_configuration_password.fill(fill);
      m_configuration_registers.fill(fill);
      m_write_password.fill(fill);
      m_read_password.fill(fill);
      break;
    }

    default:
      break;
  }

  m_bit = 0;
  m_shift = 0;
}

void Chip::ClockRising()
{
  switch (m_state)
  {
    case State::Stop:
      break;

    case State::ReadData:
    case State::ReadConfigurationRegisters:
      if (m_bit < 8)
      {
        if (m_bit == 0)
        {
          if (m_state == State::ReadData)
          {
            m_shift = m_data[DataOffset()];
            DEV_LOG("[X76F041] read data[0x{:03X}] = 0x{:02X}", DataOffset(), m_shift);
          }
          else
          {
            m_shift = m_configuration_registers[m_byte % CONFIGURATION_REGISTER_COUNT];
            DEV_LOG("[X76F041] read configuration register {} = 0x{:02X}", m_byte % CONFIGURATION_REGISTER_COUNT,
                    m_shift);
          }
        }

        m_sda_out = ((m_shift >> 7) & 1) != 0;
        m_shift <<= 1;
        m_bit++;
      }
      else
      {
        // The ninth clock carries the host's ACK, which asks for the next byte, or NACK, which does not.
        m_bit = 0;
        m_sda_out = false;
        if (!m_sda_in)
          m_byte++;
      }
      break;

    default:
      if (m_bit < 8)
      {
        m_shift = (m_shift << 1) | (m_sda_in ? 1 : 0);
        m_bit++;
      }
      else
      {
        ClockInByteComplete();
      }
      break;
  }
}

void Chip::SetClockLine(bool high)
{
  const bool rising = high && !m_scl;
  m_scl = high;
  if (rising && !m_cs_high)
    ClockRising();
}

void Chip::SetDataInLine(bool high)
{
  if (!m_cs_high && m_scl)
  {
    if (high && !m_sda_in)
    {
      DEV_LOG("[X76F041] STOP");
      m_state = State::Stop;
      m_sda_out = false;
    }
    else if (!high && m_sda_in)
    {
      // START. A repeated START in the middle of a read restarts with a new address; elsewhere it is ignored.
      switch (m_state)
      {
        case State::Stop:
          DEV_LOG("[X76F041] START");
          m_state = State::LoadCommand;
          break;

        case State::ReadData:
          DEV_LOG("[X76F041] repeated START");
          m_state = State::LoadAddress;
          break;

        default:
          break;
      }

      m_bit = 0;
      m_byte = 0;
      m_shift = 0;
      m_sda_out = false;
    }
  }

  m_sda_in = high;
}

bool Chip::DoState(StateWrapper& sw)
{
  sw.Do(&m_cs_high);
  sw.Do(&m_scl);
  sw.Do(&m_sda_in);
  sw.Do(&m_sda_out);
  u8 state = static_cast<u8>(m_state);
  sw.Do(&state);
  sw.Do(&m_shift);
  sw.Do(&m_bit);
  sw.Do(&m_byte);
  sw.Do(&m_command);
  sw.Do(&m_address);
  sw.Do(&m_password_matched);
  sw.DoArray(m_write_buffer.data(), m_write_buffer.size());
  sw.DoArray(m_password_temp.data(), m_password_temp.size());
  sw.DoArray(m_response_to_reset.data(), m_response_to_reset.size());
  sw.DoArray(m_write_password.data(), m_write_password.size());
  sw.DoArray(m_read_password.data(), m_read_password.size());
  sw.DoArray(m_configuration_password.data(), m_configuration_password.size());
  sw.DoArray(m_configuration_registers.data(), m_configuration_registers.size());
  sw.DoArray(m_data.data(), m_data.size());
  if (sw.IsReading())
  {
    // Command and address are single bytes. The states that receive into a buffer keep the byte count inside it;
    // reads and configuration data writes wrap inside the array.
    if (sw.HasError() || state > static_cast<u8>(State::MassErase) || m_bit > 8 || m_command > 0xFF || m_address > 0xFF)
    {
      return false;
    }
    m_state = static_cast<State>(state);
    switch (m_state)
    {
      case State::LoadPassword:
      case State::WriteData:
        if (m_byte >= m_write_buffer.size())
          return false;
        break;
      case State::WriteConfigurationRegisters:
        if (m_byte >= m_configuration_registers.size())
          return false;
        break;
      case State::ProgramWritePassword:
      case State::ProgramReadPassword:
      case State::ProgramConfigurationPassword:
        if (m_byte >= m_password_temp.size())
          return false;
        break;
      default:
        break;
    }
  }
  return !sw.HasError();
}

} // namespace X76F041
