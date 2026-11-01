// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/twinkle/konami_twinkle_link.h"

#include "core/arcade/arcade_link.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_uart.h"
#include "core/sio.h"
#include "core/timing_event.h"

#include "common/log.h"

#include <algorithm>
#include <deque>
#include <memory>
#include <vector>

Log_SetChannel(KonamiTwinkleLink);

namespace KonamiTwinkleLink {
namespace {

// A link message is a run of records in the order the events happened on the sending cabinet's port.
constexpr u8 RECORD_DATA = 'D';  // Count, then that many bytes the guest transmitted
constexpr u8 RECORD_LINES = 'L'; // Bit 0 DTR, bit 1 RTS
constexpr u8 LINE_DTR = 0x01;
constexpr u8 LINE_RTS = 0x02;
constexpr size_t MAX_DATA_RECORD = 255;

// The DDR side of each Club generation joins the same session.
constexpr const char* CLUB_1_SESSION = "iidx-ddr-club-1";
constexpr const char* CLUB_2_SESSION = "iidx-ddr-club-2";

class SIO1Device final : public SIO::SerialDevice
{
public:
  void OnByteTransmitted(u8 data) override;
  void OnModemOutputsChanged(bool dtr, bool rts) override;
};

bool s_active = false;
Port s_port = Port::SIO1;
std::unique_ptr<Arcade::Link::Transport> s_transport;
SIO1Device s_sio1_device;

u8 s_local_lines = 0;
u8 s_peer_lines = 0;
u32 s_peer_mask = 0;
std::vector<u8> s_outgoing;
size_t s_open_data_record = SIZE_MAX;

// UART2 takes received bytes straight into its FIFO, so they are spaced out here at its character rate.
std::deque<u8> s_uart2_line;
std::unique_ptr<TimingEvent> s_uart2_event;

void AppendData(u8 data)
{
  if (s_open_data_record == SIZE_MAX || s_outgoing[s_open_data_record + 1] == MAX_DATA_RECORD)
  {
    s_open_data_record = s_outgoing.size();
    s_outgoing.push_back(RECORD_DATA);
    s_outgoing.push_back(0);
  }

  s_outgoing.push_back(data);
  s_outgoing[s_open_data_record + 1]++;
}

void AppendLines()
{
  s_outgoing.push_back(RECORD_LINES);
  s_outgoing.push_back(s_local_lines);
  s_open_data_record = SIZE_MAX;
}

void SetLocalLines(bool dtr, bool rts)
{
  s_local_lines = static_cast<u8>((dtr ? LINE_DTR : 0) | (rts ? LINE_RTS : 0));
  AppendLines();
}

void ApplyPeerLines()
{
  const bool dtr = (s_peer_lines & LINE_DTR) != 0;
  const bool rts = (s_peer_lines & LINE_RTS) != 0;
  if (s_port == Port::SIO1)
    SIO::SetModemInputs(rts, dtr);
  else
    KonamiTwinkleUART::SetNetworkModemInputs(rts, dtr, dtr);
}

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
  ScheduleUART2Delivery();
}

void DeliverByte(u8 data)
{
  if (s_port == Port::SIO1)
  {
    SIO::QueueReceiveByte(data);
  }
  else
  {
    s_uart2_line.push_back(data);
    ScheduleUART2Delivery();
  }
}

void ProcessMessage(const std::vector<u8>& message)
{
  size_t pos = 0;
  while (pos + 2 <= message.size())
  {
    const u8 type = message[pos];
    const u8 value = message[pos + 1];
    pos += 2;
    if (type == RECORD_LINES)
    {
      s_peer_lines = value;
      ApplyPeerLines();
    }
    else if (type == RECORD_DATA && pos + value <= message.size())
    {
      for (u32 i = 0; i < value; i++)
        DeliverByte(message[pos + i]);
      pos += value;
    }
    else
    {
      WARNING_LOG("Malformed link message, {} bytes dropped", message.size() - pos);
      return;
    }
  }
}

void SIO1Device::OnByteTransmitted(u8 data)
{
  AppendData(data);
}

void SIO1Device::OnModemOutputsChanged(bool dtr, bool rts)
{
  SetLocalLines(dtr, rts);
}

} // namespace

void Initialize(Port port)
{
  Shutdown();

  s_transport = Arcade::Link::CreateTransport(port == Port::UART2 ? CLUB_1_SESSION : CLUB_2_SESSION);
  if (!s_transport)
    return;

  s_active = true;
  s_port = port;
  if (port == Port::SIO1)
  {
    SIO::AttachDevice(&s_sio1_device);
  }
  else
  {
    s_uart2_event = std::make_unique<TimingEvent>("Twinkle Link Receive", 1, 1, UART2DeliveryEvent, nullptr);
    s_uart2_event->Deactivate();
  }

  INFO_LOG("[TWINKLE] network link on {} as cabinet {}", port == Port::SIO1 ? "SIO1" : "UART2",
           s_transport->GetCabinetID());
  Reset();
}

void Reset()
{
  if (!s_active)
    return;

  // The cabinet's outputs drop with its reset. The peer keeps whatever its own outputs are.
  s_local_lines = 0;
  s_outgoing.clear();
  s_open_data_record = SIZE_MAX;
  AppendLines();
  s_uart2_line.clear();
  if (s_uart2_event)
    s_uart2_event->Deactivate();
  ApplyPeerLines();
}

void Shutdown()
{
  if (s_active && s_port == Port::SIO1)
    SIO::AttachDevice(nullptr);

  s_transport.reset();
  if (s_uart2_event)
    s_uart2_event->Deactivate();
  s_uart2_event.reset();
  s_uart2_line.clear();
  s_outgoing.clear();
  s_open_data_record = SIZE_MAX;
  s_local_lines = 0;
  s_peer_lines = 0;
  s_peer_mask = 0;
  s_active = false;
}

void ProcessFrame()
{
  if (!s_active)
    return;

  const u32 self = 1u << (s_transport->GetCabinetID() - 1);
  const u32 peers = s_transport->GetConnectedMask() & ~self;
  if (peers != s_peer_mask)
  {
    // A newly connected peer learns our line state; a lost peer leaves an open cable.
    if (peers & ~s_peer_mask)
      AppendLines();
    if (peers == 0)
    {
      s_peer_lines = 0;
      ApplyPeerLines();
    }
    s_peer_mask = peers;
  }

  if (!s_outgoing.empty())
  {
    for (u8 cabinet = 1; cabinet <= Arcade::Link::Transport::MAX_CABINETS; cabinet++)
    {
      if (peers & (1u << (cabinet - 1)))
        s_transport->Send(cabinet, s_outgoing);
    }
    s_outgoing.clear();
    s_open_data_record = SIZE_MAX;
  }

  u8 cabinet;
  std::vector<u8> message;
  while (s_transport->Receive(&cabinet, &message))
    ProcessMessage(message);
}

void OnUART2Transmit(u8 data)
{
  if (s_active)
    AppendData(data);
}

void OnUART2ModemOutputs(bool dtr, bool rts)
{
  if (s_active)
    SetLocalLines(dtr, rts);
}

} // namespace KonamiTwinkleLink
