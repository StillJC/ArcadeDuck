// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/arcade_serial_link.h"

#include "common/log.h"

Log_SetChannel(ArcadeSerialLink);

namespace Arcade::Link {
namespace {

// A link message is a run of records:
//   'D' count, then that many bytes the guest transmitted
//   'L' lines: bit 0 DTR, bit 1 RTS
//   'R' u32 little-endian bit rate of the bytes that follow, 0 if unknown
constexpr u8 RECORD_DATA = 'D';
constexpr u8 RECORD_LINES = 'L';
constexpr u8 RECORD_RATE = 'R';
constexpr u8 LINE_DTR = 0x01;
constexpr u8 LINE_RTS = 0x02;
constexpr size_t MAX_DATA_RECORD = 255;
constexpr u32 DROP_LOG_LIMIT = 8;

// The receiver finds the start edge and samples each bit in the middle of its own bit time. With 8 data bits the stop
// bit is sampled 9.5 receiver bit times after the edge, and it must still fall inside the sender's stop bit (9 to 10
// sender bit times). Earlier bits have more margin.
bool CanFrame(u32 sender_rate, u32 receiver_rate)
{
  const u64 a = sender_rate;
  const u64 b = receiver_rate;
  return (18 * b <= 19 * a) && (19 * a < 20 * b);
}

} // namespace

SerialBridge::SerialBridge() = default;

SerialBridge::~SerialBridge() = default;

bool SerialBridge::Open(std::string_view session, Port* port)
{
  Close();
  m_transport = CreateTransport(session);
  if (!m_transport)
    return false;

  m_port = port;
  Reset();
  return true;
}

void SerialBridge::Close()
{
  m_transport.reset();
  m_port = nullptr;
  m_local_lines = 0;
  m_peer_lines = 0;
  m_sent_rate = 0;
  m_peer_rate = 0;
  m_peer_mask = 0;
  m_dropped_bytes = 0;
  m_outgoing.clear();
  m_open_data_record = SIZE_MAX;
}

u8 SerialBridge::GetCabinetID() const
{
  return m_transport ? m_transport->GetCabinetID() : 0;
}

void SerialBridge::Transmit(u8 data)
{
  if (!m_transport)
    return;

  const u32 rate = m_port->GetBitRate();
  if (rate != m_sent_rate)
    AppendRate(rate);

  if (m_open_data_record == SIZE_MAX || m_outgoing[m_open_data_record + 1] == MAX_DATA_RECORD)
  {
    m_open_data_record = m_outgoing.size();
    m_outgoing.push_back(RECORD_DATA);
    m_outgoing.push_back(0);
  }

  m_outgoing.push_back(data);
  m_outgoing[m_open_data_record + 1]++;
}

void SerialBridge::SetLines(bool dtr, bool rts)
{
  if (!m_transport)
    return;

  m_local_lines = static_cast<u8>((dtr ? LINE_DTR : 0) | (rts ? LINE_RTS : 0));
  AppendLines();
}

void SerialBridge::Reset()
{
  if (!m_transport)
    return;

  m_local_lines = 0;
  m_outgoing.clear();
  m_open_data_record = SIZE_MAX;
  AppendLines();
  ApplyPeerLines();
}

void SerialBridge::ApplyPeerLines()
{
  m_port->SetPeerLines((m_peer_lines & LINE_DTR) != 0, (m_peer_lines & LINE_RTS) != 0);
}

void SerialBridge::AppendLines()
{
  m_outgoing.push_back(RECORD_LINES);
  m_outgoing.push_back(m_local_lines);
  m_open_data_record = SIZE_MAX;
}

void SerialBridge::AppendRate(u32 rate)
{
  m_outgoing.push_back(RECORD_RATE);
  for (u32 i = 0; i < 4; i++)
    m_outgoing.push_back(static_cast<u8>(rate >> (i * 8)));
  m_sent_rate = rate;
  m_open_data_record = SIZE_MAX;
}

void SerialBridge::ProcessFrame()
{
  if (!m_transport)
    return;

  const u32 self = 1u << (m_transport->GetCabinetID() - 1);
  const u32 peers = m_transport->GetConnectedMask() & ~self;
  if (peers != m_peer_mask)
  {
    // A newly connected peer learns our line state and rate; a lost peer leaves an open cable.
    if (peers & ~m_peer_mask)
    {
      AppendLines();
      AppendRate(m_port->GetBitRate());
    }
    if (peers == 0)
    {
      m_peer_rate = 0;
      m_peer_lines = 0;
      ApplyPeerLines();
    }
    m_peer_mask = peers;
  }

  if (!m_outgoing.empty())
  {
    for (u8 cabinet = 1; cabinet <= Transport::MAX_CABINETS; cabinet++)
    {
      if (peers & (1u << (cabinet - 1)))
        m_transport->Send(cabinet, m_outgoing);
    }
    m_outgoing.clear();
    m_open_data_record = SIZE_MAX;
  }

  u8 cabinet;
  std::vector<u8> message;
  while (m_transport->Receive(&cabinet, &message))
    ProcessMessage(message);
}

void SerialBridge::ProcessMessage(const std::vector<u8>& message)
{
  size_t pos = 0;
  while (pos + 2 <= message.size())
  {
    const u8 type = message[pos];
    if (type == RECORD_RATE && pos + 5 <= message.size())
    {
      m_peer_rate = static_cast<u32>(message[pos + 1]) | (static_cast<u32>(message[pos + 2]) << 8) |
                    (static_cast<u32>(message[pos + 3]) << 16) | (static_cast<u32>(message[pos + 4]) << 24);
      pos += 5;
      continue;
    }

    const u8 value = message[pos + 1];
    pos += 2;
    if (type == RECORD_LINES)
    {
      m_peer_lines = value;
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

void SerialBridge::DeliverByte(u8 data)
{
  const u32 rate = m_port->GetBitRate();
  if (m_peer_rate != 0 && rate != 0 && !CanFrame(m_peer_rate, rate))
  {
    if (m_dropped_bytes++ < DROP_LOG_LIMIT)
    {
      WARNING_LOG("Byte 0x{:02X} sent at {} bit/s cannot be framed at {} bit/s and is lost", data, m_peer_rate,
                  rate);
    }
    return;
  }

  m_port->ReceiveByte(data);
}

} // namespace Arcade::Link
