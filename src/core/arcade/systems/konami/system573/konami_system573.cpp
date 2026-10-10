// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573.h"
#include "core/arcade/systems/konami/system573/konami_system573_storage.h"

#include "core/arcade/arcade_database.h"
#include "core/bus.h"
#include "core/dma.h"
#include "core/interrupt_controller.h"
#include "core/system.h"
#include "core/timing_event.h"

#include "util/cd_image.h"

#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"
#include "common/md5_digest.h"
#include "common/minizip_helpers.h"
#include "common/path.h"
#include "common/sha1_digest.h"
#include "common/string_util.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "fmt/format.h"

Log_SetChannel(KonamiSystem573);

namespace KonamiSystem573 {
namespace {

constexpr u32 FLASH_WINDOW_OFFSET = 0x00000000;
constexpr u32 FLASH_WINDOW_SIZE = 0x00400000;
constexpr u32 INTERNAL_FLASH_SIZE = 0x01000000;
constexpr u32 STORAGE_CHIP_SIZE = 0x00200000;
constexpr u32 BANK_CONTROL_OFFSET = 0x00500000;
constexpr u32 BASE_IO_OFFSET = 0x00400000;
constexpr u32 BASE_IO_SIZE = 0x10;
constexpr u32 ATAPI_COMMAND_OFFSET = 0x00480000;
constexpr u32 ATAPI_CONTROL_OFFSET = 0x004c0000;
constexpr u32 ATAPI_RESET_OFFSET = 0x00560000;
constexpr u32 TIMEKEEPER_OFFSET = 0x00620000;
constexpr u32 TIMEKEEPER_WINDOW_SIZE = 0x00004000;
constexpr u32 M48T58_DATA_SIZE = M48T58::DATA_SIZE;
constexpr TickCount STORAGE_FLUSH_DELAY = System::MASTER_CLOCK * 2;
constexpr u32 SECURITY_LATCH_OFFSET = 0x006a0000;
constexpr u32 ATAPI_TRACE_LIMIT = 1024;
constexpr u32 STORAGE_TRACE_LIMIT = 256;
constexpr u32 TIMEKEEPER_TRACE_LIMIT = 512;
constexpr u32 SECURITY_TRACE_LIMIT = 512;
constexpr u32 SECURITY_LATCH_TRACE_LIMIT = 96;
constexpr u32 X76F041_IMAGE_SIZE = 0x224;
constexpr u32 X76F100_IMAGE_SIZE = 0x84;
constexpr u32 ZS01_IMAGE_SIZE = 0x8c;
constexpr u32 DS2401_SERIAL_SIZE = 8;
constexpr u32 PCCARD_SLOT_COUNT = 2;
constexpr u32 PCCARD_MAX_BANKS = 8;
constexpr u16 BASE_IO_MISC_SECURITY_SDA = UINT16_C(0x0004);

constexpr u8 ATA_STATUS_BSY = UINT8_C(0x80);
constexpr u8 ATA_STATUS_DRDY = UINT8_C(0x40);
constexpr u8 ATA_STATUS_DSC = UINT8_C(0x10);
constexpr u8 ATA_STATUS_DRQ = UINT8_C(0x08);
constexpr u8 ATA_STATUS_ERR = UINT8_C(0x01);
constexpr u8 ATA_DIAGNOSTIC_PASSED = UINT8_C(0x01);

constexpr u8 ATAPI_IREASON_COMMAND = UINT8_C(0x01);
constexpr u8 ATAPI_IREASON_IO = UINT8_C(0x02);
constexpr u8 ATAPI_PACKET_SIZE = UINT8_C(12);
constexpr u8 ATAPI_REQUEST_SENSE_SIZE = UINT8_C(16);
constexpr u8 ATAPI_READ_TOC_SIZE = UINT8_C(12);
constexpr u8 ATAPI_MODE_SENSE_10_AUDIO_SIZE = UINT8_C(24);
constexpr u8 ATAPI_READ_CAPACITY_SIZE = UINT8_C(8);
constexpr u32 ATAPI_SECTOR_SIZE = 2048;
constexpr TickCount ATAPI_NEXT_SECTOR_DELAY = 4096;
constexpr TickCount ATAPI_IDLE_EVENT_DELAY = 0x7fffffff;

constexpr u16 PackATAChars(char first, char second)
{
  return static_cast<u16>((static_cast<u16>(static_cast<u8>(first)) << 8) |
                          static_cast<u16>(static_cast<u8>(second)));
}

[[nodiscard]] constexpr u16 GetIdentifyPacketWord(u16 word_index)
{
  switch (word_index)
  {
    case 0:
      // ATAPI CD-ROM, removable media, 12-byte packet command set.
      return UINT16_C(0x85c0);

    case 23:
      return PackATAChars('1', '.');
    case 24:
      return PackATAChars('0', 'b');
    case 25:
    case 26:
      return PackATAChars(' ', ' ');

    case 27:
      return PackATAChars('M', 'A');
    case 28:
      return PackATAChars('T', 'S');
    case 29:
      return PackATAChars('H', 'I');
    case 30:
      return PackATAChars('T', 'A');
    case 31:
      return PackATAChars(' ', 'C');
    case 32:
      return PackATAChars('R', '-');
    case 33:
      return PackATAChars('5', '8');
    case 34:
      return PackATAChars('9', ' ');
    case 35:
    case 36:
    case 37:
    case 38:
    case 39:
    case 40:
    case 41:
    case 42:
    case 43:
    case 44:
    case 45:
    case 46:
      return PackATAChars(' ', ' ');

    case 49:
      // DMA capable. The System 573 DMA channel-5 data path is a later S573-02 step.
      return UINT16_C(0x0400);

    default:
      return 0;
  }
}

[[nodiscard]] constexpr u16 GetRequestSenseWord(u8 word_index)
{
  // Fixed-format, no-sense response clipped to the 16 bytes requested by the
  // GX700 BIOS after a CHECK CONDITION. Bytes are transferred little-endian
  // through the 16-bit ATAPI data register.
  switch (word_index)
  {
    case 0:
      return UINT16_C(0x0070);
    case 3:
      return UINT16_C(0x0a00);
    default:
      return 0;
  }
}

[[nodiscard]] constexpr u16 GetUnmountedReadTOCWord(u8 word_index, u8 start_track)
{
  // READ TOC format 0, allocation length 12, with the drive present but no
  // mounted image metadata yet. The independent System573_MiSTer model uses
  // this power-up metadata state: one data track beginning at LBA 0 and an
  // unknown/zero lead-out. The GX700 drive check first asks for start track 0
  // (reported as track 1) and then explicitly asks for 0xAA (lead-out).
  //
  // Bytes for track 1:
  //   00 12 01 01 00 14 01 00 00 00 00 00
  // Bytes for lead-out:
  //   00 12 01 01 00 14 AA 00 00 00 00 00
  switch (word_index)
  {
    case 0:
      return UINT16_C(0x1200);
    case 1:
      return UINT16_C(0x0101);
    case 2:
      return UINT16_C(0x1400);
    case 3:
      return (start_track == UINT8_C(0xaa)) ? UINT16_C(0x00aa) : UINT16_C(0x0001);
    default:
      return 0;
  }
}


[[nodiscard]] constexpr u16 GetModeSense10AudioControlWord(u8 word_index)
{
  // MODE SENSE(10), page 0x0E (CD Audio Control), allocation length 24.
  // This exact 24-byte response matches the frozen System573_MiSTer
  // hardware-adjudication path used for the GX700 drive check.
  //
  // Bytes:
  //   00 16 00 00 00 00 00 00 0E 0E 04 00 00 00 00 4B
  //   01 FF 02 FF 00 00 00 00
  switch (word_index)
  {
    case 0:
      return UINT16_C(0x1600);
    case 4:
      return UINT16_C(0x0e0e);
    case 5:
      return UINT16_C(0x0004);
    case 7:
      return UINT16_C(0x4b00);
    case 8:
      return UINT16_C(0xff01);
    case 9:
      return UINT16_C(0xff02);
    default:
      return 0;
  }
}

[[nodiscard]] constexpr u16 GetUnmountedReadCapacityWord(u8 word_index)
{
  // READ CAPACITY(10), one 8-byte data-in phase. With no mounted CD metadata,
  // the frozen System573_MiSTer drive model starts with lead-out LBA 0 and
  // reports last-LBA = lead-out - 1, which wraps to 0xFFFFFFFF. The logical
  // block size is 2048 bytes.
  //
  // Bytes:
  //   FF FF FF FF 00 00 08 00
  switch (word_index)
  {
    case 0:
    case 1:
      return UINT16_C(0xffff);
    case 2:
      return UINT16_C(0x0000);
    case 3:
      return UINT16_C(0x0008);
    default:
      return 0;
  }
}

struct ATAPIState
{
  ATAPIState()
  {
    data_ready_event =
      std::make_unique<TimingEvent>("System 573 ATAPI Data Ready", 1, 1, &ATAPIState::DataReadyEventCallback, this);
  }

  ~ATAPIState()
  {
    if (data_ready_event)
      data_ready_event->Deactivate();
  }

  static void DataReadyEventCallback(void* param, TickCount, TickCount)
  {
    static_cast<ATAPIState*>(param)->OnDataReadyEvent();
  }

  void ScheduleDataReady(TickCount ticks)
  {
    data_ready_event->SetIntervalAndSchedule(ticks);
  }

  void OnDataReadyEvent()
  {
    // Park the reusable event first. If DMA immediately drains the sector,
    // FinishDiscSector() will replace this with the next-sector pacing delay.
    data_ready_event->Schedule(ATAPI_IDLE_EVENT_DELAY);

    if (completion_irq_pending)
    {
      completion_irq_pending = false;
      irq_pending = true;
      UpdateIRQ();
      return;
    }

    if (!disc_read_active || disc_sectors_remaining == 0)
      return;

    if (!LoadDiscSector(disc_lba))
      WARNING_LOG("[S573ATAPI] scheduled CD sector load failed lba={}", disc_lba);
  }

  void UpdateDMARequest() const
  {
    DMA::SetRequest(DMA::Channel::PIO,
                    disc_read_active && (status & ATA_STATUS_DRQ) != 0);
  }

  void SetMedia(std::unique_ptr<CDImage> image)
  {
    if (data_ready_event)
      data_ready_event->Deactivate();

    completion_irq_pending = false;
    media = std::move(image);
    disc_read_active = false;
    disc_lba = 0;
    disc_sectors_remaining = 0;
    disc_data_position = 0;
    data_buffer.fill(0);
    UpdateDMARequest();

    if (media)
    {
      INFO_LOG("[S573ATAPI] CD mounted path='{}' tracks={} disc_lba_count={} user_lba_count={} user_lba_offset={}",
               media->GetFileName(), media->GetTrackCount(), media->GetLBACount(),
               GetUserLBACount(), GetUserLBAOffset());
    }
    else
    {
      INFO_LOG("[S573ATAPI] CD media detached");
    }
  }

  [[nodiscard]] u32 GetUserLBAOffset() const
  {
    if (!media || media->GetTrackCount() == 0)
      return 0;

    return media->GetTrackStartPosition(1);
  }

  [[nodiscard]] u32 GetUserLBACount() const
  {
    if (!media)
      return 0;

    const u32 offset = GetUserLBAOffset();
    const u32 disc_lba_count = media->GetLBACount();
    return (disc_lba_count > offset) ? (disc_lba_count - offset) : 0;
  }

  [[nodiscard]] u32 GetUserTrackStartLBA(u8 track) const
  {
    if (!media || track == 0 || track > media->GetTrackCount())
      return 0;

    const u32 disc_lba = media->GetTrackStartPosition(track);
    const u32 offset = GetUserLBAOffset();
    return (disc_lba >= offset) ? (disc_lba - offset) : 0;
  }

  [[nodiscard]] bool IsAudioTrack(u8 track) const
  {
    return media && track > 0 && track <= media->GetTrackCount() &&
           media->GetTrackMode(track) == CDImage::TrackMode::Audio;
  }

  [[nodiscard]] u16 GetReadTOCWord(u8 word_index, u8 start_track) const
  {
    if (!media || media->GetTrackCount() == 0)
      return GetUnmountedReadTOCWord(word_index, start_track);

    const u8 track_count =
      static_cast<u8>(std::min<u32>(media->GetTrackCount(), UINT32_C(99)));
    const bool lead_out = (start_track == CDImage::LEAD_OUT_TRACK_NUMBER);
    const u8 served_track =
      lead_out ? UINT8_C(0) :
      ((start_track <= UINT8_C(1)) ? UINT8_C(1) : start_track);

    if (!lead_out && served_track > track_count)
      return UINT16_C(0xffff);

    // The BIOS requests a 12-byte READ TOC response for the checks currently
    // exercised by System 573. Keep the response length in bytes, then return
    // the individual bytes through the existing little-endian 16-bit register.
    const u16 toc_length = UINT16_C(10);
    const u8 descriptor_track =
      lead_out ? CDImage::LEAD_OUT_TRACK_NUMBER : served_track;
    const bool descriptor_audio =
      (!lead_out && IsAudioTrack(served_track));
    const u32 descriptor_lba =
      lead_out ? GetUserLBACount() : GetUserTrackStartLBA(served_track);

    switch (word_index)
    {
      case 0:
        return static_cast<u16>(((toc_length >> 8) & 0xff) |
                                ((toc_length & 0xff) << 8));
      case 1:
        return static_cast<u16>(UINT16_C(0x0001) |
                                (static_cast<u16>(track_count) << 8));
      case 2:
        return static_cast<u16>(
          (descriptor_audio ? UINT8_C(0x10) : UINT8_C(0x14)) << 8);
      case 3:
        return static_cast<u16>(descriptor_track);
      case 4:
        return static_cast<u16>(((descriptor_lba >> 24) & 0xff) |
                                (((descriptor_lba >> 16) & 0xff) << 8));
      case 5:
        return static_cast<u16>(((descriptor_lba >> 8) & 0xff) |
                                ((descriptor_lba & 0xff) << 8));
      default:
        return 0;
    }
  }
  [[nodiscard]] u16 GetReadCapacityWord(u8 word_index) const
  {
    const u32 last_lba =
      (GetUserLBACount() > 0) ? (GetUserLBACount() - 1) : UINT32_C(0xffffffff);

    switch (word_index)
    {
      case 0:
        return static_cast<u16>(((last_lba >> 24) & 0xff) |
                                (((last_lba >> 16) & 0xff) << 8));
      case 1:
        return static_cast<u16>(((last_lba >> 8) & 0xff) |
                                ((last_lba & 0xff) << 8));
      case 2:
        return UINT16_C(0x0000);
      case 3:
        return UINT16_C(0x0008);
      default:
        return 0;
    }
  }

