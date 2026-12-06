// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_msu.h"

#include "core/system.h"
#include "core/timing_event.h"

#include "util/cd_image.h"

#include "common/log.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <optional>
#include <utility>

Log_SetChannel(KonamiSystem573MSU);

namespace KonamiSystem573 {
namespace {

constexpr u8 SLIP_END = 0xc0;
constexpr u8 SLIP_ESC = 0xdb;
constexpr u8 SLIP_ESC_END = 0xdc;
constexpr u8 SLIP_ESC_ESC = 0xdd;

constexpr u32 MIN_FRAME_LENGTH = 4;
constexpr u32 MAX_FRAME_LENGTH = 0x40;
constexpr u32 LINK_HEADER_SIZE = 2;
constexpr u32 LINK_CRC_SIZE = 2;
constexpr u16 CRC_RESIDUE = 0xf0b8;
constexpr u32 NODE_ID_BITS = 5;

constexpr u32 OWN_NODE = 0;

// The console is connected to the first of the unit's serial ports; the node number of a port is the port plus one.
constexpr u32 CONSOLE_PORT = 0;

// Messages in the frame payload.
constexpr u8 OP_MEMBERSHIP = 0x01;
constexpr u8 OP_HELLO = 0x02;
constexpr u8 OP_HELLO_REPLY = 0x03;
constexpr u8 OP_PING = 0x1e;
constexpr u8 OP_PING_REPLY = 0x1f;
constexpr u8 OP_OPEN = 0x20;
constexpr u8 OP_STREAM = 0xff;

// Messages in the byte stream.
constexpr u8 OP_INFO_REQUEST = 0x04;
constexpr u8 OP_INFO_REPLY = 0x05;
constexpr u8 OP_OPEN_FILE = 0x40;
constexpr u8 OP_COMPLETION = 0x47;
constexpr u8 OP_AUDIO_ROUTING = 0x50;

constexpr u32 STREAM_HEADER_SIZE = 4;
constexpr u32 STREAM_WINDOW = 0x40;

// Stream commands that are acknowledged with a two byte reply, in the order the unit sends the replies. A size of zero
// means the command is a length byte followed by the data. The commands that go to the unit's control tasks are
// completed later by a separate message.
struct StreamCommand
{
  u8 opcode;
  u8 size;
  u8 reply;
  bool completes_later;
};

constexpr std::array<StreamCommand, 9> STREAM_COMMANDS = {{
  {OP_OPEN_FILE, 0, 0x41, true},
  {0x42, 1, 0x43, true},
  {0x44, 2, 0x45, true},
  {0x4a, 2, 0x4b, true},
  {0x4c, 2, 0x4d, false},
  {OP_AUDIO_ROUTING, 4, 0x51, false},
  {0x58, 2, 0x59, false},
  {0x60, 2, 0x61, false},
  {0x62, 2, 0x63, false},
}};

// The completion message is sent between the replies of the commands 0x4C and 0x50.
constexpr u32 COMPLETION_BEFORE_COMMAND = 5;
static_assert(STREAM_COMMANDS[COMPLETION_BEFORE_COMMAND].opcode == OP_AUDIO_ROUTING);

// The control tasks finish a command within a service tick; opening a file takes a few more.
constexpr u32 COMMAND_COMPLETION_TICKS = 1;
constexpr u32 OPEN_FILE_COMPLETION_TICKS = 2;

constexpr u32 MAX_PATH_SIZE = 0x40;
constexpr u32 MAX_FILE_SIZE = 0x6ff800;

// A session without a frame for this long is closed.
constexpr u64 SESSION_TIMEOUT_MS = 10001;

// The unit services its sessions at this interval when no frame arrives.
constexpr u64 POLL_INTERVAL_MS = 16;

constexpr std::array<u8, 0x20> UNIT_RECORD = {'S', 'E', 'S', 'S', 'I', 'O', 'N'};

constexpr u32 RAW_MODE_OFFSET = 15;
constexpr u32 RAW_MODE1_DATA_OFFSET = 16;
constexpr u32 RAW_MODE2_DATA_OFFSET = 24;

constexpr u32 ISO_SECTOR_SIZE = 2048;
constexpr u32 ISO_PRIMARY_DESCRIPTOR_LBA = 16;
constexpr u32 ISO_ROOT_RECORD_OFFSET = 156;
constexpr u32 ISO_RECORD_EXTENT = 2;
constexpr u32 ISO_RECORD_SIZE = 10;
constexpr u32 ISO_RECORD_FLAGS = 25;
constexpr u32 ISO_RECORD_NAME_LENGTH = 32;
constexpr u32 ISO_RECORD_NAME = 33;
constexpr u32 ISO_RECORD_MIN_LENGTH = 34;
constexpr u8 ISO_FLAG_DIRECTORY = 0x02;

// CRC-16/X-25: reflected polynomial 0x1021, initial value and final XOR 0xffff.
constexpr std::array<u16, 256> MakeCRCTable()
{
  std::array<u16, 256> table{};
  for (u32 i = 0; i < 256; i++)
  {
    u16 crc = static_cast<u16>(i);
    for (u32 bit = 0; bit < 8; bit++)
      crc = (crc & 1) ? static_cast<u16>((crc >> 1) ^ 0x8408) : static_cast<u16>(crc >> 1);
    table[i] = crc;
  }
  return table;
}

constexpr std::array<u16, 256> CRC_TABLE = MakeCRCTable();

u16 UpdateCRC(u16 crc, std::span<const u8> data)
{
  for (const u8 byte : data)
    crc = static_cast<u16>(CRC_TABLE[(crc ^ byte) & 0xff] ^ (crc >> 8));
  return crc;
}

// Distance from b to a in a sequence space that wraps at 256, as a signed value.
s32 SequenceDifference(u8 a, u8 b)
{
  return static_cast<s8>(static_cast<u8>(a - b));
}

u32 ReadLE32(const u8* data)
{
  return static_cast<u32>(data[0]) | (static_cast<u32>(data[1]) << 8) | (static_cast<u32>(data[2]) << 16) |
         (static_cast<u32>(data[3]) << 24);
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b)
{
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
         });
}

