// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_jvs.h"

#include "common/log.h"

#include <algorithm>
#include <string_view>

Log_SetChannel(KonamiSystem573JVS);

namespace KonamiSystem573 {
namespace {

constexpr u8 HOST_ADDRESS = 0x00;
constexpr u8 ADDRESS_MIN = 0x01;
constexpr u8 ADDRESS_MAX = 0x1f;
constexpr u32 LOG_LIMIT = 32;

constexpr u8 CMD_IO_ID = 0x10;
constexpr u8 CMD_COMMAND_FORMAT = 0x11;
constexpr u8 CMD_JVS_REVISION = 0x12;
constexpr u8 CMD_COMM_VERSION = 0x13;
constexpr u8 CMD_FEATURES = 0x14;
constexpr u8 CMD_RETRANSMIT = 0x2f;
constexpr u8 CMD_RESET = 0xf0;
constexpr u8 CMD_RESET_ARGUMENT = 0xd9;
constexpr u8 CMD_ASSIGN_ADDRESS = 0xf1;

constexpr u8 STATUS_NORMAL = 0x01;
constexpr u8 STATUS_UNKNOWN_COMMAND = 0x02;
constexpr u8 STATUS_OVERFLOW = 0x04;
constexpr u8 REPORT_NORMAL = 0x01;

struct DeviceProfile
{
  std::string_view id;
  u8 command_format;
  u8 jvs_revision;
  u8 comm_version;
};

// The White I/O board advertises no switch, coin or analog functions: only the identification and version
// commands are answered.
constexpr DeviceProfile WHITE_IO_PROFILE = {"KONAMI CO.,LTD.;White I/O;Ver1.0;White I/O PCB", 0x11, 0x20, 0x10};

const DeviceProfile& GetProfile(JVSDeviceType type)
{
  switch (type)
  {
    case JVSDeviceType::MemoryCardReader:
    default:
      return WHITE_IO_PROFILE;
  }
}

} // namespace

bool JVSBus::Reply::Append(u8 value)
{
  if (size >= data.size())
    return false;

  data[size++] = value;
  return true;
}

bool JVSBus::Reply::Append(std::span<const u8> values)
{
  if (values.size() > (data.size() - size))
    return false;

  std::copy(values.begin(), values.end(), data.begin() + size);
  size += static_cast<u32>(values.size());
  return true;
}

void JVSBus::Reset()
{
  for (Node& node : m_nodes)
  {
    node.address = UNASSIGNED;
    node.reset_count = 0;
    node.last_reply.size = 0;
  }

  m_tx_size = 0;
  m_rx_size = 0;
  m_rx_read = 0;
}

void JVSBus::AddDevice(JVSDeviceType type)
{
  Node& node = m_nodes.emplace_back();
  node.type = type;
}

bool JVSBus::GetSense() const
{
  return std::any_of(m_nodes.begin(), m_nodes.end(), [](const Node& node) { return node.address == UNASSIGNED; }) ||
         m_nodes.empty();
}

void JVSBus::ClearReply()
{
  m_rx_size = 0;
  m_rx_read = 0;
}

u16 JVSBus::ReadWord()
{
  if (!IsReplyReady())
    return 0;

  const u16 low = m_rx[m_rx_read++];
  const u16 high = (m_rx_read < m_rx_size) ? m_rx[m_rx_read++] : 0;
  if (m_rx_read >= m_rx_size)
    ClearReply();

  return static_cast<u16>(low | (high << 8));
}

void JVSBus::WriteWord(u16 value)
{
  if ((m_tx_size + 2) > m_tx.size())
    m_tx_size = 0;

  m_tx[m_tx_size++] = static_cast<u8>(value);
  m_tx[m_tx_size++] = static_cast<u8>(value >> 8);

  // A packet starts with the sync byte and a non-zero destination.
  if (m_tx[0] != SYNC || (m_tx_size >= 2 && m_tx[1] == HOST_ADDRESS))
  {
    m_tx_size = 0;
    return;
  }

  if (m_tx_size < 3)
    return;

  // The length counts the payload and the checksum, so a packet carries at least one command byte.
  const u32 length = m_tx[2];
  if (length < 2)
  {
    m_tx_size = 0;
    return;
  }

  const u32 packet_size = 3 + length;
  if (m_tx_size < packet_size)
    return;

  u8 checksum = 0;
  for (u32 i = 1; i < (packet_size - 1); i++)
    checksum = static_cast<u8>(checksum + m_tx[i]);

  if (checksum == m_tx[packet_size - 1])
  {
    ClearReply();
    ProcessPacket(m_tx[1], std::span<const u8>(m_tx.data() + 3, length - 1));
  }
  else if (m_log_count++ < LOG_LIMIT)
  {
    WARNING_LOG("[S573JVS] dropped packet for 0x{:02X} with bad checksum 0x{:02X} (expected 0x{:02X})", m_tx[1],
                m_tx[packet_size - 1], checksum);
  }

  m_tx_size = 0;
}

void JVSBus::ProcessPacket(u8 destination, std::span<const u8> commands)
{
  // The first node in the chain without an address takes the address from the broadcast.
  if (destination == BROADCAST && commands.size() == 2 && commands[0] == CMD_ASSIGN_ADDRESS)
  {
    const auto node =
      std::find_if(m_nodes.begin(), m_nodes.end(), [](const Node& n) { return n.address == UNASSIGNED; });
    if (node == m_nodes.end() || commands[1] < ADDRESS_MIN || commands[1] > ADDRESS_MAX)
      return;

    node->address = commands[1];
    node->reset_count = 0;
    node->last_reply.size = 0;
    node->last_reply.Append(STATUS_NORMAL);
    node->last_reply.Append(REPORT_NORMAL);
    QueueReply(node->last_reply);
    return;
  }

  // Broadcast packets are executed by every node and never answered.
  const bool broadcast = (destination == BROADCAST);
  for (Node& node : m_nodes)
  {
    if (broadcast || node.address == destination)
      ProcessNode(node, commands, !broadcast);
  }
}

void JVSBus::ProcessNode(Node& node, std::span<const u8> commands, bool send_reply)
{
  if (commands[0] == CMD_RESET)
  {
    // The reset takes two consecutive commands and has no reply.
    if (commands.size() != 2 || commands[1] != CMD_RESET_ARGUMENT)
      return;

    if (++node.reset_count >= 2)
    {
      node.address = UNASSIGNED;
      node.reset_count = 0;
      node.last_reply.size = 0;
    }
    return;
  }

  node.reset_count = 0;

  if (commands[0] == CMD_RETRANSMIT)
  {
    if (send_reply && node.last_reply.size > 0)
      QueueReply(node.last_reply);
    return;
  }

  Reply reply;
  reply.Append(STATUS_NORMAL);
  while (!commands.empty())
  {
    u32 consumed = 0;
    const CommandResult result = ExecuteCommand(node, commands, consumed, reply);
    if (result == CommandResult::Ok)
    {
      commands = commands.subspan(consumed);
      continue;
    }

    if (result == CommandResult::Unknown && m_log_count++ < LOG_LIMIT)
      WARNING_LOG("[S573JVS] node 0x{:02X}: command 0x{:02X} is not supported", node.address, commands[0]);

    reply.size = 0;
    reply.Append(result == CommandResult::Unknown ? STATUS_UNKNOWN_COMMAND : STATUS_OVERFLOW);
    break;
  }

  node.last_reply = reply;
  if (send_reply)
    QueueReply(reply);
}

JVSBus::CommandResult JVSBus::ExecuteCommand(Node& node, std::span<const u8> command, u32& consumed, Reply& reply)
{
  const DeviceProfile& profile = GetProfile(node.type);
  consumed = 1;

  switch (command[0])
  {
    case CMD_IO_ID:
    {
      const std::span<const u8> id(reinterpret_cast<const u8*>(profile.id.data()), profile.id.size());
      return (reply.Append(REPORT_NORMAL) && reply.Append(id) && reply.Append(0)) ? CommandResult::Ok :
                                                                                     CommandResult::Overflow;
    }

    case CMD_COMMAND_FORMAT:
      return (reply.Append(REPORT_NORMAL) && reply.Append(profile.command_format)) ? CommandResult::Ok :
                                                                                       CommandResult::Overflow;

    case CMD_JVS_REVISION:
      return (reply.Append(REPORT_NORMAL) && reply.Append(profile.jvs_revision)) ? CommandResult::Ok :
                                                                                     CommandResult::Overflow;

    case CMD_COMM_VERSION:
      return (reply.Append(REPORT_NORMAL) && reply.Append(profile.comm_version)) ? CommandResult::Ok :
                                                                                     CommandResult::Overflow;

    case CMD_FEATURES:
      // The list of functions ends with 0.
      return (reply.Append(REPORT_NORMAL) && reply.Append(0)) ? CommandResult::Ok : CommandResult::Overflow;

    default:
      return CommandResult::Unknown;
  }
}

void JVSBus::QueueReply(const Reply& reply)
{
  const u8 length = static_cast<u8>(reply.size + 1);
  u8 checksum = static_cast<u8>(HOST_ADDRESS + length);
  u32 size = 0;
  m_rx[size++] = SYNC;
  m_rx[size++] = HOST_ADDRESS;
  m_rx[size++] = length;
  for (u32 i = 0; i < reply.size; i++)
  {
    m_rx[size++] = reply.data[i];
    checksum = static_cast<u8>(checksum + reply.data[i]);
  }
  m_rx[size++] = checksum;
  // The buffer is read in 16-bit words.
  if ((size & 1) != 0)
    m_rx[size++] = 0;

  m_rx_size = size;
  m_rx_read = 0;
}

} // namespace KonamiSystem573
