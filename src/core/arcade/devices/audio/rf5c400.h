// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <functional>

class StateWrapper;

namespace RF5C400 {

class Chip
{
public:
  static constexpr u32 NUM_VOICES = 32;

  // The chip reads and writes its sample memory in 16-bit words at word addresses.
  using ReadCallback = std::function<u16(u32 word_address)>;
  using WriteCallback = std::function<void(u32 word_address, u16 value)>;

  void Initialize(ReadCallback read_word, WriteCallback write_word);
  void Reset();

  // Register numbers are the 16-bit register index, i.e. the byte offset from the chip base divided by 2.
  u16 ReadRegister(u32 reg);
  void WriteRegister(u32 reg, u16 value);

  // Produces one sample for the chip's native 44.1 kHz output.
  void GenerateFrame(s32* left, s32* right);

  /// Registers and voice positions. The sample memory belongs to the caller.
  bool DoState(StateWrapper& sw);

private:
  enum class Phase : u8
  {
    Off,
    Playing,
    Release,
  };

  struct Voice
  {
    std::array<u16, 0x20> registers = {};
    u64 position = 0; // sample word address in the upper bits, 16 fractional bits
    u64 step = 0;
    Phase phase = Phase::Off;
    u32 level = 0;
  };

  void WriteChannelControl(u16 value);
  void WriteVoiceRegister(Voice& voice, u32 reg, u16 value);
  void WriteExternalMemoryCommand(u16 command);

  ReadCallback m_read_word;
  WriteCallback m_write_word;

  std::array<u16, 256> m_volume_gain = {};
  std::array<u32, 256> m_pan_gain = {};
  std::array<u16, 0x400> m_global_registers = {};
  std::array<Voice, NUM_VOICES> m_voices = {};
  u32 m_external_address = 0;
  u16 m_external_data = 0;
};

} // namespace RF5C400
