// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/storage/chd_hard_disk.h"

#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"
#include "common/path.h"

#include "util/state_wrapper.h"

#include "libchdr/chd.h"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

Log_SetChannel(ArcadeCHDHardDisk);

namespace Arcade::Storage {
namespace {

constexpr u32 SECTOR_SIZE = 512;

// Loading reads thousands of compressed hunks within a few frames. Once reads run in sequence, worker threads
// decompress the hunks ahead of the reader. The cache stays within READ_AHEAD_BYTES; a disk whose hunks are too large
// for READ_AHEAD_MIN_HUNKS of them is read without it.
constexpr u32 READ_AHEAD_BYTES = 16 * 1024 * 1024;
constexpr u32 READ_AHEAD_MIN_HUNKS = 64;
constexpr u32 READ_AHEAD_MAX_HUNKS = 8192;
constexpr u32 READ_AHEAD_MAX_WORKERS = 3;
constexpr u32 READ_AHEAD_SEQUENTIAL_HUNKS = 2;

enum class SlotState : u8
{
  Empty,
  Decoding,
  Ready,
};

} // namespace

struct CHDHardDisk::Impl
{
  chd_file* chd = nullptr;
  std::string path;
  Geometry geometry;
  u32 block_count = 0;
  u32 hunk_bytes = 0;
  u32 hunk_count = 0;
  u32 sectors_per_hunk = 0;
  std::vector<u8> hunk_buffer;
  u32 current_hunk = UINT32_MAX;
  std::unordered_map<u32, std::array<u8, SECTOR_SIZE>> write_overlay;

  // Read-ahead cache: hunk n uses slot n % slot_count, and slot_hunk records which hunk a slot holds.
  struct Worker
  {
    chd_file* chd = nullptr;
    std::thread thread;
  };
  std::vector<Worker> workers;
  std::mutex read_ahead_mutex;
  std::condition_variable work_available;
  std::condition_variable hunk_ready;
  std::vector<u8> slot_data;
  std::vector<u32> slot_hunk;
  std::vector<SlotState> slot_state;
  u32 slot_count = 0;
  u32 next_claim = 0;
  u32 claim_end = 0;
  u32 sequential_hunks = 0;
  bool stop_workers = false;

  // Opening a worker handle can fail, and the disk is then read without the workers. Allocation and thread creation
  // failures end the process, as everywhere in this exception-free build.
  void StartReadAhead()
  {
    if (READ_AHEAD_BYTES / hunk_bytes < READ_AHEAD_MIN_HUNKS)
      return;

    slot_count = std::min(READ_AHEAD_BYTES / hunk_bytes, READ_AHEAD_MAX_HUNKS);
    const u32 worker_count =
      std::clamp<u32>(std::thread::hardware_concurrency() / 2, 2, READ_AHEAD_MAX_WORKERS + 1) - 1;
    for (u32 i = 0; i < worker_count; i++)
    {
      // Each worker decompresses through a handle of its own.
      auto fp = FileSystem::OpenManagedSharedCFile(path.c_str(), "rb", FileSystem::FileShareMode::DenyWrite, nullptr);
      chd_file* worker_chd = nullptr;
      if (!fp || chd_open_file(fp.get(), CHD_OPEN_READ | CHD_OPEN_TRANSFER_FILE, nullptr, &worker_chd) != CHDERR_NONE)
        break;

      fp.release();
      workers.push_back({worker_chd, {}});
    }
    if (workers.empty())
    {
      slot_count = 0;
      return;
    }

    slot_data.resize(static_cast<size_t>(slot_count) * hunk_bytes);
    slot_hunk.assign(slot_count, UINT32_MAX);
    slot_state.assign(slot_count, SlotState::Empty);
    for (Worker& worker : workers)
      worker.thread = std::thread(&Impl::ReadAheadThread, this, worker.chd);
  }

  void StopReadAhead()
  {
    {
      std::lock_guard lock(read_ahead_mutex);
      stop_workers = true;
    }
    work_available.notify_all();
    for (Worker& worker : workers)
    {
      if (worker.thread.joinable())
        worker.thread.join();
      chd_close(worker.chd);
    }
    workers.clear();
  }

  // The workers are joined before any handle closes; the primary handle closes last.
  ~Impl()
  {
    StopReadAhead();
    if (chd)
      chd_close(chd);
  }

