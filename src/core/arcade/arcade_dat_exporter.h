// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/arcade_database.h"

#include <string>
#include <string_view>
#include <vector>

class Error;

namespace Arcade::DATExport {

enum class GameFilter : u8
{
  All,
  WorkingOnly,
};

enum class CHDFilter : u8
{
  IncludeAll,
  ExcludeRhythm,
  ExcludeAll,
};

enum class Layout : u8
{
  NonMerged,
  Split,
  Merged,
  FullNonMerged,
};

struct Options
{
  // System ids; an empty list selects nothing.
  std::vector<std::string> systems;
  GameFilter games = GameFilter::All;
  CHDFilter chd = CHDFilter::IncludeAll;
  Layout layout = Layout::NonMerged;
  bool optional_firmware = true;
};

struct Statistics
{
  u32 games = 0;
  u32 parents = 0;
  u32 clones = 0;
  u32 parent_dependencies = 0;
  u32 standalone_clones = 0;
  u32 bios_sets = 0;
  u32 device_sets = 0;
  u32 roms = 0;
  u32 disks = 0;
  u32 nodump = 0;
  u32 omitted_optional = 0;
};

struct Result
{
  std::string xml;
  Statistics stats;
  std::vector<std::string> warnings;
};

bool IsRhythmGame(const Database::GameDefinition& game);
bool RequiresCHD(const Database::GameDefinition& game);
std::vector<std::string> GetAllSystemIds();

bool Generate(const Options& options, Result* result, Error* error);
bool WriteDAT(const Options& options, const std::string& path, Result* result, Error* error);

// File name of a single-system DAT, unique within the database.
std::string GetSystemFilename(const Database::SystemDefinition& system);

// Release-style file name for a combined DAT, e.g. "ArcadeDuck-Working-No-CHD-Rhythm.dat".
std::string GetCombinedFilename(const Options& options);

// The files WriteDATs() would write, without writing them. Systems with no games after filtering are skipped.
bool GetOutputPaths(const Options& options, const std::string& directory, std::string_view combined_name,
                    bool per_system, std::vector<std::string>* paths, Error* error);

// One DAT per system in the options, plus the combined DAT when combined_name is not empty.
bool WriteDATs(const Options& options, const std::string& directory, std::string_view combined_name, bool per_system,
               std::vector<std::string>* written, Error* error);

// The official release layout: combined All, Working, No-CHD-Rhythm and No-CHD DATs, and Systems/<system>.dat.
bool WriteReleasePackage(const std::string& directory, std::vector<std::string>* written, Error* error);

} // namespace Arcade::DATExport
