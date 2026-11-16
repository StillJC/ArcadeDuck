// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>

/// Xicor X76F041 password-protected secure serial flash.
///
/// The chip holds four 128 byte arrays, three 8 byte passwords (write, read, configuration) and eight configuration
/// registers. The protocol and the 0x224 byte image layout follow the behavior of MAME's x76f041 device
/// (BSD-3-Clause, copyright-holders smf); see THIRD-PARTY-LICENSES.txt.
class StateWrapper;

namespace X76F041 {

/// Image layout: response to reset (4), write password (8), read password (8), configuration password (8),
/// configuration registers (8), data (512).
constexpr u32 RESPONSE_TO_RESET_SIZE = 4;
constexpr u32 PASSWORD_SIZE = 8;
constexpr u32 CONFIGURATION_REGISTER_COUNT = 8;
constexpr u32 DATA_SIZE = 512;
constexpr u32 IMAGE_SIZE =
  RESPONSE_TO_RESET_SIZE + 3 * PASSWORD_SIZE + CONFIGURATION_REGISTER_COUNT + DATA_SIZE;

class Chip
{
public:
  /// Loads a complete IMAGE_SIZE image and resets the bus state. Returns false if the image has the wrong size.
  bool Initialize(const u8* image, size_t size);

  /// Releases the bus. The memory, passwords, configuration and retry counter are kept.
  void Reset();

  // Chip select is active low. These methods take the physical line levels as driven by the host, and SDA is read back
  // through GetDataOutLine(); the chip answers ACK and data by pulling it low or high while it is selected.
  void SetChipSelectLine(bool high);
  void SetClockLine(bool high);
  void SetDataInLine(bool high);
  bool GetDataOutLine() const;

  /// Bus state and the complete memory, which the game may change while it runs.
  bool DoState(StateWrapper& sw);

private:
  enum class State : u8
  {
    Stop,
    LoadCommand,
    LoadAddress,
    LoadPassword,
    VerifyPassword,
    ReadData,
    WriteData,
    ConfigurationWriteData,
    ReadConfigurationRegisters,
    WriteConfigurationRegisters,
    ProgramWritePassword,
    ProgramReadPassword,
    ProgramConfigurationPassword,
    ResetWritePassword,
    ResetReadPassword,
    MassProgram,
    MassErase,
  };

  using Password = std::array<u8, PASSWORD_SIZE>;

  Password& CurrentPassword();
  u32 DataOffset() const;
  u8 ArrayControlRegister() const;
  void CommandAddressReceived();
  void PasswordAccepted();
  void ClockInByteComplete();
  void ProgramPassword(Password& target);
  void ClockRising();

  bool m_cs_high = false;
  bool m_scl = false;
  bool m_sda_in = false;
  bool m_sda_out = false;

  State m_state = State::Stop;
  u32 m_shift = 0;
  u32 m_bit = 0;
  u32 m_byte = 0;
  u32 m_command = 0;
  u32 m_address = 0;
  bool m_password_matched = false;

  std::array<u8, PASSWORD_SIZE> m_write_buffer = {};
  std::array<u8, PASSWORD_SIZE * 2> m_password_temp = {};

  std::array<u8, RESPONSE_TO_RESET_SIZE> m_response_to_reset = {};
  Password m_write_password = {};
  Password m_read_password = {};
  Password m_configuration_password = {};
  std::array<u8, CONFIGURATION_REGISTER_COUNT> m_configuration_registers = {};
  std::array<u8, DATA_SIZE> m_data = {};
};

} // namespace X76F041