// Looks a path up in the ISO 9660 volume of the first track. Returns the file size, or nothing when there is no such
// file.
std::optional<u32> FindFile(CDImage& disc, std::string_view path)
{
  // Extents are relative to the first track and must lie inside it: Seek(1, lba) only adds the track's start, so an
  // LBA past its end would read the following track.
  const u32 track_sectors = (disc.GetTrackCount() >= 1) ? disc.GetTrackLength(1) : 0;
  const auto extent_on_disc = [track_sectors](u32 lba, u32 size) {
    const u64 sector_count = (static_cast<u64>(size) + ISO_SECTOR_SIZE - 1) / ISO_SECTOR_SIZE;
    return static_cast<u64>(lba) + sector_count <= track_sectors;
  };

  std::array<u8, ISO_SECTOR_SIZE> sector;
  const auto read_sector = [&](u32 lba) {
    // The drive finds the user data by the mode in the sector header.
    std::array<u8, CDImage::RAW_SECTOR_SIZE> raw;
    if (lba >= track_sectors || !disc.Seek(1, lba) || disc.Read(CDImage::ReadMode::RawSector, 1, raw.data()) != 1)
      return false;

    const u32 offset = (raw[RAW_MODE_OFFSET] == 2) ? RAW_MODE2_DATA_OFFSET : RAW_MODE1_DATA_OFFSET;
    std::memcpy(sector.data(), &raw[offset], ISO_SECTOR_SIZE);
    return true;
  };

  if (!read_sector(ISO_PRIMARY_DESCRIPTOR_LBA) || std::memcmp(&sector[1], "CD001", 5) != 0)
    return std::nullopt;

  u32 extent = ReadLE32(&sector[ISO_ROOT_RECORD_OFFSET + ISO_RECORD_EXTENT]);
  u32 size = ReadLE32(&sector[ISO_ROOT_RECORD_OFFSET + ISO_RECORD_SIZE]);
  bool is_directory = true;

  while (!path.empty())
  {
    while (path.starts_with('/'))
      path.remove_prefix(1);
    if (path.empty())
      break;

    const size_t end = path.find('/');
    const std::string_view component = path.substr(0, end);
    path = (end == std::string_view::npos) ? std::string_view() : path.substr(end);
    if (!is_directory)
      return std::nullopt;

    if (!extent_on_disc(extent, size))
      return std::nullopt;

    const u32 sector_count = static_cast<u32>((static_cast<u64>(size) + ISO_SECTOR_SIZE - 1) / ISO_SECTOR_SIZE);
    bool found = false;
    for (u32 i = 0; i < sector_count && !found; i++)
    {
      if (!read_sector(extent + i))
        return std::nullopt;

      // Records never cross a sector boundary, and a zero length ends the records of the sector. The directory's size
      // also ends them in its last sector.
      const u32 sector_end = std::min<u32>(ISO_SECTOR_SIZE, size - (i * ISO_SECTOR_SIZE));
      for (u32 position = 0; position < sector_end && sector[position] != 0; position += sector[position])
      {
        const u32 length = sector[position];
        if (length < ISO_RECORD_MIN_LENGTH || position + length > sector_end)
          break;

        const u8* record = &sector[position];
        const u32 name_length = record[ISO_RECORD_NAME_LENGTH];
        if (ISO_RECORD_NAME + name_length > length)
          continue;

        std::string_view name(reinterpret_cast<const char*>(record + ISO_RECORD_NAME), name_length);
        name = name.substr(0, name.find(';'));
        if (name.ends_with('.'))
          name.remove_suffix(1);
        if (!EqualsIgnoreCase(name, component))
          continue;

        extent = ReadLE32(record + ISO_RECORD_EXTENT);
        size = ReadLE32(record + ISO_RECORD_SIZE);
        is_directory = (record[ISO_RECORD_FLAGS] & ISO_FLAG_DIRECTORY) != 0;
        found = true;
        break;
      }
    }

    if (!found)
      return std::nullopt;
  }

  return (is_directory || !extent_on_disc(extent, size)) ? std::nullopt : std::optional<u32>(size);
}

} // namespace

