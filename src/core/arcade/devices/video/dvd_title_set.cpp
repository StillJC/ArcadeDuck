// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/video/dvd_title_set.h"

#include "common/error.h"
#include "common/log.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

Log_SetChannel(DvdTitleSet);

namespace Dvd {
namespace {

// IFO files store their numbers big-endian. Tables are addressed in sectors, and the sectors of an IFO file are the
// same size as the disc's.
u32 ReadU16(const std::vector<u8>& d, size_t offset)
{
  return (static_cast<u32>(d[offset]) << 8) | d[offset + 1];
}

u32 ReadU32(const std::vector<u8>& d, size_t offset)
{
  return (ReadU16(d, offset) << 16) | ReadU16(d, offset + 2);
}

bool InRange(const std::vector<u8>& d, size_t offset, size_t size)
{
  return offset <= d.size() && size <= d.size() - offset;
}

constexpr char VMG_IDENTIFIER[] = "DVDVIDEO-VMG";
constexpr char VTS_IDENTIFIER[] = "DVDVIDEO-VTS";
constexpr size_t IDENTIFIER_SIZE = 12;

// Offsets into the video manager and the video title set information.
constexpr size_t VMG_TT_SRPT_SECTOR = 0xC4;
constexpr size_t VTS_PTT_SRPT_SECTOR = 0xC8;
constexpr size_t VTS_PGCIT_SECTOR = 0xCC;

constexpr size_t TT_SRPT_ENTRY_SIZE = 12;
constexpr size_t TT_SRPT_HEADER_SIZE = 8;
constexpr size_t TT_SRPT_ENTRY_VTS_NUMBER = 6;

// Within a program chain: the tables of programs and cells.
constexpr size_t PGC_PROGRAM_COUNT = 2;
constexpr size_t PGC_CELL_COUNT = 3;
constexpr size_t PGC_PROGRAM_MAP_OFFSET = 0xE6;
constexpr size_t PGC_CELL_PLAYBACK_OFFSET = 0xE8;
constexpr size_t CELL_PLAYBACK_ENTRY_SIZE = 24;
constexpr size_t CELL_FIRST_SECTOR = 8;
constexpr size_t CELL_LAST_SECTOR = 20;

constexpr u32 MAX_VOB_FILES = 9;

// Limits the allocation for an IFO file, so a malformed extent cannot request gigabytes.
constexpr u32 MAX_IFO_SIZE = 16 * 1024 * 1024;
constexpr u32 MAX_CHAPTERS = 999;

} // namespace

bool TitleSet::Open(Image* image, Error* error)
{
  Close();
  m_image = image;

  FileExtent extent;
  std::vector<u8> vmg;
  if (!image->FindFile("VIDEO_TS/VIDEO_TS.IFO", &extent) || extent.size > MAX_IFO_SIZE ||
      !image->ReadFile(extent, &vmg) || !InRange(vmg, 0, VMG_TT_SRPT_SECTOR + 4) ||
      std::memcmp(vmg.data(), VMG_IDENTIFIER, IDENTIFIER_SIZE) != 0)
  {
    Error::SetStringFmt(error, "The DVD has no readable VIDEO_TS.IFO.");
    return false;
  }

  // The first title says which title set holds the video.
  const size_t table = static_cast<size_t>(ReadU32(vmg, VMG_TT_SRPT_SECTOR)) * SECTOR_SIZE;
  const size_t entry = table + TT_SRPT_HEADER_SIZE;
  if (table == 0 || !InRange(vmg, table, TT_SRPT_HEADER_SIZE + TT_SRPT_ENTRY_SIZE) || ReadU16(vmg, table) == 0)
  {
    Error::SetStringFmt(error, "The DVD's title table is missing.");
    return false;
  }

  const u32 title_set_number = vmg[entry + TT_SRPT_ENTRY_VTS_NUMBER];
  char name[64];
  std::snprintf(name, sizeof(name), "VIDEO_TS/VTS_%02u_0.IFO", title_set_number);
  std::vector<u8> ifo;
  if (title_set_number == 0 || !image->FindFile(name, &extent) || extent.size > MAX_IFO_SIZE ||
      !image->ReadFile(extent, &ifo) || !InRange(ifo, 0, VTS_PGCIT_SECTOR + 4) ||
      std::memcmp(ifo.data(), VTS_IDENTIFIER, IDENTIFIER_SIZE) != 0)
  {
    Error::SetStringFmt(error, "The DVD's title set {} has no readable IFO.", title_set_number);
    return false;
  }

  if (!ParseTitleSetInformation(ifo, error) || !OpenVobFiles(title_set_number, error))
  {
    Close();
    return false;
  }

  return true;
}

void TitleSet::Close()
{
  m_image = nullptr;
  m_vob_files.clear();
  m_chapters.clear();
}

bool TitleSet::ParseTitleSetInformation(const std::vector<u8>& ifo, Error* error)
{
  // Chapter n of the first title is a program of its program chain, and a program runs from its first cell to the
  // cell before the next program's.
  const size_t ptt_table = static_cast<size_t>(ReadU32(ifo, VTS_PTT_SRPT_SECTOR)) * SECTOR_SIZE;
  const size_t pgcit = static_cast<size_t>(ReadU32(ifo, VTS_PGCIT_SECTOR)) * SECTOR_SIZE;
  if (ptt_table == 0 || pgcit == 0 || !InRange(ifo, ptt_table, 16) || !InRange(ifo, pgcit, 8) ||
      ReadU16(ifo, ptt_table) == 0)
  {
    Error::SetStringFmt(error, "The DVD's chapter tables are missing.");
    return false;
  }

  const size_t title_offset = ptt_table + ReadU32(ifo, ptt_table + 8);
  const size_t table_end = ptt_table + ReadU32(ifo, ptt_table + 4) + 1;
  const size_t next_title_offset = (ReadU16(ifo, ptt_table) > 1) ? ptt_table + ReadU32(ifo, ptt_table + 12) : table_end;
  if (next_title_offset <= title_offset || next_title_offset > ifo.size() || title_offset > ifo.size())
  {
    Error::SetStringFmt(error, "The DVD's chapter table is malformed.");
    return false;
  }

  const u32 chapter_count = std::min<u32>(static_cast<u32>((next_title_offset - title_offset) / 4), MAX_CHAPTERS);
  for (u32 chapter = 0; chapter < chapter_count; chapter++)
  {
    const u32 pgcn = ReadU16(ifo, title_offset + chapter * 4);
    const u32 pgn = ReadU16(ifo, title_offset + chapter * 4 + 2);

    const size_t pgc_entry = pgcit + 8 + static_cast<size_t>(pgcn - 1) * 8;
    if (pgcn == 0 || !InRange(ifo, pgc_entry, 8))
    {
      Error::SetStringFmt(error, "Chapter {} names a program chain that does not exist.", chapter + 1);
      return false;
    }

    const size_t pgc = pgcit + ReadU32(ifo, pgc_entry + 4);
    if (!InRange(ifo, pgc, PGC_CELL_PLAYBACK_OFFSET + 2))
    {
      Error::SetStringFmt(error, "Chapter {} names a program chain outside the IFO.", chapter + 1);
      return false;
    }

    const u32 program_count = ifo[pgc + PGC_PROGRAM_COUNT];
    const u32 cell_count = ifo[pgc + PGC_CELL_COUNT];
    const size_t program_map = pgc + ReadU16(ifo, pgc + PGC_PROGRAM_MAP_OFFSET);
    const size_t cell_table = pgc + ReadU16(ifo, pgc + PGC_CELL_PLAYBACK_OFFSET);
    if (pgn == 0 || pgn > program_count || !InRange(ifo, program_map, program_count) ||
        !InRange(ifo, cell_table, static_cast<size_t>(cell_count) * CELL_PLAYBACK_ENTRY_SIZE))
    {
      Error::SetStringFmt(error, "Chapter {} names a program that does not exist.", chapter + 1);
      return false;
    }

    const u32 first_cell = ifo[program_map + pgn - 1];
    const u32 end_cell = (pgn < program_count) ? ifo[program_map + pgn] : cell_count + 1;
    if (first_cell == 0 || end_cell <= first_cell || end_cell > cell_count + 1)
    {
      Error::SetStringFmt(error, "Chapter {} has an invalid cell range.", chapter + 1);
      return false;
    }

    SectorRange range;
    range.first = ReadU32(ifo, cell_table + (first_cell - 1) * CELL_PLAYBACK_ENTRY_SIZE + CELL_FIRST_SECTOR);
    range.last = ReadU32(ifo, cell_table + (end_cell - 2) * CELL_PLAYBACK_ENTRY_SIZE + CELL_LAST_SECTOR);
    if (range.last < range.first)
    {
      Error::SetStringFmt(error, "Chapter {} has an invalid sector range.", chapter + 1);
      return false;
    }

    m_chapters.push_back(range);
  }

  return true;
}

bool TitleSet::OpenVobFiles(u32 title_set_number, Error* error)
{
  // The title's VOB files are VTS_nn_1.VOB onward, and their sectors are numbered as if they were one file.
  u32 first_set_sector = 0;
  for (u32 i = 1; i <= MAX_VOB_FILES; i++)
  {
    char name[64];
    std::snprintf(name, sizeof(name), "VIDEO_TS/VTS_%02u_%u.VOB", title_set_number, i);

    VobFile file;
    if (!m_image->FindFile(name, &file.extent))
      break;

    file.first_set_sector = first_set_sector;
    file.sector_count = file.extent.size / SECTOR_SIZE;
    first_set_sector += file.sector_count;
    m_vob_files.push_back(file);
  }

  if (m_vob_files.empty())
  {
    Error::SetStringFmt(error, "The DVD's title set {} has no VOB files.", title_set_number);
    return false;
  }

  return true;
}

bool TitleSet::GetChapterRange(u32 chapter, SectorRange* range) const
{
  if (chapter == 0 || chapter > m_chapters.size() || m_vob_files.empty())
    return false;

  // The chapter has to lie within the title's VOB files, which also keeps the sector after it representable.
  const VobFile& last_file = m_vob_files.back();
  const SectorRange& chapter_range = m_chapters[chapter - 1];
  if (chapter_range.last >= last_file.first_set_sector + last_file.sector_count)
  {
    WARNING_LOG("Chapter {} ends at sector {}, beyond the title's VOB files", chapter, chapter_range.last);
    return false;
  }

  *range = chapter_range;
  return true;
}

bool TitleSet::ReadSectors(u32 set_sector, u32 count, u8* buffer)
{
  while (count > 0)
  {
    const auto it = std::find_if(m_vob_files.begin(), m_vob_files.end(), [&](const VobFile& file) {
      return set_sector >= file.first_set_sector && set_sector - file.first_set_sector < file.sector_count;
    });
    if (it == m_vob_files.end())
      return false;

    // A read stops at the end of its file and carries on in the next one.
    const u32 offset = set_sector - it->first_set_sector;
    const u32 chunk = std::min(count, it->sector_count - offset);
    if (!m_image->ReadSectors(it->extent.lba + offset, chunk, buffer))
      return false;

    set_sector += chunk;
    count -= chunk;
    buffer += static_cast<size_t>(chunk) * SECTOR_SIZE;
  }

  return true;
}

} // namespace Dvd
