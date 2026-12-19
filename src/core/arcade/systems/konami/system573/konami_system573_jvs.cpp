// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_jvs.h"

#include "util/state_wrapper.h"

#include "common/log.h"

#include <algorithm>
#include <ctime>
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
constexpr u8 REPORT_PARAMETER_ERROR = 0x02;
constexpr u8 REPORT_BUSY = 0x04;

// Memory card reader boot ROM (885A01) vendor command and the commands of the firmware the game uploads with it.
constexpr u8 CMD_READER_RAM = 0x70;
constexpr u8 RAM_SUB_READ = 0x00;
constexpr u8 RAM_SUB_WRITE = 0x01;
constexpr u8 RAM_SUB_EXECUTE = 0x02;
constexpr u8 CMD_READER_STATUS = 0x71;
constexpr u8 CMD_READER_PLATE = 0x72;
constexpr u8 CMD_READER_CARD_START = 0x73;
constexpr u8 CMD_READER_CARD_READ = 0x74;
constexpr u8 CMD_READER_CARD_WRITE = 0x75;
constexpr u8 CMD_READER_CARD_CLEAR = 0x76;
constexpr u8 CMD_READER_PAD = 0x77;

constexpr u32 READER_RAM_SIZE = 0x80000;
constexpr u32 READER_TRANSFER_MAX = 0x80;
constexpr u32 CARD_SECTOR_SIZE = 128;
constexpr u32 CARD_SECTORS = 0x400;
// 74 and 75 select the reader port with the top bit of the sector number.
constexpr u32 CARD_SLOT_SHIFT = 15;
constexpr u32 CARD_SECTOR_MASK = 0x7fff;
constexpr u32 PLATE_SIZE = 0x200;
constexpr u32 PLATE_CONFIG_SIZE = 5;
constexpr u8 PLATE_SLOT_CN63 = 0;

// Firmware status word (71). Error bits 0x001E are sticky until 76.
constexpr u16 READER_NOT_STARTED = 0x0001;
constexpr u16 READER_CARD_NO_RESPONSE = 0x0002;
constexpr u16 READER_CARD_WRITE_FAILED = 0x0004;
constexpr u16 READER_CARD_ERRORS = 0x001e;
constexpr u16 READER_PLATE_NO_DEVICE = 0x0020;
constexpr u16 READER_PLATE_ERRORS = 0x0060;
constexpr u16 READER_STARTING = 0x0100;
constexpr u16 READER_CARD_BUSY = 0x0600;
constexpr u16 READER_PLATE_BUSY = 0x7800;
constexpr u16 READER_PLATE_READ_WRITE_BUSY = 0x0800;
constexpr u16 READER_PLATE_CONFIG_BUSY = 0x1000;
constexpr u16 READER_PLATE_MASS_PROGRAM_BUSY = 0x2000;
constexpr u16 READER_PLATE_PASSWORD_BUSY = 0x4000;
// A card job completed and the card's FLAG did not report "no write yet".
constexpr u16 READER_CARD_OK = 0x8000;
// Completion of a card job keeps everything but the busy bits and 0x8000, then adds the result's bit.
constexpr u16 READER_CARD_COMPLETION_KEEP = 0x79ff;

[[nodiscard]] u32 ReadBE16(std::span<const u8> data, u32 offset)
{
  return (static_cast<u32>(data[offset]) << 8) | data[offset + 1];
}

[[nodiscard]] u32 ReadBE24(std::span<const u8> data, u32 offset)
{
  return (static_cast<u32>(data[offset]) << 16) | (static_cast<u32>(data[offset + 1]) << 8) | data[offset + 2];
}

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
constexpr DeviceProfile MASTER_CALENDAR_PROFILE = {"KONAMI CO.,LTD.;Master Calendar;Ver1.0;", 0x11, 0x20, 0x10};

