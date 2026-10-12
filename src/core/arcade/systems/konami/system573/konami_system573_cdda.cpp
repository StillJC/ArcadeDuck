// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_cdda.h"

#include "util/cd_image.h"

namespace KonamiSystem573 {
namespace {

constexpr u8 SELECT_MASK = 0x0f;
constexpr u8 VOLUME_MAX = 0xff;

constexpr u8 PAGE_IMMED = 0x04;
constexpr u8 PAGE_SOTC = 0x02;
constexpr u32 PAGE_BLOCKS_PER_SECOND = 6;
constexpr u32 PAGE_PORTS = 8;
constexpr u16 BLOCKS_PER_SECOND = CDImage::FRAMES_PER_SECOND;

constexpr std::array<CDAudio::Port, 4> DEFAULT_PORTS = {{{1, VOLUME_MAX}, {2, VOLUME_MAX}, {0, 0}, {0, 0}}};

} // namespace

CDAudio::CDAudio()
{
  m_ports = DEFAULT_PORTS;
}

void CDAudio::Reset()
{
  m_immed = true;
  m_sotc = false;
  m_ports = DEFAULT_PORTS;
}

void CDAudio::GetModePage(std::array<u8, MODE_PAGE_SIZE>& page) const
{
  page.fill(0);
  page[0] = MODE_PAGE_CODE;
  page[1] = MODE_PAGE_SIZE - 2;
  page[2] = (m_immed ? PAGE_IMMED : 0) | (m_sotc ? PAGE_SOTC : 0);
  page[PAGE_BLOCKS_PER_SECOND] = static_cast<u8>(BLOCKS_PER_SECOND >> 8);
  page[PAGE_BLOCKS_PER_SECOND + 1] = static_cast<u8>(BLOCKS_PER_SECOND);
  for (u32 i = 0; i < m_ports.size(); i++)
  {
    page[PAGE_PORTS + (i * 2)] = m_ports[i].select;
    page[PAGE_PORTS + (i * 2) + 1] = m_ports[i].volume;
  }
}

void CDAudio::SetModePage(const std::array<u8, MODE_PAGE_SIZE>& page)
{
  m_immed = (page[2] & PAGE_IMMED) != 0;
  m_sotc = (page[2] & PAGE_SOTC) != 0;
  for (u32 i = 0; i < m_ports.size(); i++)
  {
    m_ports[i].select = page[PAGE_PORTS + (i * 2)] & SELECT_MASK;
    m_ports[i].volume = page[PAGE_PORTS + (i * 2) + 1];
  }
}

} // namespace KonamiSystem573
