// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <span>
#include <vector>

namespace KonamiSystem573 {

enum class JVSDeviceType : u8
{
  MemoryCardReader, // "White I/O" board of the memory card reader
};

// JVS bus behind the packet buffers of the main board.
//
// The game writes a request packet to the transmit buffer as 16-bit words (low byte first). The buffer forwards
// the packet to the bus once the length and checksum of the packet are complete. The reply, if any, is placed in
// the receive buffer as E0, destination 00, length, status and reports, checksum, and is read back as 16-bit words.
// Escape sequences are not applied on either side of the buffers.
class JVSBus
{
public:
  static constexpr u8 SYNC = 0xe0;
  static constexpr u8 BROADCAST = 0xff;
  static constexpr u8 UNASSIGNED = 0xff;
  static constexpr u32 PAYLOAD_SIZE_MAX = 255;
  // Sync, destination and length followed by the payload and its checksum.
  static constexpr u32 PACKET_SIZE_MAX = 3 + PAYLOAD_SIZE_MAX;

  void Reset();
  // Adds a node to the end of the chain. Nodes come up unassigned.
  void AddDevice(JVSDeviceType type);

  void WriteWord(u16 value);
  // Takes the next word of the reply; 0 when there is none.
  [[nodiscard]] u16 ReadWord();

  // Low once every node has an address; high with no node on the bus.
  [[nodiscard]] bool GetSense() const;
  [[nodiscard]] bool IsReplyReady() const { return m_rx_read < m_rx_size; }

private:
  // Status byte and reports of one reply packet (the packet payload).
  struct Reply
  {
    std::array<u8, PAYLOAD_SIZE_MAX - 1> data{};
    u32 size = 0;

    bool Append(u8 value);
    bool Append(std::span<const u8> values);
  };

  struct Node
  {
    JVSDeviceType type = JVSDeviceType::MemoryCardReader;
    u8 address = UNASSIGNED;
    u8 reset_count = 0;
    Reply last_reply;
  };

  enum class CommandResult : u8
  {
    Ok,
    Unknown,
    Overflow,
  };

  void ProcessPacket(u8 destination, std::span<const u8> commands);
  void ProcessNode(Node& node, std::span<const u8> commands, bool send_reply);
  [[nodiscard]] CommandResult ExecuteCommand(Node& node, std::span<const u8> command, u32& consumed, Reply& reply);
  void QueueReply(const Reply& reply);
  void ClearReply();

  std::vector<Node> m_nodes;
  std::array<u8, PACKET_SIZE_MAX + 2> m_tx{};
  u32 m_tx_size = 0;
  std::array<u8, PACKET_SIZE_MAX + 2> m_rx{};
  u32 m_rx_size = 0;
  u32 m_rx_read = 0;
  u32 m_log_count = 0;
};

} // namespace KonamiSystem573
