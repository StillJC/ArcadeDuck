// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/sio.h"
#include "core/types.h"

#include <array>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class CDImage;
class TimingEvent;

namespace KonamiSystem573 {

// External multisession unit on the console's second serial port.
//
// The console talks to it with SLIP frames at 115200 bit/s. A frame carries a source node, a destination node mask
// and a CRC-16. Each console node has a session; its application messages travel in a sliding-window byte stream
// that is acknowledged and numbered per byte.
class MultisessionUnit final : public SIO::SerialDevice
{
public:
  MultisessionUnit();
  ~MultisessionUnit() override;

  // The disc in the unit's own drive, the source of the files the console asks for.
  void SetDisc(std::unique_ptr<CDImage> disc);

  // Files of an undumped unit disc that the console only opens. Without a disc, an open of one of these completes.
  void SetUndumpedDiscFiles(std::vector<std::string> names);

  void Reset();

  void OnByteTransmitted(u8 value) override;

private:
  static constexpr u32 MAX_NODES = 4;
  static constexpr u32 MAX_FRAME_SIZE = 0x3ee;
  // A frame holds at most 0x40 bytes with its header and CRC.
  static constexpr u32 MAX_PAYLOAD_SIZE = 0x3c;
  static constexpr u32 RECORD_SIZE = 0x20;
  static constexpr u32 STREAM_BUFFER_SIZE = 0x800;
  static constexpr u32 MAX_INFO_REQUESTS = 5;
  static constexpr u32 NUM_STREAM_COMMANDS = 9;
  static constexpr u32 MEMBERSHIP_ANNOUNCEMENTS = 4;

  struct InfoRequest
  {
    u8 node;
    u8 length;
  };

  struct Session
  {
    bool active;
    u64 last_receive_tick;

    // Identification sent with the opening message.
    u32 record_size;
    std::array<u8, RECORD_SIZE> record;

    // Byte stream: sequence numbers count bytes and wrap at 256.
    u8 send_next;
    u8 send_acked;
    u8 receive_next;
    bool ack_pending;
    u32 send_count;
    u32 receive_count;
    std::array<u8, STREAM_BUFFER_SIZE> send_buffer;
    std::array<u8, STREAM_BUFFER_SIZE> receive_buffer;

    // Membership changes still to be announced to the console.
    u32 changed_nodes;
    u32 announced_generation;
    u32 announcement_count;

    // Replies owed to the console, sent in the order of the unit's reply handlers.
    bool hello_reply_pending;
    bool ping_reply_pending;
    u32 info_request_count;
    std::array<InfoRequest, MAX_INFO_REQUESTS> info_requests;
    std::array<bool, NUM_STREAM_COMMANDS> command_reply_pending;
    std::array<u8, NUM_STREAM_COMMANDS> command_reply_result;

    // Result of the last command that finishes asynchronously, reported after the given number of service ticks.
    u32 completion_ticks;
    u8 completion_result;
    bool completion_reply_pending;
  };

  void ReceiveFrame(std::span<const u8> frame);
  void ReceiveMessages(u32 node, std::span<const u8> data);
  u32 OnHello(u32 node, Session& session, std::span<const u8> data);
  u32 OnStreamPacket(Session& session, std::span<const u8> data);
  u32 OnStreamMessage(u32 node, Session& session, std::span<const u8> data);
  void ReceiveStreamData(u32 node, Session& session);
  [[nodiscard]] bool OpenFile(std::string_view path);

  void OpenSession(u32 node, Session& session, std::span<const u8> record);
  void ExpireSessions(u64 now);
  void NoteMembershipChange(u32 node);
  void AnnounceMembership(Session& session);

  void PollSession(u32 node, Session& session);
  void AnswerInfoRequests(Session& session);
  void SendStream(u32 node, Session& session);
  [[nodiscard]] bool AppendStreamData(Session& session, std::span<const u8> data);
  [[nodiscard]] std::span<const u8> GetRecord(u32 node) const;

  void QueueOutput(u32 node, std::span<const u8> data);
  void FlushOutput(u32 node);
  void SendFrame(u32 node, std::span<const u8> payload);

  [[nodiscard]] bool HasPendingWork() const;
  void UpdatePollEvent();
  static void PollEventCallback(void* param, TickCount ticks, TickCount ticks_late);

  // SLIP decoder state.
  std::array<u8, MAX_FRAME_SIZE> m_frame{};
  u32 m_frame_length = 0;
  bool m_discard = false;
  bool m_escape = false;

  // Messages collected for the frame being answered.
  std::array<u8, MAX_PAYLOAD_SIZE> m_output{};
  u32 m_output_size = 0;

  std::array<Session, MAX_NODES> m_sessions{};

  // Nodes whose sessions changed, and the number of changes so far.
  u32 m_changed_nodes = 0;
  u32 m_generation = 0;

  std::unique_ptr<CDImage> m_disc;
  std::vector<std::string> m_undumped_disc_files;
  std::unique_ptr<TimingEvent> m_poll_event;
};

} // namespace KonamiSystem573
