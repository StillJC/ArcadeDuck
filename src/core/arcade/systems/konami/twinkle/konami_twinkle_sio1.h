// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/devices/video/disc_player.h"
#include "core/types.h"

/// The external disc player's serial control link on 1st Style, which is on the PlayStation's own SIO1 port. Later
/// boards put the player on UART2 instead and use SIO1 for the network link.
namespace KonamiTwinkleSIO1 {

void Initialize(u32 seek_digits);
void Reset();
void Shutdown();

const DiscPlayer::State& GetPlayerState();

} // namespace KonamiTwinkleSIO1
