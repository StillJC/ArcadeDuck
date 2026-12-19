// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_link.h"

#include "core/system.h"

#include "common/log.h"

Log_SetChannel(KonamiSystem573Link);

namespace KonamiSystem573 {

namespace {
constexpr TickCount LINK_POLL_INTERVAL = System::MASTER_CLOCK / 4000;
} // namespace

bool CabinetLink::Open(std::string_view session)
{
  if (!m_bridge.Open(session, this))
    return false;

  if (session == "punchmania2")
  {
    m_poll_event = std::make_unique<TimingEvent>("Punch Mania 2 Link", LINK_POLL_INTERVAL, LINK_POLL_INTERVAL,
                                                &CabinetLink::PollEvent, this);
    m_poll_event->Deactivate();
  }

  SIO::AttachDevice(this);
  SIO::SetModemInputs(false, true);
  INFO_LOG("[S573] Cabinet link on SIO1 as cabinet {}", m_bridge.GetCabinetID());
  return true;
}

void CabinetLink::Close()
{
  if (!m_bridge.IsOpen())
    return;

  if (m_poll_event)
  {
    m_poll_event->Deactivate();
    m_poll_event.reset();
  }

  SIO::AttachDevice(nullptr);
  m_bridge.Close();
}

// SIO1 comes out of reset with RTS low.
void CabinetLink::Reset()
{
  if (!m_bridge.IsOpen())
    return;

  SIO::SetModemInputs(false, true);
  if (m_poll_event)
    m_poll_event->Deactivate();
  m_bridge.Reset();
}

void CabinetLink::ProcessFrame()
{
  if (!m_poll_event)
  {
    m_bridge.ProcessFrame();
    return;
  }

  if (!m_poll_event->IsActive())
    m_poll_event->Schedule(LINK_POLL_INTERVAL);
}

void CabinetLink::PollEvent(void* param, TickCount, TickCount)
{
  CabinetLink* const link = static_cast<CabinetLink*>(param);
  link->m_poll_event->Schedule(LINK_POLL_INTERVAL);
  link->m_bridge.ProcessFrame();
}

void CabinetLink::OnByteTransmitted(u8 data)
{
  m_bridge.Transmit(data);
}

// NOTE: The link cable's wiring is not documented and MAME does not emulate the link. The port's RTS is looped back to
// its own CTS with DSR held high, and the peer's lines are not used.
void CabinetLink::OnModemOutputsChanged(bool dtr, bool rts)
{
  SIO::SetModemInputs(rts, true);
  m_bridge.SetLines(dtr, rts);
}

void CabinetLink::ReceiveByte(u8 data)
{
  SIO::QueueReceiveByte(data);
}

void CabinetLink::SetPeerLines(bool, bool)
{
}

u32 CabinetLink::GetBitRate() const
{
  return SIO::GetBitRate();
}

} // namespace KonamiSystem573