  bool LoadDiscSector(u32 lba)
  {
    const u32 user_lba_count = GetUserLBACount();
    if (!media || lba >= user_lba_count)
    {
      ERROR_LOG("[S573ATAPI] READ user LBA {} outside mounted CD (user_lba_count={} disc_lba_count={})",
                lba, user_lba_count, media ? media->GetLBACount() : 0);
      status = ATA_STATUS_DRDY | ATA_STATUS_ERR;
      error = UINT8_C(0x10); // IDNF
      disc_read_active = false;
      disc_data_position = 0;
      disc_sectors_remaining = 0;
      UpdateDMARequest();
      irq_pending = true;
      UpdateIRQ();
      return false;
    }

    const u32 physical_lba = lba + GetUserLBAOffset();
    if (!media->Seek(physical_lba) ||
        media->Read(CDImage::ReadMode::DataOnly, 1, data_buffer.data()) != 1)
    {
      ERROR_LOG("[S573ATAPI] Failed reading CD user LBA {} (physical LBA {}) from '{}'",
                lba, physical_lba, media->GetFileName());
      status = ATA_STATUS_DRDY | ATA_STATUS_ERR;
      error = UINT8_C(0x04); // ABRT
      disc_read_active = false;
      disc_data_position = 0;
      disc_sectors_remaining = 0;
      UpdateDMARequest();
      irq_pending = true;
      UpdateIRQ();
      return false;
    }

    disc_lba = lba;
    disc_data_position = 0;
    status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
    sector_count = ATAPI_IREASON_IO;
    error = 0;
    irq_pending = true;
    UpdateDMARequest();
    UpdateIRQ();

    VERBOSE_LOG("[S573ATAPI] CD READ ready lba={} remaining={}",
                disc_lba, disc_sectors_remaining);
    return true;
  }

  void FinishDiscSector()
  {
    if (!disc_read_active)
      return;

    irq_pending = false;
    status = ATA_STATUS_BSY;
    UpdateDMARequest();
    UpdateIRQ();

    if (disc_sectors_remaining > 1)
    {
      disc_sectors_remaining--;
      disc_lba++;
      disc_data_position = 0;
      sector_count = ATAPI_IREASON_IO;
      ScheduleDataReady(ATAPI_NEXT_SECTOR_DELAY);
      return;
    }

    disc_sectors_remaining = 0;
    disc_read_active = false;
    disc_data_position = 0;
    status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
    sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
    UpdateDMARequest();

    // DMARead() runs inside the DMA engine's device-to-RAM transfer callback.
    // The System573_MiSTer reference uses a 4096-clk1x pacing interval for
    // the ATAPI data/completion interrupt after the sector is consumed.
    // Do not assert IRQ10 synchronously before the DMA transaction returns
    // to the DMA engine.
    irq_pending = false;
    UpdateIRQ();
    completion_irq_pending = true;
    ScheduleDataReady(ATAPI_NEXT_SECTOR_DELAY);
  }

  u16 ReadDiscDataWord()
  {
    if (!disc_read_active || (status & ATA_STATUS_DRQ) == 0 ||
        (disc_data_position + sizeof(u16)) > ATAPI_SECTOR_SIZE)
      return UINT16_C(0xffff);

    const u16 value = static_cast<u16>(data_buffer[disc_data_position]) |
                      (static_cast<u16>(data_buffer[disc_data_position + 1]) << 8);
    disc_data_position += sizeof(u16);
    if (disc_data_position >= ATAPI_SECTOR_SIZE)
      FinishDiscSector();
    return value;
  }

  void DMARead(u32* words, u32 word_count)
  {
    DEBUG_LOG("[S573ATAPI] DMA5 entry words={} active={} drq={} status=0x{:02X} lba={} pos={} remaining={}",
              word_count, disc_read_active ? 1 : 0,
              (status & ATA_STATUS_DRQ) != 0 ? 1 : 0,
              status, disc_lba, disc_data_position, disc_sectors_remaining);

    if (!disc_read_active || (status & ATA_STATUS_DRQ) == 0)
    {
      DEBUG_LOG("[S573ATAPI] DMA5 early return active={} drq={} status=0x{:02X}",
                disc_read_active ? 1 : 0,
                (status & ATA_STATUS_DRQ) != 0 ? 1 : 0,
                status);
      std::fill_n(words, word_count, UINT32_C(0xffffffff));
      return;
    }

    const u32 available_words =
      (ATAPI_SECTOR_SIZE - disc_data_position) / sizeof(u32);
    const u32 words_to_copy = std::min(word_count, available_words);

    for (u32 i = 0; i < words_to_copy; i++)
    {
      const u32 p = disc_data_position;
      words[i] = static_cast<u32>(data_buffer[p]) |
                 (static_cast<u32>(data_buffer[p + 1]) << 8) |
                 (static_cast<u32>(data_buffer[p + 2]) << 16) |
                 (static_cast<u32>(data_buffer[p + 3]) << 24);
      disc_data_position += sizeof(u32);
    }

    if (words_to_copy < word_count)
      std::fill(words + words_to_copy, words + word_count, UINT32_C(0xffffffff));

    if (disc_data_position >= ATAPI_SECTOR_SIZE)
      FinishDiscSector();

    DEV_LOG("[S573ATAPI] DMA5 transfer words={} lba={} bytes_consumed={} remaining_sectors={}",
            words_to_copy, disc_lba, disc_data_position, disc_sectors_remaining);
  }
  void Reset()
  {
    reset_asserted = false;
    feature = 0;
    error = ATA_DIAGNOSTIC_PASSED;
    sector_count = 1;
    sector_number = 1;
    cylinder_low = UINT8_C(0x14);
    cylinder_high = UINT8_C(0xeb);
    device_head = 0;
    status = ATA_STATUS_DSC;
    command = 0;
    device_control = 0;
    identify_active = false;
    identify_word_index = 0;
    packet_active = false;
    packet_byte_index = 0;
    packet.fill(0);
    request_sense_active = false;
    request_sense_word_index = 0;
    read_toc_active = false;
    read_toc_word_index = 0;
    read_toc_start_track = 0;
    mode_sense_10_audio_active = false;
    mode_sense_10_audio_word_index = 0;
    read_capacity_active = false;
    read_capacity_word_index = 0;
    disc_read_active = false;
    disc_lba = 0;
    disc_sectors_remaining = 0;
    disc_data_position = 0;
    completion_irq_pending = false;
    data_buffer.fill(0);
    if (data_ready_event)
      data_ready_event->Deactivate();
    DMA::SetRequest(DMA::Channel::PIO, false);
    irq_pending = false;
    UpdateIRQ();
  }

  void SetDedicatedReset(bool asserted)
  {
    reset_asserted = asserted;
    identify_active = false;
    identify_word_index = 0;
    packet_active = false;
    packet_byte_index = 0;
    packet.fill(0);
    request_sense_active = false;
    request_sense_word_index = 0;
    read_toc_active = false;
    read_toc_word_index = 0;
    read_toc_start_track = 0;
    mode_sense_10_audio_active = false;
    mode_sense_10_audio_word_index = 0;
    read_capacity_active = false;
    read_capacity_word_index = 0;
    disc_read_active = false;
    disc_lba = 0;
    disc_sectors_remaining = 0;
    disc_data_position = 0;
    completion_irq_pending = false;
    if (data_ready_event)
      data_ready_event->Deactivate();
    DMA::SetRequest(DMA::Channel::PIO, false);
    irq_pending = false;

    if (asserted)
    {
      error = 0;
      sector_count = 0;
      sector_number = 0;
      cylinder_low = 0;
      cylinder_high = 0;
      device_head = 0;
      status = ATA_STATUS_BSY;
      UpdateIRQ();
      return;
    }

    error = ATA_DIAGNOSTIC_PASSED;
    sector_count = 1;
    sector_number = 1;
    cylinder_low = UINT8_C(0x14);
    cylinder_high = UINT8_C(0xeb);
    device_head &= UINT8_C(0x10);
    status = ATA_STATUS_DSC;
    UpdateIRQ();
  }

  [[nodiscard]] u8 ReadCS0Byte(u32 byte_offset) const
  {
    if ((byte_offset & 1) != 0)
      return UINT8_C(0xff);

    switch (byte_offset)
    {
      case 0x02:
        return error;
      case 0x04:
        return sector_count;
      case 0x06:
        return sector_number;
      case 0x08:
        return cylinder_low;
      case 0x0a:
        return cylinder_high;
      case 0x0c:
        return device_head;
      case 0x0e:
        return status;
      default:
        return UINT8_C(0xff);
    }
  }

  [[nodiscard]] u32 ReadCS0(u32 width, u32 byte_offset)
  {
    if (byte_offset == 0x00 && width == 2)
    {
      if (disc_read_active)
        return ReadDiscDataWord();

      if (read_capacity_active)
      {
        const u16 value = media ? GetReadCapacityWord(read_capacity_word_index)
                                : GetUnmountedReadCapacityWord(read_capacity_word_index);
        read_capacity_word_index++;
        if (read_capacity_word_index >= (ATAPI_READ_CAPACITY_SIZE / 2))
        {
          read_capacity_active = false;
          status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
          sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
          irq_pending = true;
          UpdateIRQ();
        }
        return value;
      }

      if (mode_sense_10_audio_active)
      {
        const u16 value = GetModeSense10AudioControlWord(mode_sense_10_audio_word_index);
        mode_sense_10_audio_word_index++;
        if (mode_sense_10_audio_word_index >= (ATAPI_MODE_SENSE_10_AUDIO_SIZE / 2))
        {
          mode_sense_10_audio_active = false;
          status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
          sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
          irq_pending = true;
          UpdateIRQ();
        }
        return value;
      }

      if (read_toc_active)
      {
        const u16 value = GetReadTOCWord(read_toc_word_index, read_toc_start_track);
        read_toc_word_index++;
        if (read_toc_word_index >= (ATAPI_READ_TOC_SIZE / 2))
        {
          read_toc_active = false;
          status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
          sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
          irq_pending = true;
          UpdateIRQ();
        }
        return value;
      }

      if (request_sense_active)
      {
        const u16 value = GetRequestSenseWord(request_sense_word_index);
        request_sense_word_index++;
        if (request_sense_word_index >= (ATAPI_REQUEST_SENSE_SIZE / 2))
        {
          request_sense_active = false;
          status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
          sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
          irq_pending = true;
          UpdateIRQ();
        }
        return value;
      }

      if (!identify_active)
        return UINT32_C(0x0000ffff);

      const u16 value = GetIdentifyPacketWord(identify_word_index);
      identify_word_index++;
      if (identify_word_index >= 256)
      {
        identify_active = false;
        status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
        sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
        irq_pending = true;
        UpdateIRQ();
      }
      return value;
    }

    u32 value = 0;
    for (u32 i = 0; i < width; i++)
      value |= static_cast<u32>(ReadCS0Byte(byte_offset + i)) << (i * 8);

    // Reading the primary status register acknowledges the current ATA interrupt.
    if (byte_offset <= 0x0e && (byte_offset + width) > 0x0e)
    {
      irq_pending = false;
      UpdateIRQ();
    }

    return value;
  }

  [[nodiscard]] u32 ReadCS1(u32 width, u32 byte_offset) const
  {
    if (width == 1 && byte_offset == 0x0c)
      return status;
    return UINT32_C(0xffffffff);
  }

