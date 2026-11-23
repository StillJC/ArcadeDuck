// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_martial.h"

#include "core/arcade/arcade_input.h"

#include "util/state_wrapper.h"

#include "common/log.h"

#include <array>
#include <numeric>
#include <string_view>

Log_SetChannel(KonamiSystem573Martial);

namespace KonamiSystem573 {

namespace {

constexpr u8 PACKET_START = 0xaa;
constexpr u8 BUS_REQUEST = 0xaa;
constexpr u8 BUS_REPLY = 0xa5;
constexpr u8 NODE_REQUEST = 0x00;

constexpr u8 COMMAND_INIT = 0x00;
constexpr u8 COMMAND_ENUMERATE = 0x01;
constexpr u8 COMMAND_VERSION = 0x02;
constexpr u8 COMMAND_EXECUTE = 0x03;

constexpr u8 NODE_ADDRESS = 1;
constexpr u32 PACKET_HEADER_SIZE = 5;
constexpr u32 NUM_SENSOR_BYTES = 6;
constexpr u32 SENSOR_FRAME_SIZE = NUM_SENSOR_BYTES + 1;

// The game accepts unit type 0x00000301 and version 1.0.x. It checks the length byte reads 5 and waits for the
// three bytes that follow the version.
constexpr std::array<u8, 11> VERSION_PAYLOAD = {{0x00, 0x00, 0x03, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00}};
constexpr u8 VERSION_LENGTH = 5;

// The beams of each target the player strikes, by sensor byte.
struct SensorGroup
{
  u8 port;
  std::string_view key;
  std::array<u8, NUM_SENSOR_BYTES> mask;
};

constexpr std::array<SensorGroup, 10> SENSOR_GROUPS = {{
  {0, "Button1", {0x03, 0x00, 0x00, 0x00, 0x00, 0x00}}, // top left, top
  {0, "Button2", {0x10, 0x01, 0x60, 0x00, 0x00, 0x00}}, // top left, middle
  {0, "Button3", {0x40, 0x00, 0x03, 0x40, 0x00, 0x00}}, // top left, bottom
  {0, "Button4", {0x00, 0x20, 0x00, 0x00, 0x00, 0x3f}}, // left punch
  {0, "Button5", {0x00, 0x00, 0x00, 0x00, 0x07, 0x40}}, // left kick
  {1, "Button1", {0x0c, 0x00, 0x00, 0x00, 0x00, 0x00}}, // top right, top
  {1, "Button2", {0x20, 0x0e, 0x00, 0x00, 0x00, 0x00}}, // top right, middle
  {1, "Button3", {0x00, 0x10, 0x1c, 0x00, 0x00, 0x00}}, // top right, bottom
  {1, "Button4", {0x00, 0x40, 0x00, 0x03, 0x78, 0x00}}, // right punch
  {1, "Button5", {0x00, 0x00, 0x00, 0x3c, 0x00, 0x00}}, // right kick
}};

[[nodiscard]] u8 Sum(std::span<const u8> data)
{
  return static_cast<u8>(std::accumulate(data.begin(), data.end(), 0u));
}

} // namespace

void MartialBeatIO::Reset()
{
  m_packet.clear();
  m_streaming = false;
}

void MartialBeatIO::ProcessFrame()
{
  if (!m_streaming)
    return;

  std::array<u8, SENSOR_FRAME_SIZE> frame{};
  for (const SensorGroup& group : SENSOR_GROUPS)
  {
    if (!ArcadeInput::IsDigitalPressed(group.port, group.key))
      continue;
    for (u32 i = 0; i < NUM_SENSOR_BYTES; i++)
      frame[i] |= group.mask[i];
  }
  frame[NUM_SENSOR_BYTES] = Sum(std::span<const u8>(frame.data(), NUM_SENSOR_BYTES)) & 0x7f;
  frame[0] |= 0x80;

  // The frames that fit in a 60 Hz video frame at ten bits per character.
  for (u32 count = SIO::GetBitRate() / (10 * 60 * SENSOR_FRAME_SIZE);
       count > 0 && SIO::GetReceiveQueueSpace() >= SENSOR_FRAME_SIZE; count--)
  {
    Send(frame);
  }
}

void MartialBeatIO::OnByteTransmitted(u8 data)
{
  // Bytes outside a packet pass along the ring.
  if (m_packet.empty() && data != PACKET_START)
  {
    SIO::QueueReceiveByte(data);
    return;
  }

  m_packet.push_back(data);
  ReceivePacket();
}

void MartialBeatIO::ReceivePacket()
{
  if (m_packet.size() < 4)
    return;

  const u8 command = m_packet[1];
  const u8 node = m_packet[2];
  const u8 sub_command = m_packet[3];

  // Synchronization (AA AA AA 55) and bus initialization (AA AA 00 00) carry no length; both stop the stream.
  if ((command == BUS_REQUEST && node == 0xaa && sub_command == 0x55) ||
      (command == BUS_REQUEST && sub_command == COMMAND_INIT))
  {
    m_streaming = false;
    Send(m_packet);
    m_packet.clear();
    return;
  }

  if (m_packet.size() < PACKET_HEADER_SIZE || m_packet.size() < PACKET_HEADER_SIZE + m_packet[4] + 1)
    return;

  const bool valid = (Sum(std::span<const u8>(m_packet).subspan(1, m_packet.size() - 2)) == m_packet.back());
  if (!valid)
  {
    WARNING_LOG("Martial Beat I/O packet {:02X} {:02X} has a bad sum.", command, sub_command);
  }
  else if (command == BUS_REQUEST && sub_command == COMMAND_ENUMERATE && m_packet[4] != 0)
  {
    m_packet[PACKET_HEADER_SIZE]++;
    m_packet.back()++;
  }

  Send(m_packet);
  if (valid && node == NODE_ADDRESS)
  {
    if (command == BUS_REQUEST && sub_command == COMMAND_VERSION)
    {
      SendReply(sub_command, VERSION_PAYLOAD, VERSION_LENGTH);
    }
    else if (command == BUS_REQUEST && sub_command == COMMAND_EXECUTE)
    {
      static constexpr std::array<u8, 1> status = {{0x00}};
      SendReply(sub_command, status, static_cast<u8>(status.size()));
    }
    else if (command == NODE_REQUEST && sub_command == COMMAND_INIT)
    {
      INFO_LOG("Martial Beat I/O node started.");
      m_streaming = true;
    }
  }
  m_packet.clear();
}

void MartialBeatIO::Send(std::span<const u8> data)
{
  for (const u8 value : data)
    SIO::QueueReceiveByte(value);
}

void MartialBeatIO::SendReply(u8 command, std::span<const u8> payload, u8 length)
{
  std::vector<u8> reply = {PACKET_START, BUS_REPLY, NODE_ADDRESS, command, length};
  reply.insert(reply.end(), payload.begin(), payload.end());
  reply.push_back(Sum(std::span<const u8>(reply).subspan(1)));
  Send(reply);
}

bool MartialBeatIO::DoState(StateWrapper& sw)
{
  static constexpr u32 MAX_PACKET_SIZE = 512;

  u32 size = static_cast<u32>(m_packet.size());
  sw.Do(&size);
  if (sw.IsReading())
  {
    if (sw.HasError() || size > MAX_PACKET_SIZE)
      return false;
    m_packet.resize(size);
  }
  sw.DoBytes(m_packet.data(), m_packet.size());
  sw.Do(&m_streaming);
  return !sw.HasError();
}

} // namespace KonamiSystem573
