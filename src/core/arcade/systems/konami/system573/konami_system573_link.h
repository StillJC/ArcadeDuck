// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/arcade_serial_link.h"
#include "core/sio.h"
#include "core/types.h"

#include <string_view>

namespace KonamiSystem573 {

// DDR side of the beatmania IIDX Club link: SIO1 through the security cassette's network port.
//
// The cassette ties RTS back to CTS, so CTS follows the cabinet's own RTS. DSR keeps the asserted level of an open
// port. Which of the IIDX cabinet's lines the cable carries to this side is not known, so the peer's DTR/RTS drive
// nothing here; the cabinet's own DTR/RTS are still sent for the IIDX side.
class ClubLink final : public SIO::SerialDevice, public Arcade::Link::SerialBridge::Port
{
public:
  // Joins the session and takes SIO1 when System Link is enabled. Returns false when linking is disabled.
  bool Open(std::string_view session);
  void Close();
  void Reset();
  void ProcessFrame();

  void OnByteTransmitted(u8 data) override;
  void OnModemOutputsChanged(bool dtr, bool rts) override;

  void ReceiveByte(u8 data) override;
  void SetPeerLines(bool dtr, bool rts) override;
  u32 GetBitRate() const override;

private:
  Arcade::Link::SerialBridge m_bridge;
};

} // namespace KonamiSystem573
