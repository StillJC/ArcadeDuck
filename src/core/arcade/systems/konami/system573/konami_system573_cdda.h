// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <memory>

class CDImage;
class StateWrapper;
class TimingEvent;

namespace KonamiSystem573 {

// Audio playback of the CR-589 drive: PLAY AUDIO, PAUSE/RESUME and the position and status of READ SUB-CHANNEL,
// together with the CD audio control mode page that routes the two audio channels to the line outputs.
//
// Addresses at this interface are logical block addresses, 0 being the first sector of track 1. The drive plays
// 75 sectors per second of emulated time and feeds the decoded frames to the external CD audio path of the SPU.
class CDAudio
{
public:
  static constexpr u32 SUB_CHANNEL_HEADER_SIZE = 4;
  static constexpr u32 SUB_CHANNEL_POSITION_SIZE = 16;
  static constexpr u32 MODE_PAGE_SIZE = 16;
  static constexpr u8 MODE_PAGE_CODE = 0x0e;

  enum class PlayResult : u8
  {
    Started,
    OutOfRange,
    NotAudio,
    ReadError,
  };

  struct Port
  {
    u8 select;
    u8 volume;
  };

  CDAudio();
  ~CDAudio();

  // The media is owned by the caller. Changing it stops playback.
  void SetMedia(CDImage* media);
  // Stops playback and restores the power-on audio control page.
  void Reset();

  PlayResult Play(u32 lba, u32 sector_count);
  void Pause();
  void Resume();
  void Stop();

  // Builds the READ SUB-CHANNEL response and returns its size. The current position is returned only when
  // current_position is set. A completed or failed play operation is reported once.
  [[nodiscard]] u32 BuildSubChannel(u8* response, bool msf, bool current_position);

  // Audio control page (0x0E), as the 16 bytes of the page.
  void GetModePage(std::array<u8, MODE_PAGE_SIZE>& page) const;
  void SetModePage(const std::array<u8, MODE_PAGE_SIZE>& page);

  void MixFrame(s16 left, s16 right, s32* output_left, s32* output_right) const;

  // Play position and the decoded frames not yet played, so audio continues from the same sample.
  bool DoState(StateWrapper& sw);

private:
  enum class State : u8
  {
    None,
    Playing,
    Paused,
    Completed,
    Error,
  };

  static void EventCallback(void* param, TickCount ticks, TickCount ticks_late);

  void OnEvent();
  void Finish(State state);
  void ClearOutput();
  void QueueReadAhead();
  [[nodiscard]] bool QueueSector(u32 disc_lba);
  [[nodiscard]] u32 GetLBAOffset() const;

  CDImage* m_media = nullptr;
  std::unique_ptr<TimingEvent> m_event;

  State m_state = State::None;
  u32 m_lba = 0;      // disc position of the sector being played
  u32 m_read_lba = 0; // next sector to decode
  u32 m_end_lba = 0;

  bool m_immed = true;
  bool m_sotc = false;
  std::array<Port, 4> m_ports{};
};

} // namespace KonamiSystem573
