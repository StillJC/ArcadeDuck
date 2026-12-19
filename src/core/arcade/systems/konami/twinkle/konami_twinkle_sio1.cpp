// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/twinkle/konami_twinkle_sio1.h"

#include "core/arcade/devices/serial/delayed_sender.h"
#include "core/arcade/devices/video/jlip_player.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_video.h"
#include "core/sio.h"

#include "util/state_wrapper.h"

#include "common/log.h"

#include <array>

Log_SetChannel(KonamiTwinkleSIO1);

namespace KonamiTwinkleSIO1 {
namespace {

// The player's JLIP ID.
constexpr u8 PLAYER_DEVICE_ID = 0x21;

// How long the player takes to answer a command, as a fraction of a second. The host does not time this closely: its
// device check was satisfied with an answer a full second late.
constexpr u32 REPLY_DELAY_DIVISOR = 10;

class PlayerLink final : public SIO::SerialDevice
{
public:
  PlayerLink() : m_player(PLAYER_DEVICE_ID)
  {
    m_player.SetReplyHandler([this](const std::array<u8, JlipPlayer::Device::FRAME_SIZE>& frame) {
      m_reply.Send(frame.data(), frame.size());
    });
  }

  void Initialize(u32 seek_digits)
  {
    m_player.SetSeekDigits(seek_digits);
    m_reply.Initialize(
      [](u8 data) {
        DEV_LOG("[TWINKLE] SIO1 RX 0x{:02X}", data);
        SIO::QueueReceiveByte(data);
      },
      REPLY_DELAY_DIVISOR);
    Reset();
  }

  void Shutdown() { m_reply.Shutdown(); }

  void Reset()
  {
    m_player.Reset();
    m_reply.Reset();
    m_rts = false;
    UpdateModemLines();
  }

  void OnByteTransmitted(u8 data) override
  {
    DEV_LOG("[TWINKLE] SIO1 TX 0x{:02X}", data);
    const DiscPlayer::State before = m_player.GetState();
    m_player.ReceiveByte(data);

    const DiscPlayer::State& after = m_player.GetState();
    if (before.powered != after.powered || before.chapter != after.chapter || before.transport != after.transport)
      KonamiTwinkleVideo::SetPlayerState(after);
  }

  void OnModemOutputsChanged(bool dtr, bool rts) override
  {
    DEV_LOG("[TWINKLE] SIO1 modem outputs DTR={} RTS={}", dtr, rts);
    m_rts = rts;
    UpdateModemLines();
  }

  const DiscPlayer::State& GetPlayerState() const { return m_player.GetState(); }

  bool DoState(StateWrapper& sw)
  {
    if (!m_player.DoState(sw) || !m_reply.DoState(sw))
      return false;
    sw.Do(&m_rts);
    return !sw.HasError();
  }

  void UpdateModemLines()
  {
    // The player is powered whenever the cabinet is, and it takes the host's request to send as permission to answer
    // with clear to send while it can accept commands.
    SIO::SetModemInputs(m_rts && m_player.IsReadyForCommands(), true);
  }

private:
  JlipPlayer::Device m_player;
  Serial::DelayedSender m_reply;
  bool m_rts = false;
};

PlayerLink s_link;

} // namespace

void Initialize(u32 seek_digits)
{
  s_link.Initialize(seek_digits);
  SIO::AttachDevice(&s_link);
  s_link.Reset();
}

void Reset()
{
  s_link.Reset();
}

void Shutdown()
{
  SIO::AttachDevice(nullptr);
  s_link.Shutdown();
}

const DiscPlayer::State& GetPlayerState()
{
  return s_link.GetPlayerState();
}

bool DoState(StateWrapper& sw)
{
  return s_link.DoState(sw);
}

} // namespace KonamiTwinkleSIO1
