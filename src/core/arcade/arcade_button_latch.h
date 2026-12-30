// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "common/types.h"

namespace ArcadeInput {

/// The state of one digital control as the guest sees it, used when a game preserves short presses.
///
/// Host events are delivered between emulated frames, so a press and release that arrive together would leave the guest
/// no time to read the press. A change is therefore held until emulated time has passed since the previous one; later
/// changes wait their turn. The waiting changes are always alternate presses and releases, so only their number is
/// kept. This lengthens a tap shorter than one host poll to one frame.
class ButtonLatch
{
public:
  /// Changes that may wait. Beyond this a press and release pair is dropped, which keeps the final state.
  static constexpr u8 MAX_PENDING = 3;

  bool IsPressed() const { return m_pressed; }

  /// Records that the host state became pressed or released. `ticks` is the current emulated time.
  void Set(bool pressed, u64 ticks)
  {
    const bool latest = m_pressed != ((m_pending % 2) != 0);
    if (pressed == latest)
      return;

    if (m_pending == 0 && !(m_changed && ticks == m_change_ticks))
      Toggle(ticks);
    else if (++m_pending > MAX_PENDING)
      m_pending -= 2;
  }

  /// Applies the next waiting change once emulated time has passed. Returns true if the guest state changed.
  bool Update(u64 ticks)
  {
    if (m_pending == 0 || ticks == m_change_ticks)
      return false;

    m_pending--;
    Toggle(ticks);
    return true;
  }

  /// Sets the state at once and drops anything waiting.
  void Reset(bool pressed)
  {
    m_pressed = pressed;
    m_pending = 0;
    m_changed = false;
  }

private:
  void Toggle(u64 ticks)
  {
    m_pressed = !m_pressed;
    m_change_ticks = ticks;
    m_changed = true;
  }

  u64 m_change_ticks = 0;
  bool m_pressed = false;
  bool m_changed = false;
  u8 m_pending = 0;
};

} // namespace ArcadeInput
