// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/devices/video/dvd_title_set.h"
#include "core/types.h"

#include <vector>

namespace Dvd {

// The MPEG-2 video of one chapter, taken out of the program stream of the VOB files. Navigation, audio, subpicture and
// padding packets are dropped, leaving the elementary video stream.
class VideoStreamReader
{
public:
  explicit VideoStreamReader(TitleSet* title_set);

  // Positions at the start of a chapter. Fails if it does not exist.
  bool OpenChapter(u32 chapter);

  // Copies up to size bytes of the video stream and returns how many, or 0 at the end of the chapter.
  size_t Read(u8* buffer, size_t size);

private:
  static constexpr u32 SECTORS_PER_READ = 16;

  bool Refill();
  void ExtractVideo(const u8* sector);

  TitleSet* m_title_set;
  u32 m_next_sector = 0;
  u32 m_end_sector = 0; // One past the chapter's last sector
  std::vector<u8> m_sectors;
  std::vector<u8> m_video;
  size_t m_video_offset = 0;
};

} // namespace Dvd
