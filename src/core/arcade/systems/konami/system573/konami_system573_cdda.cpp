// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_cdda.h"

#include "core/cdrom.h"
#include "core/system.h"
#include "core/timing_event.h"
#include "util/cd_image.h"
#include "util/state_wrapper.h"

#include "common/log.h"

#include <algorithm>
#include <cstring>

Log_SetChannel(KonamiSystem573CDAudio);

namespace KonamiSystem573 {
namespace {

constexpr u32 FRAMES_PER_SECTOR = CDImage::RAW_SECTOR_SIZE / (2 * sizeof(s16));
constexpr u32 READ_AHEAD_SECTORS = 4;
constexpr u8 SELECT_MASK = 0x0f;
constexpr u8 VOLUME_MAX = 0xff;

constexpr u8 AUDIO_STATUS_PLAYING = 0x11;
constexpr u8 AUDIO_STATUS_PAUSED = 0x12;
constexpr u8 AUDIO_STATUS_COMPLETED = 0x13;
constexpr u8 AUDIO_STATUS_ERROR = 0x14;
constexpr u8 AUDIO_STATUS_NONE = 0x15;

constexpr u8 PAGE_IMMED = 0x04;
constexpr u8 PAGE_SOTC = 0x02;
constexpr u32 PAGE_BLOCKS_PER_SECOND = 6;
constexpr u32 PAGE_PORTS = 8;
constexpr u16 BLOCKS_PER_SECOND = CDImage::FRAMES_PER_SECOND;

constexpr std::array<CDAudio::Port, 4> DEFAULT_PORTS = {{{1, VOLUME_MAX}, {2, VOLUME_MAX}, {0, 0}, {0, 0}}};

// A port selects audio channel 0 (left), channel 1 (right) or the average of both.
s32 SelectChannel(u8 select, s16 left, s16 right)
{
  switch (select & 0x03)
  {
    case 1:
      return left;
    case 2:
      return right;
    case 3:
      return (static_cast<s32>(left) + static_cast<s32>(right)) / 2;
    default:
      return 0;
  }
}

} // namespace

CDAudio::CDAudio()
{
  m_event = std::make_unique<TimingEvent>("System 573 CDDA", 1, 1, &CDAudio::EventCallback, this);
  m_ports = DEFAULT_PORTS;
}

CDAudio::~CDAudio()
{
  m_event->Deactivate();
  CDROM::ClearExternalCDAudioFrames();
}

void CDAudio::SetMedia(CDImage* media)
{
  Stop();
  m_media = media;
}

void CDAudio::Reset()
{
  Stop();
  m_lba = 0;
  m_immed = true;
  m_sotc = false;
  m_ports = DEFAULT_PORTS;
}

u32 CDAudio::GetLBAOffset() const
{
  return m_media ? m_media->GetTrackStartPosition(1) : 0;
}

void CDAudio::ClearOutput()
{
  CDROM::ClearExternalCDAudioFrames();
}

bool CDAudio::QueueSector(u32 disc_lba)
{
  const CDImage::Index* index = nullptr;
  for (const CDImage::Index& entry : m_media->GetIndices())
  {
    if (disc_lba >= entry.start_lba_on_disc && (disc_lba - entry.start_lba_on_disc) < entry.length)
    {
      index = &entry;
      break;
    }
  }

  std::array<u8, CDImage::RAW_SECTOR_SIZE> raw;
  if (!index || index->mode != CDImage::TrackMode::Audio || !m_media->Seek(disc_lba) ||
      m_media->Read(CDImage::ReadMode::RawSector, 1, raw.data()) != 1)
  {
    return false;
  }

  // Audio sectors hold interleaved little-endian 16-bit left and right samples.
  std::array<u32, FRAMES_PER_SECTOR> frames;
  for (u32 i = 0; i < FRAMES_PER_SECTOR; i++)
  {
    u16 left;
    u16 right;
    std::memcpy(&left, &raw[i * 4], sizeof(left));
    std::memcpy(&right, &raw[(i * 4) + 2], sizeof(right));
    frames[i] = static_cast<u32>(left) | (static_cast<u32>(right) << 16);
  }

  CDROM::PushExternalCDAudioFrames(frames.data(), FRAMES_PER_SECTOR);
  return true;
}

void CDAudio::QueueReadAhead()
{
  while (m_read_lba < m_end_lba && m_read_lba < (m_lba + READ_AHEAD_SECTORS))
  {
    if (!QueueSector(m_read_lba))
    {
      WARNING_LOG("Audio sector {} cannot be played", m_read_lba);
      Finish(State::Error);
      return;
    }
    m_read_lba++;
  }
}

void CDAudio::Finish(State state)
{
  m_state = state;
  m_event->Deactivate();
}

CDAudio::PlayResult CDAudio::Play(u32 lba, u32 sector_count)
{
  Stop();
  if (!m_media)
    return PlayResult::ReadError;

  const u32 offset = GetLBAOffset();
  const u32 disc_lba_count = m_media->GetLBACount();
  if (static_cast<u64>(lba) + sector_count > static_cast<u64>(disc_lba_count > offset ? disc_lba_count - offset : 0))
    return PlayResult::OutOfRange;

  for (const CDImage::Index& entry : m_media->GetIndices())
  {
    const u32 disc_lba = lba + offset;
    if (disc_lba >= entry.start_lba_on_disc && (disc_lba - entry.start_lba_on_disc) < entry.length)
    {
      if (entry.mode != CDImage::TrackMode::Audio)
        return PlayResult::NotAudio;
      break;
    }
  }

  m_lba = lba + offset;
  m_read_lba = m_lba;
  m_end_lba = m_lba + sector_count;
  m_state = State::Playing;
  QueueReadAhead();
  if (m_state != State::Playing)
    return PlayResult::ReadError;

  const TickCount ticks = System::GetTicksPerSecond() / CDImage::FRAMES_PER_SECOND;
  m_event->SetInterval(ticks);
  m_event->Schedule(ticks);
  return PlayResult::Started;
}

void CDAudio::Pause()
{
  if (m_state != State::Playing)
    return;

  m_state = State::Paused;
  m_event->Deactivate();
  ClearOutput();
  m_read_lba = m_lba;
}

void CDAudio::Resume()
{
  if (m_state != State::Paused)
    return;

  m_state = State::Playing;
  QueueReadAhead();
  if (m_state != State::Playing)
    return;

  m_event->Schedule(m_event->GetInterval());
}

void CDAudio::Stop()
{
  m_event->Deactivate();
  ClearOutput();
  m_state = State::None;
}

void CDAudio::EventCallback(void* param, TickCount, TickCount)
{
  static_cast<CDAudio*>(param)->OnEvent();
}

// The sector being played advances once per sector period while the decoder stays READ_AHEAD_SECTORS ahead of it.
void CDAudio::OnEvent()
{
  m_lba++;
  if (m_lba >= m_end_lba)
  {
    m_lba = (m_end_lba > 0) ? (m_end_lba - 1) : 0;
    Finish(State::Completed);
    return;
  }

  QueueReadAhead();
}

u32 CDAudio::BuildSubChannel(u8* response, bool msf, bool current_position)
{
  u8 status = AUDIO_STATUS_NONE;
  switch (m_state)
  {
    case State::Playing:
      status = AUDIO_STATUS_PLAYING;
      break;
    case State::Paused:
      status = AUDIO_STATUS_PAUSED;
      break;
    case State::Completed:
      status = AUDIO_STATUS_COMPLETED;
      break;
    case State::Error:
      status = AUDIO_STATUS_ERROR;
      break;
    default:
      break;
  }

  // Completed and failed operations are reported once.
  if (m_state == State::Completed || m_state == State::Error)
    m_state = State::None;

  std::fill_n(response, SUB_CHANNEL_POSITION_SIZE, UINT8_C(0));
  response[1] = status;
  if (!current_position || !m_media)
    return SUB_CHANNEL_HEADER_SIZE;

  const u32 offset = GetLBAOffset();
  const CDImage::Index* index = nullptr;
  for (const CDImage::Index& entry : m_media->GetIndices())
  {
    if (m_lba >= entry.start_lba_on_disc && (m_lba - entry.start_lba_on_disc) < entry.length)
    {
      index = &entry;
      break;
    }
  }

  u32 track_start = m_lba;
  response[3] = SUB_CHANNEL_POSITION_SIZE - SUB_CHANNEL_HEADER_SIZE;
  response[4] = 0x01;
  if (index)
  {
    track_start = m_media->GetTrack(index->track_number).start_lba;
    response[5] = static_cast<u8>((1u << 4) | (index->control.bits >> 4)); // ADR 1, control from the Q channel
    response[6] = static_cast<u8>(index->track_number);
    response[7] = static_cast<u8>(index->index_number);
  }

  const u32 relative = (m_lba > track_start) ? (m_lba - track_start) : 0;
  if (msf)
  {
    const CDImage::Position absolute = CDImage::Position::FromLBA(m_lba);
    const CDImage::Position track = CDImage::Position::FromLBA(relative);
    response[9] = absolute.minute;
    response[10] = absolute.second;
    response[11] = absolute.frame;
    response[13] = track.minute;
    response[14] = track.second;
    response[15] = track.frame;
  }
  else
  {
    const u32 absolute = m_lba - std::min(m_lba, offset);
    for (u32 i = 0; i < 4; i++)
    {
      response[8 + i] = static_cast<u8>(absolute >> (24 - (i * 8)));
      response[12 + i] = static_cast<u8>(relative >> (24 - (i * 8)));
    }
  }

  return SUB_CHANNEL_POSITION_SIZE;
}

void CDAudio::GetModePage(std::array<u8, MODE_PAGE_SIZE>& page) const
{
  page.fill(0);
  page[0] = MODE_PAGE_CODE;
  page[1] = MODE_PAGE_SIZE - 2;
  page[2] = (m_immed ? PAGE_IMMED : 0) | (m_sotc ? PAGE_SOTC : 0);
  page[PAGE_BLOCKS_PER_SECOND] = static_cast<u8>(BLOCKS_PER_SECOND >> 8);
  page[PAGE_BLOCKS_PER_SECOND + 1] = static_cast<u8>(BLOCKS_PER_SECOND);
  for (u32 i = 0; i < m_ports.size(); i++)
  {
    page[PAGE_PORTS + (i * 2)] = m_ports[i].select;
    page[PAGE_PORTS + (i * 2) + 1] = m_ports[i].volume;
  }
}

void CDAudio::SetModePage(const std::array<u8, MODE_PAGE_SIZE>& page)
{
  m_immed = (page[2] & PAGE_IMMED) != 0;
  m_sotc = (page[2] & PAGE_SOTC) != 0;
  for (u32 i = 0; i < m_ports.size(); i++)
  {
    m_ports[i].select = page[PAGE_PORTS + (i * 2)] & SELECT_MASK;
    m_ports[i].volume = page[PAGE_PORTS + (i * 2) + 1];
  }
}

void CDAudio::MixFrame(s16 left, s16 right, s32* output_left, s32* output_right) const
{
  *output_left = (SelectChannel(m_ports[0].select, left, right) * static_cast<s32>(m_ports[0].volume)) / VOLUME_MAX;
  *output_right = (SelectChannel(m_ports[1].select, left, right) * static_cast<s32>(m_ports[1].volume)) / VOLUME_MAX;
}

bool CDAudio::DoState(StateWrapper& sw)
{
  u8 state = static_cast<u8>(m_state);
  sw.Do(&state);
  sw.Do(&m_lba);
  sw.Do(&m_read_lba);
  sw.Do(&m_end_lba);
  sw.Do(&m_immed);
  sw.Do(&m_sotc);
  for (Port& port : m_ports)
  {
    sw.Do(&port.select);
    sw.Do(&port.volume);
  }

  bool event_active = m_event->IsActive();
  TickCount interval = m_event->GetInterval();
  sw.Do(&event_active);
  sw.Do(&interval);
  if (sw.IsReading())
  {
    if (sw.HasError() || state > static_cast<u8>(State::Error) || interval <= 0 ||
        event_active != (state == static_cast<u8>(State::Playing)))
    {
      return false;
    }

    // A play in progress lies on the disc, with the read-ahead between the current and end sectors.
    if ((state == static_cast<u8>(State::Playing) || state == static_cast<u8>(State::Paused)) &&
        (!m_media || m_end_lba > m_media->GetLBACount() || m_lba > m_end_lba || m_read_lba < m_lba ||
         m_read_lba > m_end_lba || m_read_lba - m_lba > READ_AHEAD_SECTORS))
    {
      return false;
    }
    m_state = static_cast<State>(state);
    m_event->SetInterval(interval);
    if (event_active)
      m_event->Schedule(interval);
    else
      m_event->Deactivate();
  }

  return CDROM::DoExternalCDAudioState(sw) && !sw.HasError();
}

} // namespace KonamiSystem573
