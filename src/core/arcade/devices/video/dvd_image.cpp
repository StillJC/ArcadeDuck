// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/video/dvd_image.h"

#include "common/error.h"
#include "common/log.h"
#include "common/path.h"

#include <algorithm>
#include <cctype>
#include <cstring>

Log_SetChannel(DvdImage);

namespace Dvd {
namespace {

constexpr u32 BLOCKS_PER_SECTOR = SECTOR_SIZE / 512;
constexpr u32 VOLUME_DESCRIPTOR_SECTOR = 16;
constexpr u32 MAX_VOLUME_DESCRIPTORS = 8;
constexpr u8 VOLUME_DESCRIPTOR_PRIMARY = 1;
constexpr u8 VOLUME_DESCRIPTOR_TERMINATOR = 255;
constexpr u32 ROOT_RECORD_OFFSET = 156;
constexpr u32 MAX_DIRECTORY_SIZE = 4 * 1024 * 1024;
constexpr u8 FILE_FLAG_DIRECTORY = 0x02;

// ISO 9660 stores its numbers in both byte orders, and the little-endian copy comes first.
u32 ReadU32(const u8* p)
{
  return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) | (static_cast<u32>(p[2]) << 16) |
         (static_cast<u32>(p[3]) << 24);
}

std::string NormalizeName(std::string_view name)
{
  const size_t version = name.find(';');
  if (version != std::string_view::npos)
    name = name.substr(0, version);

  std::string normalized(name);
  std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                 [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
  return normalized;
}

} // namespace

bool Image::Open(const char* path, Error* error, bool* is_hard_disk)
{
  Close();

  if (is_hard_disk)
    *is_hard_disk = false;

  if (!m_disk.Open(path, error))
    return false;

  if (is_hard_disk)
    *is_hard_disk = true;

  const Arcade::Storage::CHDHardDisk::Geometry& geometry = m_disk.GetGeometry();
  m_sector_count = static_cast<u32>(static_cast<u64>(geometry.cylinders) * geometry.heads * geometry.sectors /
                                    BLOCKS_PER_SECTOR);

  std::vector<u8> sector(SECTOR_SIZE);
  bool found = false;
  for (u32 i = 0; i < MAX_VOLUME_DESCRIPTORS && !found; i++)
  {
    if (!ReadSectors(VOLUME_DESCRIPTOR_SECTOR + i, 1, sector.data()) || std::memcmp(&sector[1], "CD001", 5) != 0 ||
        sector[0] == VOLUME_DESCRIPTOR_TERMINATOR)
    {
      break;
    }

    if (sector[0] == VOLUME_DESCRIPTOR_PRIMARY)
    {
      m_root.lba = ReadU32(&sector[ROOT_RECORD_OFFSET + 2]);
      m_root.size = ReadU32(&sector[ROOT_RECORD_OFFSET + 10]);
      found = true;
    }
  }

  if (!found)
  {
    Error::SetStringFmt(error, "'{}' is not an ISO 9660 disc image.", Path::GetFileName(path));
    Close();
    return false;
  }

  return true;
}

void Image::Close()
{
  m_disk.Close();
  m_sector_count = 0;
  m_root = {};
}

bool Image::ReadSectors(u32 lba, u32 count, u8* buffer)
{
  if (!m_disk.IsOpen() || static_cast<u64>(lba) + count > m_sector_count)
    return false;

  const u64 first_block = static_cast<u64>(lba) * BLOCKS_PER_SECTOR;
  const u64 block_count = static_cast<u64>(count) * BLOCKS_PER_SECTOR;
  for (u64 i = 0; i < block_count; i++)
  {
    if (!m_disk.ReadSector(static_cast<u32>(first_block + i), buffer + i * 512))
      return false;
  }
  return true;
}

bool Image::ReadDirectory(const FileExtent& directory, std::vector<DirectoryRecord>* records)
{
  records->clear();
  if (directory.size == 0 || directory.size > MAX_DIRECTORY_SIZE)
    return false;

  const u32 sector_count = (directory.size + SECTOR_SIZE - 1) / SECTOR_SIZE;
  std::vector<u8> data(static_cast<size_t>(sector_count) * SECTOR_SIZE);
  if (!ReadSectors(directory.lba, sector_count, data.data()))
    return false;

  // Records never cross a sector boundary, and a zero length ends the records of the sector.
  for (u32 sector = 0; sector < sector_count; sector++)
  {
    const u8* base = &data[static_cast<size_t>(sector) * SECTOR_SIZE];
    u32 offset = 0;
    while (offset < SECTOR_SIZE && base[offset] != 0)
    {
      const u32 length = base[offset];
      if (length < 34 || offset + length > SECTOR_SIZE)
        break;

      const u32 name_length = base[offset + 32];
      if (33 + name_length <= length)
      {
        DirectoryRecord record;
        record.extent.lba = ReadU32(base + offset + 2);
        record.extent.size = ReadU32(base + offset + 10);
        record.is_directory = (base[offset + 25] & FILE_FLAG_DIRECTORY) != 0;
        record.name = NormalizeName(std::string_view(reinterpret_cast<const char*>(base + offset + 33), name_length));
        records->push_back(std::move(record));
      }

      offset += length;
    }
  }

  return true;
}

bool Image::FindFile(std::string_view path, FileExtent* extent)
{
  FileExtent current = m_root;
  std::vector<DirectoryRecord> records;

  while (!path.empty())
  {
    const size_t slash = path.find('/');
    const std::string component = NormalizeName(path.substr(0, slash));
    const bool last = (slash == std::string_view::npos);
    path = last ? std::string_view() : path.substr(slash + 1);

    if (!ReadDirectory(current, &records))
      return false;

    const auto it = std::find_if(records.begin(), records.end(), [&](const DirectoryRecord& record) {
      return record.name == component && record.is_directory == !last;
    });
    if (it == records.end())
      return false;

    current = it->extent;
  }

  *extent = current;
  return true;
}

bool Image::ReadFile(const FileExtent& extent, std::vector<u8>* data)
{
  // The extent has to lie on the disc before anything is allocated for it.
  const u64 sector_count = (static_cast<u64>(extent.size) + SECTOR_SIZE - 1) / SECTOR_SIZE;
  if (static_cast<u64>(extent.lba) + sector_count > m_sector_count)
    return false;

  data->resize(static_cast<size_t>(sector_count) * SECTOR_SIZE);
  if (!ReadSectors(extent.lba, static_cast<u32>(sector_count), data->data()))
    return false;

  data->resize(extent.size);
  return true;
}

} // namespace Dvd