MultisessionUnit::MultisessionUnit()
{
  m_poll_event = std::make_unique<TimingEvent>("System 573 MSU", 1, 1, &MultisessionUnit::PollEventCallback, this);
}

MultisessionUnit::~MultisessionUnit()
{
  m_poll_event->Deactivate();
}

void MultisessionUnit::SetDisc(std::unique_ptr<CDImage> disc)
{
  m_disc = std::move(disc);
}

void MultisessionUnit::SetUndumpedDiscFiles(std::vector<std::string> names)
{
  m_undumped_disc_files = std::move(names);
}

void MultisessionUnit::Reset()
{
  m_poll_event->Deactivate();
  m_frame_length = 0;
  m_discard = false;
  m_escape = false;
  m_output_size = 0;
  m_sessions = {};
  m_changed_nodes = 0;
  m_generation = 0;
}

// Characters of a frame arrive one at a time; a frame ends at an END character that follows at least one byte.
void MultisessionUnit::OnByteTransmitted(u8 value)
{
  if (m_discard && value != SLIP_END)
    return;

  if (value == SLIP_END)
  {
    if (m_frame_length == 0)
    {
      m_discard = false;
      m_escape = false;
      return;
    }

    const u32 length = std::exchange(m_frame_length, 0);
    ReceiveFrame(std::span<const u8>(m_frame.data(), length));
    return;
  }

  if (value == SLIP_ESC)
  {
    m_escape = true;
    return;
  }

  u8 byte = value;
  if (m_frame_length >= MAX_FRAME_SIZE)
  {
    m_frame_length = 0;
    m_discard = true;
    return;
  }

  if (m_escape)
  {
    m_escape = false;
    if (byte == SLIP_ESC_END)
    {
      byte = SLIP_END;
    }
    else if (byte == SLIP_ESC_ESC)
    {
      byte = SLIP_ESC;
    }
    else
    {
      m_frame_length = 0;
      m_discard = true;
      return;
    }
  }

  m_frame[m_frame_length++] = byte;
}

