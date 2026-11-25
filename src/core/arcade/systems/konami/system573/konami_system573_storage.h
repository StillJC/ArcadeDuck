// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <span>
#include <string_view>
#include <vector>

class Error;
class StateWrapper;

namespace KonamiSystem573 {

// Reads the persistent image at 'path', or creates it from 'seed' when it does not exist yet. A missing
// seed yields an erased (0xFF) image. An existing file of the wrong size is rejected rather than resized.
bool LoadPersistentImage(std::string_view path, size_t size, std::span<const u8> seed, std::vector<u8>* data,
                         Error* error);
// The image LoadPersistentImage() would return, without creating the file.
bool ReadPersistentImage(std::string_view path, size_t size, std::span<const u8> seed, std::vector<u8>* data,
                         Error* error);
bool SavePersistentImage(std::string_view path, std::span<const u8> data, Error* error);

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

  // 'contents' must be a whole number of banks.
  void Assign(std::vector<u8> contents);
  // Replaces the contents as a write would, so they are stored on the next save.
  void Replace(std::vector<u8> contents);

  [[nodiscard]] u32 GetBankCount() const { return static_cast<u32>(m_data.size() / BANK_SIZE); }
  [[nodiscard]] std::span<const u8> GetData() const { return m_data; }
  [[nodiscard]] bool IsDirty() const { return m_dirty; }
  void ClearDirty() { m_dirty = false; }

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
  bool m_dirty = false;
};

// ST M48T58: 8 KiB of battery-backed RAM whose last eight bytes are the clock registers.
//
// The clock keeps running on the battery while the emulator is closed, so it is derived from the host
// clock rather than from emulated time, and the time of the last save is stored with the image.
class M48T58
{
public:
  static constexpr u32 DATA_SIZE = 0x2000;
  static constexpr u32 NVRAM_SIZE = DATA_SIZE - 8;
  static constexpr u32 PERSISTENT_SIZE = DATA_SIZE + sizeof(u64);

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
  void LoadClockRegisters(std::span<const u8, REG_COUNT> registers, s64 elapsed_seconds);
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