// Master Calendar vendor commands (MAME k573mcal): clock, area, IDs, ID write-back and the serial ID stream.
constexpr u8 CMD_CALENDAR_CLOCK = 0x70;
constexpr u8 CMD_CALENDAR_ROM = 0x71;
constexpr u8 CMD_CALENDAR_READ_ID = 0x7c;
constexpr u8 CMD_CALENDAR_WRITE_ID = 0x7d;
constexpr u8 CMD_CALENDAR_ID_STREAM = 0x7e;
// The device's own main ID and starting sub ID are not dumped; these are MAME's placeholder values.
constexpr u32 CALENDAR_MAIN_ID = 41;
constexpr u32 CALENDAR_SUB_ID = 6379;

const DeviceProfile& GetProfile(JVSDeviceType type)
{
  switch (type)
  {
    case JVSDeviceType::MasterCalendar:
      return MASTER_CALENDAR_PROFILE;
    case JVSDeviceType::MemoryCardReader:
    default:
      return WHITE_IO_PROFILE;
  }
}

void AppendBE32(std::array<u8, 4>& out, u32 value)
{
  out = {static_cast<u8>(value >> 24), static_cast<u8>(value >> 16), static_cast<u8>(value >> 8),
         static_cast<u8>(value)};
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
    if (node.type == JVSDeviceType::MemoryCardReader)
    {
      std::fill(node.ram.begin(), node.ram.end(), 0);
      ResetReader(node);
    }
    else if (node.type == JVSDeviceType::MasterCalendar)
    {
      ResetCalendar(node);
    }
  }

  // The cards power up with the cabinet.
  for (std::optional<MemoryCard>& card : m_cards)
  {
    if (card.has_value())
      card->no_write_yet = true;
  }

  m_tx_size = 0;
  m_rx_size = 0;
  m_rx_read = 0;
}

void JVSBus::SetMemoryCard(u32 slot, std::vector<u8> data)
{
  if (data.empty())
  {
    m_cards[slot].reset();
    return;
  }

  m_cards[slot].emplace(MemoryCard{std::move(data)});
}

void JVSBus::AddDevice(JVSDeviceType type, bool security_plate)
{
  Node& node = m_nodes.emplace_back();
  node.type = type;
  if (type == JVSDeviceType::MemoryCardReader)
  {
    node.ram.assign(READER_RAM_SIZE, 0);
    ResetReader(node);
    if (security_plate)
    {
      // The genuine security plate contents are undumped. These bytes are a synthetic stand-in that follows current
      // MAME behaviour and must not be taken for plate data: "JB", two zero bytes and the complement of the sum of
      // the first two, which is the checksum the games verify, and MAME's configuration register value.
      SecurityPlate& plate = node.plate.emplace(SecurityPlate{});
      plate.data[0] = 'J';
      plate.data[1] = 'B';
      plate.data[4] = static_cast<u8>(~(plate.data[0] + plate.data[1]));
      plate.config = {0xff, 0xff, 0xac, 0x09, 0x00};
    }
  }
}

void JVSBus::AddMasterCalendar(u8 area)
{
  Node& node = m_nodes.emplace_back();
  node.type = JVSDeviceType::MasterCalendar;
  node.calendar_area = area;
  ResetCalendar(node);
}

void JVSBus::ResetCalendar(Node& node)
{
  node.calendar_seconds = 0;
  node.calendar_sub_id = CALENDAR_SUB_ID;
}

// The boot ROM runs; the uploaded firmware starts with the card subsystem not started.
void JVSBus::ResetReader(Node& node)
{
  node.firmware_running = false;
  node.status = READER_NOT_STARTED;
  node.plate_password = {};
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

    // The reader firmware ignores a reset while a card transfer runs; otherwise it restarts the boot ROM.
    if (node.firmware_running && (node.status & READER_CARD_BUSY) != 0)
      return;

    if (++node.reset_count >= 2)
    {
      node.address = UNASSIGNED;
      node.reset_count = 0;
      node.last_reply.size = 0;
      if (node.type == JVSDeviceType::MemoryCardReader)
        node.firmware_running = false;
      else if (node.type == JVSDeviceType::MasterCalendar)
        ResetCalendar(node);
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
      if (node.type == JVSDeviceType::MemoryCardReader)
        return ExecuteReaderCommand(node, command, consumed, reply);
      if (node.type == JVSDeviceType::MasterCalendar)
        return ExecuteCalendarCommand(node, command, consumed, reply);
      return CommandResult::Unknown;
  }
}

