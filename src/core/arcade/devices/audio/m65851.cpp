// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/audio/m65851.h"

#include "util/state_wrapper.h"

#include "common/log.h"

Log_SetChannel(M65851);

namespace M65851 {
namespace {

constexpr u16 SERIAL_LATCH = 0x0001;
constexpr u16 SERIAL_CLOCK = 0x0002;
constexpr u16 SERIAL_DATA = 0x0004;
constexpr u32 WORD_BITS = 16;

} // namespace

void Chip::Reset()
{
  m_groups.fill(0);
  m_shift = 0;
  m_shifted_bits = 0;
  m_clock = true;
  m_latch = false;
}

void Chip::WriteControl(u16 value)
{
  const bool clock = (value & SERIAL_CLOCK) != 0;
  const bool latch = (value & SERIAL_LATCH) != 0;

  if (m_clock && !clock)
  {
    m_shift = static_cast<u16>((m_shift << 1) | ((value & SERIAL_DATA) ? 1 : 0));
    m_shifted_bits++;
  }

  if (!m_latch && latch)
  {
    if (m_shifted_bits >= WORD_BITS)
    {
      const u32 group = m_shift >> 14;
      m_groups[group] = m_shift;
      DEV_LOG("[M65851] group {} = 0x{:04X}", group, m_shift);
    }

    m_shifted_bits = 0;
  }

  m_clock = clock;
  m_latch = latch;
}

bool Chip::DoState(StateWrapper& sw)
{
  sw.DoArray(m_groups.data(), m_groups.size());
  sw.Do(&m_shift);
  sw.Do(&m_shifted_bits);
  sw.Do(&m_clock);
  sw.Do(&m_latch);
  return !sw.HasError();
}

} // namespace M65851
