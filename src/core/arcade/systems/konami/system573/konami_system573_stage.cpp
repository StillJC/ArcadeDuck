// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_stage.h"

#include "util/state_wrapper.h"

#include "common/log.h"

Log_SetChannel(KonamiSystem573Stage);

namespace KonamiSystem573 {
namespace {

constexpr u16 WAKE_UP_WORD = 0xc90;
constexpr u32 SHIFT_BITS = 13;
constexpr u8 ANSWER_STEPS = 22;

// Right (bit 1) and up (bit 2) lines of the stage nibble.
constexpr u16 ANSWER_LINES = 0x6;

// Levels of the right and up lines per answer step, as MAME's GN845-PWB(B) model (ksys573.cpp) gives them.
constexpr std::array<u8, ANSWER_STEPS> ANSWER = {{
  0, 6, 2, 4, 0, 4, 0, 4, 0, 4, 0, 4, 0, 4, 0, 4, 0, 4, 0, 4, 0, 4,
}};

// IN2 bit position of each stage's nibble.
constexpr std::array<u32, DanceStageBoards::NUM_STAGES> NIBBLE_SHIFT = {{8, 0}};

} // namespace

void DanceStageBoards::Reset()
{
  m_boards = {};
}

void DanceStageBoards::SetLines(u32 stage, bool data, bool clock)
{
  Board& board = m_boards[stage];
  board.data = data;
  const bool rising = clock && !board.clock;
  board.clock = clock;
  if (!rising)
    return;

  board.shift = static_cast<u16>((board.shift >> 1) | (static_cast<u16>(data) << (SHIFT_BITS - 1)));
  if (!board.answering)
  {
    if (board.shift == WAKE_UP_WORD)
    {
      VERBOSE_LOG("Stage {} board woken up", stage + 1);
      board.answering = true;
      board.step = 0;
    }
    return;
  }

  if (++board.step == ANSWER_STEPS)
  {
    board.answering = false;
    board.step = 0;
  }
}

u16 DanceStageBoards::ReadPanels(u16 panels) const
{
  const bool answering = m_boards[0].answering || m_boards[1].answering;
  if (!answering)
    return panels;

  for (u32 stage = 0; stage < NUM_STAGES; stage++)
  {
    // A board that is not answering is at step 0, whose levels are low.
    const u16 low_lines = static_cast<u16>(ANSWER_LINES & ~ANSWER[m_boards[stage].step]);
    panels = static_cast<u16>(panels & ~(low_lines << NIBBLE_SHIFT[stage]));
  }
  return panels;
}

bool DanceStageBoards::DoState(StateWrapper& sw)
{
  for (Board& board : m_boards)
  {
    sw.Do(&board.data);
    sw.Do(&board.clock);
    sw.Do(&board.shift);
    sw.Do(&board.answering);
    sw.Do(&board.step);

    // A board that is not answering is at step 0.
    if (sw.IsReading() && (board.step >= ANSWER_STEPS || (!board.answering && board.step != 0)))
      return false;
  }
  return !sw.HasError();
}

} // namespace KonamiSystem573