// Vendor commands of the Master Calendar, as MAME's k573mcal answers them. Each report starts with 01.
JVSBus::CommandResult JVSBus::ExecuteCalendarCommand(Node& node, std::span<const u8> command, u32& consumed,
                                                     Reply& reply)
{
  const auto need = [&](u32 size) {
    consumed = std::min<u32>(size, static_cast<u32>(command.size()));
    return command.size() >= size;
  };
  const auto result = [](bool appended) { return appended ? CommandResult::Ok : CommandResult::Overflow; };

  switch (command[0])
  {
    case CMD_CALENDAR_CLOCK:
    {
      // The host's local date and time: year, month, day, weekday (Sunday 0), hour, minute, second.
      const std::time_t now = std::time(nullptr);
      std::tm local = {};
#ifdef _MSC_VER
      localtime_s(&local, &now);
#else
      localtime_r(&now, &local);
#endif
      const std::array<u8, 8> clock = {REPORT_NORMAL,
                                       static_cast<u8>(local.tm_year % 100),
                                       static_cast<u8>(local.tm_mon + 1),
                                       static_cast<u8>(local.tm_mday),
                                       static_cast<u8>(local.tm_wday),
                                       static_cast<u8>(local.tm_hour),
                                       static_cast<u8>(local.tm_min),
                                       node.calendar_seconds};
      node.calendar_seconds = static_cast<u8>((node.calendar_seconds + 1) % 60);
      return result(reply.Append(clock));
    }

    case CMD_CALENDAR_ROM:
      // 71 FF FF 01 asks for the area switch; the calendar ROM contents themselves are only used by other systems.
      if (!need(4))
        return result(reply.Append(REPORT_PARAMETER_ERROR));
      return result(reply.Append(REPORT_NORMAL) && reply.Append(static_cast<u8>(node.calendar_area & 0x0f)));

    case CMD_CALENDAR_READ_ID:
    {
      if (!need(4))
        return result(reply.Append(REPORT_PARAMETER_ERROR));
      std::array<u8, 4> value;
      if (ReadBE16(command, 1) == 0x7f00)
      {
        AppendBE32(value, CALENDAR_MAIN_ID);
        return result(reply.Append(REPORT_NORMAL) && reply.Append(value));
      }
      if (ReadBE16(command, 1) == 0x8000)
      {
        static constexpr std::string_view INIT_COMPLETE = "<INIT COMPLETE!>";
        std::array<u8, 4> inverted;
        AppendBE32(value, node.calendar_sub_id);
        AppendBE32(inverted, ~node.calendar_sub_id);
        return result(
          reply.Append(REPORT_NORMAL) &&
          reply.Append(std::span<const u8>(reinterpret_cast<const u8*>(INIT_COMPLETE.data()), INIT_COMPLETE.size())) &&
          reply.Append(value) && reply.Append(inverted));
      }
      return CommandResult::Ok;
    }

    case CMD_CALENDAR_WRITE_ID:
      if (!need(12))
        return result(reply.Append(REPORT_PARAMETER_ERROR));
      if (ReadBE16(command, 1) == 0x8010)
        node.calendar_sub_id = (ReadBE16(command, 4) << 16) | ReadBE16(command, 6);
      return result(reply.Append(REPORT_NORMAL));

    case CMD_CALENDAR_ID_STREAM:
      // The game streams the machine IDs a byte at a time; 01 takes the next byte.
      if (!need(2))
        return result(reply.Append(REPORT_PARAMETER_ERROR));
      return result(reply.Append(REPORT_NORMAL));

    default:
      return CommandResult::Unknown;
  }
}

