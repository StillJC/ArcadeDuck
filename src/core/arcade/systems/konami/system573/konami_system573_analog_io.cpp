// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_analog_io.h"

#include "util/state_wrapper.h"

namespace KonamiSystem573 {
namespace {

constexpr u32 LATCH_OFFSET = 0x80;
constexpr u32 LATCH_STRIDE = 0x08;

// Latch bit of each output line within its latch, as MAME's GX700-PWB(F) output numbering (ksys573.cpp).
constexpr std::array<u8, 8> LINE_BITS = {{7, 6, 1, 0, 5, 4, 3, 2}};

} // namespace

void AnalogIOBoard::Reset()
{
  m_latches.fill(0);
}

void AnalogIOBoard::WriteRegister(u32 offset, u16 value)
{
  if (offset < LATCH_OFFSET || ((offset - LATCH_OFFSET) % LATCH_STRIDE) != 0)
    return;

  const u32 latch = (offset - LATCH_OFFSET) / LATCH_STRIDE;
  if (latch < NUM_LATCHES)
    m_latches[latch] = static_cast<u8>(value);
}

bool AnalogIOBoard::GetOutputLine(u32 line) const
{
  return ((m_latches[line / 8] >> LINE_BITS[line % 8]) & 1) != 0;
}

bool AnalogIOBoard::DoState(StateWrapper& sw)
{
  sw.DoArray(m_latches.data(), m_latches.size());
  return !sw.HasError();
}

} // namespace KonamiSystem573
