// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/twinkle/konami_twinkle_link.h"

#include "core/arcade/arcade_link.h"
#include "core/arcade/arcade_serial_link.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_uart.h"
#include "core/sio.h"
#include "core/timing_event.h"

#include "common/log.h"

#include <deque>
#include <memory>

Log_SetChannel(KonamiTwinkleLink);

namespace KonamiTwinkleLink {
namespace {

class LinkPort final : public SIO::SerialDevice, public Arcade::Link::SerialBridge::Port
{
public:
  void OnByteTransmitted(u8 data) override;
  void OnModemOutputsChanged(bool dtr, bool rts) override;

  void ReceiveByte(u8 data) override;
  void SetPeerLines(bool dtr, bool rts) override;
  u32 GetBitRate() const override;
};

bool s_active = false;
Port s_port = Port::SIO1;
Arcade::Link::SerialBridge s_bridge;
LinkPort s_link_port;

// UART2 takes received bytes straight into its FIFO, so they are spaced out here at its character rate.
// The peer sends at the same rate, so the backlog holds about a frame of bytes. A backlog of more than the largest
// link message is not draining, and further bytes are lost as in a receiver overrun.
constexpr size_t MAX_UART2_LINE_BYTES = Arcade::Link::Transport::MAX_MESSAGE_SIZE;
std::deque<u8> s_uart2_line;
std::unique_ptr<TimingEvent> s_uart2_event;
bool s_uart2_overrun = false;

void ScheduleUART2Delivery()
{
  if (!s_uart2_event->IsActive() && !s_uart2_line.empty())
    s_uart2_event->Schedule(KonamiTwinkleUART::GetCharacterTicks());
}

void UART2DeliveryEvent(void*, TickCount, TickCount)
{
  s_uart2_event->Deactivate();
  if (s_uart2_line.empty())
    return;

  KonamiTwinkleUART::ReceiveNetworkByte(s_uart2_line.front());
  s_uart2_line.pop_front();
  s_uart2_overrun = false;
  ScheduleUART2Delivery();
}

void LinkPort::OnByteTransmitted(u8 data)
{
  s_bridge.Transmit(data);
}

void LinkPort::OnModemOutputsChanged(bool dtr, bool rts)
{
  s_bridge.SetLines(dtr, rts);
}

void LinkPort::ReceiveByte(u8 data)
{
  if (s_port == KonamiTwinkleLink::Port::SIO1)
  {
    SIO::QueueReceiveByte(data);
  }
  else
  {
    if (s_uart2_line.size() >= MAX_UART2_LINE_BYTES)
    {
      if (!s_uart2_overrun)
        WARNING_LOG("[TWINKLE] UART2 link backlog of {} bytes is full, received bytes are lost", s_uart2_line.size());
      s_uart2_overrun = true;
      return;
    }

    s_uart2_line.push_back(data);
    ScheduleUART2Delivery();
  }
}

// The peer's DTR/RTS drive our DSR/CTS (and DCD on UART2), as through a null-modem cable.
void LinkPort::SetPeerLines(bool dtr, bool rts)
{
  if (s_port == KonamiTwinkleLink::Port::SIO1)
    SIO::SetModemInputs(rts, dtr);
  else
    KonamiTwinkleUART::SetNetworkModemInputs(rts, dtr, dtr);
}

u32 LinkPort::GetBitRate() const
{
  return (s_port == KonamiTwinkleLink::Port::SIO1) ? SIO::GetBitRate() : KonamiTwinkleUART::GetBitRate();
}

} // namespace

void Initialize(Port port)
{
  Shutdown();

  s_port = port;
  if (port == Port::UART2)
  {
    s_uart2_event = std::make_unique<TimingEvent>("Twinkle Link Receive", 1, 1, UART2DeliveryEvent, nullptr);
    s_uart2_event->Deactivate();
  }

  if (!s_bridge.Open(port == Port::UART2 ? CLUB_1_SESSION : CLUB_2_SESSION, &s_link_port))
  {
    s_uart2_event.reset();
    return;
  }

  s_active = true;
  if (port == Port::SIO1)
    SIO::AttachDevice(&s_link_port);

  INFO_LOG("[TWINKLE] network link on {} as cabinet {}", port == Port::SIO1 ? "SIO1" : "UART2",
           s_bridge.GetCabinetID());
  Reset();
}

void Reset()
{
  if (!s_active)
    return;

  s_uart2_line.clear();
  s_uart2_overrun = false;
  if (s_uart2_event)
    s_uart2_event->Deactivate();
  s_bridge.Reset();
}

void Shutdown()
{
  if (s_active && s_port == Port::SIO1)
    SIO::AttachDevice(nullptr);

  s_bridge.Close();
  if (s_uart2_event)
    s_uart2_event->Deactivate();
  s_uart2_event.reset();
  s_uart2_line.clear();
  s_uart2_overrun = false;
  s_active = false;
}

bool IsActive()
{
  return s_active;
}

void ProcessFrame()
{
  if (s_active)
    s_bridge.ProcessFrame();
}

void OnUART2Transmit(u8 data)
{
  if (s_active)
    s_bridge.Transmit(data);
}

void OnUART2ModemOutputs(bool dtr, bool rts)
{
  if (s_active)
    s_bridge.SetLines(dtr, rts);
}

} // namespace KonamiTwinkleLink
