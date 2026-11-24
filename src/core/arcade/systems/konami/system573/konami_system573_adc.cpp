// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_adc.h"

#include "util/state_wrapper.h"

#include <algorithm>
#include <limits>

namespace KonamiSystem573 {

SerialADC::SerialADC(Type type) : m_type(type)
{
}

void SerialADC::Reset()
{
  m_cs = true;
  m_clk = false;
  m_di = false;
  m_do = true;
  m_sars = true;
  m_state = State::Idle;
  m_bit = 0;
}

void SerialADC::SetChannel(u32 channel, u8 value)
{
  if (channel < MAX_CHANNELS)
    m_channels[channel] = value;
}

void SerialADC::SetLines(bool cs, bool clk, bool di)
{
  m_di = di;

  if (cs != m_cs)
  {
    m_cs = cs;
    m_state = cs ? State::Idle : State::WaitForStart;
    m_sars = true;
    m_do = true;
  }

  if (clk != m_clk)
  {
    m_clk = clk;
    if (!m_cs)
    {
      if (clk)
        ClockRising();
      else
        ClockFalling();
    }
  }
}

void SerialADC::ClockRising()
{
  switch (m_state)
  {
    case State::WaitForStart:
      if (m_di)
      {
        m_state = State::ShiftAddress;
        m_sars = false;
        m_single_ended = false;
        m_odd = false;
        m_select1 = false;
        m_select0 = false;
        m_bit = 0;
      }
      break;

    case State::ShiftAddress:
    {
      // SGL/DIF, ODD/SIGN, SELECT 1, SELECT 0 (the ADC0834 has no SELECT 0 bit).
      switch (m_bit)
      {
        case 0:
          m_single_ended = m_di;
          break;
        case 1:
          m_odd = m_di;
          break;
        case 2:
          m_select1 = m_di;
          break;
        default:
          m_select0 = m_di;
          break;
      }

      const u32 address_bits = (m_type == Type::ADC0838) ? 4 : 3;
      if (++m_bit == address_bits)
        m_state = State::MuxSettle;
      break;
    }

    case State::WaitForSE:
      // SE is tied low: the least significant bit first output follows directly.
      m_sars = false;
      m_state = State::OutputLSBFirst;
      m_bit = 1;
      break;

    default:
      break;
  }
}

void SerialADC::ClockFalling()
{
  switch (m_state)
  {
    case State::MuxSettle:
      m_result = Convert();
      m_state = State::OutputMSBFirst;
      m_bit = 7;
      m_sars = true;
      m_do = false;
      break;

    case State::OutputMSBFirst:
      m_do = ((m_result >> m_bit) & 1) != 0;
      if (m_bit == 0)
        m_state = State::WaitForSE;
      else
        m_bit--;
      break;

    case State::OutputLSBFirst:
      m_do = ((m_result >> m_bit) & 1) != 0;
      if (++m_bit == 8)
        m_state = State::Finished;
      break;

    case State::Finished:
      m_state = State::Idle;
      m_do = false;
      break;

    default:
      break;
  }
}

u8 SerialADC::Convert() const
{
  const u32 positive = (m_type == Type::ADC0838) ?
                         (static_cast<u32>(m_odd) | (static_cast<u32>(m_select0) << 1) |
                          (static_cast<u32>(m_select1) << 2)) :
                         (static_cast<u32>(m_odd) | (static_cast<u32>(m_select1) << 1));

  // Single-ended inputs are measured against ground (COM on the ADC0838); differential pairs against their neighbour.
  const s32 negative = m_single_ended ? 0 : m_channels[positive ^ 1];
  return static_cast<u8>(std::clamp<s32>(m_channels[positive] - negative, 0, 255));
}

bool SerialADC::DoState(StateWrapper& sw)
{
  sw.DoArray(m_channels.data(), m_channels.size());
  sw.Do(&m_cs);
  sw.Do(&m_clk);
  sw.Do(&m_di);
  sw.Do(&m_do);
  sw.Do(&m_sars);
  u8 state = static_cast<u8>(m_state);
  sw.Do(&state);
  sw.Do(&m_bit);
  sw.Do(&m_single_ended);
  sw.Do(&m_odd);
  sw.Do(&m_select1);
  sw.Do(&m_select0);
  sw.Do(&m_result);
  if (sw.IsReading())
  {
    if (state > static_cast<u8>(State::Finished))
      return false;
    m_state = static_cast<State>(state);

    // States saved by earlier builds wrapped the bit counter after the last most significant bit first.
    if (m_state == State::WaitForSE && m_bit == std::numeric_limits<u32>::max())
      m_bit = 0;

    // Output states shift the 8-bit result; the other states keep the last count, at most 8.
    const bool output = (m_state == State::OutputMSBFirst || m_state == State::OutputLSBFirst);
    if (m_bit > (output ? 7u : 8u))
      return false;
  }
  return !sw.HasError();
}

} // namespace KonamiSystem573
