// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/systems/konami/system573/konami_system573_adc.h"
#include "core/types.h"

#include <array>

class StateWrapper;

namespace KonamiSystem573 {

// Punch Mania punching pads.
//
// The six pads (left and right column, top to bottom) are pushed out and pulled back by motors that the game drives
// through the analog I/O board outputs. A potentiometer on each pad is read through the ADC0838 of the security
// cassette, channels 0-5. A punch knocks the pad back to its rest position.
class PunchPads
{
public:
  static constexpr u32 NUM_PADS = 6;

  explicit PunchPads(u64 ticks_per_second);

  void Reset(u64 now);

  // Motor drive of one pad: +1 out, -1 in, 0 off.
  void SetMotor(u32 pad, s32 direction, u64 now);

  // Moves the pads up to 'now'; a pad that is being punched stays at its rest position.
  void Update(const std::array<bool, NUM_PADS>& punched, u64 now);

  [[nodiscard]] SerialADC& GetADC() { return m_adc; }

  // Potentiometer position as of the last update: 50 at rest, 150 fully out.
  [[nodiscard]] float GetPosition(u32 pad) const { return m_position[pad]; }

  bool DoState(StateWrapper& sw);

private:
  void Advance(u64 now);

  SerialADC m_adc{SerialADC::Type::ADC0838};
  u64 m_ticks_per_second;
  u64 m_last_update = 0;
  std::array<float, NUM_PADS> m_position{};
  std::array<s32, NUM_PADS> m_motor{};
  std::array<bool, NUM_PADS> m_punched{};
};

} // namespace KonamiSystem573
