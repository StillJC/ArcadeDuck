// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/arcade_serial_link.h"
#include "core/sio.h"
#include "core/timing_event.h"
#include "core/types.h"

#include <string_view>

namespace KonamiSystem573 {

// Cabinet link on SIO1, joined to a System Link session: the DDR side of the beatmania IIDX Club link, through the
// security cassette's network port, and the session link between Guitar Freaks and DrumMania cabinets.
//
// The Club cassette ties RTS back to CTS, so CTS follows the cabinet's own RTS. DSR keeps the asserted level of an
// open port. Which of the other cabinet's lines the cable carries is not known, so the peer's DTR/RTS drive nothing
// here; the cabinet's own DTR/RTS are still sent.
// NOTE: The Guitar Freaks / DrumMania cable is not documented; its sessions run with the same line levels.
class CabinetLink final : public SIO::SerialDevice, public Arcade::Link::SerialBridge::Port
{
public:
  // Joins the session and takes SIO1 when System Link is enabled. Returns false when linking is disabled.
  bool Open(std::string_view session);
  void Close();
  void Reset();
  void ProcessFrame();
  bool HasPeer() const { return m_bridge.HasPeer(); }

  void OnByteTransmitted(u8 data) override;
  void OnModemOutputsChanged(bool dtr, bool rts) override;

  void ReceiveByte(u8 data) override;
  void SetPeerLines(bool dtr, bool rts) override;
  u32 GetBitRate() const override;

private:
  static void PollEvent(void* param, TickCount ticks, TickCount ticks_late);

  Arcade::Link::SerialBridge m_bridge;
  std::unique_ptr<TimingEvent> m_poll_event;
};

} // namespace KonamiSystem573
