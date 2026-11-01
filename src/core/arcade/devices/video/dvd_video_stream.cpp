// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/video/dvd_video_stream.h"

#include "common/log.h"

#include <algorithm>
#include <cstring>

Log_SetChannel(DvdVideoStream);

namespace Dvd {
namespace {

constexpr u8 STREAM_ID_PACK_HEADER = 0xBA;
constexpr u8 STREAM_ID_VIDEO_FIRST = 0xE0;
constexpr u8 STREAM_ID_VIDEO_LAST = 0xEF;

constexpr size_t PACK_HEADER_SIZE = 14;
constexpr size_t PES_HEADER_SIZE = 6;
constexpr size_t PES_EXTENSION_SIZE = 3;

bool IsStartCode(const u8* p)
{
  return p[0] == 0x00 && p[1] == 0x00 && p[2] == 0x01;
}

} // namespace

VideoStreamReader::VideoStreamReader(TitleSet* title_set) : m_title_set(title_set)
{
  m_sectors.resize(static_cast<size_t>(SECTORS_PER_READ) * SECTOR_SIZE);
}

bool VideoStreamReader::OpenChapter(u32 chapter)
{
  TitleSet::SectorRange range;
  if (!m_title_set->GetChapterRange(chapter, &range))
    return false;

  m_next_sector = range.first;
  m_end_sector = range.last + 1;
  m_video.clear();
  m_video_offset = 0;
  return true;
}

size_t VideoStreamReader::Read(u8* buffer, size_t size)
{
  while (m_video_offset == m_video.size())
  {
    m_video.clear();
    m_video_offset = 0;
    if (!Refill())
      return 0;
  }

  const size_t count = std::min(size, m_video.size() - m_video_offset);
  std::memcpy(buffer, m_video.data() + m_video_offset, count);
  m_video_offset += count;
  return count;
}

bool VideoStreamReader::Refill()
{
  if (m_next_sector >= m_end_sector)
    return false;

  const u32 count = std::min(SECTORS_PER_READ, m_end_sector - m_next_sector);
  if (!m_title_set->ReadSectors(m_next_sector, count, m_sectors.data()))
  {
    WARNING_LOG("DVD sectors {}..{} cannot be read", m_next_sector, m_next_sector + count - 1);
    m_next_sector = m_end_sector;
    return false;
  }

  m_next_sector += count;
  for (u32 i = 0; i < count; i++)
    ExtractVideo(&m_sectors[static_cast<size_t>(i) * SECTOR_SIZE]);

  return true;
}

void VideoStreamReader::ExtractVideo(const u8* sector)
{
  // Every sector is one pack: a pack header and then packets until the sector ends. The low bits of the header's last
  // byte count stuffing bytes.
  if (!IsStartCode(sector) || sector[3] != STREAM_ID_PACK_HEADER)
    return;

  size_t offset = PACK_HEADER_SIZE + (sector[13] & 0x07);
  while (offset + PES_HEADER_SIZE <= SECTOR_SIZE && IsStartCode(sector + offset))
  {
    const u8 stream_id = sector[offset + 3];
    const size_t length = (static_cast<size_t>(sector[offset + 4]) << 8) | sector[offset + 5];
    const size_t end = offset + PES_HEADER_SIZE + length;
    if (end > SECTOR_SIZE)
      break;

    if (stream_id >= STREAM_ID_VIDEO_FIRST && stream_id <= STREAM_ID_VIDEO_LAST &&
        length >= PES_EXTENSION_SIZE && (sector[offset + 6] & 0xC0) == 0x80)
    {
      // After the flags comes the length of the optional fields, such as the time stamps, and then the payload.
      const size_t payload = offset + PES_HEADER_SIZE + PES_EXTENSION_SIZE + sector[offset + 8];
      if (payload <= end)
        m_video.insert(m_video.end(), sector + payload, sector + end);
    }

    offset = end;
  }
}

} // namespace Dvd
