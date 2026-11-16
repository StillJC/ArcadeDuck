// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/twinkle/konami_twinkle_scsi.h"

#include "core/dma.h"
#include "core/interrupt_controller.h"
#include "util/cd_image.h"
#include "util/state_wrapper.h"

#include "common/error.h"
#include "common/log.h"

#include <algorithm>
#include <array>
#include <cstring>

Log_SetChannel(KonamiTwinkleScsi);

namespace KonamiTwinkleScsi {
namespace {

using namespace NCR53CF96;

constexpr size_t RESPONSE_CAPACITY = 0xFF;
constexpr u32 SCSI_LOGICAL_BLOCK_SIZE = 2048;

using ControllerState = NCR53CF96::ControllerState<RESPONSE_CAPACITY, SCSI_LOGICAL_BLOCK_SIZE>;

void ExecuteCDB(u32 pc);
bool LoadReadSector();

struct ControllerPolicy
{
  static constexpr std::string_view RESET_EVENT_NAME = "Konami Twinkle NCR53CF96 Reset";
  static constexpr std::string_view SELECTION_EVENT_NAME = "Konami Twinkle NCR53CF96 Selection";
  static constexpr std::string_view DISCONNECT_EVENT_NAME = "Konami Twinkle NCR53CF96 Disconnect";
  static constexpr std::string_view LOG_PREFIX = "[TWINKLE]";

  static std::string_view GetSetName() { return "konami_twinkle"; }

  template<typename... T>
  static void Info(fmt::format_string<T...> format, T&&... args)
  {
    INFO_LOG(format, std::forward<T>(args)...);
  }

  template<typename... T>
  static void Detail(fmt::format_string<T...> format, T&&... args)
  {
    DEV_LOG(format, std::forward<T>(args)...);
  }

  template<typename... T>
  static void Warning(fmt::format_string<T...> format, T&&... args)
  {
    WARNING_LOG(format, std::forward<T>(args)...);
  }

  template<typename... T>
  static void Error(fmt::format_string<T...> format, T&&... args)
  {
    ERROR_LOG(format, std::forward<T>(args)...);
  }

  static void DeliverDMARequest(bool request) { DMA::SetRequest(DMA::Channel::PIO, request); }

  static void DeliverIRQ(bool state) { InterruptController::SetLineState(InterruptController::IRQ::IRQ10, state); }

  static void ResetTargetProtocol(ControllerState& state)
  {
    NCR53CF96::ResetTargetProtocolState(state, true);
    DMA::SetRequest(DMA::Channel::PIO, false);
  }

  static void TargetInitialize(ControllerState&) {}
  static void TargetReset(ControllerState&) {}
  static void TargetShutdown(ControllerState&) {}

  static void ExecuteCDB(u32 pc) { KonamiTwinkleScsi::ExecuteCDB(pc); }
  static bool ReadSector(ControllerState&) { return LoadReadSector(); }
  static void OnTargetDisconnect(ControllerState&) {}

  // The program disc is read a sector at a time from the restored LBA, so the target has nothing of its own to save.
  template<typename Wrapper>
  static void DoStateExtraPrefix(Wrapper&, ControllerState&)
  {
  }

  template<typename Wrapper>
  static void DoStateExtraSuffix(Wrapper&, ControllerState&)
  {
  }

