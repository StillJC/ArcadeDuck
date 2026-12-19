// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/devices/video/disc_player.h"
#include "core/types.h"

#include <array>
#include <functional>

class StateWrapper;

namespace JlipPlayer {

using Transport = DiscPlayer::Transport;
using State = DiscPlayer::State;

// The control side of a disc player on a JLIP-style serial link. Commands are 11 byte frames, FF FF, the device ID,
// six command bytes and a checksum. The device tracks the logical player state and does not know about any disc. It
// answers each frame addressed to it only if a reply handler is set; a host that never reads the link, like 2nd Style,
// does not need one.
class Device
{
public:
  static constexpr u32 FRAME_SIZE = 11;

  // The status in a reply's fourth byte.
  enum class ReplyStatus : u8
  {
    UnknownCommand = 1,
    Ok = 3,
    Error = 5,
  };

  using ReplyHandler = std::function<void(const std::array<u8, FRAME_SIZE>& frame)>;

  explicit Device(u8 device_id);

  void SetReplyHandler(ReplyHandler handler) { m_reply_handler = std::move(handler); }

  // How many digits a chapter number has in a seek command. A Video CD player takes two, with the digits in the first
  // two of the three places, and a DVD player three.
  void SetSeekDigits(u32 digits) { m_seek_digits = digits; }

  void Reset();

  // A byte the host sent.
  void ReceiveByte(u8 data);

  const State& GetState() const { return m_state; }

  bool DoState(StateWrapper& sw);

  // Whether the player accepts bytes, which is what the host sees as the CTS line.
  bool IsReadyForCommands() const { return true; }

private:
  void ProcessFrame();
  bool SelectChapter(u32 chapter);
  u32 GetSeekChapter() const;
  void SendReply(ReplyStatus status);

  u8 m_device_id;
  std::array<u8, FRAME_SIZE> m_frame = {};
  u32 m_frame_length = 0;
  State m_state;
  u32 m_seek_digits = 2;
  ReplyHandler m_reply_handler;
};

} // namespace JlipPlayer
