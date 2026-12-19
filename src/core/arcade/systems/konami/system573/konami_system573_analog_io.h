// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>

class StateWrapper;

namespace KonamiSystem573 {

// GX700-PWB(F) analog I/O board, behind the 0x1F640000 expansion window of the main board.
//
// The host side is four 8-bit output latches at 0x80, 0x88, 0x90 and 0x98 that drive the cabinet lamps and the
// lines of devices such as the dance stage boards. Nothing on the window reads back; reads return 0.
class AnalogIOBoard
{
public:
  static constexpr u32 WINDOW_SIZE = 0x100;
  static constexpr u32 NUM_LATCHES = 4;
  static constexpr u32 NUM_OUTPUT_LINES = NUM_LATCHES * 8;

  void Reset();

  void WriteRegister(u32 offset, u16 value);

  // Output line n is bit n % 8 of latch n / 8, in the cabinet wiring order of the latch bits.
  [[nodiscard]] bool GetOutputLine(u32 line) const;

  bool DoState(StateWrapper& sw);

private:
  std::array<u8, NUM_LATCHES> m_latches{};
};

} // namespace KonamiSystem573