// A frame is [flags, source << 5 | destination mask, payload..., CRC-16 low, high]. A sender without an address yet
// uses source 0 and is known by the number of the port it is connected to plus one.
void MultisessionUnit::ReceiveFrame(std::span<const u8> frame)
{
  if (frame.size() < MIN_FRAME_LENGTH || frame.size() > MAX_FRAME_LENGTH || (frame[0] & 0xf0) != 0)
  {
    WARNING_LOG("Frame of {} bytes with header {:02X} rejected", frame.size(), frame[0]);
    return;
  }

  if (UpdateCRC(0xffff, frame) != CRC_RESIDUE)
  {
    WARNING_LOG("Frame of {} bytes rejected, CRC mismatch", frame.size());
    return;
  }

  const u32 source = frame[1] >> NODE_ID_BITS;
  const u32 destinations = frame[1] & ((1u << NODE_ID_BITS) - 1);
  u32 node;
  if (source == 0)
  {
    if (frame[1] != (1u << OWN_NODE))
    {
      WARNING_LOG("Frame from an unaddressed sender rejected, destination mask {:02X}", destinations);
      return;
    }
    node = CONSOLE_PORT + 1;
  }
  else
  {
    if (CONSOLE_PORT + 1 != source)
    {
      WARNING_LOG("Frame rejected, port {} does not match source node {}", CONSOLE_PORT, source);
      return;
    }
    node = source;
  }

  if ((destinations & (1u << OWN_NODE)) == 0)
  {
    DEV_LOG("Frame from node {} for mask {:02X} is not for this unit", node, destinations);
    return;
  }

  DEV_LOG("Frame from node {}: {:02X}", node, fmt::join(frame, " "));
  ReceiveMessages(node, frame.subspan(LINK_HEADER_SIZE, frame.size() - LINK_HEADER_SIZE - LINK_CRC_SIZE));
}

// The payload of a frame is a run of messages, each one opcode byte followed by its data. A session that is not open
// accepts only the opening messages; an empty frame keeps an open session alive.
void MultisessionUnit::ReceiveMessages(u32 node, std::span<const u8> data)
{
  const u64 now = static_cast<u64>(System::GetGlobalTickCounter());
  ExpireSessions(now);

  Session& session = m_sessions[node - 1];
  if (data.empty() || (!session.active && data[0] != OP_HELLO && data[0] != OP_OPEN))
  {
    if (session.active)
      session.last_receive_tick = now;
    else
      DEV_LOG("Frame from node {} ignored, session closed", node);
    return;
  }

  if (session.active && data[0] != OP_HELLO)
    session.last_receive_tick = now;

  while (!data.empty())
  {
    u32 consumed;
    switch (data[0])
    {
      case OP_HELLO:
        consumed = OnHello(node, session, data);
        break;

      case OP_PING:
        session.ping_reply_pending = true;
        consumed = 1;
        break;

      case OP_STREAM:
        consumed = OnStreamPacket(session, data);
        break;

      default:
        WARNING_LOG("Message {:02X} from node {} is not implemented", data[0], node);
        consumed = 1;
        break;
    }

    if (consumed == 0)
      break;
    data = data.subspan(std::min<size_t>(consumed, data.size()));
  }

  if (session.active)
  {
    ReceiveStreamData(node, session);
    PollSession(node, session);
  }
  UpdatePollEvent();
}