// Vendor commands of the memory card reader. The boot ROM knows only 70 (RAM read, write and execute); 70 02 starts
// the uploaded firmware, which keeps the node address and adds 71-77; its reset returns to the boot ROM without an
// address. Firmware jobs complete at once.
// Card jobs transfer whole sectors between the card in the selected port and the reader RAM; an empty port gives
// "no response". Plate jobs end with "no device" unless the set fits a plate to CN63.
JVSBus::CommandResult JVSBus::ExecuteReaderCommand(Node& node, std::span<const u8> command, u32& consumed,
                                                   Reply& reply)
{
  const auto report = [&reply](u8 value) {
    return reply.Append(value) ? CommandResult::Ok : CommandResult::Overflow;
  };
  // A command cut short by the end of the packet is a parameter error that swallows the rest.
  const auto need = [&](u32 size) {
    if (command.size() >= size)
    {
      consumed = size;
      return true;
    }
    consumed = static_cast<u32>(command.size());
    return false;
  };

  if (command[0] == CMD_READER_RAM)
  {
    if (!need(2))
      return report(REPORT_PARAMETER_ERROR);

    switch (command[1])
    {
      case RAM_SUB_READ:
      {
        if (!need(6))
          return report(REPORT_PARAMETER_ERROR);
        const u32 address = ReadBE24(command, 2);
        const u32 length = command[5];
        if (length == 0 || length > READER_TRANSFER_MAX || address + length > READER_RAM_SIZE)
          return report(REPORT_PARAMETER_ERROR);
        return (reply.Append(REPORT_NORMAL) &&
                reply.Append(std::span<const u8>(node.ram.data() + address, length))) ?
                 CommandResult::Ok :
                 CommandResult::Overflow;
      }

      case RAM_SUB_WRITE:
      {
        if (!need(6) || !need(6 + command[5]))
          return report(REPORT_PARAMETER_ERROR);
        const u32 address = ReadBE24(command, 2);
        const u32 length = command[5];
        if (length == 0 || length > READER_TRANSFER_MAX || address + length > READER_RAM_SIZE)
          return report(REPORT_PARAMETER_ERROR);
        std::copy_n(command.begin() + 6, length, node.ram.begin() + address);
        return report(REPORT_NORMAL);
      }

      case RAM_SUB_EXECUTE:
        if (!need(5))
          return report(REPORT_PARAMETER_ERROR);
        if (!node.firmware_running)
        {
          VERBOSE_LOG("[S573JVS] memory card reader starts its firmware at 0x{:06X}", ReadBE24(command, 2));
          node.firmware_running = true;
          node.status = READER_NOT_STARTED;
        }
        return report(REPORT_NORMAL);

      default:
        return CommandResult::Unknown;
    }
  }

  if (!node.firmware_running)
    return CommandResult::Unknown;

  switch (command[0])
  {
    case CMD_READER_STATUS:
      return (reply.Append(REPORT_NORMAL) && reply.Append(static_cast<u8>(node.status >> 8)) &&
              reply.Append(static_cast<u8>(node.status))) ?
               CommandResult::Ok :
               CommandResult::Overflow;

    case CMD_READER_PLATE:
    {
      if (!need(2))
        return report(REPORT_PARAMETER_ERROR);

      const u32 slot = command[1] & 1;
      const u8 sub = static_cast<u8>(command[1] & ~1);
      if (sub == 0x10)
      {
        // Password for the later jobs of this slot; taken at once.
        if (!need(10))
          return report(REPORT_PARAMETER_ERROR);
        if ((node.status & READER_PLATE_BUSY) != 0)
          return report(REPORT_BUSY);
        std::copy_n(command.begin() + 2, 8, node.plate_password[slot].begin());
        node.status &= static_cast<u16>(~0x0040);
        return report(REPORT_NORMAL);
      }

      u16 busy;
      bool valid = true;
      u32 eeprom = 0;
      u32 ram = 0;
      u32 length = 0;
      switch (sub)
      {
        case 0x00:
          // Reset and identify the plate.
          if ((node.status & READER_PLATE_BUSY) != 0)
            return report(REPORT_BUSY);
          node.status = static_cast<u16>((node.status | READER_PLATE_BUSY) & ~READER_PLATE_ERRORS);
          busy = READER_PLATE_BUSY;
          break;

        case 0x20:
        case 0x30:
        {
          // Read the plate into RAM, or page-write it from RAM.
          if (!need(9))
            return report(REPORT_PARAMETER_ERROR);
          const bool read = (sub == 0x20);
          eeprom = ReadBE16(command, read ? 2 : 5);
          ram = ReadBE24(command, read ? 4 : 2);
          length = ReadBE16(command, 7);
          valid = length > 0 && eeprom + length <= PLATE_SIZE && ram + length <= READER_RAM_SIZE &&
                  (read || ((eeprom | length) & 7) == 0);
          busy = READER_PLATE_READ_WRITE_BUSY;
          break;
        }

        case 0x40:
        case 0x50:
          // Read or program the configuration registers.
          if (!need(5))
            return report(REPORT_PARAMETER_ERROR);
          ram = ReadBE24(command, 2);
          valid = ram + PLATE_CONFIG_SIZE <= READER_RAM_SIZE;
          busy = READER_PLATE_CONFIG_BUSY;
          break;

        case 0x60:
          busy = READER_PLATE_MASS_PROGRAM_BUSY;
          break;

        case 0x70:
          // New configuration password.
          if (!need(10))
            return report(REPORT_PARAMETER_ERROR);
          busy = READER_PLATE_PASSWORD_BUSY;
          break;

        default:
          return CommandResult::Unknown;
      }

      if (sub != 0x00)
      {
        if ((node.status & (READER_PLATE_BUSY | READER_PLATE_ERRORS)) != 0)
          return report(REPORT_BUSY);
        if (!valid)
          return report(REPORT_PARAMETER_ERROR);
        node.status |= busy;
      }

      if (slot != PLATE_SLOT_CN63 || !node.plate.has_value())
      {
        node.status = static_cast<u16>((node.status & ~READER_PLATE_BUSY) | READER_PLATE_NO_DEVICE);
        return report(REPORT_NORMAL);
      }

      // The fitted plate accepts every password. Mass programming and the password change leave its contents as
      // they are.
      SecurityPlate& plate = node.plate.value();
      switch (sub)
      {
        case 0x20:
          std::copy_n(plate.data.begin() + eeprom, length, node.ram.begin() + ram);
          break;
        case 0x30:
          std::copy_n(node.ram.begin() + ram, length, plate.data.begin() + eeprom);
          break;
        case 0x40:
          std::copy_n(plate.config.begin(), PLATE_CONFIG_SIZE, node.ram.begin() + ram);
          break;
        case 0x50:
          std::copy_n(node.ram.begin() + ram, PLATE_CONFIG_SIZE, plate.config.begin());
          break;
        default:
          break;
      }
      node.status &= static_cast<u16>(~READER_PLATE_BUSY);
      return report(REPORT_NORMAL);
    }

    case CMD_READER_CARD_START:
      if ((node.status & (READER_STARTING | READER_NOT_STARTED)) != READER_NOT_STARTED)
        return report(REPORT_BUSY);
      // The card task reports ready.
      node.status &= static_cast<u16>(~(READER_STARTING | READER_NOT_STARTED));
      return report(REPORT_NORMAL);

    case CMD_READER_CARD_READ:
    case CMD_READER_CARD_WRITE:
    {
      if (!need(8))
        return report(REPORT_PARAMETER_ERROR);
      if ((node.status & (READER_CARD_BUSY | READER_CARD_ERRORS | READER_NOT_STARTED)) != 0)
        return report(REPORT_BUSY);

      const bool read = (command[0] == CMD_READER_CARD_READ);
      const u32 sector_word = ReadBE16(command, read ? 1 : 4);
      const u32 slot = sector_word >> CARD_SLOT_SHIFT;
      const u32 sector = sector_word & CARD_SECTOR_MASK;
      const u32 ram = ReadBE24(command, read ? 3 : 1);
      const u32 count = ReadBE16(command, 6);
      if (count == 0 || sector + count > CARD_SECTORS || ram + count * CARD_SECTOR_SIZE > READER_RAM_SIZE)
        return report(REPORT_PARAMETER_ERROR);

      // Without a card a read ends with "no response" and a write with "write failed". A read of a card completes
      // OK unless its FLAG reports "no write yet"; a write clears that FLAG and ends with the firmware's verify read
      // of sector 0, which then completes OK.
      u16 result;
      std::optional<MemoryCard>& card = m_cards[slot];
      if (!card.has_value())
      {
        result = read ? READER_CARD_NO_RESPONSE : READER_CARD_WRITE_FAILED;
      }
      else
      {
        u8* const card_data = card->data.data() + sector * CARD_SECTOR_SIZE;
        u8* const ram_data = node.ram.data() + ram;
        const u32 size = count * CARD_SECTOR_SIZE;
        if (read)
        {
          std::copy_n(card_data, size, ram_data);
        }
        else
        {
          if (!std::equal(ram_data, ram_data + size, card_data))
          {
            card->dirty = true;
            card->write_count++;
          }
          std::copy_n(ram_data, size, card_data);
          card->no_write_yet = false;
        }
        result = card->no_write_yet ? 0 : READER_CARD_OK;
      }

      node.status = static_cast<u16>((node.status & READER_CARD_COMPLETION_KEEP) | result);
      return report(REPORT_NORMAL);
    }

    case CMD_READER_CARD_CLEAR:
      if ((node.status & READER_CARD_BUSY) != 0)
        return report(REPORT_BUSY);
      node.status &= static_cast<u16>(~READER_CARD_ERRORS);
      return report(REPORT_NORMAL);

    case CMD_READER_PAD:
      // Both controller ports are empty.
      if ((node.status & (READER_CARD_BUSY | READER_NOT_STARTED)) != 0)
        return report(REPORT_BUSY);
      return (reply.Append(REPORT_NORMAL) && reply.Append(std::array<u8, 4>{})) ? CommandResult::Ok :
                                                                                     CommandResult::Overflow;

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

bool JVSBus::DoState(StateWrapper& sw)
{
  u32 node_count = static_cast<u32>(m_nodes.size());
  sw.Do(&node_count);
  if (sw.HasError() || node_count != m_nodes.size())
    return false;

  for (Node& node : m_nodes)
  {
    u8 type = static_cast<u8>(node.type);
    u32 ram_size = static_cast<u32>(node.ram.size());
    bool has_plate = node.plate.has_value();
    sw.Do(&type);
    sw.Do(&ram_size);
    sw.Do(&has_plate);
    if (sw.HasError() || type != static_cast<u8>(node.type) || ram_size != node.ram.size() ||
        has_plate != node.plate.has_value())
    {
      return false;
    }

    sw.Do(&node.address);
    sw.Do(&node.reset_count);
    sw.DoArray(node.last_reply.data.data(), node.last_reply.data.size());
    sw.Do(&node.last_reply.size);
    sw.DoBytes(node.ram.data(), node.ram.size());
    sw.Do(&node.firmware_running);
    sw.Do(&node.status);
    for (auto& password : node.plate_password)
      sw.DoArray(password.data(), password.size());
    if (node.plate.has_value())
    {
      sw.DoArray(node.plate->data.data(), node.plate->data.size());
      sw.DoArray(node.plate->config.data(), node.plate->config.size());
    }
    if (node.type == JVSDeviceType::MasterCalendar)
    {
      sw.Do(&node.calendar_area);
      sw.Do(&node.calendar_seconds);
      sw.Do(&node.calendar_sub_id);
      if (sw.IsReading() && node.calendar_seconds >= 60)
        return false;
    }
    if (sw.IsReading() && node.last_reply.size > node.last_reply.data.size())
      return false;
  }

  if (sw.GetVersion() >= 76)
  {
    for (std::optional<MemoryCard>& card : m_cards)
    {
      bool present = card.has_value();
      bool no_write_yet = present && card->no_write_yet;
      sw.Do(&present);
      sw.Do(&no_write_yet);
      if (sw.HasError() || present != card.has_value())
        return false;
      if (present)
        card->no_write_yet = no_write_yet;
    }
  }

  sw.DoArray(m_tx.data(), m_tx.size());
  sw.Do(&m_tx_size);
  sw.DoArray(m_rx.data(), m_rx.size());
  sw.Do(&m_rx_size);
  sw.Do(&m_rx_read);
  if (sw.IsReading() && (m_tx_size > m_tx.size() || m_rx_size > m_rx.size() || m_rx_read > m_rx_size))
    return false;
  return !sw.HasError();
}

} // namespace KonamiSystem573
