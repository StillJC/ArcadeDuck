// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>

class StateWrapper;

namespace KonamiSystem573 {

// GN845-PWB(B) stage boards of Dance Dance Revolution cabinets, one per player stage.
//
// Each board takes a data and a clock line from the cabinet outputs and passes the four panel sensors of its stage
// to IN2, bits 8-11 for the first stage and 0-3 for the second (left, right, up, down; active low). Once the game
// has clocked the 13-bit word 0xC90 into a board, the board answers the next 21 clocks on its right and up lines.
// While a board answers, the right and up lines of the other stage read low.
class DanceStageBoards
{
public:
  static constexpr u32 NUM_STAGES = 2;

  void Reset();

  // The levels of the data and clock lines of one stage. Data is shifted in on the rising clock edge.
  void SetLines(u32 stage, bool data, bool clock);

  // The IN2 panel bits as the game reads them through the boards.
  [[nodiscard]] u16 ReadPanels(u16 panels) const;

  bool DoState(StateWrapper& sw);

private:
  struct Board
  {
    bool data;
    bool clock;
    u16 shift;
    bool answering;
    u8 step;
  };

  std::array<Board, NUM_STAGES> m_boards{};
};

} // namespace KonamiSystem573
