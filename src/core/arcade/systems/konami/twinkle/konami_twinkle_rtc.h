// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <string_view>
#include <vector>

class Error;
class StateWrapper;

namespace Arcade::SaveState {
struct NVRAMComponent;
}

/// RTC-65271 real-time clock with its 4 KB of battery-backed extended RAM.
namespace KonamiTwinkleRTC {

bool Initialize(std::string_view persistence_directory, Error* error);
void Shutdown();

/// The chip runs on its battery through a system reset, but its update cycle is timed against emulated time, which
/// restarts at zero. Call after the timing epoch has been reset.
void Reset();

/// Chip address pins A0-A5: A0 = 0 selects the register index, A0 = 1 the register data.
u32 ReadClock(u32 address);
void WriteClock(u32 address, u32 value);

/// Chip address pins A0-A5: addresses 0x00-0x1F are the data window, 0x20 the page register.
u32 ReadXRAM(u32 address);
void WriteXRAM(u32 address, u32 value);

/// The backup RAM and the persisted chip settings (A, B, the alarms and the user RAM). The time itself is not
/// persistent: it is set from the host clock at power-on.
void GetNVRAMComponents(std::vector<Arcade::SaveState::NVRAMComponent>* components);

/// Clock registers and timing. Backup RAM contents are matched by fingerprint instead.
bool DoState(StateWrapper& sw);

} // namespace KonamiTwinkleRTC
