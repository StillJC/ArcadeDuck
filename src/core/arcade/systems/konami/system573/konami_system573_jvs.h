// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <optional>
#include <span>
#include <vector>

class StateWrapper;

namespace KonamiSystem573 {

enum class JVSDeviceType : u8
{
  // "White I/O" board of the memory card reader (GE885). Its boot ROM loads RAM and starts firmware that the game
  // uploads; the firmware runs the memory card ports and the security plate.
  MemoryCardReader,
  // Konami's Master Calendar, a factory and development tool. Games find it at boot and run their initialization
  // code instead of the game: sales area, clock and, for some, the flash checksum table.
  MasterCalendar,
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
  // The reader's two PlayStation memory card ports. A card holds 1024 sectors of 128 bytes.
  static constexpr u32 MEMORY_CARD_SLOTS = 2;
  static constexpr u32 MEMORY_CARD_SIZE = 0x20000;

  void Reset();
  // Adds a node to the end of the chain. Nodes come up unassigned. A memory card reader can have a security plate
  // fitted to its first plate connector (CN63).
  void AddDevice(JVSDeviceType type, bool security_plate = false);
  // Adds a Master Calendar set to a sales area (its area switch: 0 JA, 1 UA, 2 EA, 4 AA, 5 KA, ...).
  void AddMasterCalendar(u8 area);

  // Inserts a card image (MEMORY_CARD_SIZE bytes) into a reader port, or removes the card with an empty image.
  void SetMemoryCard(u32 slot, std::vector<u8> data);
  [[nodiscard]] bool HasMemoryCard(u32 slot) const { return m_cards[slot].has_value(); }
  [[nodiscard]] std::span<const u8> GetMemoryCardData(u32 slot) const { return m_cards[slot]->data; }
  // Whether sectors were written since the image was last stored.
  [[nodiscard]] bool IsMemoryCardDirty(u32 slot) const { return m_cards[slot].has_value() && m_cards[slot]->dirty; }
  void ClearMemoryCardDirty(u32 slot) { m_cards[slot]->dirty = false; }
  // Counts the write jobs that changed the card's contents.
  [[nodiscard]] u32 GetMemoryCardWriteCount(u32 slot) const { return m_cards[slot]->write_count; }

  void WriteWord(u16 value);
  // Takes the next word of the reply; 0 when there is none.
  [[nodiscard]] u16 ReadWord();

  // Low once every node has an address; high with no node on the bus.
  [[nodiscard]] bool GetSense() const;
  [[nodiscard]] bool IsReplyReady() const { return m_rx_read < m_rx_size; }

  // Packets in flight and every node's state, including the reader's RAM and the uploaded firmware it runs. Card
  // images are external media and are not part of the state; only whether each port holds a card and its FLAG are.
  bool DoState(StateWrapper& sw);

private:
  // Status byte and reports of one reply packet (the packet payload).
  struct Reply
  {
    std::array<u8, PAYLOAD_SIZE_MAX - 1> data{};
    u32 size = 0;

    bool Append(u8 value);
    bool Append(std::span<const u8> values);
  };

  // X76F041 security plate: 512-byte array and 5 configuration register bytes.
  struct SecurityPlate
  {
    std::array<u8, 0x200> data{};
    std::array<u8, 5> config{};
  };

  struct Node
  {
    JVSDeviceType type = JVSDeviceType::MemoryCardReader;
    u8 address = UNASSIGNED;
    u8 reset_count = 0;
    Reply last_reply;

    // Memory card reader: RAM the host loads through the boot ROM, whether the uploaded firmware runs, and the
    // firmware's status word.
    std::vector<u8> ram;
    bool firmware_running = false;
    u16 status = 0;
    std::array<std::array<u8, 8>, 2> plate_password{};
    std::optional<SecurityPlate> plate;

    // Master Calendar: area switch, the seconds it reports (never the same twice in a row) and the sub ID the
    // game writes back after initializing.
    u8 calendar_area = 0;
    u8 calendar_seconds = 0;
    u32 calendar_sub_id = 0;
  };

  // A memory card in a reader port. Its FLAG byte reports "no write yet" (0x08) from power-up until the first sector
  // write; the firmware completes a read of such a card without its OK bit.
  struct MemoryCard
  {
    std::vector<u8> data;
    bool no_write_yet = true;
    bool dirty = false;
    u32 write_count = 0;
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
  [[nodiscard]] CommandResult ExecuteReaderCommand(Node& node, std::span<const u8> command, u32& consumed,
                                                   Reply& reply);
  [[nodiscard]] static CommandResult ExecuteCalendarCommand(Node& node, std::span<const u8> command, u32& consumed,
                                                            Reply& reply);
  static void ResetCalendar(Node& node);
  static void ResetReader(Node& node);
  void QueueReply(const Reply& reply);
  void ClearReply();

  std::vector<Node> m_nodes;
  std::array<std::optional<MemoryCard>, MEMORY_CARD_SLOTS> m_cards;
  std::array<u8, PACKET_SIZE_MAX + 2> m_tx{};
  u32 m_tx_size = 0;
  std::array<u8, PACKET_SIZE_MAX + 2> m_rx{};
  u32 m_rx_size = 0;
  u32 m_rx_read = 0;
  u32 m_log_count = 0;
};

} // namespace KonamiSystem573
