// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/devices/video/dvd_image.h"
#include "core/types.h"

#include <vector>

class Error;

namespace Dvd {

// The video of a DVD's first title, found through its IFO tables: the chapters of the title and the sectors each of them
// covers in the title set's VOB files.
class TitleSet
{
public:
  // A range of the VOB set, in sectors from the start of its first file.
  struct SectorRange
  {
    u32 first = 0;
    u32 last = 0; // Inclusive
  };

  bool Open(Image* image, Error* error);
  void Close();

  u32 GetChapterCount() const { return static_cast<u32>(m_chapters.size()); }

  // Chapters are numbered from 1.
  bool GetChapterRange(u32 chapter, SectorRange* range) const;

  // Reads sectors of the VOB set, which is split over files of up to 1 GiB.
  bool ReadSectors(u32 set_sector, u32 count, u8* buffer);

private:
  struct VobFile
  {
    FileExtent extent;
    u32 first_set_sector = 0;
    u32 sector_count = 0;
  };

  bool ParseTitleSetInformation(const std::vector<u8>& ifo, Error* error);
  bool OpenVobFiles(u32 title_set_number, Error* error);

  Image* m_image = nullptr;
  std::vector<VobFile> m_vob_files;
  std::vector<SectorRange> m_chapters;
};

} // namespace Dvd
