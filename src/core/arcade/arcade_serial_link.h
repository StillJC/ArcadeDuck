// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/arcade_link.h"
#include "core/types.h"

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace Arcade::Link {

// Carries one serial port's line between linked cabinets: the bytes the guest transmits, its DTR/RTS outputs and the
// line rate it transmits at, in the order they happened. The receiving side frames each byte at its own rate; a byte
// sent at a rate the receiver cannot frame does not arrive.
class SerialBridge
{
public:
  // The local serial port the bridge feeds.
  class Port
  {
  public:
    virtual ~Port() = default;

    // A byte the receiver framed. It still takes the receiver's character time to arrive.
    virtual void ReceiveByte(u8 data) = 0;

    // The peer's DTR and RTS outputs. How they reach this port's modem inputs depends on the cable.
    virtual void SetPeerLines(bool dtr, bool rts) = 0;

    // The line rate the port is programmed for, in bit/s; 0 while it is not known.
    virtual u32 GetBitRate() const = 0;
  };

  SerialBridge();
  ~SerialBridge();

  // Joins the session when System Link is enabled. Returns false when linking is disabled.
  bool Open(std::string_view session, Port* port);
  void Close();
  bool IsOpen() const { return static_cast<bool>(m_transport); }
  u8 GetCabinetID() const;
  bool HasPeer() const { return m_peer_mask != 0; }

  // A byte left the transmitter.
  void Transmit(u8 data);

  // The guest changed its DTR or RTS output.
  void SetLines(bool dtr, bool rts);

  // The cabinet reset: its outputs drop and anything not yet sent is lost. The peer keeps its own lines.
  void Reset();

  // Sends what was transmitted since the last call and delivers what the peers sent.
  void ProcessFrame();

private:
  void AppendLines();
  void AppendRate(u32 rate);
  void ApplyPeerLines();
  void ProcessMessage(const std::vector<u8>& message);
  void DeliverByte(u8 data);

  std::unique_ptr<Transport> m_transport;
  Port* m_port = nullptr;

  u8 m_local_lines = 0;
  u8 m_peer_lines = 0;
  u32 m_sent_rate = 0;
  u32 m_peer_rate = 0;
  u32 m_peer_mask = 0;
  u32 m_dropped_bytes = 0;
  std::vector<u8> m_outgoing;
  size_t m_open_data_record = SIZE_MAX;
};

} // namespace Arcade::Link
