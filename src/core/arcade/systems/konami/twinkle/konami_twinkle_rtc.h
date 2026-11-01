// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <string_view>

class Error;

/// RTC-65271 real-time clock with its 4 KB of battery-backed extended RAM.
namespace KonamiTwinkleRTC {

bool Initialize(std::string_view persistence_directory, Error* error);
void Shutdown();

/// Chip address pins A0-A5: A0 = 0 selects the register index, A0 = 1 the register data.
u32 ReadClock(u32 address);
void WriteClock(u32 address, u32 value);

/// Chip address pins A0-A5: addresses 0x00-0x1F are the data window, 0x20 the page register.
u32 ReadXRAM(u32 address);
void WriteXRAM(u32 address, u32 value);

} // namespace KonamiTwinkleRTC
