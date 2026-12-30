// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/arcade_database.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

class Error;

namespace Arcade {

void ClearROMArchiveCache();

// Standalone firmware archives followed by game/parent archives containing embedded firmware.
std::vector<std::string> GetFirmwareArchiveSearchPaths(
  std::string_view archive_path, const Database::GameDefinition& game, std::string_view bios_directory,
  std::string_view firmware_archive, bool beside_set_first = false);

bool LoadROMFromArchive(std::string_view archive_path, const Database::ROMDefinition& rom, std::vector<u8>* data,
                        Error* error);
bool LoadROMFromArchives(std::span<const std::string> archive_paths, const Database::ROMDefinition& rom,
                         std::vector<u8>* data, Error* error);
bool LoadGameROM(std::string_view archive_path, const Database::GameDefinition& game,
                 const Database::ROMDefinition& rom, std::vector<u8>* data, Error* error);
bool LoadGameROM(std::span<const std::string> archive_paths, const Database::GameDefinition& game,
                 const Database::ROMDefinition& rom, std::vector<u8>* data, Error* error);
bool LoadGameROMByRole(std::string_view archive_path, const Database::GameDefinition& game, std::string_view role,
                       std::vector<u8>* data, Error* error);
bool CanResolveGameROMs(std::string_view archive_path, const Database::GameDefinition& game,
                        Database::ROMArchiveSearchScope scope = Database::ROMArchiveSearchScope::AllDirectories);

// ArcadeMachine/AllowModifiedGameFiles, from the game's settings when it has them. When set, game ROM and CHD checksum
// mismatches are logged and accepted. Firmware, sizes and archive/CHD integrity are still checked.
bool AreModifiedGameFilesAllowed(const Database::GameDefinition& game);

// Returns true and records the file when modified files are allowed for the game.
bool AcceptModifiedGameFile(const Database::GameDefinition& game, std::string_view file, std::string_view expected,
                            std::string_view actual);

// Accepted files since the last reset as "filename:actual checksum", for the boot warning and save state identity.
void ResetModifiedGameFiles();
const std::vector<std::string>& GetModifiedGameFiles();

} // namespace Arcade
