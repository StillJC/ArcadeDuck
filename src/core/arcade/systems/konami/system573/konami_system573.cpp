// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573.h"

#include "core/arcade/arcade_database.h"
#include "core/bus.h"
#include "core/interrupt_controller.h"

#include "common/error.h"
#include "common/log.h"
#include "common/md5_digest.h"
#include "common/minizip_helpers.h"
#include "common/sha1_digest.h"
#include "common/string_util.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <span>
#include <utility>
#include <vector>

Log_SetChannel(KonamiSystem573);

namespace KonamiSystem573 {
namespace {

constexpr u32 FLASH_WINDOW_OFFSET = 0x00000000;
constexpr u32 FLASH_WINDOW_SIZE = 0x00400000;
constexpr u32 INTERNAL_FLASH_SIZE = 0x01000000;
constexpr u32 PCCARD_16MB_SIZE = 0x01000000;
constexpr u32 STORAGE_CHIP_SIZE = 0x00200000;
constexpr u32 BANK_CONTROL_OFFSET = 0x00500000;
constexpr u32 BASE_IO_OFFSET = 0x00400000;
constexpr u32 BASE_IO_SIZE = 0x10;
constexpr u32 ATAPI_COMMAND_OFFSET = 0x00480000;
constexpr u32 ATAPI_CONTROL_OFFSET = 0x004c0000;
constexpr u32 ATAPI_RESET_OFFSET = 0x00560000;
constexpr u32 ATAPI_TRACE_LIMIT = 1024;
constexpr u32 STORAGE_TRACE_LIMIT = 256;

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
      if (read_capacity_active)
      {
        const u16 value = GetUnmountedReadCapacityWord(read_capacity_word_index);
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
        const u16 value = GetUnmountedReadTOCWord(read_toc_word_index, read_toc_start_track);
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

          default:
            request_sense_active = false;
            request_sense_word_index = 0;
            read_toc_active = false;
            read_toc_word_index = 0;
            mode_sense_10_audio_active = false;
            mode_sense_10_audio_word_index = 0;
            read_capacity_active = false;
            read_capacity_word_index = 0;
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
  bool irq_pending = false;
};

struct RuntimeState
{
  BaseIOASIC base_io;
  ATAPIState atapi;
  LoadedStorage storage;
  u16 bank_control = 0;
};

std::optional<RuntimeState> s_runtime;
u32 s_atapi_trace_count = 0;
u32 s_storage_trace_count = 0;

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
};

struct StorageROMTarget
{
  StorageDevice device;
  u8 bank;
  bool upper;
};

[[nodiscard]] std::optional<StorageROMTarget> DecodeStorageROMRegion(std::string_view region)
{
  static constexpr std::array<std::string_view, 4> INTERNAL_LOWER = {
    "29f016a.31m", "29f016a.31l", "29f016a.31j", "29f016a.31h"};
  static constexpr std::array<std::string_view, 4> INTERNAL_UPPER = {
    "29f016a.27m", "29f016a.27l", "29f016a.27j", "29f016a.27h"};
  static constexpr std::array<std::string_view, 4> PCCARD1_LOWER = {
    "pccard1:16mb:1l", "pccard1:16mb:2l", "pccard1:16mb:3l", "pccard1:16mb:4l"};
  static constexpr std::array<std::string_view, 4> PCCARD1_UPPER = {
    "pccard1:16mb:1u", "pccard1:16mb:2u", "pccard1:16mb:3u", "pccard1:16mb:4u"};

  for (u8 bank = 0; bank < 4; bank++)
  {
    if (region == INTERNAL_LOWER[bank])
      return StorageROMTarget{StorageDevice::InternalFlash, bank, false};
    if (region == INTERNAL_UPPER[bank])
      return StorageROMTarget{StorageDevice::InternalFlash, bank, true};
    if (region == PCCARD1_LOWER[bank])
      return StorageROMTarget{StorageDevice::PCCard1, bank, false};
    if (region == PCCARD1_UPPER[bank])
      return StorageROMTarget{StorageDevice::PCCard1, bank, true};
  }

  return std::nullopt;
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

[[nodiscard]] u8 ReadStorageByte(const RuntimeState& runtime, u32 window_offset)
{
  const u8 bank = static_cast<u8>(runtime.bank_control & UINT16_C(0x003f));

  if (bank < 4)
  {
    if (runtime.storage.internal_flash.size() != INTERNAL_FLASH_SIZE)
      return UINT8_C(0xff);
    return runtime.storage.internal_flash[(static_cast<size_t>(bank) * FLASH_WINDOW_SIZE) + window_offset];
  }

  if (bank >= 16 && bank < 32)
  {
    if (runtime.storage.pccard1.size() != PCCARD_16MB_SIZE)
      return UINT8_C(0xff);

    const u8 card_bank = static_cast<u8>((bank - 16) & 3);
    return runtime.storage.pccard1[(static_cast<size_t>(card_bank) * FLASH_WINDOW_SIZE) + window_offset];
  }

  return UINT8_C(0xff);
}

[[nodiscard]] u32 ReadStorageWindow(u32 width, u32 window_offset)
{
  if (!s_runtime.has_value() || window_offset >= FLASH_WINDOW_SIZE || width > (FLASH_WINDOW_SIZE - window_offset))
    return UINT32_C(0xffffffff);

  u32 value = 0;
  for (u32 i = 0; i < width; i++)
    value |= static_cast<u32>(ReadStorageByte(*s_runtime, window_offset + i)) << (i * 8);

  if (s_storage_trace_count < STORAGE_TRACE_LIMIT)
  {
    const u8 bank = static_cast<u8>(s_runtime->bank_control & UINT16_C(0x003f));
    WARNING_LOG("[S573FLASH] #{} R addr=0x{:08X} bank=0x{:02X} source={} width={} -> 0x{:08X}",
                s_storage_trace_count, UINT32_C(0x1F000000) + window_offset, bank, GetStorageBankName(bank), width,
                value);
  }
  s_storage_trace_count++;
  return value;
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

[[nodiscard]] u32 ReadBaseIO(u32 width, u32 byte_offset)
{
  if (!s_runtime.has_value() || !IsValidBusWidth(width) || byte_offset >= BASE_IO_SIZE ||
      width > (BASE_IO_SIZE - byte_offset))
  {
    return UINT32_C(0xFFFFFFFF);
  }

  const BaseIOASIC& io = s_runtime->base_io;

  if (width == 1)
  {
    const u32 aligned_offset = byte_offset & ~UINT32_C(1);
    const u16 value = io.ReadRegister16(aligned_offset);
    return static_cast<u32>((value >> ((byte_offset & 1) * 8)) & 0xff);
  }

  if ((byte_offset & 1) != 0)
    return UINT32_C(0xFFFFFFFF);

  if (width == 2)
    return io.ReadRegister16(byte_offset);

  if ((byte_offset & 3) != 0)
    return UINT32_C(0xFFFFFFFF);

  const u32 low = io.ReadRegister16(byte_offset);
  const u32 high = io.ReadRegister16(byte_offset + 2);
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
  std::array<u8, 4> pccard1_lane_mask{};
  u32 recognized_rom_count = 0;

  for (const Arcade::Database::ROMDefinition& rom : game.roms)
  {
    const std::optional<StorageROMTarget> target = DecodeStorageROMRegion(rom.region);
    if (!target.has_value())
    {
      if (rom.region.starts_with("pccard1:") || rom.region.starts_with("pccard2:"))
      {
        Error::SetStringFmt(error, "Konami System 573 storage region '{}' is not implemented yet.", rom.region);
        return std::nullopt;
      }
      continue;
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
    std::array<u8, 4>* lane_mask = nullptr;
    if (target->device == StorageDevice::InternalFlash)
    {
      if (storage.internal_flash.empty())
        storage.internal_flash.resize(INTERNAL_FLASH_SIZE, UINT8_C(0xff));
      destination = &storage.internal_flash;
      lane_mask = &internal_lane_mask;
    }
    else
    {
      if (storage.pccard1.empty())
        storage.pccard1.resize(PCCARD_16MB_SIZE, UINT8_C(0xff));
      destination = &storage.pccard1;
      lane_mask = &pccard1_lane_mask;
    }

    const u8 lane_bit = target->upper ? UINT8_C(0x02) : UINT8_C(0x01);
    if (((*lane_mask)[target->bank] & lane_bit) != 0)
    {
      Error::SetStringFmt(error, "Konami System 573 storage region '{}' is defined more than once.", rom.region);
      return std::nullopt;
    }

    InterleaveStorageChip(std::span<u8>(*destination), target->bank, target->upper, std::span<const u8>(chip));
    (*lane_mask)[target->bank] |= lane_bit;
    recognized_rom_count++;
  }

  const auto validate_lane_pairs = [&](const std::array<u8, 4>& masks, std::string_view device_name) -> bool {
    for (u8 bank = 0; bank < 4; bank++)
    {
      if (masks[bank] != 0 && masks[bank] != UINT8_C(0x03))
      {
        Error::SetStringFmt(error, "Konami System 573 {} bank {} is missing one x8 ROM lane.", device_name, bank);
        return false;
      }
    }
    return true;
  };

  if (!validate_lane_pairs(internal_lane_mask, "internal flash") ||
      !validate_lane_pairs(pccard1_lane_mask, "PCMCIA slot 1"))
  {
    return std::nullopt;
  }

  if (recognized_rom_count == 0)
  {
    Error::SetStringFmt(error, "Konami System 573 set '{}' has no supported raw flash/PCMCIA storage definitions.",
                        game.id);
    return std::nullopt;
  }

  VERBOSE_LOG("Loaded System 573 raw storage from '{}': internal_flash={} bytes pccard1={} bytes pccard2={} bytes.",
              archive_path, storage.internal_flash.size(), storage.pccard1.size(), storage.pccard2.size());
  return storage;
}

bool Initialize(const BIOS::Image& bios, const H8Response& h8_response, LoadedStorage&& storage)
{
  Shutdown();

  if (bios.data.size() != BIOS::BIOS_SIZE)
    return false;

  std::memcpy(Bus::g_bios, bios.data.data(), BIOS::BIOS_SIZE);

  s_runtime.emplace();
  s_runtime->base_io.SetH8Response(h8_response);
  s_runtime->storage = std::move(storage);
  s_atapi_trace_count = 0;
  s_storage_trace_count = 0;
  Reset();

  INFO_LOG(
    "System 573 base runtime activated with BIOS/H8 response and raw storage: internal_flash={} pccard1={} pccard2={}.",
    s_runtime->storage.internal_flash.size(), s_runtime->storage.pccard1.size(), s_runtime->storage.pccard2.size());
  return true;
}

void Reset()
{
  if (!s_runtime.has_value())
    return;

  s_runtime->base_io.Reset();
  BaseIOInputs inputs{};
  if (s_runtime->storage.pccard1.empty())
    inputs.misc |= UINT16_C(0x0400);
  if (s_runtime->storage.pccard2.empty())
    inputs.misc |= UINT16_C(0x0800);
  s_runtime->base_io.SetInputs(inputs);

  s_runtime->bank_control = 0;
  s_runtime->atapi.Reset();
}

void Shutdown()
{
  if (s_runtime.has_value())
    s_runtime->atapi.ClearIRQ();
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
      if (s_storage_trace_count < STORAGE_TRACE_LIMIT)
      {
        const u8 bank = static_cast<u8>(s_runtime->bank_control & UINT16_C(0x003f));
        WARNING_LOG("[S573FLASH] #{} W addr=0x{:08X} bank=0x{:02X} source={} width={} value=0x{:08X} -> "
                    "UNIMPLEMENTED",
                    s_storage_trace_count, UINT32_C(0x1F000000) + offset, bank, GetStorageBankName(bank), width,
                    value);
      }
      s_storage_trace_count++;
      return false;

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

    default:
      return false;
  }
}

} // namespace KonamiSystem573