// Opens the session for the node, which is then answered with the node's number. Returns the size of the message, 0
// when it is incomplete.
u32 MultisessionUnit::OnHello(u32 node, Session& session, std::span<const u8> data)
{
  if (data.size() < 2 || data.size() < 2u + data[1])
    return 0;

  const std::span<const u8> record = data.subspan(2, std::min<u32>(data[1], RECORD_SIZE));
  if (!session.active || session.record_size != record.size() ||
      std::memcmp(session.record.data(), record.data(), record.size()) != 0)
  {
    OpenSession(node, session, record);
  }

  session.last_receive_tick = static_cast<u64>(System::GetGlobalTickCounter());
  session.hello_reply_pending = true;
  return 2u + data[1];
}

// A session starts afresh and every session is told about the change of members.
void MultisessionUnit::OpenSession(u32 node, Session& session, std::span<const u8> record)
{
  session = {};
  session.record_size = static_cast<u32>(record.size());
  std::memcpy(session.record.data(), record.data(), record.size());
  session.active = true;
  session.changed_nodes = m_changed_nodes;
  session.announced_generation = m_generation - 1;
  NoteMembershipChange(node);

  VERBOSE_LOG("Node {} opened a session", node);
}

void MultisessionUnit::ExpireSessions(u64 now)
{
  const u64 timeout = (static_cast<u64>(System::GetTicksPerSecond()) * SESSION_TIMEOUT_MS) / 1000;
  for (u32 i = 0; i < MAX_NODES; i++)
  {
    Session& session = m_sessions[i];
    if (!session.active || (now - session.last_receive_tick) < timeout)
      continue;

    VERBOSE_LOG("Session of node {} timed out", i + 1);
    session = {};
    NoteMembershipChange(i + 1);
  }
}

void MultisessionUnit::NoteMembershipChange(u32 node)
{
  const u32 bit = 1u << (node - 1);
  m_changed_nodes |= bit;
  m_generation++;
  for (Session& session : m_sessions)
  {
    session.changed_nodes |= bit;
    session.announcement_count = 0;
  }
}

// Stream packet: [FF, sequence of the first data byte, next sequence expected from the receiver, data length, data].
// Returns the size of the packet, 0 when it is incomplete.
u32 MultisessionUnit::OnStreamPacket(Session& session, std::span<const u8> data)
{
  if (data.size() < STREAM_HEADER_SIZE)
    return 0;

  const u8 sequence = data[1];
  const u8 acknowledge = data[2];
  const u32 length = data[3];
  const u32 packet_size = STREAM_HEADER_SIZE + length;
  if (length > STREAM_WINDOW || SequenceDifference(acknowledge, session.send_next) > 0)
    return packet_size;
  if (data.size() < packet_size)
    return 0;

  // Data up to the acknowledged sequence has arrived and leaves the send buffer.
  const s32 acknowledged = SequenceDifference(acknowledge, session.send_acked);
  if (acknowledged > 0)
  {
    const u32 count = std::min<u32>(static_cast<u32>(acknowledged), session.send_count);
    std::memmove(session.send_buffer.data(), session.send_buffer.data() + count, session.send_count - count);
    session.send_count -= count;
    session.send_acked = acknowledge;
  }

  if (length == 0)
    return packet_size;

  // Data beyond the next expected byte is dropped and sent again; bytes already received are skipped.
  if (SequenceDifference(sequence, session.receive_next) > 0)
    return packet_size;
  if (SequenceDifference(static_cast<u8>(sequence + length), session.receive_next) <= 0)
    return packet_size;

  const u32 skip = static_cast<u8>(session.receive_next - sequence);
  const u32 count = std::min<u32>(length - skip, STREAM_BUFFER_SIZE - session.receive_count);
  std::memcpy(session.receive_buffer.data() + session.receive_count, data.data() + STREAM_HEADER_SIZE + skip, count);
  session.receive_count += count;
  session.receive_next = static_cast<u8>(session.receive_next + count);
  session.ack_pending = true;
  return packet_size;
}