  bool WriteCS0(u32 width, u32 byte_offset, u32 value)
  {
    if (byte_offset == 0x00 && width == 2 && packet_active)
    {
      const u8 index = packet_byte_index;
      if ((index + 1) >= ATAPI_PACKET_SIZE)
        return false;

      packet[index] = static_cast<u8>(value);
      packet[index + 1] = static_cast<u8>(value >> 8);
      packet_byte_index = static_cast<u8>(index + 2);

      if (packet_byte_index >= ATAPI_PACKET_SIZE)
      {
        packet_active = false;

        WARNING_LOG(
          "[S573ATAPI] PACKET CDB captured: {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} "
          "{:02X} {:02X} {:02X}",
          static_cast<u32>(packet[0]), static_cast<u32>(packet[1]), static_cast<u32>(packet[2]),
          static_cast<u32>(packet[3]), static_cast<u32>(packet[4]), static_cast<u32>(packet[5]),
          static_cast<u32>(packet[6]), static_cast<u32>(packet[7]), static_cast<u32>(packet[8]),
          static_cast<u32>(packet[9]), static_cast<u32>(packet[10]), static_cast<u32>(packet[11]));

        switch (packet[0])
        {
          case 0x00: // TEST UNIT READY
            request_sense_active = false;
            request_sense_word_index = 0;
            read_toc_active = false;
            read_toc_word_index = 0;
            mode_sense_10_audio_active = false;
            mode_sense_10_audio_word_index = 0;
            read_capacity_active = false;
            read_capacity_word_index = 0;
            error = 0;
            sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
            status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
            irq_pending = true;
            UpdateIRQ();
            WARNING_LOG("[S573ATAPI] TEST UNIT READY -> GOOD");
            break;

          case 0x03: // REQUEST SENSE
            if (packet[4] != ATAPI_REQUEST_SENSE_SIZE)
            {
              status = ATA_STATUS_DRDY | ATA_STATUS_ERR;
              error = UINT8_C(0x50);
              sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
              irq_pending = true;
              UpdateIRQ();
              WARNING_LOG("[S573ATAPI] REQUEST SENSE unsupported allocation length 0x{:02X} -> CHECK CONDITION",
                          static_cast<u32>(packet[4]));
              break;
            }

            read_toc_active = false;
            read_toc_word_index = 0;
            mode_sense_10_audio_active = false;
            mode_sense_10_audio_word_index = 0;
            read_capacity_active = false;
            read_capacity_word_index = 0;
            error = 0;
            sector_count = ATAPI_IREASON_IO;
            cylinder_low = ATAPI_REQUEST_SENSE_SIZE;
            cylinder_high = 0;
            status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
            request_sense_active = true;
            request_sense_word_index = 0;
            irq_pending = true;
            UpdateIRQ();
            WARNING_LOG("[S573ATAPI] REQUEST SENSE -> 16-byte NO SENSE data-in phase");
            break;

          case 0x25: // READ CAPACITY(10)
          {
            bool unsupported_fields = false;
            for (u8 i = 1; i < ATAPI_PACKET_SIZE; i++)
              unsupported_fields |= (packet[i] != 0);

            if (unsupported_fields)
            {
              status = ATA_STATUS_DRDY | ATA_STATUS_ERR;
              error = UINT8_C(0x50);
              sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
              irq_pending = true;
              UpdateIRQ();
              WARNING_LOG("[S573ATAPI] READ CAPACITY unsupported nonzero CDB fields -> CHECK CONDITION");
              break;
            }

            request_sense_active = false;
            request_sense_word_index = 0;
            read_toc_active = false;
            read_toc_word_index = 0;
            mode_sense_10_audio_active = false;
            mode_sense_10_audio_word_index = 0;
            read_capacity_active = true;
            read_capacity_word_index = 0;
            error = 0;
            sector_count = ATAPI_IREASON_IO;
            cylinder_low = ATAPI_READ_CAPACITY_SIZE;
            cylinder_high = 0;
            status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
            irq_pending = true;
            UpdateIRQ();
            WARNING_LOG("[S573ATAPI] READ CAPACITY -> 8-byte unmounted-media capacity data-in phase");
            break;
          }

          case 0x43: // READ TOC/PMA/ATIP
          {
            const u16 allocation_length =
              static_cast<u16>((static_cast<u16>(packet[7]) << 8) | static_cast<u16>(packet[8]));
            if (packet[1] != 0 || packet[2] != 0 ||
                (packet[6] != 0 && packet[6] != UINT8_C(0xaa)) ||
                allocation_length != ATAPI_READ_TOC_SIZE)
            {
              status = ATA_STATUS_DRDY | ATA_STATUS_ERR;
              error = UINT8_C(0x50);
              sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
              irq_pending = true;
              UpdateIRQ();
              WARNING_LOG(
                "[S573ATAPI] READ TOC unsupported fields msf=0x{:02X} format=0x{:02X} start=0x{:02X} alloc={} -> "
                "CHECK CONDITION",
                static_cast<u32>(packet[1]), static_cast<u32>(packet[2]), static_cast<u32>(packet[6]),
                static_cast<u32>(allocation_length));
              break;
            }

            request_sense_active = false;
            request_sense_word_index = 0;
            mode_sense_10_audio_active = false;
            mode_sense_10_audio_word_index = 0;
            read_capacity_active = false;
            read_capacity_word_index = 0;
            error = 0;
            sector_count = ATAPI_IREASON_IO;
            cylinder_low = ATAPI_READ_TOC_SIZE;
            cylinder_high = 0;
            status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
            read_toc_active = true;
            read_toc_word_index = 0;
            read_toc_start_track = (packet[6] == UINT8_C(0xaa)) ? UINT8_C(0xaa) : UINT8_C(0x01);
            irq_pending = true;
            UpdateIRQ();
            WARNING_LOG("[S573ATAPI] READ TOC start=0x{:02X} -> 12-byte unmounted-media TOC data-in phase",
                        static_cast<u32>(packet[6]));
            break;
          }

          case 0x5a: // MODE SENSE(10)
          {
            const u16 allocation_length =
              static_cast<u16>((static_cast<u16>(packet[7]) << 8) | static_cast<u16>(packet[8]));
            if (packet[1] != 0 || packet[2] != UINT8_C(0x0e) || packet[3] != 0 || packet[4] != 0 ||
                packet[5] != 0 || packet[6] != 0 || allocation_length != ATAPI_MODE_SENSE_10_AUDIO_SIZE ||
                packet[9] != 0 || packet[10] != 0 || packet[11] != 0)
            {
              status = ATA_STATUS_DRDY | ATA_STATUS_ERR;
              error = UINT8_C(0x50);
              sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
              irq_pending = true;
              UpdateIRQ();
              WARNING_LOG(
                "[S573ATAPI] MODE SENSE(10) unsupported fields byte1=0x{:02X} page=0x{:02X} alloc={} -> "
                "CHECK CONDITION",
                static_cast<u32>(packet[1]), static_cast<u32>(packet[2]), static_cast<u32>(allocation_length));
              break;
            }

            request_sense_active = false;
            request_sense_word_index = 0;
            read_toc_active = false;
            read_toc_word_index = 0;
            mode_sense_10_audio_active = true;
            mode_sense_10_audio_word_index = 0;
            error = 0;
            sector_count = ATAPI_IREASON_IO;
            cylinder_low = ATAPI_MODE_SENSE_10_AUDIO_SIZE;
            cylinder_high = 0;
            status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
            irq_pending = true;
            UpdateIRQ();
            WARNING_LOG("[S573ATAPI] MODE SENSE(10) page=0x0E -> 24-byte CD Audio Control data-in phase");
            break;
          }

          case 0x28: // READ(10)
          case 0xa8: // READ(12)
          {
            const u32 requested_lba =
              (static_cast<u32>(packet[2]) << 24) |
              (static_cast<u32>(packet[3]) << 16) |
              (static_cast<u32>(packet[4]) << 8) |
              static_cast<u32>(packet[5]);

            const u32 transfer_length =
              (packet[0] == UINT8_C(0xa8)) ?
                ((static_cast<u32>(packet[6]) << 24) |
                 (static_cast<u32>(packet[7]) << 16) |
                 (static_cast<u32>(packet[8]) << 8) |
                 static_cast<u32>(packet[9])) :
                ((static_cast<u32>(packet[7]) << 8) |
                 static_cast<u32>(packet[8]));

            if (transfer_length == 0)
            {
              status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
              error = 0;
              sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
              disc_read_active = false;
              UpdateDMARequest();
              irq_pending = true;
              UpdateIRQ();
              WARNING_LOG("[S573ATAPI] READ(10/12) zero transfer length -> GOOD");
              break;
            }

            if (!media)
            {
              status = ATA_STATUS_DRDY | ATA_STATUS_ERR;
              error = UINT8_C(0x50);
              sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
              disc_read_active = false;
              UpdateDMARequest();
              irq_pending = true;
              UpdateIRQ();
              WARNING_LOG("[S573ATAPI] READ(10/12) requested without mounted CD -> CHECK CONDITION");
              break;
            }

            if (static_cast<u64>(requested_lba) + static_cast<u64>(transfer_length) >
                static_cast<u64>(GetUserLBACount()))
            {
              status = ATA_STATUS_DRDY | ATA_STATUS_ERR;
              error = UINT8_C(0x10);
              sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
              disc_read_active = false;
              UpdateDMARequest();
              irq_pending = true;
              UpdateIRQ();
              WARNING_LOG("[S573ATAPI] READ(10/12) out of range lba={} count={} capacity={} -> CHECK CONDITION",
                          requested_lba, transfer_length, GetUserLBACount());
              break;
            }

            identify_active = false;
            identify_word_index = 0;
            request_sense_active = false;
            request_sense_word_index = 0;
            read_toc_active = false;
            read_toc_word_index = 0;
            mode_sense_10_audio_active = false;
            mode_sense_10_audio_word_index = 0;
            read_capacity_active = false;
            read_capacity_word_index = 0;

            disc_read_active = true;
            disc_lba = requested_lba;
            disc_sectors_remaining = transfer_length;
            disc_data_position = 0;
            cylinder_low = 0;
            cylinder_high = UINT8_C(0x08);
            status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
            sector_count = ATAPI_IREASON_IO;
            error = 0;
            irq_pending = false;
            UpdateIRQ();

            if (LoadDiscSector(disc_lba))
            {
              WARNING_LOG("[S573ATAPI] READ(10/12) lba={} count={} -> CD sector ready/DMA5",
                          requested_lba, transfer_length);
            }
            else
            {
              WARNING_LOG("[S573ATAPI] READ(10/12) lba={} count={} -> sector load failed",
                          requested_lba, transfer_length);
            }
            break;
          }

          default:
            request_sense_active = false;
            request_sense_word_index = 0;
            read_toc_active = false;
            read_toc_word_index = 0;
            mode_sense_10_audio_active = false;
            mode_sense_10_audio_word_index = 0;
            read_capacity_active = false;
            read_capacity_word_index = 0;
            disc_read_active = false;
            disc_data_position = 0;
            disc_sectors_remaining = 0;
            UpdateDMARequest();
            status = ATA_STATUS_DRDY | ATA_STATUS_ERR;
            error = UINT8_C(0x50);
            sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
            irq_pending = true;
            UpdateIRQ();
            WARNING_LOG("[S573ATAPI] PACKET opcode 0x{:02X} not implemented -> CHECK CONDITION",
                        static_cast<u32>(packet[0]));
            break;
        }
      }

      return true;
    }

    if (width != 1 || (byte_offset & 1) != 0)
      return false;

    const u8 data = static_cast<u8>(value);
    switch (byte_offset)
    {
      case 0x02:
        feature = data;
        return true;
      case 0x04:
        sector_count = data;
        return true;
      case 0x06:
        sector_number = data;
        return true;
      case 0x08:
        cylinder_low = data;
        return true;
      case 0x0a:
        cylinder_high = data;
        return true;
      case 0x0c:
        device_head = data;
        return true;

      case 0x0e:
        command = data;
        irq_pending = false;
        UpdateIRQ();

        if (command == UINT8_C(0xa0))
        {
          // PACKET command phase. Request one 12-byte CDB through the 16-bit
          // data register. Completed CDBs are dispatched by the narrow opcode
          // subset proven by the current GX700 drive-check trace.
          identify_active = false;
          identify_word_index = 0;
          request_sense_active = false;
          request_sense_word_index = 0;
          read_toc_active = false;
          read_toc_word_index = 0;
          mode_sense_10_audio_active = false;
          mode_sense_10_audio_word_index = 0;
          read_capacity_active = false;
          read_capacity_word_index = 0;
          packet.fill(0);
          packet_byte_index = 0;
          packet_active = true;
          error = 0;
          sector_count = ATAPI_IREASON_COMMAND;
          status = ATA_STATUS_DRQ;
          return true;
        }

        if (command == UINT8_C(0xa1))
        {
          // IDENTIFY PACKET DEVICE: one 512-byte PIO data-in phase.
          error = 0;
          sector_count = ATAPI_IREASON_IO;
          cylinder_low = 0;
          cylinder_high = UINT8_C(0x02);
          status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
          identify_active = true;
          identify_word_index = 0;
          packet_active = false;
          packet_byte_index = 0;
          request_sense_active = false;
          request_sense_word_index = 0;
          read_toc_active = false;
          read_toc_word_index = 0;
          mode_sense_10_audio_active = false;
          mode_sense_10_audio_word_index = 0;
          read_capacity_active = false;
          read_capacity_word_index = 0;
          irq_pending = true;
          UpdateIRQ();
          return true;
        }

        if (command == UINT8_C(0xef))
        {
          // SET FEATURES. The System 573 BIOS uses this during ATAPI drive
          // initialization after IDENTIFY PACKET DEVICE. The selected feature
          // and sector-count parameter remain latched as task-file state.
          identify_active = false;
          identify_word_index = 0;
          packet_active = false;
          packet_byte_index = 0;
          request_sense_active = false;
          request_sense_word_index = 0;
          read_toc_active = false;
          read_toc_word_index = 0;
          mode_sense_10_audio_active = false;
          mode_sense_10_audio_word_index = 0;
          read_capacity_active = false;
          read_capacity_word_index = 0;
          error = 0;
          status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
          irq_pending = true;
          UpdateIRQ();
          return true;
        }

        return false;

      default:
        return false;
    }
  }

  bool WriteCS1(u32 width, u32 byte_offset, u32 value)
  {
    if (width != 1 || byte_offset != 0x0c)
      return false;

    const u8 data = static_cast<u8>(value);
    const bool old_srst = (device_control & UINT8_C(0x04)) != 0;
    const bool new_srst = (data & UINT8_C(0x04)) != 0;
    device_control = data;

    if (!old_srst && new_srst)
      SetDedicatedReset(true);
    else if (old_srst && !new_srst)
      SetDedicatedReset(false);
    else
      UpdateIRQ();

    return true;
  }

  void ClearIRQ()
  {
    irq_pending = false;
    UpdateIRQ();
  }

  void UpdateIRQ() const
  {
    const bool irq_enabled = (device_control & UINT8_C(0x02)) == 0;
    InterruptController::SetLineState(InterruptController::IRQ::IRQ10, irq_pending && irq_enabled);
  }

  bool reset_asserted = false;
  u8 feature = 0;
  u8 error = ATA_DIAGNOSTIC_PASSED;
  u8 sector_count = 1;
  u8 sector_number = 1;
  u8 cylinder_low = UINT8_C(0x14);
  u8 cylinder_high = UINT8_C(0xeb);
  u8 device_head = 0;
  u8 status = ATA_STATUS_DSC;
  u8 command = 0;
  u8 device_control = 0;
  bool identify_active = false;
  u16 identify_word_index = 0;
  std::array<u8, ATAPI_PACKET_SIZE> packet{};
  u8 packet_byte_index = 0;
  bool packet_active = false;
  u8 request_sense_word_index = 0;
  bool request_sense_active = false;
  u8 read_toc_word_index = 0;
  u8 read_toc_start_track = 0;
  bool read_toc_active = false;
  u8 mode_sense_10_audio_word_index = 0;
  bool mode_sense_10_audio_active = false;
  u8 read_capacity_word_index = 0;
  bool read_capacity_active = false;

  std::unique_ptr<CDImage> media;
  std::array<u8, ATAPI_SECTOR_SIZE> data_buffer{};
  u32 disc_data_position = 0;
  u32 disc_lba = 0;
  u32 disc_sectors_remaining = 0;
  bool disc_read_active = false;
  std::unique_ptr<TimingEvent> data_ready_event;
  bool completion_irq_pending = false;

  bool irq_pending = false;
};

u32 s_security_trace_count = 0;
u32 s_security_latch_trace_count = 0;

class X76F041Security
{
public:
  void LoadImage(std::span<const u8> image)
  {
    m_present = (image.size() == X76F041_IMAGE_SIZE);
    if (!m_present)
      return;

    std::copy_n(image.data(), m_response_to_reset.size(), m_response_to_reset.begin());
    std::copy_n(image.data() + 4, m_write_password.size(), m_write_password.begin());
    std::copy_n(image.data() + 12, m_read_password.size(), m_read_password.begin());
    std::copy_n(image.data() + 20, m_configuration_password.size(), m_configuration_password.begin());
    std::copy_n(image.data() + 28, m_configuration_registers.size(), m_configuration_registers.begin());
    std::copy_n(image.data() + 36, m_data.size(), m_data.begin());
  }

  void Reset()
  {
    m_latch = 0;
    m_cs = false;
    m_rst = false;
    m_scl = false;
    m_host_sda = false;
    m_device_sda = false;
    m_state = State::Stop;
    m_shift = 0;
    m_bit_index = 0;
    m_byte_index = 0;
    m_command = 0;
    m_address = 0;
    m_password_ok = false;
    m_password_temp.fill(0);
  }

  [[nodiscard]] bool IsPresent() const { return m_present; }
  [[nodiscard]] u16 GetLatch() const { return m_latch; }

  [[nodiscard]] bool ReadSDA() const
  {
    if (!m_present || m_cs)
      return true;
    return m_device_sda;
  }

  void WriteLatch(u16 value)
  {
    const bool next_sda = (value & UINT16_C(0x0001)) != 0;
    const bool next_scl = (value & UINT16_C(0x0002)) != 0;
    const bool next_cs = (value & UINT16_C(0x0004)) != 0;
    const bool next_rst = (value & UINT16_C(0x0008)) != 0;

    // Treat the ASIC latch as a simultaneous pin update, while giving selection
    // and reset edges priority over the serial data/clock edges they gate.
    if (next_cs != m_cs)
      SetCS(next_cs);
    if (next_rst != m_rst)
      SetRST(next_rst);
    if (next_sda != m_host_sda)
      SetHostSDA(next_sda);
    if (next_scl != m_scl)
      SetSCL(next_scl);

    m_latch = value;
  }

private:
  enum class State : u8
  {
    Stop = 0,
    ResponseToReset,
    Command,
    Address,
    Password,
    VerifyPassword,
    ReadData,
    ReadConfiguration,
    WriteConfiguration,
  };

  static constexpr u8 COMMAND_WRITE = UINT8_C(0x00);
  static constexpr u8 COMMAND_READ = UINT8_C(0x20);
  static constexpr u8 COMMAND_READ_CONFIGURATION_PASSWORD = UINT8_C(0x60);
  static constexpr u8 COMMAND_CONFIGURATION = UINT8_C(0x80);
  static constexpr u8 COMMAND_VERIFY_PASSWORD = UINT8_C(0xc0);

  static constexpr u8 CONFIG_BCR1 = 0;
  static constexpr u8 CONFIG_BCR2 = 1;
  static constexpr u8 CONFIG_CR = 2;
  static constexpr u8 CONFIG_RR = 3;
  static constexpr u8 CONFIG_RC = 4;

  static constexpr u8 BCR_Y = UINT8_C(0x04);
  static constexpr u8 BCR_Z = UINT8_C(0x02);
  static constexpr u8 BCR_T = UINT8_C(0x01);

  static constexpr u8 CR_RETRY_COUNTER_ENABLE = UINT8_C(0x04);
  static constexpr u8 CR_RETRY_COUNTER_RESET = UINT8_C(0x08);
  static constexpr u8 CR_UNAUTHORIZED_ACCESS_MASK = UINT8_C(0xc0);

