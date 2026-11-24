// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/video/jlip_player.h"

#include "util/state_wrapper.h"

#include "common/log.h"

#include <algorithm>

Log_SetChannel(JlipPlayer);

namespace JlipPlayer {
namespace {

constexpr u8 FRAME_SYNC = 0xFF;
constexpr u32 FRAME_ID = 2;
constexpr u32 FRAME_STATUS = 3; // In a reply, where a command has its first command byte
constexpr u32 FRAME_CHECKSUM = 10;

// A reply starts with this byte in place of the host's first FF, so it cannot be mistaken for a command.
constexpr u8 REPLY_SYNC = 0xFC;

// The commands in the frame's bytes 3 to 5.
constexpr u32 COMMAND_DEVICE_ON = 0x3E4070;
constexpr u32 COMMAND_PLAY = 0x0C4375;
constexpr u32 COMMAND_PAUSE = 0x0C436D;
constexpr u32 COMMAND_STOP = 0x0C4460;
constexpr u32 COMMAND_SEEK_CHAPTER = 0x0C5020; // Bytes 6 and 7 are the chapter's tens and ones
constexpr u32 COMMAND_NEXT_CHAPTER = 0x0C5073;
constexpr u32 COMMAND_PREVIOUS_CHAPTER = 0x0C5061;

// The chapter number of a seek command is written in decimal digits in bytes 6 to 8 of the frame.
constexpr u32 FRAME_SEEK_DIGITS = 6;
constexpr u32 SEEK_DIGIT_COUNT = 3;

u8 CalculateChecksum(const u8* frame)
{
  u32 sum = 0x80;
  for (u32 i = 0; i < FRAME_CHECKSUM; i++)
    sum -= frame[i] & 0x7F;
  return static_cast<u8>(sum & 0x7F);
}

} // namespace

Device::Device(u8 device_id) : m_device_id(device_id)
{
}

void Device::Reset()
{
  m_frame_length = 0;
  m_state = State();
}

void Device::ReceiveByte(u8 data)
{
  // Frames start with FF FF and every other byte has bit 7 clear, so an FF inside a frame starts a new one. Extra FFs
  // in front of the frame are ignored.
  if (data == FRAME_SYNC && m_frame_length == 2)
    return;
  if (data == FRAME_SYNC && m_frame_length > 2)
    m_frame_length = 0;
  if (m_frame_length < 2 && data != FRAME_SYNC)
  {
    m_frame_length = 0;
    return;
  }

  m_frame[m_frame_length++] = data;
  if (m_frame_length == FRAME_SIZE)
  {
    m_frame_length = 0;
    ProcessFrame();
  }
}

void Device::ProcessFrame()
{
  if (m_frame[FRAME_ID] != m_device_id)
    return;

  if (m_frame[FRAME_CHECKSUM] != CalculateChecksum(m_frame.data()))
  {
    DEV_LOG("[JLIP] bad checksum 0x{:02X}, expected 0x{:02X}", m_frame[FRAME_CHECKSUM], CalculateChecksum(m_frame.data()));
    return;
  }

  const u32 command = (m_frame[3] << 16) | (m_frame[4] << 8) | m_frame[5];
  ReplyStatus status = ReplyStatus::Ok;
  switch (command)
  {
    case COMMAND_DEVICE_ON:
      m_state.powered = true;
      break;

    case COMMAND_PLAY:
      DiscPlayer::Play(m_state);
      break;

    case COMMAND_PAUSE:
      m_state.transport = Transport::Paused;
      break;

    case COMMAND_STOP:
      m_state.transport = Transport::Stopped;
      break;

    case COMMAND_SEEK_CHAPTER:
      if (!SelectChapter(GetSeekChapter()))
        status = ReplyStatus::Error;
      break;

    case COMMAND_NEXT_CHAPTER:
      if (!SelectChapter(m_state.chapter + 1))
        status = ReplyStatus::Error;
      break;

    case COMMAND_PREVIOUS_CHAPTER:
      if (!SelectChapter(m_state.chapter - 1))
        status = ReplyStatus::Error;
      break;

    default:
      DEV_LOG("[JLIP] unknown command {:02X} {:02X} {:02X}", m_frame[3], m_frame[4], m_frame[5]);
      status = ReplyStatus::UnknownCommand;
      break;
  }

  SendReply(status);
}

u32 Device::GetSeekChapter() const
{
  u32 chapter = 0;
  for (u32 i = 0; i < m_seek_digits && i < SEEK_DIGIT_COUNT; i++)
    chapter = chapter * 10 + (m_frame[FRAME_SEEK_DIGITS + i] % 10);
  return chapter;
}

bool Device::SelectChapter(u32 chapter)
{
  // The digits of the command bound the number of chapters: 1 to 99 or 1 to 999.
  u32 max_chapter = 1;
  for (u32 i = 0; i < m_seek_digits; i++)
    max_chapter *= 10;

  return DiscPlayer::SeekChapter(m_state, chapter, max_chapter - 1);
}

void Device::SendReply(ReplyStatus status)
{
  if (!m_reply_handler)
    return;

  // The reply carries the device ID back and a status, and the six bytes that would hold data are zero.
  std::array<u8, FRAME_SIZE> reply = {};
  reply[0] = REPLY_SYNC;
  reply[1] = FRAME_SYNC;
  reply[FRAME_ID] = m_device_id;
  reply[FRAME_STATUS] = static_cast<u8>(status);
  reply[FRAME_CHECKSUM] = CalculateChecksum(reply.data());
  m_reply_handler(reply);
}

bool Device::DoState(StateWrapper& sw)
{
  sw.DoArray(m_frame.data(), m_frame.size());
  sw.Do(&m_frame_length);
  // A complete frame is processed as its last byte arrives, so a pending frame is always shorter than FRAME_SIZE.
  if (!DiscPlayer::DoState(sw, m_state) || (sw.IsReading() && m_frame_length >= FRAME_SIZE))
    return false;
  return !sw.HasError();
}

} // namespace JlipPlayer