// Application messages carried by the stream.
void MultisessionUnit::ReceiveStreamData(u32 node, Session& session)
{
  u32 position = 0;
  while (position < session.receive_count)
  {
    const u32 consumed = OnStreamMessage(
      node, session, std::span<const u8>(session.receive_buffer.data() + position, session.receive_count - position));
    if (consumed == 0)
      break;
    position += consumed;
  }

  std::memmove(session.receive_buffer.data(), session.receive_buffer.data() + position,
               session.receive_count - position);
  session.receive_count -= position;
}

// Returns the size of the message, 0 when it is incomplete.
u32 MultisessionUnit::OnStreamMessage(u32 node, Session& session, std::span<const u8> data)
{
  if (data[0] == OP_INFO_REQUEST)
  {
    if (data.size() < 3)
      return 0;

    if (session.info_request_count < MAX_INFO_REQUESTS)
      session.info_requests[session.info_request_count++] = {data[1], data[2]};
    return 3;
  }

  const auto command = std::find_if(STREAM_COMMANDS.begin(), STREAM_COMMANDS.end(),
                                    [&](const StreamCommand& entry) { return entry.opcode == data[0]; });
  if (command == STREAM_COMMANDS.end())
  {
    WARNING_LOG("Stream message {:02X} from node {} is not implemented", data[0], node);
    return 1;
  }

  const u32 size = (command->size != 0) ? command->size : ((data.size() >= 2) ? 2u + data[1] : 2u);
  if (data.size() < size)
    return 0;

  // The audio routing mode 2 is refused.
  const u32 index = static_cast<u32>(command - STREAM_COMMANDS.begin());
  session.command_reply_pending[index] = true;
  session.command_reply_result[index] = (data[0] == OP_AUDIO_ROUTING && ((data[3] >> 3) & 3) == 2) ? 0 : 1;

  if (command->completes_later)
  {
    bool success = true;
    if (data[0] == OP_OPEN_FILE)
    {
      const std::string_view path(reinterpret_cast<const char*>(&data[2]), std::min<u32>(data[1], MAX_PATH_SIZE));
      success = OpenFile(path.substr(0, path.find('\0')));
    }

    session.completion_ticks = (data[0] == OP_OPEN_FILE) ? OPEN_FILE_COMPLETION_TICKS : COMMAND_COMPLETION_TICKS;
    session.completion_result = success ? 1 : 0;
  }
  return size;
}

// The file must exist on the unit's disc and fit the unit's file buffer.
// NOTE: The open only completes; the file's contents are not loaded or played.
bool MultisessionUnit::OpenFile(std::string_view path)
{
  if (!m_disc && std::any_of(m_undumped_disc_files.begin(), m_undumped_disc_files.end(),
                             [path](const std::string& name) { return EqualsIgnoreCase(name, path); }))
  {
    VERBOSE_LOG("File '{}' of the undumped disc opened", path);
    return true;
  }

  const std::optional<u32> size = m_disc ? FindFile(*m_disc, path) : std::nullopt;
  if (!size.has_value() || *size > MAX_FILE_SIZE)
  {
    WARNING_LOG("File '{}' cannot be opened", path);
    return false;
  }

  VERBOSE_LOG("File '{}' opened, {} bytes", path, *size);
  return true;
}

// The announcement is repeated; afterwards the session has seen the change.
void MultisessionUnit::AnnounceMembership(Session& session)
{
  if (++session.announcement_count < MEMBERSHIP_ANNOUNCEMENTS)
    return;

  session.changed_nodes = 0;
  session.announced_generation = m_generation;
  if (std::all_of(m_sessions.begin(), m_sessions.end(), [](const Session& other) { return other.changed_nodes == 0; }))
    m_changed_nodes = 0;
}

std::span<const u8> MultisessionUnit::GetRecord(u32 node) const
{
  if (node == 0)
    return UNIT_RECORD;
  return m_sessions[node - 1].record;
}