  static constexpr u8 CONFIG_READ_REGISTERS = UINT8_C(0x60);

  [[nodiscard]] u8 CommandGroup() const { return static_cast<u8>(m_command & UINT8_C(0xe0)); }

  [[nodiscard]] const std::array<u8, 8>& SelectedPassword() const
  {
    switch (CommandGroup())
    {
      case COMMAND_WRITE:
        return m_write_password;
      case COMMAND_READ:
        return m_read_password;
      case COMMAND_CONFIGURATION:
        if (m_address == UINT8_C(0x00))
          return m_write_password;
        if (m_address == UINT8_C(0x10))
          return m_read_password;
        return m_configuration_password;
      default:
        return m_configuration_password;
    }
  }

  [[nodiscard]] u16 DataOffset(u8 running_byte) const
  {
    const u16 block = static_cast<u16>((static_cast<u16>(m_command & UINT8_C(1)) << 8) | m_address);
    return static_cast<u16>((block & UINT16_C(0x0180)) |
                            ((block + static_cast<u16>(running_byte)) & UINT16_C(0x007f)));
  }

  void Trace(std::string_view message) const
  {
    if (s_security_trace_count < SECURITY_TRACE_LIMIT)
      WARNING_LOG("[S573SEC] #{} {}", s_security_trace_count, message);
    s_security_trace_count++;
  }

  void SetCS(bool state)
  {
    if (!m_present)
    {
      m_cs = state;
      return;
    }

    if (m_cs && !state)
    {
      m_state = State::Stop;
      m_device_sda = false;
      Trace("CS asserted");
    }
    else if (!m_cs && state)
    {
      m_state = State::Stop;
      m_device_sda = false;
      Trace("CS released");
    }

    m_cs = state;
  }

  void SetRST(bool state)
  {
    if (m_present && !m_rst && state && !m_cs)
    {
      m_state = State::ResponseToReset;
      m_bit_index = 0;
      m_byte_index = 0;
      m_device_sda = false;
      Trace("RST rising -> response-to-reset");
    }
    m_rst = state;
  }

  void SetHostSDA(bool state)
  {
    if (m_present && !m_cs && m_scl)
    {
      if (!m_host_sda && state)
      {
        m_state = State::Stop;
        m_device_sda = false;
        Trace("STOP");
      }
      else if (m_host_sda && !state)
      {
        if (m_state == State::Stop)
          m_state = State::Command;
        else if (m_state == State::ReadData)
          m_state = State::Address;

        m_bit_index = 0;
        m_byte_index = 0;
        m_shift = 0;
        m_device_sda = false;
        Trace("START");
      }
    }

    m_host_sda = state;
  }

  void SetSCL(bool state)
  {
    if (m_present && !m_cs)
    {
      const bool rising = !m_scl && state;
      const bool falling = m_scl && !state;

      if (m_state == State::ResponseToReset && falling)
      {
        const u8 byte = m_response_to_reset[m_byte_index & UINT8_C(3)];
        m_device_sda = ((byte >> m_bit_index) & UINT8_C(1)) != 0;
        m_bit_index++;
        if (m_bit_index == 8)
        {
          Trace(fmt::format("RTR byte[{}] = 0x{:02X}", m_byte_index & UINT8_C(3), byte));
          m_bit_index = 0;
          m_byte_index = static_cast<u8>((m_byte_index + 1) & UINT8_C(3));
        }
      }
      else if (rising)
      {
        if (m_state == State::Command || m_state == State::Address || m_state == State::Password ||
            m_state == State::VerifyPassword || m_state == State::WriteConfiguration)
        {
          ClockInputBit();
        }
        else if (m_state == State::ReadData || m_state == State::ReadConfiguration)
        {
          ClockOutputBit();
        }
      }
    }

    m_scl = state;
  }

  void ClockInputBit()
  {
    if (m_bit_index < 8)
    {
      m_shift = static_cast<u8>((m_shift << 1) | (m_host_sda ? UINT8_C(1) : UINT8_C(0)));
      m_bit_index++;
      return;
    }

    // Ninth clock is the device ACK phase for the byte just shifted in.
    m_device_sda = false;
    const u8 value = m_shift;
    m_bit_index = 0;
    m_shift = 0;
    ProcessInputByte(value);
  }

  void ClockOutputBit()
  {
    if (m_bit_index < 8)
    {
      if (m_bit_index == 0)
      {
        if (m_state == State::ReadData)
        {
          const u16 offset = DataOffset(m_byte_index);
          m_shift = m_data[offset];
          Trace(fmt::format("READ data[0x{:03X}] -> 0x{:02X}", offset, m_shift));
        }
        else
        {
          const u8 offset = static_cast<u8>(m_byte_index & UINT8_C(7));
          m_shift = m_configuration_registers[offset];
          Trace(fmt::format("READ config[{}] -> 0x{:02X}", offset, m_shift));
        }
      }

      m_device_sda = (m_shift & UINT8_C(0x80)) != 0;
      m_shift = static_cast<u8>(m_shift << 1);
      m_bit_index++;
      return;
    }

    // Ninth clock carries the host ACK/NAK after a device-to-host byte.
    m_bit_index = 0;
    m_device_sda = false;
    if (!m_host_sda)
      m_byte_index++;
  }

  void ProcessInputByte(u8 value)
  {
    switch (m_state)
    {
      case State::Command:
        m_command = value;
        m_state = State::Address;
        Trace(fmt::format("COMMAND 0x{:02X}", value));
        break;

      case State::Address:
        m_address = value;
        Trace(fmt::format("ADDRESS 0x{:02X}", value));
        BeginAccess();
        break;

      case State::Password:
      {
        if (m_byte_index < m_password_temp.size())
          m_password_temp[m_byte_index] = value;
        m_byte_index++;

        if (m_byte_index == m_password_temp.size())
        {
          const auto& expected = SelectedPassword();
          m_password_ok = std::equal(m_password_temp.begin(), m_password_temp.end(), expected.begin());
          if (!m_password_ok && (m_configuration_registers[CONFIG_CR] & CR_RETRY_COUNTER_ENABLE) != 0)
            m_configuration_registers[CONFIG_RC]++;
          m_state = State::VerifyPassword;
          m_byte_index = 0;
          Trace(fmt::format("PASSWORD received -> {}", m_password_ok ? "MATCH" : "MISMATCH"));
        }
        break;
      }

      case State::VerifyPassword:
        if (value == COMMAND_VERIFY_PASSWORD && m_password_ok)
        {
          Trace("VERIFY 0xC0 -> ACCEPT");
          PasswordAccepted();
        }
        else
        {
          m_device_sda = true;
          Trace(fmt::format("VERIFY 0x{:02X} -> REJECT", value));
        }
        break;

      case State::WriteConfiguration:
      {
        const u8 offset = static_cast<u8>(m_byte_index & UINT8_C(7));
        m_configuration_registers[offset] = value;
        Trace(fmt::format("WRITE config[{}] <- 0x{:02X}", offset, value));
        m_byte_index = static_cast<u8>((m_byte_index + 1) & UINT8_C(7));
        break;
      }

      default:
        break;
    }
  }

  void Reject(std::string_view reason)
  {
    m_state = State::Stop;
    m_device_sda = true;
    Trace(fmt::format("REJECT {}", reason));
  }

  void BeginAccess()
  {
    const bool retry_enabled = (m_configuration_registers[CONFIG_CR] & CR_RETRY_COUNTER_ENABLE) != 0;
    const bool retry_exhausted =
      retry_enabled && (m_configuration_registers[CONFIG_RR] == m_configuration_registers[CONFIG_RC]);

    if (retry_exhausted)
    {
      const u8 unauthorized =
        static_cast<u8>(m_configuration_registers[CONFIG_CR] & CR_UNAUTHORIZED_ACCESS_MASK);
      if (unauthorized == UINT8_C(0x80))
      {
        Reject("retry lockout");
        return;
      }
      if (CommandGroup() != COMMAND_CONFIGURATION)
      {
        Reject("configuration-only retry lockout");
        return;
      }
    }

    if (CommandGroup() == COMMAND_CONFIGURATION)
    {
      m_state = State::Password;
      m_byte_index = 0;
      m_password_temp.fill(0);
      Trace(fmt::format("CONFIG access subcommand=0x{:02X} -> password", m_address));
      return;
    }

    if (CommandGroup() == COMMAND_READ_CONFIGURATION_PASSWORD)
    {
      m_state = State::Password;
      m_byte_index = 0;
      m_password_temp.fill(0);
      Trace("READ access -> configuration password");
      return;
    }

    if (CommandGroup() != COMMAND_READ)
    {
      Reject("unsupported write-side command");
      return;
    }

    u8 block_control = m_configuration_registers[(m_command & UINT8_C(1)) ? CONFIG_BCR2 : CONFIG_BCR1];
    if ((m_address & UINT8_C(0x80)) != 0)
      block_control = static_cast<u8>(block_control >> 4);

    if ((block_control & (BCR_Z | BCR_T)) == (BCR_Z | BCR_T))
    {
      Reject("read disabled by block control");
      return;
    }

    if ((block_control & BCR_Y) == 0)
    {
      m_state = State::ReadData;
      m_byte_index = 0;
      Trace("READ access -> no password required");
      return;
    }

    m_state = State::Password;
    m_byte_index = 0;
    m_password_temp.fill(0);
    Trace("READ access -> password");
  }

  void PasswordAccepted()
  {
    if ((m_configuration_registers[CONFIG_CR] & CR_RETRY_COUNTER_RESET) != 0)
      m_configuration_registers[CONFIG_RC] = 0;

    if (CommandGroup() == COMMAND_READ || CommandGroup() == COMMAND_READ_CONFIGURATION_PASSWORD)
    {
      m_state = State::ReadData;
      m_byte_index = 0;
      return;
    }

    if (CommandGroup() == COMMAND_CONFIGURATION && m_address == CONFIG_READ_REGISTERS)
    {
      m_state = State::ReadConfiguration;
      m_byte_index = 0;
      return;
    }

    if (CommandGroup() == COMMAND_CONFIGURATION && m_address == UINT8_C(0x50))
    {
      m_state = State::WriteConfiguration;
      m_byte_index = 0;
      Trace("CONFIG program registers -> write phase");
      return;
    }

    Reject("unsupported configuration write operation");
  }

  bool m_present = false;
  u16 m_latch = 0;
  bool m_cs = false;
  bool m_rst = false;
  bool m_scl = false;
  bool m_host_sda = false;
  bool m_device_sda = false;
  State m_state = State::Stop;
  u8 m_shift = 0;
  u8 m_bit_index = 0;
  u8 m_byte_index = 0;
  u8 m_command = 0;
  u8 m_address = 0;
  bool m_password_ok = false;

  std::array<u8, 8> m_write_password{};
  std::array<u8, 8> m_read_password{};
  std::array<u8, 8> m_configuration_password{};
  std::array<u8, 8> m_configuration_registers{};
  std::array<u8, 8> m_password_temp{};
  std::array<u8, 4> m_response_to_reset{};
  std::array<u8, 512> m_data{};
};

struct RuntimeState
{
  RuntimeState()
  {
    flush_event =
      std::make_unique<TimingEvent>("System 573 Storage Flush", 1, 1, &RuntimeState::FlushEventCallback, this);
  }

  ~RuntimeState()
  {
    if (flush_event)
      flush_event->Deactivate();
  }

  static void FlushEventCallback(void* param, TickCount, TickCount)
  {
    RuntimeState* const state = static_cast<RuntimeState*>(param);
    state->flush_pending = false;
    state->FlushStorage();
    state->flush_event->Schedule(ATAPI_IDLE_EVENT_DELAY);
  }

  [[nodiscard]] bool IsStorageDirty() const
  {
    return internal_flash.IsDirty() || timekeeper.IsDirty() || (pccard[0].has_value() && pccard[0]->IsDirty()) ||
           (pccard[1].has_value() && pccard[1]->IsDirty());
  }

  // Writable storage is written back shortly after the last change rather than on every access.
  void NotifyStorageWrite()
  {
    if (flush_pending || !IsStorageDirty())
      return;

    flush_pending = true;
    flush_event->SetIntervalAndSchedule(STORAGE_FLUSH_DELAY);
  }

  void FlushStorage()
  {
    Error error;
    const auto save = [&](FlashMemory& flash, const std::string& path) {
      if (!flash.IsDirty())
        return;

      if (SavePersistentImage(path, flash.GetData(), &error))
        flash.ClearDirty();
      else
        ERROR_LOG("Failed to save System 573 storage '{}': {}", path, error.GetDescription());
    };

    save(internal_flash, flash_path);
    for (u32 slot = 0; slot < pccard.size(); slot++)
    {
      if (pccard[slot].has_value())
        save(*pccard[slot], pccard_paths[slot]);
    }

    if (timekeeper.IsDirty())
    {
      if (SavePersistentImage(timekeeper_path, timekeeper.Serialize(), &error))
        timekeeper.ClearDirty();
      else
        ERROR_LOG("Failed to save System 573 storage '{}': {}", timekeeper_path, error.GetDescription());
    }
  }

