// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/twinkle/konami_twinkle_uart.h"

#include "core/arcade/devices/serial/uart16550.h"
#include "core/arcade/devices/video/ascii_player.h"
#include "core/arcade/devices/video/jlip_player.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_link.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_video.h"

#include "util/state_wrapper.h"

#include "common/log.h"

Log_SetChannel(KonamiTwinkleUART);

namespace KonamiTwinkleUART {
namespace {

// The Super I/O divides its 24 MHz clock by 13 for its UARTs. The divisor of 12 2nd Style programs is then 9600 baud.
constexpr u32 UART_CLOCK_HZ = 24000000 / 13;

// The player's JLIP ID. 2nd Style addresses every frame to it.
constexpr u8 PLAYER_DEVICE_ID = 0x21;

Uart16550::Chip s_uart;
Role s_role = Role::Player;

// A game may speak either protocol to the player, 7th Style both depending on how it is set up, and the player takes
// whichever it is spoken to in. The state the picture follows is the one the last command changed.
JlipPlayer::Device s_player(PLAYER_DEVICE_ID);
AsciiPlayer::Device s_ascii_player;
const DiscPlayer::State* s_active_state = &s_player.GetState();

void SetModemInputs()
{
  // The player holds CTS asserted while it can take commands. Nothing drives the other lines. On the network port the
  // link drives them, and they start low.
  if (s_role == Role::Player)
    s_uart.SetModemInputs(s_player.IsReadyForCommands(), false, false, false);
}

template<typename Device>
void FeedPlayer(Device& player, u8 data)
{
  const DiscPlayer::State before = player.GetState();
  player.ReceiveByte(data);

  const DiscPlayer::State& after = player.GetState();
  if (before.powered != after.powered || before.chapter != after.chapter || before.transport != after.transport)
  {
    s_active_state = &after;
    KonamiTwinkleVideo::SetPlayerState(after);
  }
}

void Transmit(u8 data)
{
  DEV_LOG("[TWINKLE] UART2 TX 0x{:02X}", data);
  if (s_role == Role::Network)
  {
    KonamiTwinkleLink::OnUART2Transmit(data);
    return;
  }

  FeedPlayer(s_player, data);
  FeedPlayer(s_ascii_player, data);
}

} // namespace

void Initialize(Role role, u32 seek_digits)
{
  s_role = role;
  s_player.SetSeekDigits(seek_digits);
  s_uart.Initialize(UART_CLOCK_HZ, Transmit);
  s_uart.SetModemOutputCallback(role == Role::Network ? Uart16550::Chip::ModemOutputCallback(
                                                          [](bool dtr, bool rts) {
                                                            KonamiTwinkleLink::OnUART2ModemOutputs(dtr, rts);
                                                          }) :
                                                        Uart16550::Chip::ModemOutputCallback());
  s_uart.SetModemInputs(false, false, false, false);
  Reset();
}

void Reset()
{
  s_player.Reset();
  s_ascii_player.Reset();
  s_active_state = &s_player.GetState();
  SetModemInputs();
  s_uart.Reset();
}

void Shutdown()
{
  s_uart.Shutdown();
}

u32 ReadRegister(u32 reg)
{
  return s_uart.ReadRegister(reg);
}

void WriteRegister(u32 reg, u32 value)
{
  s_uart.WriteRegister(reg, static_cast<u8>(value));
}

const DiscPlayer::State& GetPlayerState()
{
  return *s_active_state;
}

void ReceiveNetworkByte(u8 data)
{
  s_uart.ReceiveByte(data);
}

void SetNetworkModemInputs(bool cts, bool dsr, bool dcd)
{
  s_uart.SetModemInputs(cts, dsr, false, dcd);
}

TickCount GetCharacterTicks()
{
  return s_uart.GetCharacterTicks();
}

u32 GetBitRate()
{
  return s_uart.GetBitRate();
}

bool DoState(StateWrapper& sw)
{
  if (!s_uart.DoState(sw) || !s_player.DoState(sw) || !s_ascii_player.DoState(sw))
    return false;

  // The picture follows whichever protocol last changed the player.
  bool ascii_active = (s_active_state == &s_ascii_player.GetState());
  sw.Do(&ascii_active);
  if (sw.IsReading())
    s_active_state = ascii_active ? &s_ascii_player.GetState() : &s_player.GetState();
  return !sw.HasError();
}

} // namespace KonamiTwinkleUART
