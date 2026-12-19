// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

class CDImage;

namespace Vcd {

// Reads the MPEG program stream of one Video CD track. Video and audio sectors carry 2324 bytes each, and the
// stream continues across them. The empty sectors a track starts and ends with carry nothing.
class TrackReader
{
public:
  static constexpr u32 PAYLOAD_SIZE = 2324;

  explicit TrackReader(CDImage* image);

  // Positions at the start of a CD track. Fails if it does not exist or is not a Mode 2 track.
  bool OpenTrack(u32 track);

  // Copies the payload of the next sector with MPEG data. Returns false at the end of the track.
  bool ReadPayload(u8* payload);

private:
  CDImage* m_image;
  u32 m_sectors_left = 0;
};

} // namespace Vcd
