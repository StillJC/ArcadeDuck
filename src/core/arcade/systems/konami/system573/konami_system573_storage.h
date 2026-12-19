// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class Error;
class StateWrapper;

namespace Arcade::SaveState {
class PersistentFile;
}

namespace KonamiSystem573 {

// Reads the persistent image at 'path', or creates it from 'seed' when it does not exist yet. A missing
// seed yields an erased (0xFF) image. An existing file of the wrong size is rejected rather than resized.
bool LoadPersistentImage(std::string_view path, size_t size, std::span<const u8> seed, std::vector<u8>* data,
                         Error* error);
// The image LoadPersistentImage() would return, without creating the file.
bool ReadPersistentImage(std::string_view path, size_t size, std::span<const u8> seed, std::vector<u8>* data,
                         Error* error);
bool SavePersistentImage(std::string_view path, std::span<const u8> data, Error* error);

// Flash arrays are stored as MAME stores them: one file per chip, in bank order with the lower byte lane first, each
// holding the chip's bytes in address order. 'data' is the interleaved image FlashMemory works on. An array without
// any files starts from 'seed', or erased without one. An array with only some of its files, or a file of the wrong
// size, is rejected, since the missing chips cannot be recreated. A save that stopped part way is finished first, or
// the read fails.
bool ReadFlashChips(std::span<const std::string> paths, std::span<const u8> seed, std::vector<u8>* data, Error* error);
// As ReadFlashChips(), and creates the files of an array that has none. 'file' records every chip.
bool LoadFlashChips(std::span<const std::string> paths, std::span<const u8> seed, std::vector<u8>* data,
                    Arcade::SaveState::PersistentFile* file, Error* error);
// Copies chip 'chip' (bank chip / 2, lane chip & 1) out of the interleaved image 'data'.
void ExtractFlashChip(std::span<const u8> data, size_t chip, std::span<u8> out);
// Writes the chips of 'data' selected by the 'chips' mask (see FlashMemory::GetDirtyChips()); bits past the last chip
// are ignored. Every chip is written in full beside its file before any file is replaced; a failure before that leaves
// every file as it was, and a failure while replacing them leaves a journal by which the next save or read finishes
// the replacement. 'file', when given, records each chip replaced, and a chip it records as already holding its
// contents is skipped.
bool SaveFlashChips(std::span<const std::string> paths, std::span<const u8> data, u32 chips,
                    Arcade::SaveState::PersistentFile* file, Error* error);

// Formats a 128 KiB PlayStation memory card image as an empty card.
void FormatMemoryCardImage(std::span<u8> image);

// An array of Fujitsu 29F016A flash chips as wired on the System 573 main board and its PCMCIA cards.
// The chips are used in pairs on a 16-bit bus (lower chip on D0-D7, upper chip on D8-D15). Each pair is a
// 4 MiB bank, and the backing store keeps the two lanes interleaved byte by byte, which is the order the
// CPU sees on the bus.
class FlashMemory
{
public:
  static constexpr u32 BANK_SIZE = 0x400000;
  static constexpr u32 CHIP_SIZE = 0x200000;

  // 'contents' must be a whole number of banks, at most 16 (32 chips).
  void Assign(std::vector<u8> contents);
  // Replaces the contents as a write would, so they are stored on the next save.
  void Replace(std::vector<u8> contents);

  [[nodiscard]] u32 GetBankCount() const { return static_cast<u32>(m_data.size() / BANK_SIZE); }
  [[nodiscard]] std::span<const u8> GetData() const { return m_data; }
  [[nodiscard]] bool IsDirty() const { return m_dirty_chips != 0; }
  // One bit per chip changed since the last save, chip = bank * 2 + lane. Replace() sets every bit.
  [[nodiscard]] u32 GetDirtyChips() const { return m_dirty_chips; }
  void ClearDirty() { m_dirty_chips = 0; }

  // Returns every chip to array-read mode.
  void Reset();

  // 'offset' is the byte offset inside the 4 MiB bank window. Widths of 1, 2 and 4 bytes are supported.
  [[nodiscard]] u32 Read(u32 bank, u32 offset, u32 width) const;
  void Write(u32 bank, u32 offset, u32 width, u32 value);

  // True while every chip is in array-read mode, so no command sequence is part-way through.
  [[nodiscard]] bool IsIdle() const;

  // The command state of each chip. The contents are matched by fingerprint instead.
  bool DoState(StateWrapper& sw);

private:
  enum class State : u8
  {
    ReadArray,
    Unlock1,
    Unlock2,
    Autoselect,
    Program,
    EraseSetup,
    EraseUnlock1,
    EraseUnlock2,
  };

  [[nodiscard]] u8 ReadChip(u32 bank, u32 lane, u32 address) const;
  void WriteChip(u32 bank, u32 lane, u32 address, u8 value);
  void EraseRange(u32 bank, u32 lane, u32 first_address, u32 byte_count);

  std::vector<u8> m_data;
  std::vector<State> m_states;
  u32 m_dirty_chips = 0;
};

// ST M48T58: 8 KiB of battery-backed RAM whose last eight bytes are the clock registers.
//
// The clock keeps running on the battery while the emulator is closed, so it is derived from the host
// clock rather than from emulated time. The saved image is the raw 8 KiB, as MAME stores it.
class M48T58
{
public:
  static constexpr u32 DATA_SIZE = 0x2000;
  static constexpr u32 NVRAM_SIZE = DATA_SIZE - 8;
  // Earlier releases stored the host time of the save after the data. It is no longer used.
  static constexpr u32 LEGACY_PERSISTENT_SIZE = DATA_SIZE + sizeof(u64);

  // 'persistent' is the saved image (see Serialize()), or empty to start from 'seed' and the host time.
  // Returns false if 'persistent' is not a valid image.
  bool Initialize(std::span<const u8> persistent, std::span<const u8> seed);

  [[nodiscard]] std::vector<u8> Serialize() const;
  [[nodiscard]] bool IsDirty() const { return m_dirty; }
  void ClearDirty() { m_dirty = false; }

  // A machine reset releases the read/write latches but does not touch the clock.
  void Reset();

  [[nodiscard]] u8 Read(u32 address) const;
  void Write(u32 address, u8 value);

  // The battery-backed RAM without the clock registers. The clock follows the host time, so its registers are not
  // persistent data for save-state matching.
  [[nodiscard]] std::span<const u8> GetNVRAM() const { return std::span<const u8>(m_data.data(), NVRAM_SIZE); }

  // The control register and the latched clock registers of an access in progress. The clock itself keeps running on
  // the host time, as it does while the cabinet is off.
  bool DoState(StateWrapper& sw);

private:
  static constexpr u32 REG_CONTROL = 0x1ff8;
  static constexpr u32 REG_COUNT = 8;

  [[nodiscard]] s64 GetClockSeconds() const;
  void LoadClockRegisters(std::span<const u8, REG_COUNT> registers);
  void StoreClockRegisters(std::span<u8, REG_COUNT> registers, s64 seconds) const;
  void CommitWrite();

  std::array<u8, DATA_SIZE> m_data{};
  std::array<u8, REG_COUNT> m_latched{};
  bool m_stopped = false;
  s64 m_frozen_seconds = 0;
  s64 m_offset = 0;
  bool m_dirty = false;
};

} // namespace KonamiSystem573
