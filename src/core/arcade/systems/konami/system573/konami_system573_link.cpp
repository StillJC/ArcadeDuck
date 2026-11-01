// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_link.h"

#include "common/log.h"

Log_SetChannel(KonamiSystem573Link);

namespace KonamiSystem573 {

bool ClubLink::Open(std::string_view session)
{
  if (!m_bridge.Open(session, this))
    return false;

  SIO::AttachDevice(this);
  SIO::SetModemInputs(false, true);
  INFO_LOG("[S573] Club link on SIO1 as cabinet {}", m_bridge.GetCabinetID());
  return true;
}

void ClubLink::Close()
{
  if (!m_bridge.IsOpen())
    return;

  SIO::AttachDevice(nullptr);
  m_bridge.Close();
}

// SIO1 comes out of reset with RTS low.
void ClubLink::Reset()
{
  if (!m_bridge.IsOpen())
    return;

  SIO::SetModemInputs(false, true);
  m_bridge.Reset();
}

void ClubLink::ProcessFrame()
{
  m_bridge.ProcessFrame();
}

void ClubLink::OnByteTransmitted(u8 data)
{
  m_bridge.Transmit(data);
}

void ClubLink::OnModemOutputsChanged(bool dtr, bool rts)
{
  SIO::SetModemInputs(rts, true);
  m_bridge.SetLines(dtr, rts);
}

void ClubLink::ReceiveByte(u8 data)
{
  SIO::QueueReceiveByte(data);
}

void ClubLink::SetPeerLines(bool, bool)
{
}

u32 ClubLink::GetBitRate() const
{
  return SIO::GetBitRate();
}

} // namespace KonamiSystem573
