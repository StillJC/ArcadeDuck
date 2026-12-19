// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

class Error;

/// The sample hard disk on the sound board. It is read-only.
class StateWrapper;

namespace KonamiTwinkleATA {

bool Initialize(const char* path, Error* error);
void Reset();
void Shutdown();

/// Task file registers 0-7 of chip select 0. The data register is 16 bits wide.
u32 ReadRegister(u32 reg);
void WriteRegister(u32 reg, u32 value);

/// Task file and transfer position. The disk is read-only, so nothing of its contents is saved.
bool DoState(StateWrapper& sw);

} // namespace KonamiTwinkleATA
