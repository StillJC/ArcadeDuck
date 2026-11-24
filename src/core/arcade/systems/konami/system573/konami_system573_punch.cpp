// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_punch.h"

#include "util/state_wrapper.h"

#include <algorithm>

namespace KonamiSystem573 {
namespace {

// Potentiometer travel and motor speed as MAME's model of the pads (ksys573.cpp), which takes them from the game's
// own I/O simulation mode: the pot reads 50 at rest and 150 fully out, and a motor covers the travel in half a second.
constexpr float POSITION_REST = 50.0f;
constexpr float POSITION_OUT = 150.0f;
constexpr float TRAVEL_PER_SECOND = (POSITION_OUT - POSITION_REST) * 2.0f;

} // namespace

PunchPads::PunchPads(u64 ticks_per_second) : m_ticks_per_second(ticks_per_second)
{
}

void PunchPads::Reset(u64 now)
{
  m_adc.Reset();
  for (u32 channel = NUM_PADS; channel < SerialADC::MAX_CHANNELS; channel++)
    m_adc.SetChannel(channel, 0xff);
  m_last_update = now;
  m_position.fill(POSITION_REST);
  m_motor.fill(0);
  m_punched.fill(false);
  Advance(now);
}

void PunchPads::SetMotor(u32 pad, s32 direction, u64 now)
{
  if (m_motor[pad] == direction)
    return;

  Advance(now);
  m_motor[pad] = direction;
}

void PunchPads::Update(const std::array<bool, NUM_PADS>& punched, u64 now)
{
  Advance(now);
  m_punched = punched;
  Advance(now);
}

void PunchPads::Advance(u64 now)
{
  const float seconds = static_cast<float>(now - m_last_update) / static_cast<float>(m_ticks_per_second);
  m_last_update = now;

  for (u32 pad = 0; pad < NUM_PADS; pad++)
  {
    if (m_punched[pad])
      m_position[pad] = POSITION_REST;
    else
      m_position[pad] = std::clamp(m_position[pad] + seconds * TRAVEL_PER_SECOND * static_cast<float>(m_motor[pad]),
                                   POSITION_REST, POSITION_OUT);

    // The potentiometer reads inverted against VREF.
    m_adc.SetChannel(pad, static_cast<u8>(255.0f - m_position[pad]));
  }
}

bool PunchPads::DoState(StateWrapper& sw)
{
  if (!m_adc.DoState(sw))
    return false;
  sw.Do(&m_last_update);
  sw.DoArray(m_position.data(), m_position.size());
  sw.DoArray(m_motor.data(), m_motor.size());
  for (bool& punched : m_punched)
    sw.Do(&punched);

  if (sw.IsReading())
  {
    // The comparisons also reject a NaN position.
    for (u32 pad = 0; pad < NUM_PADS; pad++)
    {
      if (!(m_position[pad] >= POSITION_REST && m_position[pad] <= POSITION_OUT) || m_motor[pad] < -1 ||
          m_motor[pad] > 1)
      {
        return false;
      }
    }
  }
  return !sw.HasError();
}

} // namespace KonamiSystem573
