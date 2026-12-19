// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <vector>

class Error;

/// The GQ863 sound board: a 68000 running 863a05, a dual-port RAM mailbox to the main CPU, an ATA hard disk and
/// RF5C400 wave RAM.
class StateWrapper;

namespace KonamiTwinkleSound {

/// The program is in 68000 byte order. hdd_path is the sample HDD CHD.
bool Initialize(const std::vector<u8>& program, const char* hdd_path, Error* error);
void Reset();
void Shutdown();

/// Main CPU side of the dual-port RAM. Offsets are relative to 0x1F000000, with one byte every two addresses.
u32 ReadDPRAM(u32 offset);
void WriteDPRAM(u32 offset, u32 value);

/// One output sample of the RF5C400, through the M65851, at 44.1 kHz.
void GenerateAudioFrame(s32* left, s32* right);

/// Called by the ATA drive.
void RaiseATAInterrupt();
void WriteATADMAWord(u16 word);

/// 68000, its RAM, the mailbox, the wave RAM, the RF5C400, the M65851 and the sample disk's drive.
bool DoState(StateWrapper& sw);

/// Bytes DoState() writes, for sizing the state buffer.
size_t GetStateSize();

} // namespace KonamiTwinkleSound