  BaseIOASIC base_io;
  ATAPIState atapi;
  X76F041Security security;
  M48T58 timekeeper;
  FlashMemory internal_flash;
  std::array<std::optional<FlashMemory>, PCCARD_SLOT_COUNT> pccard;
  std::string flash_path;
  std::string timekeeper_path;
  std::array<std::string, PCCARD_SLOT_COUNT> pccard_paths;
  std::unique_ptr<TimingEvent> flush_event;
  bool flush_pending = false;
  LoadedStorage storage;
  SetPeripherals peripherals;
  u16 bank_control = 0;
};

std::optional<RuntimeState> s_runtime;
u32 s_atapi_trace_count = 0;
u32 s_storage_trace_count = 0;
u32 s_timekeeper_trace_count = 0;

[[nodiscard]] bool IsValidBusWidth(u32 width)
{
  return width == 1 || width == 2 || width == 4;
}

const Arcade::Database::ROMDefinition* FindFirmwareROM(const Arcade::Database::FirmwareDefinition& firmware,
                                                        std::string_view region, std::string_view bios_variant)
{
  for (const Arcade::Database::ROMDefinition& rom : firmware.roms)
  {
    if (rom.region != region)
      continue;
    if (!bios_variant.empty() && !StringUtil::EqualNoCase(rom.bios_variant, bios_variant))
      continue;
    return &rom;
  }

  return nullptr;
}

bool LoadROMMember(const char* archive_path, const Arcade::Database::ROMDefinition& rom, std::vector<u8>* data,
                   Error* error)
{
  unzFile zf = MinizipHelpers::OpenUnzFile(archive_path);
  if (!zf)
  {
    Error::SetStringFmt(error, "Failed to open Konami System 573 firmware archive '{}'.", archive_path);
    return false;
  }

  if (unzGoToFirstFile(zf) != UNZ_OK)
  {
    unzClose(zf);
    Error::SetStringFmt(error, "Konami System 573 firmware archive '{}' is empty or unreadable.", archive_path);
    return false;
  }

  for (;;)
  {
    unz_file_info64 file_info = {};
    char member_name[512] = {};
    if (unzGetCurrentFileInfo64(zf, &file_info, member_name, sizeof(member_name), nullptr, 0, nullptr, 0) != UNZ_OK)
    {
      unzClose(zf);
      Error::SetStringFmt(error, "Failed reading file information from Konami System 573 firmware archive '{}'.",
                          archive_path);
      return false;
    }

    member_name[sizeof(member_name) - 1] = '\0';
    if (StringUtil::EqualNoCase(member_name, rom.name))
    {
      if (file_info.uncompressed_size != rom.size)
      {
        unzClose(zf);
        Error::SetStringFmt(error, "Konami System 573 firmware ROM '{}' has size {}, expected {} bytes.", rom.name,
                            file_info.uncompressed_size, rom.size);
        return false;
      }
      if (rom.has_crc32 && static_cast<u32>(file_info.crc) != rom.crc32)
      {
        unzClose(zf);
        Error::SetStringFmt(error, "Konami System 573 firmware ROM '{}' has CRC32 {:08x}, expected {:08x}.", rom.name,
                            static_cast<u32>(file_info.crc), rom.crc32);
        return false;
      }
      if (unzOpenCurrentFile(zf) != UNZ_OK)
      {
        unzClose(zf);
        Error::SetStringFmt(error, "Failed to decompress Konami System 573 firmware ROM '{}' from '{}'.", rom.name,
                            archive_path);
        return false;
      }

      data->resize(rom.size);
      size_t read_offset = 0;
      while (read_offset < data->size())
      {
        const int bytes_read = unzReadCurrentFile(zf, data->data() + read_offset,
                                                  static_cast<unsigned>(data->size() - read_offset));
        if (bytes_read <= 0)
        {
          unzCloseCurrentFile(zf);
          unzClose(zf);
          Error::SetStringFmt(error, "Failed reading Konami System 573 firmware ROM '{}' from '{}'.", rom.name,
                              archive_path);
          return false;
        }
        read_offset += static_cast<size_t>(bytes_read);
      }

      const int close_result = unzCloseCurrentFile(zf);
      unzClose(zf);
      if (close_result != UNZ_OK)
      {
        Error::SetStringFmt(error, "CRC validation failed for Konami System 573 firmware ROM '{}' in '{}'.", rom.name,
                            archive_path);
        return false;
      }

      if (!rom.sha1.empty())
      {
        auto digest = SHA1Digest::GetDigest(std::span<const u8>(data->data(), data->size()));
        const std::string digest_string = SHA1Digest::DigestToString(digest);
        if (!StringUtil::EqualNoCase(digest_string, rom.sha1))
        {
          Error::SetStringFmt(error, "Konami System 573 firmware ROM '{}' has SHA-1 {}, expected {}.", rom.name,
                              digest_string, rom.sha1);
          return false;
        }
      }

      return true;
    }

    const int next_result = unzGoToNextFile(zf);
    if (next_result == UNZ_END_OF_LIST_OF_FILE)
      break;
    if (next_result != UNZ_OK)
    {
      unzClose(zf);
      Error::SetStringFmt(error, "Failed while reading Konami System 573 firmware archive '{}'.", archive_path);
      return false;
    }
  }

  unzClose(zf);
  Error::SetStringFmt(error, "Konami System 573 firmware archive '{}' does not contain required ROM '{}'.",
                      archive_path, rom.name);
  return false;
}

enum class StorageDevice : u8
{
  InternalFlash,
  PCCard1,
  PCCard2,
};

struct StorageROMTarget
{
  StorageDevice device;
  u32 capacity_mb;
  u8 bank;
  bool upper;
};

[[nodiscard]] std::optional<StorageROMTarget> DecodeStorageROMRegion(std::string_view region)
{
  static constexpr std::array<std::string_view, 4> INTERNAL_LOWER = {
    "29f016a.31m", "29f016a.31l", "29f016a.31j", "29f016a.31h"};
  static constexpr std::array<std::string_view, 4> INTERNAL_UPPER = {
    "29f016a.27m", "29f016a.27l", "29f016a.27j", "29f016a.27h"};

  for (u8 bank = 0; bank < 4; bank++)
  {
    if (region == INTERNAL_LOWER[bank])
      return StorageROMTarget{StorageDevice::InternalFlash, 16, bank, false};
    if (region == INTERNAL_UPPER[bank])
      return StorageROMTarget{StorageDevice::InternalFlash, 16, bank, true};
  }

  // PCMCIA flash card chips are named pccard<slot>:<capacity>mb:<bank><l|u>, with banks counted from 1.
  const std::vector<std::string_view> fields = StringUtil::SplitString(region, ':', false);
  if (fields.size() != 3 || (fields[0] != "pccard1" && fields[0] != "pccard2") || !fields[1].ends_with("mb") ||
      fields[2].size() != 2)
  {
    return std::nullopt;
  }

  const std::optional<u32> capacity_mb = StringUtil::FromChars<u32>(fields[1].substr(0, fields[1].size() - 2));
  const char bank_digit = fields[2][0];
  const char lane = fields[2][1];
  if (!capacity_mb.has_value() || (*capacity_mb != 16 && *capacity_mb != 32) || bank_digit < '1' ||
      static_cast<u32>(bank_digit - '0') > (*capacity_mb / 4) || (lane != 'l' && lane != 'u'))
  {
    return std::nullopt;
  }

  return StorageROMTarget{(fields[0] == "pccard1") ? StorageDevice::PCCard1 : StorageDevice::PCCard2, *capacity_mb,
                          static_cast<u8>(bank_digit - '1'), lane == 'u'};
}

[[nodiscard]] SecurityCassette* DecodeCassetteRegion(LoadedStorage& storage, std::string_view region, bool* serial)
{
  *serial = region.ends_with(":id");
  if (region == "cassette:game:eeprom" || region == "cassette:game:id")
    return &storage.game_cassette;
  if (region == "cassette:install:eeprom" || region == "cassette:install:id")
    return &storage.install_cassette;
  return nullptr;
}

[[nodiscard]] const std::string* FindGameProperty(const Arcade::Database::GameDefinition& game, std::string_view name)
{
  for (const Arcade::Database::Property& property : game.properties)
  {
    if (property.name == name)
      return &property.value;
  }
  return nullptr;
}

[[nodiscard]] std::optional<SecurityDeviceType> ParseSecurityDeviceType(std::string_view value)
{
  if (StringUtil::EqualNoCase(value, "none"))
    return SecurityDeviceType::None;
  if (StringUtil::EqualNoCase(value, "x76f041"))
    return SecurityDeviceType::X76F041;
  if (StringUtil::EqualNoCase(value, "x76f100"))
    return SecurityDeviceType::X76F100;
  if (StringUtil::EqualNoCase(value, "zs01"))
    return SecurityDeviceType::ZS01;
  return std::nullopt;
}

[[nodiscard]] const char* GetSecurityDeviceTypeName(SecurityDeviceType type)
{
  switch (type)
  {
    case SecurityDeviceType::X76F041:
      return "X76F041";
    case SecurityDeviceType::X76F100:
      return "X76F100";
    case SecurityDeviceType::ZS01:
      return "ZS01";
    default:
      return "none";
  }
}

[[nodiscard]] u32 GetSecurityImageSize(SecurityDeviceType type)
{
  switch (type)
  {
    case SecurityDeviceType::X76F041:
      return X76F041_IMAGE_SIZE;
    case SecurityDeviceType::X76F100:
      return X76F100_IMAGE_SIZE;
    case SecurityDeviceType::ZS01:
      return ZS01_IMAGE_SIZE;
    default:
      return 0;
  }
}

[[nodiscard]] std::optional<PCCardType> ParsePCCardType(std::string_view value)
{
  if (StringUtil::EqualNoCase(value, "none"))
    return PCCardType::None;
  if (StringUtil::EqualNoCase(value, "flash16"))
    return PCCardType::Flash16MB;
  if (StringUtil::EqualNoCase(value, "flash32"))
    return PCCardType::Flash32MB;
  if (StringUtil::EqualNoCase(value, "dual64"))
    return PCCardType::KonamiDual64MB;
  return std::nullopt;
}

[[nodiscard]] const char* GetPCCardTypeName(PCCardType type)
{
  switch (type)
  {
    case PCCardType::Flash16MB:
      return "flash16";
    case PCCardType::Flash32MB:
      return "flash32";
    case PCCardType::KonamiDual64MB:
      return "dual64";
    default:
      return "none";
  }
}

[[nodiscard]] u32 GetPCCardCapacityMB(PCCardType type)
{
  switch (type)
  {
    case PCCardType::Flash16MB:
      return 16;
    case PCCardType::Flash32MB:
      return 32;
    case PCCardType::KonamiDual64MB:
      return 64;
    default:
      return 0;
  }
}

bool ReadSecurityProperty(const Arcade::Database::GameDefinition& game, std::string_view name, bool required,
                          SecurityDeviceType* type, Error* error)
{
  const std::string* value = FindGameProperty(game, name);
  if (!value)
  {
    if (!required)
      return true;

    Error::SetStringFmt(error, "Konami System 573 set '{}' does not define the '{}' property.", game.id, name);
    return false;
  }

  const std::optional<SecurityDeviceType> parsed = ParseSecurityDeviceType(*value);
  if (!parsed.has_value())
  {
    Error::SetStringFmt(error, "Konami System 573 set '{}' has unknown {} '{}'.", game.id, name, *value);
    return false;
  }

  *type = *parsed;
  return true;
}

bool ReadPCCardProperty(const Arcade::Database::GameDefinition& game, std::string_view name, PCCardType* type,
                        Error* error)
{
  const std::string* value = FindGameProperty(game, name);
  if (!value)
    return true;

  const std::optional<PCCardType> parsed = ParsePCCardType(*value);
  if (!parsed.has_value())
  {
    Error::SetStringFmt(error, "Konami System 573 set '{}' has unknown {} '{}'.", game.id, name, *value);
    return false;
  }

  *type = *parsed;
  return true;
}

struct SubBoardDescriptor
{
  std::string_view token;
  SubBoard board;
  bool has_firmware;
};

// The token is also the firmware id of the board's archive in the system definition.
constexpr std::array<SubBoardDescriptor, 6> SUB_BOARDS = {{
  {"analog_io", SubBoard::AnalogIO, false},
  {"k573_dio", SubBoard::DigitalIO, true},
  {"k573_kara", SubBoard::Karaoke, true},
  {"k573_mcr", SubBoard::MemoryCardReader, true},
  {"k573_msu", SubBoard::MultiSessionUnit, true},
  {"k573_npu", SubBoard::NetworkUnit, true},
}};

[[nodiscard]] const SubBoardDescriptor* FindSubBoard(std::string_view token)
{
  for (const SubBoardDescriptor& descriptor : SUB_BOARDS)
  {
    if (descriptor.token == token)
      return &descriptor;
  }
  return nullptr;
}

[[nodiscard]] std::string FindSubBoardArchive(std::string_view archive_path, std::string_view bios_directory,
                                              std::string_view archive_name)
{
  const std::string beside_set = Path::Combine(Path::GetDirectory(archive_path), archive_name);
  if (FileSystem::FileExists(beside_set.c_str()))
    return beside_set;

  const std::string in_bios_directory = Path::Combine(bios_directory, archive_name);
  if (FileSystem::FileExists(in_bios_directory.c_str()))
    return in_bios_directory;

  return {};
}

bool LoadGameROMMember(const char* archive_path, const Arcade::Database::ROMDefinition& rom, std::vector<u8>* data,
                       Error* error)
{
  unzFile zf = MinizipHelpers::OpenUnzFile(archive_path);
  if (!zf)
  {
    Error::SetStringFmt(error, "Failed to open Konami System 573 set archive '{}'.", archive_path);
    return false;
  }

  if (unzGoToFirstFile(zf) != UNZ_OK)
  {
    unzClose(zf);
    Error::SetStringFmt(error, "Konami System 573 set archive '{}' is empty or unreadable.", archive_path);
    return false;
  }

  for (;;)
  {
    unz_file_info64 file_info = {};
    char member_name[512] = {};
    if (unzGetCurrentFileInfo64(zf, &file_info, member_name, sizeof(member_name), nullptr, 0, nullptr, 0) != UNZ_OK)
    {
      unzClose(zf);
      Error::SetStringFmt(error, "Failed reading file information from Konami System 573 set archive '{}'.",
                          archive_path);
      return false;
    }

    member_name[sizeof(member_name) - 1] = '\0';
    if (StringUtil::EqualNoCase(member_name, rom.name))
    {
      if (file_info.uncompressed_size != rom.size)
      {
        unzClose(zf);
        Error::SetStringFmt(error, "Konami System 573 ROM '{}' has size {}, expected {} bytes.", rom.name,
                            file_info.uncompressed_size, rom.size);
        return false;
      }
      if (rom.has_crc32 && static_cast<u32>(file_info.crc) != rom.crc32)
      {
        unzClose(zf);
        Error::SetStringFmt(error, "Konami System 573 ROM '{}' has CRC32 {:08x}, expected {:08x}.", rom.name,
                            static_cast<u32>(file_info.crc), rom.crc32);
        return false;
      }
      if (unzOpenCurrentFile(zf) != UNZ_OK)
      {
        unzClose(zf);
        Error::SetStringFmt(error, "Failed to decompress Konami System 573 ROM '{}' from '{}'.", rom.name,
                            archive_path);
        return false;
      }

      data->resize(rom.size);
      size_t read_offset = 0;
      while (read_offset < data->size())
      {
        const int bytes_read = unzReadCurrentFile(zf, data->data() + read_offset,
                                                  static_cast<unsigned>(data->size() - read_offset));
        if (bytes_read <= 0)
        {
          unzCloseCurrentFile(zf);
          unzClose(zf);
          Error::SetStringFmt(error, "Failed reading Konami System 573 ROM '{}' from '{}'.", rom.name, archive_path);
          return false;
        }
        read_offset += static_cast<size_t>(bytes_read);
      }

      const int close_result = unzCloseCurrentFile(zf);
      unzClose(zf);
      if (close_result != UNZ_OK)
      {
        Error::SetStringFmt(error, "CRC validation failed for Konami System 573 ROM '{}' in '{}'.", rom.name,
                            archive_path);
        return false;
      }

      if (!rom.sha1.empty())
      {
        auto digest = SHA1Digest::GetDigest(std::span<const u8>(data->data(), data->size()));
        const std::string digest_string = SHA1Digest::DigestToString(digest);
        if (!StringUtil::EqualNoCase(digest_string, rom.sha1))
        {
          Error::SetStringFmt(error, "Konami System 573 ROM '{}' has SHA-1 {}, expected {}.", rom.name,
                              digest_string, rom.sha1);
          return false;
        }
      }

      return true;
    }

    const int next_result = unzGoToNextFile(zf);
    if (next_result == UNZ_END_OF_LIST_OF_FILE)
      break;
    if (next_result != UNZ_OK)
    {
      unzClose(zf);
      Error::SetStringFmt(error, "Failed while reading Konami System 573 set archive '{}'.", archive_path);
      return false;
    }
  }

  unzClose(zf);
  Error::SetStringFmt(error, "Konami System 573 set archive '{}' does not contain required ROM '{}'.", archive_path,
                      rom.name);
  return false;
}

bool PlaceStorageROM(const Arcade::Database::ROMDefinition& rom, std::span<const u8> source,
                     std::span<u8> destination, Error* error)
{
  const auto place_range = [&](u32 source_offset, u32 length, u32 destination_offset, u32 group_size, u32 skip,
                               bool reverse) -> bool {
    const size_t source_start = static_cast<size_t>(source_offset);
    const size_t source_length = static_cast<size_t>(length);
    if (source_start > source.size() || source_length > (source.size() - source_start))
    {
      Error::SetStringFmt(error, "Konami System 573 ROM '{}' segment exceeds its source data.", rom.name);
      return false;
    }
    if (group_size == 0)
    {
      Error::SetStringFmt(error, "Konami System 573 ROM '{}' has an invalid group size of zero.", rom.name);
      return false;
    }

    const size_t group_length = static_cast<size_t>(group_size);
    const size_t stride = group_length + static_cast<size_t>(skip);
    size_t source_position = source_start;
    size_t destination_position = static_cast<size_t>(destination_offset);
    const size_t source_end = source_start + source_length;

    while (source_position < source_end)
    {
      const size_t bytes_this_group = std::min(group_length, source_end - source_position);
      if (destination_position > destination.size() || bytes_this_group > (destination.size() - destination_position))
      {
        Error::SetStringFmt(error, "Konami System 573 ROM '{}' exceeds storage region '{}'.", rom.name, rom.region);
        return false;
      }

      if (reverse)
      {
        for (size_t i = 0; i < bytes_this_group; i++)
          destination[destination_position + i] = source[source_position + (bytes_this_group - 1 - i)];
      }
      else
      {
        std::memcpy(destination.data() + destination_position, source.data() + source_position, bytes_this_group);
      }

      source_position += bytes_this_group;
      destination_position += stride;
    }

    return true;
  };

  if (!rom.segments.empty())
  {
    for (const Arcade::Database::ROMSegmentDefinition& segment : rom.segments)
    {
      if (segment.operation != "load" && segment.operation != "continue" && segment.operation != "reload")
      {
        Error::SetStringFmt(error, "Konami System 573 ROM '{}' uses unsupported segment operation '{}'.", rom.name,
                            segment.operation);
        return false;
      }

      if (!place_range(segment.source_offset, segment.length, segment.offset, segment.group_size, segment.skip,
                       segment.reverse))
      {
        return false;
      }
    }
    return true;
  }

  if (rom.group_size != 1 || rom.word_swap || rom.interleave == 0 || rom.interleave != (rom.group_size + rom.skip))
  {
    Error::SetStringFmt(error, "Konami System 573 ROM '{}' uses an unsupported storage load layout.", rom.name);
    return false;
  }

  return place_range(0, static_cast<u32>(source.size()), rom.offset, rom.group_size, rom.skip, false);
}

void InterleaveStorageChip(std::span<u8> storage, u8 bank, bool upper, std::span<const u8> chip)
{
  const size_t bank_base = static_cast<size_t>(bank) * FLASH_WINDOW_SIZE;
  const size_t lane = upper ? 1 : 0;
  for (size_t i = 0; i < chip.size(); i++)
    storage[bank_base + (i * 2) + lane] = chip[i];
}

[[nodiscard]] const char* GetStorageBankName(u8 bank)
{
  if (bank < 4)
    return "internal";
  if (bank >= 16 && bank < 32)
    return "pccard1";
  if (bank >= 32 && bank < 48)
    return "pccard2";
  return "absent";
}

// The bank register selects what appears in the 4 MiB flash window: internal flash banks 0-3, then
// PCMCIA slot 1 at banks 16-31 and slot 2 at banks 32-47. Card capacity is a power of two, so a
// smaller card repeats through its slot's bank range.
[[nodiscard]] FlashMemory* DecodeStorageBank(RuntimeState& runtime, u32* bank)
{
  const u32 selected = runtime.bank_control & UINT16_C(0x003f);
  if (selected < 4)
  {
    *bank = selected;
    return &runtime.internal_flash;
  }

  if (selected >= 16 && selected < 48)
  {
    const u32 slot = (selected - 16) / 16;
    std::optional<FlashMemory>& card = runtime.pccard[slot];
    if (!card.has_value())
      return nullptr;

    *bank = (selected & 15) & (card->GetBankCount() - 1);
    return &*card;
  }

  return nullptr;
}

[[nodiscard]] u32 ReadStorageWindow(u32 width, u32 window_offset)
{
  if (!s_runtime.has_value() || window_offset >= FLASH_WINDOW_SIZE || width > (FLASH_WINDOW_SIZE - window_offset))
    return UINT32_C(0xffffffff);

  u32 bank = 0;
  const FlashMemory* const memory = DecodeStorageBank(*s_runtime, &bank);
  const u32 value = memory ? memory->Read(bank, window_offset, width) : UINT32_C(0xffffffff) >> ((4 - width) * 8);

  if (s_storage_trace_count < STORAGE_TRACE_LIMIT)
  {
    const u8 selected = static_cast<u8>(s_runtime->bank_control & UINT16_C(0x003f));
    WARNING_LOG("[S573FLASH] #{} R addr=0x{:08X} bank=0x{:02X} source={} width={} -> 0x{:08X}",
                s_storage_trace_count, UINT32_C(0x1F000000) + window_offset, selected, GetStorageBankName(selected),
                width, value);
  }
  s_storage_trace_count++;
  return value;
}

bool WriteStorageWindow(u32 width, u32 window_offset, u32 value)
{
  if (!s_runtime.has_value() || window_offset >= FLASH_WINDOW_SIZE || width > (FLASH_WINDOW_SIZE - window_offset))
    return false;

  u32 bank = 0;
  FlashMemory* const memory = DecodeStorageBank(*s_runtime, &bank);
  if (memory)
  {
    memory->Write(bank, window_offset, width, value);
    s_runtime->NotifyStorageWrite();
  }

  if (s_storage_trace_count < STORAGE_TRACE_LIMIT)
  {
    const u8 selected = static_cast<u8>(s_runtime->bank_control & UINT16_C(0x003f));
    WARNING_LOG("[S573FLASH] #{} W addr=0x{:08X} bank=0x{:02X} source={} width={} value=0x{:08X} -> {}",
                s_storage_trace_count, UINT32_C(0x1F000000) + window_offset, selected, GetStorageBankName(selected),
                width, value, memory ? "FLASH" : "NO DEVICE");
  }
  s_storage_trace_count++;
  return memory != nullptr;
}

[[nodiscard]] u32 ReadBankControl(u32 width, u32 byte_offset)
{
  if (!s_runtime.has_value() || byte_offset >= 2 || width > (2 - byte_offset))
    return UINT32_C(0xffffffff);

  const u16 value = s_runtime->bank_control;
  if (width == 1)
    return static_cast<u32>((value >> (byte_offset * 8)) & UINT16_C(0x00ff));
  if (width == 2 && byte_offset == 0)
    return value;
  return UINT32_C(0xffffffff);
}

bool WriteBankControl(u32 width, u32 byte_offset, u32 value)
{
  if (!s_runtime.has_value() || byte_offset >= 2 || width > (2 - byte_offset))
    return false;

  u16 control = s_runtime->bank_control;
  if (width == 1)
  {
    const u32 shift = byte_offset * 8;
    control = static_cast<u16>((control & ~(UINT16_C(0x00ff) << shift)) |
                               ((value & UINT32_C(0x000000ff)) << shift));
  }
  else if (width == 2 && byte_offset == 0)
  {
    control = static_cast<u16>(value);
  }
  else
  {
    return false;
  }

  s_runtime->bank_control = control;
  if (s_storage_trace_count < STORAGE_TRACE_LIMIT)
  {
    const u8 bank = static_cast<u8>(control & UINT16_C(0x003f));
    WARNING_LOG("[S573FLASH] #{} BANK value=0x{:04X} bank=0x{:02X} source={}", s_storage_trace_count, control, bank,
                GetStorageBankName(bank));
  }
  s_storage_trace_count++;
  return true;
}

[[nodiscard]] u32 ReadTimekeeper(u32 width, u32 byte_offset)
{
  if (!s_runtime.has_value() || byte_offset >= TIMEKEEPER_WINDOW_SIZE ||
      width > (TIMEKEEPER_WINDOW_SIZE - byte_offset))
  {
    return UINT32_C(0xffffffff);
  }

  u32 value = 0;
  bool has_device_lane = false;
  for (u32 i = 0; i < width; i++)
  {
    const u32 physical_offset = byte_offset + i;
    u8 byte = UINT8_C(0xff);

    // The System 573 exposes the 8-bit M48T58 on byte lanes 0 and 2 of
    // the 32-bit EXP1 bus. Consecutive timekeeper bytes therefore appear
    // at consecutive even CPU addresses across the 0x4000-byte window.
    if ((physical_offset & 1) == 0)
    {
      byte = s_runtime->timekeeper.Read(physical_offset >> 1);
      has_device_lane = true;
    }

    value |= static_cast<u32>(byte) << (i * 8);
  }

  if (s_timekeeper_trace_count < TIMEKEEPER_TRACE_LIMIT)
  {
    WARNING_LOG("[S573TK] #{} R addr=0x{:08X} index=0x{:04X} width={} -> 0x{:08X}{}",
                s_timekeeper_trace_count, UINT32_C(0x1F000000) + TIMEKEEPER_OFFSET + byte_offset,
                byte_offset >> 1, width, value, has_device_lane ? "" : " OPEN_BUS");
  }
  s_timekeeper_trace_count++;
  return value;
}

bool WriteTimekeeper(u32 width, u32 byte_offset, u32 value)
{
  if (!s_runtime.has_value() || byte_offset >= TIMEKEEPER_WINDOW_SIZE ||
      width > (TIMEKEEPER_WINDOW_SIZE - byte_offset))
  {
    return false;
  }

  bool handled = false;
  for (u32 i = 0; i < width; i++)
  {
    const u32 physical_offset = byte_offset + i;
    if ((physical_offset & 1) != 0)
      continue;

    s_runtime->timekeeper.Write(physical_offset >> 1, static_cast<u8>((value >> (i * 8)) & UINT32_C(0xff)));
    handled = true;
  }

  if (handled)
    s_runtime->NotifyStorageWrite();

  if (s_timekeeper_trace_count < TIMEKEEPER_TRACE_LIMIT)
  {
    WARNING_LOG("[S573TK] #{} W addr=0x{:08X} index=0x{:04X} width={} value=0x{:08X} -> {}",
                s_timekeeper_trace_count, UINT32_C(0x1F000000) + TIMEKEEPER_OFFSET + byte_offset,
                byte_offset >> 1, width, value, handled ? "STORED" : "OPEN_BUS");
  }
  s_timekeeper_trace_count++;
  return handled;
}

[[nodiscard]] u32 ReadSecurityLatch(u32 width, u32 byte_offset)
{
  if (!s_runtime.has_value() || byte_offset >= 2 || width > (2 - byte_offset))
    return UINT32_C(0xffffffff);

  const u16 latch = s_runtime->security.GetLatch();
  if (width == 1)
    return static_cast<u32>((latch >> (byte_offset * 8)) & UINT16_C(0x00ff));
  if (width == 2 && byte_offset == 0)
    return latch;
  return UINT32_C(0xffffffff);
}

bool WriteSecurityLatch(u32 width, u32 byte_offset, u32 value)
{
  if (!s_runtime.has_value() || byte_offset >= 2 || width > (2 - byte_offset))
    return false;

  u16 latch = s_runtime->security.GetLatch();
  if (width == 1)
  {
    const u32 shift = byte_offset * 8;
    latch = static_cast<u16>((latch & ~(UINT16_C(0x00ff) << shift)) |
                             ((value & UINT32_C(0x000000ff)) << shift));
  }
  else if (width == 2 && byte_offset == 0)
  {
    latch = static_cast<u16>(value);
  }
  else
  {
    return false;
  }

  if (s_security_latch_trace_count < SECURITY_LATCH_TRACE_LIMIT)
  {
    WARNING_LOG("[S573SEC-LATCH] #{} value=0x{:04X} sda={} scl={} cs={} rst={}", s_security_latch_trace_count, latch,
                (latch & UINT16_C(0x0001)) != 0, (latch & UINT16_C(0x0002)) != 0,
                (latch & UINT16_C(0x0004)) != 0, (latch & UINT16_C(0x0008)) != 0);
  }
  s_security_latch_trace_count++;

  s_runtime->security.WriteLatch(latch);
  return true;
}

[[nodiscard]] u32 ReadBaseIO(u32 width, u32 byte_offset)
{
  if (!s_runtime.has_value() || !IsValidBusWidth(width) || byte_offset >= BASE_IO_SIZE ||
      width > (BASE_IO_SIZE - byte_offset))
  {
    return UINT32_C(0xFFFFFFFF);
  }

  const BaseIOASIC& io = s_runtime->base_io;
  const auto read_register = [&](u32 register_offset) -> u16 {
    u16 value = io.ReadRegister16(register_offset);
    if (register_offset == 0x06)
    {
      value = static_cast<u16>(value & ~BASE_IO_MISC_SECURITY_SDA);
      if (s_runtime->security.ReadSDA())
        value = static_cast<u16>(value | BASE_IO_MISC_SECURITY_SDA);
    }
    return value;
  };

  if (width == 1)
  {
    const u32 aligned_offset = byte_offset & ~UINT32_C(1);
    const u16 value = read_register(aligned_offset);
    return static_cast<u32>((value >> ((byte_offset & 1) * 8)) & 0xff);
  }

  if ((byte_offset & 1) != 0)
    return UINT32_C(0xFFFFFFFF);

  if (width == 2)
    return read_register(byte_offset);

  if ((byte_offset & 3) != 0)
    return UINT32_C(0xFFFFFFFF);

  const u32 low = read_register(byte_offset);
  const u32 high = read_register(byte_offset + 2);
  return low | (high << 16);
}

bool WriteBaseIO(u32 width, u32 byte_offset, u32 value)
{
  if (!s_runtime.has_value() || !IsValidBusWidth(width) || byte_offset >= BASE_IO_SIZE ||
      width > (BASE_IO_SIZE - byte_offset))
  {
    return false;
  }

  BaseIOASIC& io = s_runtime->base_io;

  if (width == 1)
  {
    if (byte_offset > 1)
      return false;

    u16 control = io.GetControl();
    const u32 shift = byte_offset * 8;
    control = static_cast<u16>((control & ~(UINT16_C(0xff) << shift)) |
                               ((value & UINT32_C(0xff)) << shift));
    return io.WriteRegister16(0, control);
  }

  if ((byte_offset & 1) != 0)
    return false;

  if (width == 2)
    return io.WriteRegister16(byte_offset, static_cast<u16>(value));

  if ((byte_offset & 3) != 0 || byte_offset != 0)
    return false;

  // OUT0's verified control signals all live in the low 16 bits. Consume a
  // naturally aligned 32-bit write while applying only that verified halfword.
  return io.WriteRegister16(0, static_cast<u16>(value));
}

[[nodiscard]] const char* GetSubBoardToken(SubBoard board)
{
  for (const SubBoardDescriptor& descriptor : SUB_BOARDS)
  {
    if (descriptor.board == board)
      return descriptor.token.data();
  }
  return "unknown";
}

} // namespace

static_assert(DecodeEXP1Offset(0x000000) == EXP1Target::Flash);
static_assert(DecodeEXP1Offset(0x3fffff) == EXP1Target::Flash);
static_assert(DecodeEXP1Offset(0x400000) == EXP1Target::BaseIO);
static_assert(DecodeEXP1Offset(0x480000) == EXP1Target::ATAPICommand);
static_assert(DecodeEXP1Offset(0x4c0000) == EXP1Target::ATAPIControl);
static_assert(DecodeEXP1Offset(0x500000) == EXP1Target::BankControl);
static_assert(DecodeEXP1Offset(0x520000) == EXP1Target::JVSReadyClear);
static_assert(DecodeEXP1Offset(0x560000) == EXP1Target::ATAPIReset);
static_assert(DecodeEXP1Offset(0x5c0000) == EXP1Target::Watchdog);
static_assert(DecodeEXP1Offset(0x600000) == EXP1Target::DigitalOutput);
static_assert(DecodeEXP1Offset(0x620000) == EXP1Target::Timekeeper);
static_assert(DecodeEXP1Offset(0x640000) == EXP1Target::Expansion);
static_assert(DecodeEXP1Offset(0x680000) == EXP1Target::JVSData);
static_assert(DecodeEXP1Offset(0x6a0000) == EXP1Target::SecurityLatch);
static_assert(DecodeEXP1Offset(0x700000) == EXP1Target::Unmapped);
static_assert(DecodeEXP1Offset(EXP1_WINDOW_SIZE) == EXP1Target::Unmapped);

void BaseIOASIC::Reset()
{
  m_control = 0;
  m_inputs = {};
  m_h8_response_index = 0;
}

u16 BaseIOASIC::ReadRegister16(u32 byte_offset) const
{
  switch (byte_offset)
  {
    case 0x04:
      return static_cast<u16>((m_inputs.status & ~UINT16_C(0x00f0)) |
                              ((m_h8_response[m_h8_response_index] & UINT8_C(0x0f)) << 4));

    case 0x06:
      return m_inputs.misc;

    case 0x08:
      return m_inputs.jamma;

    case 0x0c:
      return m_inputs.extra_player1;

    case 0x0e:
      return m_inputs.extra_player2;

    default:
      return 0;
  }
}

bool BaseIOASIC::WriteRegister16(u32 byte_offset, u16 value)
{
  if (byte_offset != 0x00)
    return false;

  const bool old_h8_clock = GetH8Clock();
  const bool new_h8_clock = (value & CONTROL_H8_CLK) != 0;
  if (!old_h8_clock && new_h8_clock && (m_h8_response_index + 1) < m_h8_response.size())
    m_h8_response_index++;

  m_control = value;
  return true;
}

std::optional<BIOS::Image> LoadFirmwareBIOS(const char* firmware_archive_path,
                                            const Arcade::Database::FirmwareDefinition& firmware,
                                            std::string_view bios_variant, Error* error)
{
  const Arcade::Database::ROMDefinition* bios_rom = FindFirmwareROM(firmware, "maincpu:rom", bios_variant);
  if (!bios_rom || bios_rom->size != BIOS::BIOS_SIZE)
  {
    Error::SetStringFmt(error, "Konami System 573 firmware '{}' has no valid '{}' 512 KiB BIOS definition.",
                        firmware.id, bios_variant);
    return std::nullopt;
  }

  std::vector<u8> data;
  if (!LoadROMMember(firmware_archive_path, *bios_rom, &data, error))
    return std::nullopt;

  BIOS::Image image{};
  image.info = nullptr;
  image.data.resize(BIOS::BIOS_SIZE);
  std::memcpy(image.data.data(), data.data(), BIOS::BIOS_SIZE);
  image.hash = MD5Digest::HashData(image.data);

  INFO_LOG("Loaded validated System 573 BIOS archive='{}' member='{}' variant='{}'.", firmware_archive_path,
           bios_rom->name, bios_variant);
  return image;
}

std::optional<H8Response> LoadH8Response(const char* firmware_archive_path,
                                         const Arcade::Database::FirmwareDefinition& firmware,
                                         std::string_view bios_variant, Error* error)
{
  const Arcade::Database::ROMDefinition* h8_rom = FindFirmwareROM(firmware, "h8_response", bios_variant);
  if (!h8_rom || h8_rom->size != H8_RESPONSE_SIZE)
  {
    Error::SetStringFmt(error, "Konami System 573 firmware '{}' has no valid '{}' 64-byte H8 response definition.",
                        firmware.id, bios_variant);
    return std::nullopt;
  }

  std::vector<u8> data;
  if (!LoadROMMember(firmware_archive_path, *h8_rom, &data, error))
    return std::nullopt;

  H8Response response{};
  std::memcpy(response.data(), data.data(), response.size());

  INFO_LOG("Loaded validated System 573 H8 response archive='{}' member='{}' variant='{}'.", firmware_archive_path,
           h8_rom->name, bios_variant);
  return response;
}

std::optional<LoadedStorage> LoadStorageContent(const char* archive_path,
                                                const Arcade::Database::GameDefinition& game, Error* error)
{
  LoadedStorage storage;
  std::array<u8, 4> internal_lane_mask{};
  std::array<std::array<u8, PCCARD_MAX_BANKS>, PCCARD_SLOT_COUNT> pccard_lane_mask{};
  std::array<u32, PCCARD_SLOT_COUNT> pccard_image_capacity_mb{};
  u32 recognized_rom_count = 0;

  if (!ReadSecurityProperty(game, "gameCassette", true, &storage.game_cassette.type, error) ||
      !ReadSecurityProperty(game, "installCassette", false, &storage.install_cassette.type, error) ||
      !ReadPCCardProperty(game, "pcCard1", &storage.pccard1_type, error) ||
      !ReadPCCardProperty(game, "pcCard2", &storage.pccard2_type, error))
  {
    return std::nullopt;
  }

  for (const Arcade::Database::ROMDefinition& rom : game.roms)
  {
    const std::string_view region = rom.region;

    // These entries select the BIOS and H8 response, which are loaded from the system archive.
    if (region == "maincpu:rom" || region == "h8_response")
      continue;

    bool is_serial = false;
    if (SecurityCassette* cassette = DecodeCassetteRegion(storage, region, &is_serial))
    {
      if (is_serial ? (rom.size != DS2401_SERIAL_SIZE || cassette->serial.has_value()) : !cassette->image.empty())
      {
        Error::SetStringFmt(error, "Konami System 573 set '{}' region '{}' is invalid or defined more than once.",
                            game.id, region);
        return std::nullopt;
      }

      std::vector<u8> data;
      if (!LoadGameROMMember(archive_path, rom, &data, error))
        return std::nullopt;

      if (is_serial)
      {
        DS2401Serial serial;
        std::copy_n(data.begin(), serial.size(), serial.begin());
        cassette->serial = serial;
      }
      else
      {
        cassette->image = std::move(data);
      }
      continue;
    }

    if (region == "ds2401_id" || region == "m48t58")
    {
      const bool is_timekeeper = (region == "m48t58");
      const u32 expected_size = is_timekeeper ? M48T58_DATA_SIZE : DS2401_SERIAL_SIZE;
      if (rom.size != expected_size || (is_timekeeper ? !storage.timekeeper_image.empty() :
                                                        storage.digital_board_id.has_value()))
      {
        Error::SetStringFmt(error, "Konami System 573 set '{}' region '{}' is invalid or defined more than once.",
                            game.id, region);
        return std::nullopt;
      }

      std::vector<u8> data;
      if (!LoadGameROMMember(archive_path, rom, &data, error))
        return std::nullopt;

      if (is_timekeeper)
      {
        storage.timekeeper_image = std::move(data);
      }
      else
      {
        DS2401Serial serial;
        std::copy_n(data.begin(), serial.size(), serial.begin());
        storage.digital_board_id = serial;
      }
      continue;
    }

    const std::optional<StorageROMTarget> target = DecodeStorageROMRegion(region);
    if (!target.has_value())
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' ROM '{}' uses unrecognised storage region '{}'.",
                          game.id, rom.name, region);
      return std::nullopt;
    }

