// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/devices/video/disc_player.h"
#include "core/types.h"

/// UART2 of the FDC37C665GT Super I/O. From substream on it is wired to the external disc player's serial control
/// link; on 1st Style, whose player is on SIO1, it is the network port.
class StateWrapper;

namespace KonamiTwinkleUART {

enum class Role : u8
{
  Player,
  Network,
};

void Initialize(Role role, u32 seek_digits);
void Reset();
void Shutdown();

u32 ReadRegister(u32 reg);
void WriteRegister(u32 reg, u32 value);

const DiscPlayer::State& GetPlayerState();

/// Network role: a byte on the receive line, the modem inputs the link drives, and the port's character time and
/// line rate.
void ReceiveNetworkByte(u8 data);
void SetNetworkModemInputs(bool cts, bool dsr, bool dcd);
TickCount GetCharacterTicks();
u32 GetBitRate();

bool DoState(StateWrapper& sw);

} // namespace KonamiTwinkleUART
