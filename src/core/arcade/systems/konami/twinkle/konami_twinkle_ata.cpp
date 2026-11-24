// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/twinkle/konami_twinkle_ata.h"

#include "core/arcade/devices/storage/chd_hard_disk.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_sound.h"

#include "util/state_wrapper.h"

#include "common/error.h"
#include "common/log.h"

#include <algorithm>
#include <array>
#include <vector>

Log_SetChannel(KonamiTwinkleATA);

namespace KonamiTwinkleATA {
namespace {

constexpr u32 SECTOR_SIZE = 512;

constexpr u8 STATUS_ERR = 0x01;
constexpr u8 STATUS_DRQ = 0x08;
constexpr u8 STATUS_DSC = 0x10;
constexpr u8 STATUS_DRDY = 0x40;
constexpr u8 ERROR_ABRT = 0x04;
constexpr u8 ERROR_IDNF = 0x10;

constexpr u8 COMMAND_READ_SECTORS = 0x20;
constexpr u8 COMMAND_READ_DMA = 0xC8;
constexpr u8 COMMAND_IDENTIFY_DEVICE = 0xEC;
constexpr u8 COMMAND_SET_FEATURES = 0xEF;
constexpr u8 FEATURE_SET_TRANSFER_MODE = 0x03;

enum Register : u32
{
  REG_DATA = 0,
  REG_ERROR_FEATURES = 1,
  REG_SECTOR_COUNT = 2,
  REG_LBA_LOW = 3,
  REG_LBA_MID = 4,
  REG_LBA_HIGH = 5,
  REG_DEVICE_HEAD = 6,
  REG_STATUS_COMMAND = 7,
};

Arcade::Storage::CHDHardDisk s_disk;

u8 s_error = 0;
u8 s_features = 0;
u8 s_sector_count = 0;
u8 s_lba_low = 0;
u8 s_lba_mid = 0;
u8 s_lba_high = 0;
u8 s_device_head = 0;
u8 s_status = STATUS_DRDY | STATUS_DSC;

// Sector (or IDENTIFY data) being read through the data register, and the sectors that follow it.
std::array<u8, SECTOR_SIZE> s_buffer = {};
u32 s_buffer_position = 0;
u32 s_lba = 0;
u32 s_sectors_remaining = 0;

void RaiseInterrupt()
{
  KonamiTwinkleSound::RaiseATAInterrupt();
}

void Abort(u8 error)
{
  s_error = error;
  s_status = STATUS_DRDY | STATUS_DSC | STATUS_ERR;
  s_sectors_remaining = 0;
  RaiseInterrupt();
}

u32 GetTaskLBA()
{
  return (static_cast<u32>(s_device_head & 0x0F) << 24) | (static_cast<u32>(s_lba_high) << 16) |
         (static_cast<u32>(s_lba_mid) << 8) | s_lba_low;
}

u32 GetTaskSectorCount()
{
  return s_sector_count != 0 ? s_sector_count : 256;
}

bool IsTaskRangeValid()
{
  const u32 lba = GetTaskLBA();
  return lba < s_disk.GetBlockCount() && GetTaskSectorCount() <= (s_disk.GetBlockCount() - lba);
}

// Loads the sector at s_lba into the data register and signals it is ready.
void LoadSector()
{
  if (!s_disk.ReadSector(s_lba, s_buffer.data()))
  {
    Abort(ERROR_ABRT);
    return;
  }

  s_buffer_position = 0;
  s_status = STATUS_DRDY | STATUS_DSC | STATUS_DRQ;
  RaiseInterrupt();
}

void PutIdentifyWord(u32 index, u16 value)
{
  s_buffer[index * 2] = static_cast<u8>(value);
  s_buffer[index * 2 + 1] = static_cast<u8>(value >> 8);
}

// The CHD has no IDENTIFY data of its own, so describe the disk from its geometry.
void StartIdentify()
{
  const Arcade::Storage::CHDHardDisk::Geometry& geometry = s_disk.GetGeometry();
  const u32 blocks = s_disk.GetBlockCount();

  s_buffer.fill(0);
  PutIdentifyWord(0, 0x0040); // fixed disk
  PutIdentifyWord(1, static_cast<u16>(geometry.cylinders));
  PutIdentifyWord(3, static_cast<u16>(geometry.heads));
  PutIdentifyWord(6, static_cast<u16>(geometry.sectors));
  PutIdentifyWord(49, 0x0300); // DMA and LBA supported
  PutIdentifyWord(53, 0x0001); // words 54-58 are valid
  PutIdentifyWord(54, static_cast<u16>(geometry.cylinders));
  PutIdentifyWord(55, static_cast<u16>(geometry.heads));
  PutIdentifyWord(56, static_cast<u16>(geometry.sectors));
  PutIdentifyWord(57, static_cast<u16>(blocks));
  PutIdentifyWord(58, static_cast<u16>(blocks >> 16));
  PutIdentifyWord(60, static_cast<u16>(blocks));
  PutIdentifyWord(61, static_cast<u16>(blocks >> 16));
  PutIdentifyWord(63, 0x0007); // multiword DMA modes 0-2

  s_buffer_position = 0;
  s_sectors_remaining = 1;
  s_status = STATUS_DRDY | STATUS_DSC | STATUS_DRQ;
  RaiseInterrupt();
}
void StartPIORead()
{
  if (!IsTaskRangeValid())
  {
    Abort(ERROR_IDNF);
    return;
  }

  DEV_LOG("[TWINKLE] ATA read sectors lba={} count={}", GetTaskLBA(), GetTaskSectorCount());
  s_lba = GetTaskLBA();
  s_sectors_remaining = GetTaskSectorCount();
  LoadSector();
}

// The drive hands the data to the board's DMA, which writes it into wave RAM. The drive interrupts at the end.
void StartDMARead()
{
  if (!IsTaskRangeValid())
  {
    Abort(ERROR_IDNF);
    return;
  }

  DEV_LOG("[TWINKLE] ATA read DMA lba={} count={}", GetTaskLBA(), GetTaskSectorCount());
  const u32 sector_count = GetTaskSectorCount();
  for (u32 i = 0; i < sector_count; i++)
  {
    if (!s_disk.ReadSector(GetTaskLBA() + i, s_buffer.data()))
    {
      Abort(ERROR_ABRT);
      return;
    }

    for (u32 offset = 0; offset < SECTOR_SIZE; offset += 2)
      KonamiTwinkleSound::WriteATADMAWord(static_cast<u16>(s_buffer[offset] | (s_buffer[offset + 1] << 8)));
  }

  s_status = STATUS_DRDY | STATUS_DSC;
  RaiseInterrupt();
}

void ExecuteCommand(u8 command)
{
  s_error = 0;

  switch (command)
  {
    case COMMAND_IDENTIFY_DEVICE:
      DEV_LOG("[TWINKLE] ATA identify device");
      StartIdentify();
      break;

    case COMMAND_SET_FEATURES:
      DEV_LOG("[TWINKLE] ATA set features 0x{:02X} count=0x{:02X}", s_features, s_sector_count);
      if (s_features != FEATURE_SET_TRANSFER_MODE)
      {
        Abort(ERROR_ABRT);
        break;
      }
      s_status = STATUS_DRDY | STATUS_DSC;
      RaiseInterrupt();
      break;

    case COMMAND_READ_SECTORS:
      StartPIORead();
      break;

    case COMMAND_READ_DMA:
      StartDMARead();
      break;

    default:
      DEV_LOG("[TWINKLE] ATA unsupported command 0x{:02X}", command);
      Abort(ERROR_ABRT);
      break;
  }
}

// Moves on once the 256 words of the current sector or IDENTIFY data have been read.
void FinishBuffer()
{
  s_sectors_remaining--;
  if (s_sectors_remaining == 0)
  {
    s_status = STATUS_DRDY | STATUS_DSC;
    return;
  }

  s_lba++;
  LoadSector();
}

u32 ReadData()
{
  if ((s_status & STATUS_DRQ) == 0)
    return 0;

  // The data register is 16 bits wide and the drive supplies the lower byte first, so the 68000 sees each pair
  // of bytes on the disk swapped.
  const u32 word = s_buffer[s_buffer_position] | (s_buffer[s_buffer_position + 1] << 8);
  s_buffer_position += 2;
  if (s_buffer_position == SECTOR_SIZE)
    FinishBuffer();

  return word;
}

} // namespace

bool Initialize(const char* path, Error* error)
{
  Shutdown();
  if (!s_disk.Open(path, error))
    return false;

  Reset();
  return true;
}

void Reset()
{
  s_error = 0x01;
  s_features = 0;
  s_sector_count = 0x01;
  s_lba_low = 0x01;
  s_lba_mid = 0;
  s_lba_high = 0;
  s_device_head = 0;
  s_status = STATUS_DRDY | STATUS_DSC;
  s_buffer_position = 0;
  s_lba = 0;
  s_sectors_remaining = 0;
}

void Shutdown()
{
  s_disk.Close();
}

u32 ReadRegister(u32 reg)
{
  switch (reg)
  {
    case REG_DATA:
      return ReadData();

    case REG_ERROR_FEATURES:
      return s_error;

    case REG_SECTOR_COUNT:
      return s_sector_count;

    case REG_LBA_LOW:
      return s_lba_low;

    case REG_LBA_MID:
      return s_lba_mid;

    case REG_LBA_HIGH:
      return s_lba_high;

    case REG_DEVICE_HEAD:
      return s_device_head;

    default:
      return s_status;
  }
}

void WriteRegister(u32 reg, u32 value)
{
  const u8 byte = static_cast<u8>(value);
  switch (reg)
  {
    case REG_ERROR_FEATURES:
      s_features = byte;
      break;

    case REG_SECTOR_COUNT:
      s_sector_count = byte;
      break;

    case REG_LBA_LOW:
      s_lba_low = byte;
      break;

    case REG_LBA_MID:
      s_lba_mid = byte;
      break;

    case REG_LBA_HIGH:
      s_lba_high = byte;
      break;

    case REG_DEVICE_HEAD:
      s_device_head = byte;
      break;

    case REG_STATUS_COMMAND:
      ExecuteCommand(byte);
      break;

    default:
      break;
  }
}

bool DoState(StateWrapper& sw)
{
  sw.Do(&s_error);
  sw.Do(&s_features);
  sw.Do(&s_sector_count);
  sw.Do(&s_lba_low);
  sw.Do(&s_lba_mid);
  sw.Do(&s_lba_high);
  sw.Do(&s_device_head);
  sw.Do(&s_status);
  sw.DoArray(s_buffer.data(), s_buffer.size());
  sw.Do(&s_buffer_position);
  sw.Do(&s_lba);
  sw.Do(&s_sectors_remaining);
  if (sw.IsReading())
  {
    // A completed transfer leaves the position at the end of the buffer. While DRQ is up the next word lies inside
    // it and at least one sector, at most 256, is still to be read.
    if (sw.HasError() || s_buffer_position > SECTOR_SIZE ||
        ((s_status & STATUS_DRQ) != 0 && (s_buffer_position >= SECTOR_SIZE || (s_buffer_position & 1) != 0 ||
                                          s_sectors_remaining == 0 || s_sectors_remaining > 256)))
    {
      return false;
    }

    // Hunks decoded ahead of the old position stay valid, since the disk never changes; only the queued work goes.
    s_disk.ResetReadAhead();
  }
  return !sw.HasError();
}

} // namespace KonamiTwinkleATA
