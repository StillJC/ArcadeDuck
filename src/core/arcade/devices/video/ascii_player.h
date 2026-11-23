// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/devices/video/disc_player.h"
#include "core/types.h"

#include <array>

class StateWrapper;

namespace AsciiPlayer {

// The control side of the JVC XV-S1100 DVD player, which takes its commands as text. 7th and 8th Style use it when
// the cabinet is set up for that player (8th Style's DVD CHECK names it), and the JLIP XV-D701 otherwise. A command is
// STX, '>', a three letter command, 'c', eight characters of parameter, the sum of all the characters from the '>' on
// as two hexadecimal digits, and ETX. The device tracks the logical player state, does not know about any disc, and
// does not answer: the hosts that use this link never read from it.
class Device
{
public:
  void Reset();

  // A byte the host sent.
  void ReceiveByte(u8 data);

  const DiscPlayer::State& GetState() const { return m_state; }

  bool DoState(StateWrapper& sw);

private:
  // Everything between STX and ETX: '>', command, 'c', parameter and checksum.
  static constexpr u32 BODY_SIZE = 15;

  void ProcessFrame();

  std::array<u8, BODY_SIZE> m_body = {};
  u32 m_body_length = 0;
  bool m_in_frame = false;
  DiscPlayer::State m_state;
};

} // namespace AsciiPlayer
