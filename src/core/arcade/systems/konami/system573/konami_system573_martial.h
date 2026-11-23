// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/sio.h"
#include "core/types.h"

#include <span>
#include <vector>

class StateWrapper;

namespace KonamiSystem573 {

// Martial Beat cabinet I/O on the console's second serial port, at 38400 bit/s.
//
// The console and its I/O nodes form a ring: each packet the console sends comes back to it through the nodes,
// followed by the reply of the node it addresses. A packet is 0xAA, a command (0xAA to the bus, 0x00 to a node), the
// node address, a sub-command, the payload length, the payload and the 8-bit sum of the bytes after the first.
// Enumeration carries a count each node increments, and nodes are addressed from 1. Once started, the node streams
// its 42 beam sensors without being asked: six bytes of seven sensors and their 7-bit sum, the first byte marked
// with bit 7.
class MartialBeatIO final : public SIO::SerialDevice
{
public:
  void Reset();

  // Streams the sensors for about a video frame of line time.
  void ProcessFrame();

  void OnByteTransmitted(u8 data) override;

  // The request being received. Bytes already sent back are on the SIO line, which the board saves.
  bool DoState(StateWrapper& sw);

private:
  void ReceivePacket();
  void Send(std::span<const u8> data);
  void SendReply(u8 command, std::span<const u8> payload, u8 length);

  std::vector<u8> m_packet;
  bool m_streaming = false;
};

} // namespace KonamiSystem573