    if (rom.size != STORAGE_CHIP_SIZE)
    {
      Error::SetStringFmt(error, "Konami System 573 storage ROM '{}' has size {}, expected {} bytes.", rom.name,
                          rom.size, STORAGE_CHIP_SIZE);
      return std::nullopt;
    }

    std::vector<u8> source;
    if (!LoadGameROMMember(archive_path, rom, &source, error))
      return std::nullopt;

    std::vector<u8> chip(STORAGE_CHIP_SIZE, UINT8_C(0xff));
    if (!PlaceStorageROM(rom, std::span<const u8>(source), std::span<u8>(chip), error))
      return std::nullopt;

    std::vector<u8>* destination = nullptr;
    u8* lane_mask = nullptr;
    if (target->device == StorageDevice::InternalFlash)
    {
      if (storage.internal_flash.empty())
        storage.internal_flash.resize(INTERNAL_FLASH_SIZE, UINT8_C(0xff));
      destination = &storage.internal_flash;
      lane_mask = &internal_lane_mask[target->bank];
    }
    else
    {
      const u32 slot = (target->device == StorageDevice::PCCard1) ? 0 : 1;
      std::vector<u8>& card = (slot == 0) ? storage.pccard1 : storage.pccard2;
      if (card.empty())
      {
        pccard_image_capacity_mb[slot] = target->capacity_mb;
        card.resize(static_cast<size_t>(target->capacity_mb) * 1024 * 1024, UINT8_C(0xff));
      }
      else if (pccard_image_capacity_mb[slot] != target->capacity_mb)
      {
        Error::SetStringFmt(error, "Konami System 573 set '{}' mixes PCMCIA slot {} capacities.", game.id, slot + 1);
        return std::nullopt;
      }
      destination = &card;
      lane_mask = &pccard_lane_mask[slot][target->bank];
    }