  void ReadAheadThread(chd_file* worker_chd)
  {
    std::vector<u8> buffer(hunk_bytes);
    std::unique_lock lock(read_ahead_mutex);
    for (;;)
    {
      work_available.wait(lock, [this]() { return stop_workers || next_claim < claim_end; });
      if (stop_workers)
        return;

      const u32 hunk = next_claim++;
      const u32 slot = hunk % slot_count;
      if (slot_hunk[slot] == hunk && slot_state[slot] != SlotState::Empty)
        continue;

      slot_hunk[slot] = hunk;
      slot_state[slot] = SlotState::Decoding;
      lock.unlock();
      const bool ok = (chd_read(worker_chd, hunk, buffer.data()) == CHDERR_NONE);
      lock.lock();

      // The slot may have been given to a later hunk in the meantime.
      if (slot_hunk[slot] == hunk)
      {
        if (ok)
          std::memcpy(&slot_data[static_cast<size_t>(slot) * hunk_bytes], buffer.data(), hunk_bytes);
        slot_state[slot] = ok ? SlotState::Ready : SlotState::Empty;
        hunk_ready.notify_all();
      }
    }
  }

  // Returns true if the hunk came from the read-ahead, and moves the read-ahead on.
  bool TakeReadAheadHunk(u32 hunk)
  {
    if (workers.empty())
      return false;

    std::unique_lock lock(read_ahead_mutex);
    const u32 slot = hunk % slot_count;
    hunk_ready.wait(lock, [&]() { return slot_hunk[slot] != hunk || slot_state[slot] != SlotState::Decoding; });
    const bool taken = (slot_hunk[slot] == hunk && slot_state[slot] == SlotState::Ready);
    if (taken)
      std::memcpy(hunk_buffer.data(), &slot_data[static_cast<size_t>(slot) * hunk_bytes], hunk_bytes);

    sequential_hunks = (current_hunk != UINT32_MAX && hunk == current_hunk + 1) ? (sequential_hunks + 1) : 0;
    if (sequential_hunks >= READ_AHEAD_SEQUENTIAL_HUNKS)
    {
      // Slots of hunks behind this one are free, so the workers may run a full cache ahead of it.
      next_claim = std::max(next_claim, hunk + 1);
      claim_end = std::min(hunk + slot_count, hunk_count);
      if (next_claim < claim_end)
        work_available.notify_all();
    }
    else
    {
      next_claim = hunk + 1;
      claim_end = hunk + 1;
    }
    return taken;
  }

  void ResetReadAhead()
  {
    std::lock_guard lock(read_ahead_mutex);
    claim_end = next_claim;
    sequential_hunks = 0;
    current_hunk = UINT32_MAX;
  }

