// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/video/ascii_player.h"

#include "util/state_wrapper.h"

#include "common/log.h"

#include <cstring>
#include <string_view>

Log_SetChannel(AsciiPlayer);

namespace AsciiPlayer {
namespace {

constexpr u8 STX = 0x02;
constexpr u8 ETX = 0x03;
constexpr u8 COMMAND_START = '>';
constexpr u8 COMMAND_SEPARATOR = 'c';

// Positions in the body of a frame.
constexpr u32 COMMAND_OFFSET = 1;
constexpr u32 COMMAND_SIZE = 3;
constexpr u32 SEPARATOR_OFFSET = 4;
constexpr u32 PARAMETER_OFFSET = 5;
constexpr u32 PARAMETER_SIZE = 8;
constexpr u32 CHECKSUM_OFFSET = 13;

// A skip parameter starts with a letter: G and three digits go to that chapter, N to the next one and P to the
// previous one.
constexpr u8 SEEK_CHAPTER = 'G';
constexpr u8 SKIP_NEXT = 'N';
constexpr u8 SKIP_PREVIOUS = 'P';
constexpr u32 SEEK_DIGITS = 3;
constexpr u32 MAX_CHAPTER = 999;

int HexValue(u8 c)
{
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  return -1;
}

} // namespace

void Device::Reset()
{
  m_body_length = 0;
  m_in_frame = false;
  m_state = DiscPlayer::State();
}

void Device::ReceiveByte(u8 data)
{
  if (data == STX)
  {
    m_in_frame = true;
    m_body_length = 0;
    return;
  }

  if (!m_in_frame)
    return;

  if (data == ETX)
  {
    m_in_frame = false;
    if (m_body_length == BODY_SIZE)
      ProcessFrame();
    return;
  }

  if (m_body_length < BODY_SIZE)
    m_body[m_body_length++] = data;
  else
    m_in_frame = false;
}

void Device::ProcessFrame()
{
  if (m_body[0] != COMMAND_START || m_body[SEPARATOR_OFFSET] != COMMAND_SEPARATOR)
    return;

  u32 sum = 0;
  for (u32 i = 0; i < CHECKSUM_OFFSET; i++)
    sum += m_body[i];

  const int high = HexValue(m_body[CHECKSUM_OFFSET]);
  const int low = HexValue(m_body[CHECKSUM_OFFSET + 1]);
  if (high < 0 || low < 0 || ((high << 4) | low) != static_cast<int>(sum & 0xFF))
  {
    DEV_LOG("[ASCII] bad checksum {}{}, expected {:02X}", static_cast<char>(m_body[CHECKSUM_OFFSET]),
            static_cast<char>(m_body[CHECKSUM_OFFSET + 1]), sum & 0xFF);
    return;
  }

  const std::string_view command(reinterpret_cast<const char*>(&m_body[COMMAND_OFFSET]), COMMAND_SIZE);
  const std::string_view parameter(reinterpret_cast<const char*>(&m_body[PARAMETER_OFFSET]), PARAMETER_SIZE);

  if (command == "POW")
  {
    if (parameter.starts_with("ON"))
      m_state.powered = true;
    else if (parameter.starts_with("OFF"))
      m_state.powered = false;
  }
  else if (command == "PLY")
  {
    if (parameter.starts_with("FWD"))
      DiscPlayer::Play(m_state);
    else if (parameter.starts_with("PAU"))
      m_state.transport = DiscPlayer::Transport::Paused;
    else
      DEV_LOG("[ASCII] unknown play mode '{}'", parameter);
  }
  else if (command == "STP")
  {
    m_state.transport = DiscPlayer::Transport::Stopped;
  }
  else if (command == "SKP" && parameter[0] == SEEK_CHAPTER)
  {
    u32 chapter = 0;
    for (u32 i = 1; i <= SEEK_DIGITS; i++)
      chapter = chapter * 10 + (static_cast<u32>(parameter[i] - '0') % 10);
    DiscPlayer::SeekChapter(m_state, chapter, MAX_CHAPTER);
  }
  else if (command == "SKP" && parameter[0] == SKIP_NEXT)
  {
    DiscPlayer::SeekChapter(m_state, m_state.chapter + 1, MAX_CHAPTER);
  }
  else if (command == "SKP" && parameter[0] == SKIP_PREVIOUS)
  {
    DiscPlayer::SeekChapter(m_state, m_state.chapter - 1, MAX_CHAPTER);
  }
  else if (command != "SET")
  {
    // SET carries a player setting the picture does not depend on.
    DEV_LOG("[ASCII] unknown command '{}' parameter '{}'", command, parameter);
  }
}

bool Device::DoState(StateWrapper& sw)
{
  sw.DoArray(m_body.data(), m_body.size());
  sw.Do(&m_body_length);
  sw.Do(&m_in_frame);
  if (!DiscPlayer::DoState(sw, m_state) || (sw.IsReading() && m_body_length > BODY_SIZE))
    return false;
  return !sw.HasError();
}

} // namespace AsciiPlayer