    const u8 lane_bit = target->upper ? UINT8_C(0x02) : UINT8_C(0x01);
    if ((*lane_mask & lane_bit) != 0)
    {
      Error::SetStringFmt(error, "Konami System 573 storage region '{}' is defined more than once.", region);
      return std::nullopt;
    }

    InterleaveStorageChip(std::span<u8>(*destination), target->bank, target->upper, std::span<const u8>(chip));
    *lane_mask |= lane_bit;
    recognized_rom_count++;
  }

  const auto validate_lane_masks = [&](std::span<const u8> masks, std::string_view device_name) -> bool {
    for (size_t bank = 0; bank < masks.size(); bank++)
    {
      if (masks[bank] != 0 && masks[bank] != UINT8_C(0x03))
      {
        Error::SetStringFmt(error, "Konami System 573 {} bank {} is missing one x8 ROM lane.", device_name, bank);
        return false;
      }
    }
    return true;
  };

  if (!validate_lane_masks(internal_lane_mask, "internal flash") ||
      !validate_lane_masks(pccard_lane_mask[0], "PCMCIA slot 1") ||
      !validate_lane_masks(pccard_lane_mask[1], "PCMCIA slot 2"))
  {
    return std::nullopt;
  }

  // The cassette type comes from the set definition, so a mismatching image is a data error
  // rather than something to infer a different device from.
  const auto validate_cassette = [&](const SecurityCassette& cassette, std::string_view name) -> bool {
    if (cassette.type == SecurityDeviceType::None)
    {
      if (!cassette.image.empty() || cassette.serial.has_value())
      {
        Error::SetStringFmt(error, "Konami System 573 set '{}' provides {} cassette content but no cassette device.",
                            game.id, name);
        return false;
      }
      return true;
    }

    if (!cassette.image.empty() && cassette.image.size() != GetSecurityImageSize(cassette.type))
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' {} cassette image is {} bytes, expected {} for {}.",
                          game.id, name, cassette.image.size(), GetSecurityImageSize(cassette.type),
                          GetSecurityDeviceTypeName(cassette.type));
      return false;
    }
    return true;
  };

  if (!validate_cassette(storage.game_cassette, "game") || !validate_cassette(storage.install_cassette, "install"))
    return std::nullopt;

  const std::array<PCCardType, PCCARD_SLOT_COUNT> pccard_types = {storage.pccard1_type, storage.pccard2_type};
  for (u32 slot = 0; slot < PCCARD_SLOT_COUNT; slot++)
  {
    if (pccard_image_capacity_mb[slot] != 0 && pccard_image_capacity_mb[slot] != GetPCCardCapacityMB(pccard_types[slot]))
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' provides a {} MB image for PCMCIA slot {} defined as {}.",
                          game.id, pccard_image_capacity_mb[slot], slot + 1, GetPCCardTypeName(pccard_types[slot]));
      return std::nullopt;
    }
  }

  if (recognized_rom_count == 0)
  {
    // The System 573 main board has an onboard 16 MiB 29F016 flash device even
    // for titles whose game content is installed from CD or otherwise lives on
    // an expansion card. Start with an erased device instead of making the
    // absence of flash images a launch blocker.
    storage.internal_flash.resize(INTERNAL_FLASH_SIZE, UINT8_C(0xff));
    WARNING_LOG("System 573 set '{}' defines no dumped flash or PCMCIA images; using a blank 16 MiB onboard flash.",
                game.id);
  }

  VERBOSE_LOG("Loaded System 573 set content from '{}': internal_flash={} bytes pccard1={} bytes pccard2={} bytes.",
              archive_path, storage.internal_flash.size(), storage.pccard1.size(), storage.pccard2.size());
  return storage;
}

std::optional<SetPeripherals> LoadPeripherals(std::string_view archive_path, std::string_view bios_directory,
                                              const Arcade::Database::GameDefinition& game,
                                              const Arcade::Database::SystemDefinition& system, Error* error)
{
  SetPeripherals peripherals;

  const auto locate_disc = [&](std::string_view role) {
    DiscImage disc;
    if (const Arcade::Database::MediaDefinition* media = Arcade::Database::GetMediaByRole(game, role))
    {
      disc.name = media->name;
      disc.path = Arcade::Database::GetCompanionMediaPath(archive_path, game, *media);
      disc.sha1 = media->sha1;
      disc.required = media->required;
      disc.bad_dump = media->bad_dump;
      disc.present = FileSystem::FileExists(disc.path.c_str());
    }
    else if (const Arcade::Database::MediaDefinition* undumped = Arcade::Database::GetUndumpedMediaByRole(game, role))
    {
      disc.name = undumped->name;
      disc.required = undumped->required;
      disc.undumped = true;
    }
    return disc;
  };
  peripherals.install_disc = locate_disc("install");
  peripherals.multisession_disc = locate_disc("multisession");

  const std::string* sub_boards = FindGameProperty(game, "subBoards");
  if (!sub_boards)
    return peripherals;

  for (const std::string_view token : StringUtil::SplitString(*sub_boards, ',', true))
  {
    const SubBoardDescriptor* descriptor = FindSubBoard(token);
    if (!descriptor)
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' lists unknown sub-board '{}'.", game.id, token);
      return std::nullopt;
    }

    SubBoardContent& board = peripherals.sub_boards.emplace_back();
    board.board = descriptor->board;
    if (!descriptor->has_firmware)
      continue;

    board.firmware_id = std::string(descriptor->token);
    const Arcade::Database::FirmwareDefinition* firmware =
      Arcade::Database::GetFirmwareDefinition(system, descriptor->token);
    if (!firmware)
    {
      Error::SetStringFmt(error, "Konami System 573 has no firmware definition for sub-board '{}' required by '{}'.",
                          descriptor->token, game.id);
      return std::nullopt;
    }

    // The devices behind these archives are not modelled yet, so an unusable archive is reported
    // without preventing the set from launching.
    const std::string archive = FindSubBoardArchive(archive_path, bios_directory, firmware->archive_name);
    if (archive.empty())
    {
      WARNING_LOG("System 573 set '{}' requires sub-board firmware '{}' but '{}' was not found next to the set or in "
                  "'{}'.",
                  game.id, firmware->id, firmware->archive_name, bios_directory);
      continue;
    }

    Error archive_error;
    bool loaded = true;
    for (const Arcade::Database::ROMDefinition& rom : firmware->roms)
    {
      FirmwareImage image;
      image.name = rom.name;
      if (!LoadROMMember(archive.c_str(), rom, &image.data, &archive_error))
      {
        WARNING_LOG("System 573 sub-board firmware '{}' is unusable: {}", firmware->id, archive_error.GetDescription());
        loaded = false;
        break;
      }
      board.firmware.push_back(std::move(image));
    }

    board.firmware_available = loaded;
    if (!loaded)
      board.firmware.clear();
  }

  return peripherals;
}

