// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>

class StateWrapper;

namespace M65851 {

// The control side of the Mitsubishi M65851 karaoke effects processor. The chip's registers are loaded through a
// 3-wire serial port, but what they mean and how the audio is processed are not known, so no audio is generated.
class Chip
{
public:
  static constexpr u32 NUM_GROUPS = 4;

  void Reset();

  // The serial port shares a control register with other board bits. Bit 0 latches, bit 1 is the clock and bit 2 is
  // the data. A word is 16 bits, most significant first, shifted in on the falling clock edge and committed when the
  // latch rises. Clock edges outside a transfer only disturb the shift register, never a committed group.
  void WriteControl(u16 value);

  // The last word latched for a group. Bits 15-14 of a word select its group.
  u16 GetGroup(u32 group) const { return m_groups[group]; }

  bool DoState(StateWrapper& sw);

private:
  std::array<u16, NUM_GROUPS> m_groups = {};
  u16 m_shift = 0;
  u32 m_shifted_bits = 0;
  bool m_clock = true;
  bool m_latch = false;
};

} // namespace M65851
