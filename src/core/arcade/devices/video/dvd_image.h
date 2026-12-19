// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/devices/storage/chd_hard_disk.h"
#include "core/types.h"

#include <string>
#include <string_view>
#include <vector>

class Error;

namespace Dvd {

constexpr u32 SECTOR_SIZE = 2048;

// A file of the disc's ISO 9660 volume, which is contiguous on the disc.
struct FileExtent
{
  u32 lba = 0;
  u32 size = 0;
};

// A DVD-Video image stored in a CHD as a hard disk. The disc's 2048 byte sectors are four of the disk's 512 byte
// blocks, and the volume is read through its ISO 9660 directory tree.
class Image
{
public:
  // Opens the CHD and reads the disc's volume. If the CHD is not a hard-disk image at all, the disc cannot be a DVD and
  // is_hard_disk is set to false, so the caller can try it as another kind of media.
  bool Open(const char* path, Error* error, bool* is_hard_disk = nullptr);
  void Close();
  bool IsOpen() const { return m_disk.IsOpen(); }

  u32 GetSectorCount() const { return m_sector_count; }

  // Reads 2048 byte sectors. Returns false if any of them lies outside the disc or cannot be read.
  bool ReadSectors(u32 lba, u32 count, u8* buffer);

  // Finds a file by its path from the volume root, such as "VIDEO_TS/VTS_01_0.IFO". Names are matched without regard to
  // case or the ";1" version suffix.
  bool FindFile(std::string_view path, FileExtent* extent);

  // Reads a whole file.
  bool ReadFile(const FileExtent& extent, std::vector<u8>* data);

private:
  struct DirectoryRecord
  {
    std::string name;
    FileExtent extent;
    bool is_directory = false;
  };

  bool ReadDirectory(const FileExtent& directory, std::vector<DirectoryRecord>* records);

  Arcade::Storage::CHDHardDisk m_disk;
  u32 m_sector_count = 0;
  FileExtent m_root;
};

} // namespace Dvd