bool MultisessionUnit::AppendStreamData(Session& session, std::span<const u8> data)
{
  if (data.size() > STREAM_BUFFER_SIZE - session.send_count)
    return false;

  std::memcpy(session.send_buffer.data() + session.send_count, data.data(), data.size());
  session.send_count += static_cast<u32>(data.size());
  return true;
}

// Each request asks for the identification of one node: node 0 is the unit itself, 1..4 are the console nodes.
void MultisessionUnit::AnswerInfoRequests(Session& session)
{
  u32 answered = 0;
  for (; answered < session.info_request_count; answered++)
  {
    const InfoRequest& request = session.info_requests[answered];
    std::array<u8, 2 + RECORD_SIZE> reply = {OP_INFO_REPLY};
    u32 size = 2;
    if (request.node <= MAX_NODES)
    {
      const u32 length = std::min<u32>(request.length, RECORD_SIZE);
      std::memcpy(&reply[2], GetRecord(request.node).data(), length);
      reply[1] = static_cast<u8>(length);
      size += length;
    }

    if (!AppendStreamData(session, std::span<const u8>(reply.data(), size)))
      break;
  }

  std::move(session.info_requests.begin() + answered, session.info_requests.begin() + session.info_request_count,
            session.info_requests.begin());
  session.info_request_count -= answered;
}

// The replies owed to the console, in the order of the unit's reply handlers, followed by the stream data. They share
// one frame as far as it holds them.
void MultisessionUnit::PollSession(u32 node, Session& session)
{
  if (session.hello_reply_pending)
  {
    session.hello_reply_pending = false;
    const std::array<u8, 2> reply = {OP_HELLO_REPLY, static_cast<u8>(node)};
    QueueOutput(node, reply);
  }

  AnswerInfoRequests(session);

  if (session.ping_reply_pending)
  {
    session.ping_reply_pending = false;
    const std::array<u8, 1> reply = {OP_PING_REPLY};
    QueueOutput(node, reply);
  }

  if (session.announced_generation != m_generation)
  {
    if (session.changed_nodes == 0 && m_changed_nodes == 0)
    {
      session.announced_generation = m_generation;
    }
    else
    {
      const std::array<u8, 2> message = {OP_MEMBERSHIP,
                                         static_cast<u8>(((m_generation & 0xf) << 4) | (session.changed_nodes & 0xf))};
      QueueOutput(node, message);
      AnnounceMembership(session);
    }
  }

  for (u32 i = 0; i < STREAM_COMMANDS.size(); i++)
  {
    if (i == COMPLETION_BEFORE_COMMAND && session.completion_reply_pending)
    {
      const std::array<u8, 2> reply = {OP_COMPLETION, session.completion_result};
      if (AppendStreamData(session, reply))
        session.completion_reply_pending = false;
    }

    if (!session.command_reply_pending[i])
      continue;

    const std::array<u8, 2> reply = {STREAM_COMMANDS[i].reply, session.command_reply_result[i]};
    if (AppendStreamData(session, reply))
      session.command_reply_pending[i] = false;
  }

  SendStream(node, session);
  FlushOutput(node);
}

// Sends the data the window allows, or just the acknowledgement when there is none.
void MultisessionUnit::SendStream(u32 node, Session& session)
{
  for (;;)
  {
    if (MAX_PAYLOAD_SIZE - m_output_size < STREAM_HEADER_SIZE)
      FlushOutput(node);

    const u32 in_flight = static_cast<u8>(session.send_next - session.send_acked);
    const u32 unsent = (session.send_count > in_flight) ? (session.send_count - in_flight) : 0;
    const u32 room = MAX_PAYLOAD_SIZE - m_output_size - STREAM_HEADER_SIZE;
    const u32 count = std::min({unsent, STREAM_WINDOW - std::min(in_flight, STREAM_WINDOW), room});
    if (count == 0 && !session.ack_pending)
      return;

    std::array<u8, MAX_PAYLOAD_SIZE> packet = {OP_STREAM, session.send_next, session.receive_next,
                                               static_cast<u8>(count)};
    std::memcpy(&packet[STREAM_HEADER_SIZE], session.send_buffer.data() + in_flight, count);
    QueueOutput(node, std::span<const u8>(packet.data(), STREAM_HEADER_SIZE + count));
    session.send_next = static_cast<u8>(session.send_next + count);
    session.ack_pending = false;
    if (count == 0)
      return;
  }
}

