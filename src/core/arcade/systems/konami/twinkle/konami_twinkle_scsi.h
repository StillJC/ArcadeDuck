// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/devices/storage/ncr53cf96.h"

class Error;

class StateWrapper;

namespace KonamiTwinkleScsi {

using DeferredStopReason = NCR53CF96::DeferredStopReason;

/// Opens the program CD and attaches it to the NCR53CF96 as SCSI target 4.
bool Initialize(const char* program_cd_path, Error* error);
void Reset();
void Shutdown();
bool IsActive();

u32 ReadRegister(u32 width, u32 offset);
void WriteRegister(u32 width, u32 offset, u32 value, u32 pc);

/// Returns the pending controlled-stop reason once after it is requested.
DeferredStopReason ConsumeDeferredStopRequest();
u8 GetActiveCommand();
u8 GetTargetCommandOpcode();

/// DMA channel 5 transfer from the NCR53CF96 Data In path.
void DMARead(u32* data, u32 word_count);

bool DoState(StateWrapper& sw);

} // namespace KonamiTwinkleScsi