  static bool ValidateExtraState(const ControllerState&) { return true; }
};

using SharedController = NCR53CF96::ControllerAdapter<ControllerState, ControllerPolicy>;

SharedController s_controller;
ControllerState& s_state = s_controller.GetState();
std::unique_ptr<CDImage> s_program_cd;
CDImage::LBA s_data_track_start_lba = 0;

// Command and completion sequence follow the Konami GV SCSI target: a select-with-ATN that
// carries a CDB completes as Function Complete | Bus Service whatever phase the target enters.
constexpr u8 SELECT_COMPLETION_CAUSE = INTERRUPT_FUNCTION_COMPLETE | INTERRUPT_BUS_SERVICE;

void StartDataIn(u16 length)
{
  s_state.response_length = length;
  s_state.response_position = 0;
  s_state.target_transfer_length = length;
  s_state.data_in_active = length != 0;
  s_state.target_status = SCSI_STATUS_GOOD;
  s_state.target_message = SCSI_MESSAGE_COMMAND_COMPLETE;
  s_controller.SetPhase(Phase::DataIn);
  s_state.sequence_step = 0x04;
  s_controller.AssertIRQ(SELECT_COMPLETION_CAUSE);
}

void ExecuteTestUnitReady()
{
  s_state.target_status = SCSI_STATUS_GOOD;
  s_state.target_message = SCSI_MESSAGE_COMMAND_COMPLETE;
  s_state.sense_key = SCSI_SENSE_NO_SENSE;
  s_state.sense_asc = 0;
  s_state.sense_ascq = 0;
  s_state.test_unit_ready_complete = true;
  s_state.status_message_pending = true;
  s_state.status_message_consumption_logged = false;

  // No-data commands complete inside the target; no status/message bytes reach the FIFO.
  s_controller.SetPhase(Phase::BusFree);
  s_state.sequence_step = 0x06;
  s_controller.AssertIRQ(SELECT_COMPLETION_CAUSE);
}

void ExecuteRequestSense()
{
  const u8 allocation_length = s_state.cdb[4];
  s_state.response.fill(0);
  s_state.response[0] = 0x70;
  s_state.response[2] = s_state.sense_key;
  s_state.response[7] = 0x0a;
  s_state.response[12] = s_state.sense_asc;
  s_state.response[13] = s_state.sense_ascq;
  StartDataIn(std::min<u16>(allocation_length, static_cast<u16>(s_state.response.size())));
}

void ExecuteInquiry(u32 pc)
{
  const bool evpd = (s_state.cdb[1] & 0x01) != 0;
  const u8 page_code = s_state.cdb[2];
  if (evpd || page_code != 0)
  {
    s_controller.RequestDeferredStop(DeferredStopReason::UnsupportedTargetCommand, "unsupported_inquiry_variant", pc);
    return;
  }

  // The program drive is the same Toshiba XM-5401 used on Konami GV.
  static constexpr std::array<u8, 36> inquiry = {0x05, 0x80, 0x02, 0x02, 0x20, 0x00, 0x00, 0x98, 'T', 'O', 'S', 'H',
                                                 'I',  'B',  'A',  ' ',  'C',  'D',  '-',  'R',  'O', 'M', ' ', 'X',
                                                 'M',  '-',  '5',  '4',  '0',  '1',  'T',  'A',  '3', '6', '0', '5'};
  s_state.response.fill(0);
  std::memcpy(s_state.response.data(), inquiry.data(), inquiry.size());
  StartDataIn(std::min<u16>(s_state.cdb[4], static_cast<u16>(inquiry.size())));
}

void ExecuteRead10()
{
  s_state.read_lba = (static_cast<u32>(s_state.cdb[2]) << 24) | (static_cast<u32>(s_state.cdb[3]) << 16) |
                     (static_cast<u32>(s_state.cdb[4]) << 8) | s_state.cdb[5];
  s_state.read_blocks_remaining = static_cast<u16>((static_cast<u16>(s_state.cdb[7]) << 8) | s_state.cdb[8]);
  s_state.read_total_bytes = static_cast<u32>(s_state.read_blocks_remaining) * SCSI_LOGICAL_BLOCK_SIZE;
  s_state.read_transferred_bytes = 0;
  s_state.read_sector_offset = 0;
  s_state.sector_valid = false;
  s_state.read_active = s_state.read_blocks_remaining != 0;
  s_state.target_status = SCSI_STATUS_GOOD;
  s_state.target_message = SCSI_MESSAGE_COMMAND_COMPLETE;
  s_controller.SetPhase(Phase::DataIn);
  s_state.sequence_step = 0x04;
  DEV_LOG("[TWINKLE] READ(10) lba={} blocks={}", s_state.read_lba, s_state.read_blocks_remaining);
  s_controller.AssertIRQ(SELECT_COMPLETION_CAUSE);
}

void ExecuteReadTOC(u32 pc)
{
  if ((s_state.cdb[2] & 0x0f) != 0)
  {
    s_controller.RequestDeferredStop(DeferredStopReason::UnsupportedTargetCommand, "unsupported_read_toc_format", pc);
    return;
  }

  const bool msf = (s_state.cdb[1] & 0x02) != 0;
  const u8 requested_track = s_state.cdb[6];
  const u16 allocation_length = static_cast<u16>((static_cast<u16>(s_state.cdb[7]) << 8) | s_state.cdb[8]);
  const u8 first_track = static_cast<u8>(s_program_cd->GetFirstTrackNumber());
  const u8 last_track = static_cast<u8>(s_program_cd->GetLastTrackNumber());

  s_state.response.fill(0);
  s_state.response[2] = first_track;
  s_state.response[3] = last_track;

  u32 length = 4;
  const auto append = [&](u8 track_number, const CDImage::Track& track, CDImage::LBA lba) {
    if ((length + 8) > s_state.response.size())
      return;
    s_state.response[length + 1] = static_cast<u8>(0x10 | (track.control.bits >> 4));
    s_state.response[length + 2] = track_number;
    if (msf)
    {
      const CDImage::Position position = CDImage::Position::FromLBA(lba);
      s_state.response[length + 5] = position.minute;
      s_state.response[length + 6] = position.second;
      s_state.response[length + 7] = position.frame;
    }
    else
    {
      s_state.response[length + 4] = static_cast<u8>(lba >> 24);
      s_state.response[length + 5] = static_cast<u8>(lba >> 16);
      s_state.response[length + 6] = static_cast<u8>(lba >> 8);
      s_state.response[length + 7] = static_cast<u8>(lba);
    }
    length += 8;
  };

  if (requested_track != CDImage::LEAD_OUT_TRACK_NUMBER)
  {
    for (u8 track = std::max(first_track, requested_track); track <= last_track; track++)
      append(track, s_program_cd->GetTrack(track), s_program_cd->GetTrack(track).start_lba);
  }
  append(CDImage::LEAD_OUT_TRACK_NUMBER, s_program_cd->GetTrack(last_track), s_program_cd->GetLBACount());

  s_state.response[0] = static_cast<u8>((length - 2) >> 8);
  s_state.response[1] = static_cast<u8>(length - 2);
  StartDataIn(static_cast<u16>(std::min<u32>(allocation_length, length)));
}

void ExecuteModeSense6(u32 pc)
{
  const bool disable_block_descriptor = (s_state.cdb[1] & 0x08) != 0;
  const u8 page_code = s_state.cdb[2] & 0x3f;
  if (page_code != 0x0e)
  {
    s_controller.RequestDeferredStop(DeferredStopReason::UnsupportedTargetCommand, "unsupported_mode_sense_page", pc);
    return;
  }

  s_state.response.fill(0);
  u32 length = 4;
  s_state.response[2] = 0x80;
  if (!disable_block_descriptor)
  {
    const u32 last_block = s_program_cd->GetLBACount() - 1;
    s_state.response[3] = 8;
    s_state.response[5] = static_cast<u8>(last_block >> 16);
    s_state.response[6] = static_cast<u8>(last_block >> 8);
    s_state.response[7] = static_cast<u8>(last_block);
    s_state.response[10] = static_cast<u8>(SCSI_LOGICAL_BLOCK_SIZE >> 8);
    s_state.response[11] = static_cast<u8>(SCSI_LOGICAL_BLOCK_SIZE);
    length += 8;
  }

  // CD audio control page: immediate mode, all four output ports routed at full volume.
  static constexpr std::array<u8, 16> audio_control_page = {0x8e, 0x0e, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                            0x01, 0xff, 0x02, 0xff, 0x04, 0xff, 0x08, 0xff};
  std::memcpy(&s_state.response[length], audio_control_page.data(), audio_control_page.size());
  length += static_cast<u32>(audio_control_page.size());

  s_state.response[0] = static_cast<u8>(length - 1);
  StartDataIn(std::min<u16>(s_state.cdb[4], static_cast<u16>(length)));
}

void ExecuteCDB(u32 pc)
{
  if (s_state.fifo_count < 2)
  {
    s_state.status |= STATUS_GROSS_ERROR;
    s_controller.RequestDeferredStop(DeferredStopReason::IncompleteCDB, "selection_without_cdb", pc);
    return;
  }

  // FIFO byte 0 is the IDENTIFY message; the CDB follows it.
  const u8 opcode = NCR53CF96::PeekFIFO(s_state, 1);
  const u8 cdb_length = NCR53CF96::GetCDBLength(opcode);
  if (cdb_length == 0 || cdb_length > s_state.cdb.size() || s_state.fifo_count < (cdb_length + 1))
  {
    s_state.status |= STATUS_GROSS_ERROR;
    s_controller.RequestDeferredStop(DeferredStopReason::IncompleteCDB, "unsupported_or_incomplete_cdb", pc);
    return;
  }

  s_state.cdb.fill(0);
  for (u8 i = 0; i < cdb_length; i++)
    s_state.cdb[i] = NCR53CF96::PeekFIFO(s_state, static_cast<u8>(i + 1));
  s_state.cdb_length = cdb_length;
  NCR53CF96::ClearFIFO(s_state);
  s_state.initiator_connected = true;
  s_state.disconnect_pending = false;
  s_controller.DeactivateDisconnectEvent();
  s_controller.SetPhase(Phase::Command);
  s_state.sequence_step = (opcode == 0x00) ? 0x06 : 0x04;

  DEV_LOG("[TWINKLE] CDB {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} dest_id={} tc=0x{:06X}",
          s_state.cdb[0], s_state.cdb[1], s_state.cdb[2], s_state.cdb[3], s_state.cdb[4], s_state.cdb[5],
          s_state.cdb[6], s_state.cdb[7], s_state.cdb[8], s_state.cdb[9], s_state.destination_id,
          s_state.transfer_count);

  switch (opcode)
  {
    case 0x00:
      ExecuteTestUnitReady();
      return;

    case 0x03:
      ExecuteRequestSense();
      return;

    case 0x12:
      ExecuteInquiry(pc);
      return;

    case 0x1a:
      ExecuteModeSense6(pc);
      return;

    case 0x28:
      ExecuteRead10();
      return;

    case 0x43:
      ExecuteReadTOC(pc);
      return;

    default:
      ERROR_LOG("[TWINKLE] unsupported CDB opcode 0x{:02X} pc=0x{:08X}", opcode, pc);
      s_controller.RequestDeferredStop(DeferredStopReason::UnsupportedTargetCommand, "unimplemented_target_command",
                                       pc);
      return;
  }
}

bool LoadReadSector()
{
  if (s_state.sector_valid || s_state.read_blocks_remaining == 0)
    return s_state.sector_valid;

  // CDImage::ReadMode::DataOnly assumes Mode 2 and skips 24 bytes, but this disc is Mode 1 with its user
  // data at byte 16. Take the offset from the sector header, as the Konami GV loader does.
  const CDImage::LBA lba = s_data_track_start_lba + s_state.read_lba;
  std::array<u8, CDImage::RAW_SECTOR_SIZE> raw_sector;
  if (!s_program_cd->Seek(lba) || s_program_cd->Read(CDImage::ReadMode::RawSector, 1, raw_sector.data()) != 1)
  {
    s_state.sector_buffer.fill(0);
    ERROR_LOG("[TWINKLE] program CD read failed lba={}", s_state.read_lba);
    s_state.sector_valid = true;
    return true;
  }

  bool has_sync = raw_sector[0] == 0x00 && raw_sector[11] == 0x00;
  for (u32 i = 1; has_sync && i < 11; i++)
    has_sync = raw_sector[i] == 0xff;

  const u32 data_offset = !has_sync ? 0 : (raw_sector[15] == 0x02 ? 24 : 16);
  std::memcpy(s_state.sector_buffer.data(), raw_sector.data() + data_offset, SCSI_LOGICAL_BLOCK_SIZE);
  s_state.sector_valid = true;
  return true;
}
} // namespace

bool Initialize(const char* program_cd_path, Error* error)
{
  Shutdown();

  s_program_cd = CDImage::Open(program_cd_path, false, error);
  if (!s_program_cd)
    return false;

  const auto data_track =
    std::find_if(s_program_cd->GetTracks().begin(), s_program_cd->GetTracks().end(),
                 [](const CDImage::Track& track) { return track.mode != CDImage::TrackMode::Audio; });
  if (data_track == s_program_cd->GetTracks().end())
  {
    Error::SetStringFmt(error, "Konami Twinkle program CD '{}' has no data track.", program_cd_path);
    s_program_cd.reset();
    return false;
  }

  s_data_track_start_lba = data_track->start_lba;
  s_controller.Initialize();
  return true;
}

void Reset()
{
  s_controller.Reset();
}

void Shutdown()
{
  s_controller.Shutdown();
  s_program_cd.reset();
}

bool IsActive()
{
  return s_controller.IsActive();
}

u32 ReadRegister(u32 width, u32 offset)
{
  return s_controller.ReadRegister(width, offset);
}

void WriteRegister(u32 width, u32 offset, u32 value, u32 pc)
{
  s_controller.WriteRegister(width, offset, value, pc);
}

DeferredStopReason ConsumeDeferredStopRequest()
{
  return s_controller.ConsumeDeferredStopRequest();
}

u8 GetActiveCommand()
{
  return s_controller.GetActiveCommand();
}

u8 GetTargetCommandOpcode()
{
  return s_controller.GetTargetCommandOpcode();
}

void DMARead(u32* data, u32 word_count)
{
  s_controller.DMARead(data, word_count);
}

bool DoState(StateWrapper& sw)
{
  return s_controller.DoState(sw);
}

} // namespace KonamiTwinkleScsi