void LogSetContent(const LoadedStorage& storage, const SetPeripherals& peripherals)
{
  const auto describe_cassette = [](const SecurityCassette& cassette) {
    return fmt::format("{} image={}B ds2401={}", GetSecurityDeviceTypeName(cassette.type), cassette.image.size(),
                       cassette.serial.has_value() ? "yes" : "no");
  };
  const auto describe_disc = [](const DiscImage& disc) {
    if (disc.name.empty())
      return std::string("none");

    return fmt::format("{}({}){}{}", disc.name, disc.undumped ? "undumped" : (disc.present ? "present" : "missing"),
                       disc.required ? ",required" : "", disc.bad_dump ? ",baddump" : "");
  };

  std::string boards;
  for (const SubBoardContent& board : peripherals.sub_boards)
  {
    if (!boards.empty())
      boards += ' ';
    boards += GetSubBoardToken(board.board);
    if (!board.firmware_id.empty())
      boards += board.firmware_available ? "(firmware)" : "(no firmware)";
  }

  INFO_LOG("System 573 set content: game_cassette=[{}] install_cassette=[{}] pccard1={}/{}B pccard2={}/{}B "
           "digital_board_id={} m48t58={}B install_disc={} multisession_disc={} sub_boards=[{}]",
           describe_cassette(storage.game_cassette), describe_cassette(storage.install_cassette),
           GetPCCardTypeName(storage.pccard1_type), storage.pccard1.size(), GetPCCardTypeName(storage.pccard2_type),
           storage.pccard2.size(), storage.digital_board_id.has_value() ? "yes" : "no",
           storage.timekeeper_image.size(), describe_disc(peripherals.install_disc),
           describe_disc(peripherals.multisession_disc), boards);
}

void DMARead(u32* words, u32 word_count)
{
  if (!s_runtime.has_value())
  {
    std::fill_n(words, word_count, UINT32_C(0xffffffff));
    return;
  }

  s_runtime->atapi.DMARead(words, word_count);
}

// Creates or loads the writable storage under the set's persistence directory. The images defined by the
// set are only seeds for the first run.
static bool InitializeStorage(RuntimeState& runtime, std::string_view persistence_directory, Error* error)
{
  LoadedStorage& storage = runtime.storage;

  runtime.flash_path = Path::Combine(persistence_directory, "flash");
  const bool flash_existed = FileSystem::FileExists(runtime.flash_path.c_str());
  std::vector<u8> contents;
  if (!LoadPersistentImage(runtime.flash_path, INTERNAL_FLASH_SIZE, storage.internal_flash, &contents, error))
    return false;
  runtime.internal_flash.Assign(std::move(contents));

  std::array<bool, PCCARD_SLOT_COUNT> card_existed{};
  const std::array<PCCardType, PCCARD_SLOT_COUNT> types = {storage.pccard1_type, storage.pccard2_type};
  const std::array<const std::vector<u8>*, PCCARD_SLOT_COUNT> seeds = {&storage.pccard1, &storage.pccard2};
  for (u32 slot = 0; slot < PCCARD_SLOT_COUNT; slot++)
  {
    if (types[slot] == PCCardType::None)
      continue;

    runtime.pccard_paths[slot] = Path::Combine(persistence_directory, slot == 0 ? "pccard1" : "pccard2");
    card_existed[slot] = FileSystem::FileExists(runtime.pccard_paths[slot].c_str());
    if (!LoadPersistentImage(runtime.pccard_paths[slot], static_cast<size_t>(GetPCCardCapacityMB(types[slot])) << 20,
                             *seeds[slot], &contents, error))
    {
      return false;
    }
    runtime.pccard[slot].emplace().Assign(std::move(contents));
  }

  // The first run starts the clock from the host time; later runs continue it.
  runtime.timekeeper_path = Path::Combine(persistence_directory, "m48t58");
  const bool timekeeper_existed = FileSystem::FileExists(runtime.timekeeper_path.c_str());
  runtime.timekeeper.Initialize({}, storage.timekeeper_image);
  if (!LoadPersistentImage(runtime.timekeeper_path, M48T58::PERSISTENT_SIZE, runtime.timekeeper.Serialize(),
                           &contents, error))
  {
    return false;
  }
  if (!runtime.timekeeper.Initialize(contents, {}))
  {
    Error::SetStringFmt(error, "System 573 timekeeper image '{}' is not valid.", runtime.timekeeper_path);
    return false;
  }

  const M48T58& tk = runtime.timekeeper;
  INFO_LOG("System 573 storage in '{}': flash={} pccard1={} pccard2={} m48t58={} clock=20{:02X}-{:02X}-{:02X} "
           "{:02X}:{:02X}:{:02X}",
           persistence_directory, flash_existed ? "loaded" : "seeded",
           (types[0] == PCCardType::None) ? "none" : (card_existed[0] ? "loaded" : "seeded"),
           (types[1] == PCCardType::None) ? "none" : (card_existed[1] ? "loaded" : "seeded"),
           timekeeper_existed ? "loaded" : (storage.timekeeper_image.empty() ? "blank" : "seeded"), tk.Read(0x1fff),
           tk.Read(0x1ffe), tk.Read(0x1ffd), tk.Read(0x1ffb), tk.Read(0x1ffa), tk.Read(0x1ff9) & 0x7f);

  // The seed images are no longer needed once the persistent copies are loaded.
  storage.internal_flash = {};
  storage.pccard1 = {};
  storage.pccard2 = {};
  storage.timekeeper_image = {};
  return true;
}


bool Initialize(const BIOS::Image& bios, const H8Response& h8_response, LoadedStorage&& storage,
                SetPeripherals&& peripherals, std::unique_ptr<CDImage> media, std::string_view persistence_directory,
                Error* error)
{
  Shutdown();

  if (bios.data.size() != BIOS::BIOS_SIZE)
    return false;

  s_runtime.emplace();
  s_runtime->storage = std::move(storage);
  if (!InitializeStorage(*s_runtime, persistence_directory, error))
  {
    s_runtime.reset();
    return false;
  }

  std::memcpy(Bus::g_bios, bios.data.data(), BIOS::BIOS_SIZE);

  s_runtime->base_io.SetH8Response(h8_response);
  s_runtime->peripherals = std::move(peripherals);
  s_runtime->atapi.SetMedia(std::move(media));
  if (s_runtime->storage.game_cassette.type == SecurityDeviceType::X76F041 &&
      !s_runtime->storage.game_cassette.image.empty())
  {
    s_runtime->security.LoadImage(std::span<const u8>(s_runtime->storage.game_cassette.image));
  }
  s_atapi_trace_count = 0;
  s_storage_trace_count = 0;
  s_timekeeper_trace_count = 0;
  s_security_trace_count = 0;
  s_security_latch_trace_count = 0;
  Reset();

  INFO_LOG(
    "System 573 base runtime activated with BIOS/H8 response, raw storage and security cassette: "
    "internal_flash={} pccard1={} pccard2={} game_cassette={} ({} bytes) security_x76f041={}.",
    s_runtime->internal_flash.GetData().size(),
    s_runtime->pccard[0].has_value() ? s_runtime->pccard[0]->GetData().size() : 0,
    s_runtime->pccard[1].has_value() ? s_runtime->pccard[1]->GetData().size() : 0,
    GetSecurityDeviceTypeName(s_runtime->storage.game_cassette.type), s_runtime->storage.game_cassette.image.size(),
    s_runtime->security.IsPresent());
  return true;
}

void Reset()
{
  if (!s_runtime.has_value())
    return;

  s_runtime->base_io.Reset();

  // System 573 cabinet inputs are electrically active-low. Present the
  // verified inactive levels until host input plumbing is connected; zeroing
  // these registers makes TEST, START, coins and JAMMA controls appear held.
  BaseIOInputs inputs{};
  inputs.status = UINT16_C(0x1007);        // DIP1/2/3 off, startup device=flash, network off.
  inputs.misc = UINT16_C(0x1300);          // Coin 1, Coin 2 and service inactive.
  inputs.jamma = UINT16_C(0xFFFF);         // P1/P2 directions, buttons and starts inactive.
  inputs.extra_player1 = UINT16_C(0x0F00); // P1 buttons 4/5/6 and TEST inactive.
  inputs.extra_player2 = UINT16_C(0x0F00); // P2 buttons 4/5/6 plus active-low spare inactive.

  // The card-detect lines read high when the slot is empty.
  if (!s_runtime->pccard[0].has_value())
    inputs.misc |= UINT16_C(0x0400);
  if (!s_runtime->pccard[1].has_value())
    inputs.misc |= UINT16_C(0x0800);
  s_runtime->base_io.SetInputs(inputs);

  s_runtime->internal_flash.Reset();
  for (std::optional<FlashMemory>& card : s_runtime->pccard)
  {
    if (card.has_value())
      card->Reset();
  }
  s_runtime->timekeeper.Reset();
  s_runtime->bank_control = 0;
  s_runtime->security.Reset();
  s_runtime->atapi.Reset();
}

void Shutdown()
{
  if (s_runtime.has_value())
  {
    DMA::SetRequest(DMA::Channel::PIO, false);
    s_runtime->atapi.ClearIRQ();
    s_runtime->FlushStorage();
  }
  s_runtime.reset();
}

bool IsActive()
{
  return s_runtime.has_value();
}

u32 ReadEXP1(u32 width, u32 offset)
{
  if (!s_runtime.has_value() || !IsValidBusWidth(width))
    return UINT32_C(0xFFFFFFFF);

  const EXP1Target target = DecodeEXP1Offset(offset);
  switch (target)
  {
    case EXP1Target::Flash:
      return ReadStorageWindow(width, offset - FLASH_WINDOW_OFFSET);

    case EXP1Target::BaseIO:
      return ReadBaseIO(width, offset - BASE_IO_OFFSET);

    case EXP1Target::BankControl:
      return ReadBankControl(width, offset - BANK_CONTROL_OFFSET);

    case EXP1Target::ATAPICommand:
    {
      const u32 byte_offset = offset - ATAPI_COMMAND_OFFSET;
      const u32 value = s_runtime->atapi.ReadCS0(width, byte_offset);
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        WARNING_LOG("[S573ATAPI] #{} R CS0 addr=0x{:08X} reg=0x{:02X} width={} -> 0x{:08X}",
                    s_atapi_trace_count, UINT32_C(0x1F000000) + offset, byte_offset, width, value);
      }
      s_atapi_trace_count++;
      return value;
    }

    case EXP1Target::ATAPIControl:
    {
      const u32 byte_offset = offset - ATAPI_CONTROL_OFFSET;
      const u32 value = s_runtime->atapi.ReadCS1(width, byte_offset);
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        WARNING_LOG("[S573ATAPI] #{} R CS1 addr=0x{:08X} reg=0x{:02X} width={} -> 0x{:08X}",
                    s_atapi_trace_count, UINT32_C(0x1F000000) + offset, byte_offset, width, value);
      }
      s_atapi_trace_count++;
      return value;
    }

    case EXP1Target::ATAPIReset:
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        WARNING_LOG("[S573ATAPI] #{} R RESET addr=0x{:08X} reg=0x{:02X} width={} -> OPEN_BUS",
                    s_atapi_trace_count, UINT32_C(0x1F000000) + offset, offset - ATAPI_RESET_OFFSET, width);
      }
      s_atapi_trace_count++;
      return UINT32_C(0xFFFFFFFF);

    case EXP1Target::Timekeeper:
      return ReadTimekeeper(width, offset - TIMEKEEPER_OFFSET);

    case EXP1Target::SecurityLatch:
      return ReadSecurityLatch(width, offset - SECURITY_LATCH_OFFSET);

    default:
      // Remaining System 573 windows belong to later individually tested
      // devices and read as open bus until those devices are installed.
      return UINT32_C(0xFFFFFFFF);
  }
}

bool WriteEXP1(u32 width, u32 offset, u32 value)
{
  if (!s_runtime.has_value() || !IsValidBusWidth(width))
    return false;

  const EXP1Target target = DecodeEXP1Offset(offset);
  switch (target)
  {
    case EXP1Target::Flash:
      return WriteStorageWindow(width, offset - FLASH_WINDOW_OFFSET, value);

    case EXP1Target::BaseIO:
      return WriteBaseIO(width, offset - BASE_IO_OFFSET, value);

    case EXP1Target::BankControl:
      return WriteBankControl(width, offset - BANK_CONTROL_OFFSET, value);

    case EXP1Target::ATAPICommand:
    {
      const u32 byte_offset = offset - ATAPI_COMMAND_OFFSET;
      const bool handled = s_runtime->atapi.WriteCS0(width, byte_offset, value);
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        WARNING_LOG("[S573ATAPI] #{} W CS0 addr=0x{:08X} reg=0x{:02X} width={} value=0x{:08X} -> {}",
                    s_atapi_trace_count, UINT32_C(0x1F000000) + offset, byte_offset, width, value,
                    handled ? "LATCHED" : "UNIMPLEMENTED");
      }
      s_atapi_trace_count++;
      return handled;
    }

    case EXP1Target::ATAPIControl:
    {
      const u32 byte_offset = offset - ATAPI_CONTROL_OFFSET;
      const bool handled = s_runtime->atapi.WriteCS1(width, byte_offset, value);
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        WARNING_LOG("[S573ATAPI] #{} W CS1 addr=0x{:08X} reg=0x{:02X} width={} value=0x{:08X} -> {}",
                    s_atapi_trace_count, UINT32_C(0x1F000000) + offset, byte_offset, width, value,
                    handled ? "LATCHED" : "UNIMPLEMENTED");
      }
      s_atapi_trace_count++;
      return handled;
    }

    case EXP1Target::ATAPIReset:
    {
      if (width != 2 || offset != ATAPI_RESET_OFFSET)
      {
        if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
        {
          WARNING_LOG("[S573ATAPI] #{} W RESET addr=0x{:08X} reg=0x{:02X} width={} value=0x{:08X} -> UNIMPLEMENTED",
                      s_atapi_trace_count, UINT32_C(0x1F000000) + offset, offset - ATAPI_RESET_OFFSET, width, value);
        }
        s_atapi_trace_count++;
        return false;
      }

      const bool asserted = (value & UINT32_C(1)) == 0;
      s_runtime->atapi.SetDedicatedReset(asserted);
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        WARNING_LOG("[S573ATAPI] #{} W RESET addr=0x{:08X} width={} value=0x{:08X} -> {} status=0x{:02X}",
                    s_atapi_trace_count, UINT32_C(0x1F000000) + offset, width, value,
                    asserted ? "ASSERT" : "RELEASE", s_runtime->atapi.status);
      }
      s_atapi_trace_count++;
      return true;
    }

    case EXP1Target::Timekeeper:
      return WriteTimekeeper(width, offset - TIMEKEEPER_OFFSET, value);

    case EXP1Target::SecurityLatch:
      return WriteSecurityLatch(width, offset - SECURITY_LATCH_OFFSET, value);

    default:
      return false;
  }
}

} // namespace KonamiSystem573