  bool LoadHunk(u32 hunk)
  {
    if (!chd || hunk >= hunk_count)
      return false;

    if (current_hunk == hunk)
      return true;

    if (TakeReadAheadHunk(hunk))
    {
      current_hunk = hunk;
      return true;
    }

    // The buffer is overwritten from here on, so it holds no hunk if the read fails.
    current_hunk = UINT32_MAX;
    const chd_error err = chd_read(chd, hunk, hunk_buffer.data());
    if (err != CHDERR_NONE)
    {
      ERROR_LOG("Arcade CHD hard-disk hunk read failed path='{}' hunk={} error='{}'", path, hunk,
                chd_error_string(err));
      return false;
    }

    current_hunk = hunk;
    return true;
  }
};

CHDHardDisk::CHDHardDisk() = default;

CHDHardDisk::~CHDHardDisk()
{
  Close();
}

CHDHardDisk::CHDHardDisk(CHDHardDisk&& other) noexcept = default;

CHDHardDisk& CHDHardDisk::operator=(CHDHardDisk&& other) noexcept = default;

bool CHDHardDisk::Open(const char* path, Error* error)
{
  Close();

  auto fp = FileSystem::OpenManagedSharedCFile(path, "rb", FileSystem::FileShareMode::DenyWrite, error);
  if (!fp)
    return false;

  chd_file* chd = nullptr;
  const chd_error open_error = chd_open_file(fp.get(), CHD_OPEN_READ | CHD_OPEN_TRANSFER_FILE, nullptr, &chd);
  if (open_error != CHDERR_NONE)
  {
    Error::SetStringFmt(error, "Failed to open arcade hard-disk CHD '{}': {}", Path::GetFileName(path),
                        chd_error_string(open_error));
    return false;
  }
  fp.release();

  const chd_header* const header = chd_get_header(chd);
  if (!header || header->hunkbytes == 0 || header->logicalbytes == 0)
  {
    chd_close(chd);
    Error::SetStringFmt(error, "Arcade hard-disk CHD '{}' has an invalid header.", Path::GetFileName(path));
    return false;
  }

  std::array<char, 256> metadata = {};
  u32 metadata_length = 0;
  const chd_error metadata_error =
    chd_get_metadata(chd, HARD_DISK_METADATA_TAG, 0, metadata.data(), static_cast<u32>(metadata.size() - 1),
                     &metadata_length, nullptr, nullptr);
  if (metadata_error != CHDERR_NONE)
  {
    chd_close(chd);
    Error::SetStringFmt(error, "Arcade hard-disk CHD '{}' is missing hard-disk geometry metadata: {}",
                        Path::GetFileName(path), chd_error_string(metadata_error));
    return false;
  }
  metadata[std::min<u32>(metadata_length, static_cast<u32>(metadata.size() - 1))] = '\0';

  int cylinders = 0;
  int heads = 0;
  int sectors = 0;
  int bytes_per_sector = 0;
  if (std::sscanf(metadata.data(), HARD_DISK_METADATA_FORMAT, &cylinders, &heads, &sectors, &bytes_per_sector) != 4 ||
      cylinders <= 0 || heads <= 0 || sectors <= 0 || bytes_per_sector <= 0)
  {
    chd_close(chd);
    Error::SetStringFmt(error, "Arcade hard-disk CHD '{}' has malformed geometry metadata: {}",
                        Path::GetFileName(path), metadata.data());
    return false;
  }

  const Geometry geometry = {
    .cylinders = static_cast<u32>(cylinders),
    .heads = static_cast<u32>(heads),
    .sectors = static_cast<u32>(sectors),
    .bytes_per_sector = static_cast<u32>(bytes_per_sector),
  };

  if (geometry.bytes_per_sector != SECTOR_SIZE || (header->logicalbytes % SECTOR_SIZE) != 0 ||
      (header->hunkbytes % SECTOR_SIZE) != 0)
  {
    chd_close(chd);
    Error::SetStringFmt(error,
                        "Arcade hard-disk CHD '{}' has unsupported geometry ({} cylinders, {} heads, {} sectors, "
                        "{} bytes/sector, {} bytes/hunk).",
                        Path::GetFileName(path), geometry.cylinders, geometry.heads, geometry.sectors,
                        geometry.bytes_per_sector, header->hunkbytes);
    return false;
  }

  const u64 block_count64 = header->logicalbytes / SECTOR_SIZE;
  const u64 geometry_block_count = static_cast<u64>(geometry.cylinders) * geometry.heads * geometry.sectors;
  const u32 hunk_count = header->hunkcount != 0 ? header->hunkcount : header->totalhunks;
  if (block_count64 == 0 || block_count64 > UINT32_MAX || geometry_block_count != block_count64 || hunk_count == 0)
  {
    chd_close(chd);
    Error::SetStringFmt(error,
                        "Arcade hard-disk CHD '{}' has inconsistent geometry or logical size "
                        "(geometry blocks={}, logical blocks={}, hunks={}).",
                        Path::GetFileName(path), geometry_block_count, block_count64, hunk_count);
    return false;
  }

  auto impl = std::make_unique<Impl>();
  impl->chd = chd;
  impl->path = path;
  impl->geometry = geometry;
  impl->block_count = static_cast<u32>(block_count64);
  impl->hunk_bytes = header->hunkbytes;
  impl->hunk_count = hunk_count;
  impl->sectors_per_hunk = header->hunkbytes / SECTOR_SIZE;
  impl->hunk_buffer.resize(header->hunkbytes);
  impl->current_hunk = UINT32_MAX;
  impl->StartReadAhead();
  m_impl = std::move(impl);

  VERBOSE_LOG("Arcade CHD hard-disk opened path='{}' cylinders={} heads={} sectors={} bytes_per_sector={} blocks={} "
           "hunk_bytes={} hunks={} sectors_per_hunk={}",
           m_impl->path, m_impl->geometry.cylinders, m_impl->geometry.heads, m_impl->geometry.sectors,
           m_impl->geometry.bytes_per_sector, m_impl->block_count, m_impl->hunk_bytes, m_impl->hunk_count,
           m_impl->sectors_per_hunk);
  return true;
}

void CHDHardDisk::Close()
{
  if (!m_impl)
    return;

  VERBOSE_LOG("Arcade CHD hard-disk closed path='{}' overlay_sectors={}", m_impl->path, m_impl->write_overlay.size());
  m_impl.reset();
}

bool CHDHardDisk::IsOpen() const
{
  return m_impl && m_impl->chd;
}

std::string_view CHDHardDisk::GetPath() const
{
  return m_impl ? std::string_view(m_impl->path) : std::string_view{};
}

const CHDHardDisk::Geometry& CHDHardDisk::GetGeometry() const
{
  static constexpr Geometry empty_geometry{};
  return m_impl ? m_impl->geometry : empty_geometry;
}

u32 CHDHardDisk::GetBlockCount() const
{
  return m_impl ? m_impl->block_count : 0;
}

bool CHDHardDisk::ReadMetadata(u32 tag, u32 index, std::vector<u8>* data) const
{
  if (!m_impl || !m_impl->chd || !data)
    return false;

  u8 probe = 0;
  u32 metadata_length = 0;
  const chd_error probe_error =
    chd_get_metadata(m_impl->chd, tag, index, &probe, 1, &metadata_length, nullptr, nullptr);
  if (probe_error != CHDERR_NONE)
    return false;

  data->resize(metadata_length);
  if (metadata_length == 0)
    return true;

  u32 actual_length = 0;
  const chd_error read_error =
    chd_get_metadata(m_impl->chd, tag, index, data->data(), static_cast<u32>(data->size()),
                     &actual_length, nullptr, nullptr);
  if (read_error != CHDERR_NONE)
  {
    data->clear();
    return false;
  }

  if (actual_length < data->size())
    data->resize(actual_length);
  return true;
}
bool CHDHardDisk::ReadSector(u32 lba, u8* buffer)
{
  if (!m_impl || !m_impl->chd || !buffer || lba >= m_impl->block_count)
    return false;

  if (const auto it = m_impl->write_overlay.find(lba); it != m_impl->write_overlay.end())
  {
    std::memcpy(buffer, it->second.data(), SECTOR_SIZE);
    return true;
  }

  const u64 byte_offset = static_cast<u64>(lba) * SECTOR_SIZE;
  const u32 hunk = static_cast<u32>(byte_offset / m_impl->hunk_bytes);
  const u32 hunk_offset = static_cast<u32>(byte_offset % m_impl->hunk_bytes);
  if ((hunk_offset + SECTOR_SIZE) > m_impl->hunk_buffer.size() || !m_impl->LoadHunk(hunk))
    return false;

  std::memcpy(buffer, m_impl->hunk_buffer.data() + hunk_offset, SECTOR_SIZE);
  return true;
}

bool CHDHardDisk::WriteSector(u32 lba, const u8* buffer)
{
  if (!m_impl || !m_impl->chd || !buffer || lba >= m_impl->block_count)
    return false;

  auto& sector = m_impl->write_overlay[lba];
  std::memcpy(sector.data(), buffer, sector.size());
  return true;
}

void CHDHardDisk::ClearWriteOverlay()
{
  if (!m_impl)
    return;

  if (!m_impl->write_overlay.empty())
    VERBOSE_LOG("Arcade CHD hard-disk overlay cleared sectors={}", m_impl->write_overlay.size());
  m_impl->write_overlay.clear();
}

void CHDHardDisk::ResetReadAhead()
{
  if (m_impl)
    m_impl->ResetReadAhead();
}

bool CHDHardDisk::DoWriteOverlayState(StateWrapper& sw)
{
  if (!m_impl)
    return false;

  // Sorted by LBA so identical overlays serialize identically.
  std::vector<u32> lbas;
  lbas.reserve(m_impl->write_overlay.size());
  for (const auto& [lba, sector] : m_impl->write_overlay)
    lbas.push_back(lba);
  std::sort(lbas.begin(), lbas.end());

  u32 count = static_cast<u32>(lbas.size());
  sw.Do(&count);
  if (sw.IsReading())
  {
    if (sw.HasError() || count > m_impl->block_count)
      return false;

    m_impl->write_overlay.clear();
    for (u32 i = 0; i < count; i++)
    {
      u32 lba = 0;
      std::array<u8, SECTOR_SIZE> sector;
      sw.Do(&lba);
      sw.DoBytes(sector.data(), sector.size());
      if (sw.HasError() || lba >= m_impl->block_count)
        return false;
      m_impl->write_overlay[lba] = sector;
    }
  }
  else
  {
    for (u32 lba : lbas)
    {
      sw.Do(&lba);
      sw.DoBytes(m_impl->write_overlay[lba].data(), SECTOR_SIZE);
    }
  }

  return !sw.HasError();
}

} // namespace Arcade::Storage
