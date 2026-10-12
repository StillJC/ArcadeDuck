// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>

namespace KonamiSystem573 {

// CD audio control state of the CR-589 drive: the mode page (0x0E) that routes the two audio channels to the
// line outputs.
class CDAudio
{
public:
  static constexpr u32 MODE_PAGE_SIZE = 16;
  static constexpr u8 MODE_PAGE_CODE = 0x0e;

  struct Port
  {
    u8 select;
    u8 volume;
  };

  CDAudio();

  // Restores the power-on audio control page.
  void Reset();

  // Audio control page (0x0E), as the 16 bytes of the page.
  void GetModePage(std::array<u8, MODE_PAGE_SIZE>& page) const;
  void SetModePage(const std::array<u8, MODE_PAGE_SIZE>& page);

private:
  bool m_immed = true;
  bool m_sotc = false;
  std::array<Port, 4> m_ports{};
};

} // namespace KonamiSystem573
