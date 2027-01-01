// SPDX-FileCopyrightText: 2019-2024 Connor McLaughlin <stenzek@gmail.com>
// SPDX-License-Identifier: (GPL-3.0 OR CC-BY-NC-ND-4.0)

#pragma once

#include "common/types.h"

static constexpr u32 SAVE_STATE_MAGIC = 0x43435544;

// Arcade states share the header layout. Their media-path region holds Arcade::SaveState::Metadata instead of
// a disc path, and PS1 builds reject the different magic.
static constexpr u32 ARCADE_SAVE_STATE_MAGIC = 0x53414441;
static constexpr u32 SAVE_STATE_VERSION = 78;
static constexpr u32 SAVE_STATE_MINIMUM_VERSION = 42;

// Arcade states otherwise load only in the format they were saved with. Older formats this build still loads:
// 72 lacks the System 12 settings DAC outputs (73); System 12 restores full brightness.
// 72 and 73 lack the per-block MDEC state (74), and their pending macroblock is handed over in one piece when due.
// 72 and 73 also lack the Twinkle RF5C400 low RAM (74), which the sound CPU only fills at boot, so the Twinkle handler
// refuses them (MachineHandler::GetOldestLoadableSaveStateVersion).
// 72-74 also lack the System 573 MPEG decoder's volume matrix and mute bit (75); they keep the unscaled decoder level
// they were saved with until the game writes its volume again.
// 72-75 also lack the System 573 memory card ports (76); they were made without cards, and a load with a card
// inserted is refused by the NVRAM check.
// 72-76 lack Punch Mania matrix memory (77); the display refreshes from guest writes.
// 72-77 lack the Twinkle cabinet and sound board output latches (78); they stay off until the game writes them.
// Intermediate rhythm development builds wrote System 573 and Twinkle states as 73 with the per-block MDEC state
// already present, so the System 573 handler also refuses states older than 74. The distributed Rhythm Test Builds
// wrote 72 (1.0.1) and 74-76 (1.0.2-1.0.4).
static constexpr u32 ARCADE_SAVE_STATE_OLDEST_UPGRADABLE_VERSION = 72;

static_assert(SAVE_STATE_VERSION >= SAVE_STATE_MINIMUM_VERSION);
static_assert(SAVE_STATE_VERSION >= ARCADE_SAVE_STATE_OLDEST_UPGRADABLE_VERSION);

#pragma pack(push, 4)
struct SAVE_STATE_HEADER
{
  enum : u32
  {
    MAX_TITLE_LENGTH = 128,
    MAX_SERIAL_LENGTH = 32,
    MAX_SAVE_STATE_SIZE = 32 * 1024 * 1024,
  };

  enum class CompressionType : u32
  {
    None = 0,
    Deflate = 1,
    Zstandard = 2,
  };

  u32 magic;
  u32 version;
  char title[MAX_TITLE_LENGTH];
  char serial[MAX_SERIAL_LENGTH];

  u32 media_path_length;
  u32 offset_to_media_path;
  u32 media_subimage_index;
  
  // Screenshot compression added in version 69.
  // Uncompressed size not stored, it can be inferred from width/height.
  u32 screenshot_compression_type;
  u32 screenshot_width;
  u32 screenshot_height;
  u32 screenshot_compressed_size;
  u32 offset_to_screenshot;

  u32 data_compression_type;
  u32 data_compressed_size;
  u32 data_uncompressed_size;
  u32 offset_to_data;
};
#pragma pack(pop)