void MultisessionUnit::QueueOutput(u32 node, std::span<const u8> data)
{
  if (data.size() > MAX_PAYLOAD_SIZE - m_output_size)
    FlushOutput(node);

  std::memcpy(m_output.data() + m_output_size, data.data(), data.size());
  m_output_size += static_cast<u32>(data.size());
}

void MultisessionUnit::FlushOutput(u32 node)
{
  if (m_output_size == 0)
    return;

  SendFrame(node, std::span<const u8>(m_output.data(), m_output_size));
  m_output_size = 0;
}

// Sends one frame addressed to the node.
void MultisessionUnit::SendFrame(u32 node, std::span<const u8> payload)
{
  std::array<u8, MAX_FRAME_LENGTH> frame{};
  u32 length = 0;
  frame[length++] = 0;
  frame[length++] = static_cast<u8>((OWN_NODE << NODE_ID_BITS) | (1u << node));
  std::memcpy(&frame[length], payload.data(), payload.size());
  length += static_cast<u32>(payload.size());

  const u16 crc = static_cast<u16>(~UpdateCRC(0xffff, std::span<const u8>(frame.data(), length)));
  frame[length++] = static_cast<u8>(crc);
  frame[length++] = static_cast<u8>(crc >> 8);
  DEV_LOG("Frame to node {}: {:02X}", node, fmt::join(std::span<const u8>(frame.data(), length), " "));

  // Every byte may need an escape, plus one END before and after the frame.
  if (SIO::GetReceiveQueueSpace() < (2 * length) + 2)
  {
    WARNING_LOG("Frame to node {} dropped, serial queue full", node);
    return;
  }

  SIO::QueueReceiveByte(SLIP_END);
  for (u32 i = 0; i < length; i++)
  {
    if (frame[i] == SLIP_END || frame[i] == SLIP_ESC)
    {
      SIO::QueueReceiveByte(SLIP_ESC);
      SIO::QueueReceiveByte((frame[i] == SLIP_END) ? SLIP_ESC_END : SLIP_ESC_ESC);
    }
    else
    {
      SIO::QueueReceiveByte(frame[i]);
    }
  }
  SIO::QueueReceiveByte(SLIP_END);
}

bool MultisessionUnit::HasPendingWork() const
{
  return std::any_of(m_sessions.begin(), m_sessions.end(), [&](const Session& session) {
    return session.active && (session.announced_generation != m_generation || session.completion_ticks != 0 ||
                              session.completion_reply_pending);
  });
}

void MultisessionUnit::UpdatePollEvent()
{
  if (!HasPendingWork())
  {
    m_poll_event->Deactivate();
    return;
  }

  if (!m_poll_event->IsActive())
  {
    const TickCount ticks =
      static_cast<TickCount>((static_cast<u64>(System::GetTicksPerSecond()) * POLL_INTERVAL_MS) / 1000);
    m_poll_event->SetInterval(ticks);
    m_poll_event->Schedule(ticks);
  }
}

void MultisessionUnit::PollEventCallback(void* param, TickCount, TickCount)
{
  MultisessionUnit* const unit = static_cast<MultisessionUnit*>(param);
  for (u32 i = 0; i < MAX_NODES; i++)
  {
    Session& session = unit->m_sessions[i];
    if (!session.active)
      continue;

    // A finished command is reported on the service tick after the control task completes it.
    if (session.completion_ticks != 0 && --session.completion_ticks == 0)
      session.completion_reply_pending = true;
    unit->PollSession(i + 1, session);
  }
  unit->UpdatePollEvent();
}

} // namespace KonamiSystem573
