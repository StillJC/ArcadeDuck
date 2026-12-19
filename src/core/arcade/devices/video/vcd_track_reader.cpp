// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/video/vcd_track_reader.h"

#include "util/cd_image.h"

#include "common/log.h"

#include <array>
#include <cstring>

Log_SetChannel(VcdTrackReader);

namespace Vcd {
namespace {

// A raw Mode 2 sector is 12 bytes of sync, a 4 byte header and an 8 byte subheader, then the data. The third
// subheader byte is the submode, whose bits mark video and audio sectors.
constexpr u32 SUBMODE_OFFSET = 18;
constexpr u32 PAYLOAD_OFFSET = 24;
constexpr u8 SUBMODE_VIDEO = 0x02;
constexpr u8 SUBMODE_AUDIO = 0x04;

} // namespace

TrackReader::TrackReader(CDImage* image) : m_image(image)
{
}

bool TrackReader::OpenTrack(u32 track)
{
  m_sectors_left = 0;

  if (track < m_image->GetFirstTrackNumber() || track > m_image->GetLastTrackNumber() ||
      m_image->GetTrackMode(static_cast<u8>(track)) != CDImage::TrackMode::Mode2Raw ||
      !m_image->Seek(track, static_cast<CDImage::LBA>(0)))
  {
    WARNING_LOG("Video CD track {} cannot be read", track);
    return false;
  }

  m_sectors_left = m_image->GetTrackLength(static_cast<u8>(track));
  return true;
}

bool TrackReader::ReadPayload(u8* payload)
{
  std::array<u8, CDImage::RAW_SECTOR_SIZE> sector;
  while (m_sectors_left > 0)
  {
    m_sectors_left--;
    if (m_image->Read(CDImage::ReadMode::RawSector, 1, sector.data()) != 1)
    {
      WARNING_LOG("Video CD sector read failed");
      m_sectors_left = 0;
      return false;
    }

    if (sector[SUBMODE_OFFSET] & (SUBMODE_VIDEO | SUBMODE_AUDIO))
    {
      std::memcpy(payload, &sector[PAYLOAD_OFFSET], PAYLOAD_SIZE);
      return true;
    }
  }

  return false;
}

} // namespace Vcd
