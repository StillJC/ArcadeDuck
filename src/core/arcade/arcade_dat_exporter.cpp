// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/arcade_dat_exporter.h"

#include "common/error.h"
#include "common/file_system.h"
#include "common/path.h"
#include "common/string_util.h"

#include "scmversion/arcadeduck_version.h"

#include "fmt/format.h"

#include <algorithm>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace Arcade::DATExport {
namespace {

struct ROMEntry
{
  std::string name;
  std::string sha1;
  std::string merge;
  std::optional<u32> crc32;
  u32 size = 0;
  bool bad_dump = false;
  bool nodump = false;
};

struct DiskEntry
{
  std::string name;
  std::string sha1;
  std::string merge;
  bool bad_dump = false;
  bool nodump = false;
};

struct SetEntry
{
  std::string name;
  std::string description;
  std::string year;
  std::string manufacturer;
  std::string cloneof;
  std::string romof;
  bool is_bios = false;
  std::vector<std::string> comments;
  std::vector<ROMEntry> roms;
  std::vector<DiskEntry> disks;
};

std::string GetArchiveTitle(std::string_view archive_name)
{
  return std::string(Path::GetFileTitle(archive_name));
}

void ToLowerASCII(std::string* value)
{
  for (char& ch : *value)
  {
    if (ch >= 'A' && ch <= 'Z')
      ch = static_cast<char>(ch - 'A' + 'a');
  }
}

std::string GetLookupKey(std::string_view value)
{
  std::string key(value);
  ToLowerASCII(&key);
  return key;
}

bool IsCHD(const Database::MediaDefinition& media)
{
  return media.type == Database::MediaType::CHDCDROM || media.type == Database::MediaType::CHDHardDisk;
}

bool IsSameFile(const Database::ROMDefinition& a, const Database::ROMDefinition& b)
{
  return a.size == b.size && !a.sha1.empty() && StringUtil::EqualNoCase(a.sha1, b.sha1);
}

void AddROM(SetEntry* set, ROMEntry rom, std::vector<std::string>* warnings)
{
  for (const ROMEntry& existing : set->roms)
  {
    if (!StringUtil::EqualNoCase(existing.name, rom.name))
      continue;

    if (existing.nodump == rom.nodump && existing.size == rom.size &&
        StringUtil::EqualNoCase(existing.sha1, rom.sha1))
    {
      return;
    }

    warnings->push_back(fmt::format("Set '{}' lists '{}' with different contents; only the first is exported.",
                                    set->name, rom.name));
    return;
  }

  set->roms.push_back(std::move(rom));
}

ROMEntry MakeROMEntry(const Database::ROMDefinition& rom)
{
  ROMEntry entry;
  entry.name = rom.name;
  entry.size = rom.size;
  entry.bad_dump = rom.bad_dump;
  if (rom.has_crc32)
    entry.crc32 = rom.crc32;
  entry.sha1 = rom.sha1;
  ToLowerASCII(&entry.sha1);
  entry.nodump = !rom.has_crc32 && rom.sha1.empty();
  return entry;
}

ROMEntry MakeNoDumpEntry(const Database::UndumpedROMDefinition& rom)
{
  ROMEntry entry;
  entry.name = rom.name;
  entry.size = rom.size;
  entry.nodump = true;
  return entry;
}

std::string GetGameDescription(const Database::GameDefinition& game)
{
  std::string details;
  // Some revisions already name the region.
  const bool region_in_revision = !game.region.empty() && game.revision.find(game.region) != std::string::npos;
  for (const std::string* field : {&game.region, &game.revision})
  {
    if (field->empty() || (field == &game.region && region_in_revision))
      continue;
    if (!details.empty())
      details.append(", ");
    details.append(*field);
  }
  return details.empty() ? game.title : fmt::format("{} ({})", game.title, details);
}

const char* GetGameFilterName(GameFilter filter)
{
  return (filter == GameFilter::WorkingOnly) ? "working only" : "all";
}

const char* GetCHDFilterName(CHDFilter filter)
{
  switch (filter)
  {
    case CHDFilter::ExcludeRhythm:
      return "rhythm games requiring CHDs excluded";
    case CHDFilter::ExcludeAll:
      return "games requiring CHDs excluded";
    default:
      return "all";
  }
}

// Split and merged sets both keep shared files only in the parent, and list clones with 'merge' attributes. They differ
// only in where the ROM manager stores clone files, which the header tells it.
bool UsesParentSets(Layout layout)
{
  return layout == Layout::Split || layout == Layout::Merged;
}

const char* GetLayoutName(Layout layout)
{
  switch (layout)
  {
    case Layout::Split:
      return "split";
    case Layout::Merged:
      return "merged";
    case Layout::FullNonMerged:
      return "full non-merged";
    default:
      return "non-merged";
  }
}

bool IsGameSelected(const Database::GameDefinition& game, const Options& options)
{
  if (options.games == GameFilter::WorkingOnly && game.status != Database::WorkingStatus::Working)
    return false;
  if (options.chd == CHDFilter::ExcludeAll && RequiresCHD(game))
    return false;
  if (options.chd == CHDFilter::ExcludeRhythm && RequiresCHD(game) && IsRhythmGame(game))
    return false;
  return true;
}

SetEntry BuildGameSet(const Database::GameDefinition& game, Statistics* stats,
                      std::vector<std::string>* warnings)
{
  SetEntry set;
  set.name = GetArchiveTitle(game.archive_name);
  set.description = GetGameDescription(game);
  if (game.year != 0)
    set.year = fmt::format("{}", game.year);
  set.manufacturer = game.manufacturer;
  if (game.status != Database::WorkingStatus::Working)
    set.comments.push_back(fmt::format("ArcadeDuck status: {}", Database::GetWorkingStatusName(game.status)));

  // BIOS ROMs are listed separately or added from the firmware definition in the full non-merged layout.
  const Database::SystemDefinition* const system = Database::GetSystem(game.system_id);
  const Database::FirmwareDefinition* const bios = system ? Database::ResolveFirmwareProfile(*system) : nullptr;
  const auto in_bios = [bios](const Database::ROMDefinition& rom) {
    return bios && std::any_of(bios->roms.begin(), bios->roms.end(),
                               [&rom](const Database::ROMDefinition& bios_rom) { return IsSameFile(rom, bios_rom); });
  };
  const auto undumped_in_bios = [bios](const Database::UndumpedROMDefinition& rom) {
    return bios && std::any_of(bios->undumped_roms.begin(), bios->undumped_roms.end(),
                               [&rom](const Database::UndumpedROMDefinition& bios_rom) {
                                 return StringUtil::EqualNoCase(rom.name, bios_rom.name);
                               });
  };

  for (const Database::ROMDefinition& rom : game.roms)
  {
    if (in_bios(rom))
      continue;
    if (!rom.required)
    {
      stats->omitted_optional++;
      set.comments.push_back(fmt::format("Optional ROM '{}' is not listed", rom.name));
      continue;
    }

    if (!rom.has_crc32)
      warnings->push_back(fmt::format("ROM '{}' in set '{}' has no CRC32.", rom.name, set.name));
    if (rom.alternate_crc32.has_value())
    {
      set.comments.push_back(
        fmt::format("'{}' is also accepted with CRC32 {:08x} SHA-1 {}", rom.name, *rom.alternate_crc32,
                    rom.alternate_sha1));
    }
    AddROM(&set, MakeROMEntry(rom), warnings);
  }

  for (const Database::UndumpedROMDefinition& rom : game.undumped_roms)
  {
    if (undumped_in_bios(rom))
      continue;
    if (rom.required.has_value() && !rom.required.value())
    {
      stats->omitted_optional++;
      continue;
    }
    AddROM(&set, MakeNoDumpEntry(rom), warnings);
  }

  for (const Database::MediaDefinition& media : game.media)
  {
    if (!IsCHD(media))
    {
      warnings->push_back(fmt::format("Media '{}' in set '{}' is not a CHD and cannot be represented.", media.name,
                                      set.name));
      continue;
    }
    if (!media.required)
    {
      stats->omitted_optional++;
      set.comments.push_back(fmt::format("Optional CHD '{}' is not listed", media.name));
      continue;
    }

    DiskEntry disk;
    disk.name = std::string(Path::GetFileTitle(Database::GetMediaFilename(media)));
    disk.sha1 = media.sha1;
    ToLowerASCII(&disk.sha1);
    disk.bad_dump = media.bad_dump;
    set.disks.push_back(std::move(disk));
  }

  for (const Database::MediaDefinition& media : game.undumped_media)
  {
    if (!media.required)
    {
      stats->omitted_optional++;
      continue;
    }

    DiskEntry disk;
    disk.name = std::string(Path::GetFileTitle(Database::GetMediaFilename(media)));
    disk.nodump = true;
    set.disks.push_back(std::move(disk));
  }

  // Companion CHDs are found in a folder named after the game id.
  if (!set.disks.empty() && !StringUtil::EqualNoCase(game.id, set.name))
  {
    warnings->push_back(fmt::format("CHDs for '{}' are read from folder '{}', which differs from its set name '{}'.",
                                    game.id, game.id, set.name));
  }

  return set;
}

SetEntry BuildFirmwareSet(const Database::FirmwareDefinition& firmware, const Database::SystemDefinition* system,
                          bool is_bios, std::vector<std::string>* warnings)
{
  SetEntry set;
  set.name = GetArchiveTitle(firmware.archive_name);
  set.is_bios = is_bios;
  if (!firmware.description.empty())
    set.description = firmware.description;
  else if (is_bios)
    set.description = fmt::format("{} BIOS", system->name);
  else if (system)
    set.description = fmt::format("{} {} firmware", system->name, firmware.id);
  else
    set.description = fmt::format("{} firmware", firmware.id);
  if (firmware.optional)
    set.description.append(" (optional)");
  if (system)
    set.manufacturer = system->manufacturer;

  for (const Database::ROMDefinition& rom : firmware.roms)
    AddROM(&set, MakeROMEntry(rom), warnings);
  for (const Database::UndumpedROMDefinition& rom : firmware.undumped_roms)
  {
    if (!rom.required.has_value() || rom.required.value())
      AddROM(&set, MakeNoDumpEntry(rom), warnings);
  }
  return set;
}

void ApplyMerges(SetEntry* clone, const SetEntry& parent)
{
  for (ROMEntry& rom : clone->roms)
  {
    if (rom.nodump)
      continue;
    const auto iter = std::find_if(parent.roms.begin(), parent.roms.end(), [&rom](const ROMEntry& parent_rom) {
      return !parent_rom.nodump && parent_rom.size == rom.size && parent_rom.sha1 == rom.sha1;
    });
    if (iter != parent.roms.end())
      rom.merge = iter->name;
  }
  for (DiskEntry& disk : clone->disks)
  {
    if (disk.nodump)
      continue;
    const auto iter = std::find_if(parent.disks.begin(), parent.disks.end(), [&disk](const DiskEntry& parent_disk) {
      return !parent_disk.nodump && parent_disk.sha1 == disk.sha1;
    });
    if (iter != parent.disks.end())
      disk.merge = iter->name;
  }
}

void AppendEscaped(std::string* out, std::string_view text)
{
  for (const char ch : text)
  {
    switch (ch)
    {
      case '&':
        out->append("&amp;");
        break;
      case '<':
        out->append("&lt;");
        break;
      case '>':
        out->append("&gt;");
        break;
      case '"':
        out->append("&quot;");
        break;
      case '\'':
        out->append("&apos;");
        break;
      default:
        // XML 1.0 has no representation for other C0 control characters.
        if (static_cast<u8>(ch) >= 0x20 || ch == '\t' || ch == '\n' || ch == '\r')
          out->push_back(ch);
        break;
    }
  }
}

void AppendElement(std::string* out, std::string_view indent, std::string_view tag, std::string_view text)
{
  out->append(indent).append("<").append(tag).append(">");
  AppendEscaped(out, text);
  out->append("</").append(tag).append(">\n");
}

void AppendAttribute(std::string* out, std::string_view name, std::string_view value)
{
  out->append(" ").append(name).append("=\"");
  AppendEscaped(out, value);
  out->append("\"");
}

std::string GetScopeName(const std::vector<const Database::SystemDefinition*>& systems, const Options& options)
{
  std::string name = "ArcadeDuck";
  if (systems.size() == 1)
  {
    name.append(" - ").append(systems.front()->name);
  }
  else if (systems.size() != Database::GetSystems().size())
  {
    name.append(" - ");
    for (size_t i = 0; i < systems.size(); i++)
      name.append(i ? ", " : "").append(systems[i]->name);
  }

  if (options.games == GameFilter::WorkingOnly)
    name.append(" (Working)");
  if (options.chd == CHDFilter::ExcludeRhythm)
    name.append(" (No CHD Rhythm)");
  else if (options.chd == CHDFilter::ExcludeAll)
    name.append(" (No CHD)");
  if (options.layout == Layout::Split)
    name.append(" (Split)");
  else if (options.layout == Layout::Merged)
    name.append(" (Merged)");
  else if (options.layout == Layout::FullNonMerged)
    name.append(" (Full Non-Merged)");
  if (!options.optional_firmware)
    name.append(" (No Optional Firmware)");
  return name;
}

std::string GetSanitizedName(std::string_view name)
{
  std::string result;
  for (const char ch : name)
  {
    if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'))
      result.push_back(ch);
    else if (!result.empty() && result.back() != '-')
      result.push_back('-');
  }
  while (!result.empty() && result.back() == '-')
    result.pop_back();
  return result;
}

std::string GetNativePath(std::string_view path)
{
  std::string result = Path::ToNativePath(path);
  Path::Canonicalize(&result);
  return result;
}

bool WriteTextFile(const std::string& path, const std::string& text, Error* error)
{
  const std::string native_path = GetNativePath(path);
  const std::string directory(Path::GetDirectory(native_path));
  if (!directory.empty() && !FileSystem::DirectoryExists(directory.c_str()) &&
      !FileSystem::CreateDirectory(directory.c_str(), true, error))
  {
    Error::AddPrefixFmt(error, "Failed to create '{}': ", directory);
    return false;
  }

  if (!FileSystem::WriteAtomicRenamedFile(native_path, text.data(), text.size(), error))
  {
    Error::AddPrefixFmt(error, "Failed to write '{}': ", native_path);
    return false;
  }
  return true;
}

} // namespace

bool IsRhythmGame(const Database::GameDefinition& game)
{
  const std::string_view genre = game.genre;
  const std::string_view category = StringUtil::StripWhitespace(genre.substr(0, genre.find('/')));
  return StringUtil::EqualNoCase(category, "Rhythm");
}

bool RequiresCHD(const Database::GameDefinition& game)
{
  return std::any_of(game.media.begin(), game.media.end(),
                     [](const Database::MediaDefinition& media) { return media.required && IsCHD(media); });
}

std::vector<std::string> GetAllSystemIds()
{
  std::vector<std::string> ids;
  for (const Database::SystemDefinition& system : Database::GetSystems())
    ids.push_back(system.id);
  return ids;
}

bool Generate(const Options& options, Result* result, Error* error)
{
  *result = {};
  if (!Database::EnsureLoaded())
  {
    Error::SetStringView(error, "The arcade database could not be loaded.");
    return false;
  }
  if (options.systems.empty())
  {
    Error::SetStringView(error, "No arcade systems are selected.");
    return false;
  }

  std::vector<const Database::SystemDefinition*> systems;
  for (const Database::SystemDefinition& system : Database::GetSystems())
  {
    if (std::any_of(options.systems.begin(), options.systems.end(),
                    [&system](const std::string& id) { return StringUtil::EqualNoCase(id, system.id); }))
    {
      systems.push_back(&system);
    }
  }
  for (const std::string& id : options.systems)
  {
    if (!Database::GetSystem(id))
    {
      Error::SetStringFmt(error, "Unknown arcade system '{}'.", id);
      return false;
    }
  }

  Statistics& stats = result->stats;
  std::vector<const Database::GameDefinition*> games;
  std::unordered_set<const Database::GameDefinition*> chosen;
  for (const Database::GameDefinition& game : Database::GetGames())
  {
    const bool in_system = std::any_of(systems.begin(), systems.end(), [&game](const Database::SystemDefinition* s) {
      return StringUtil::EqualNoCase(s->id, game.system_id);
    });
    if (in_system && IsGameSelected(game, options))
    {
      games.push_back(&game);
      chosen.insert(&game);
    }
  }

  // Split and merged sets keep shared files only in the parent, so a selected clone brings its parent along.
  std::unordered_set<const Database::GameDefinition*> dependencies;
  if (UsesParentSets(options.layout))
  {
    for (size_t i = 0; i < games.size(); i++)
    {
      const Database::GameDefinition* const parent =
        games[i]->parent.empty() ? nullptr : Database::GetGame(games[i]->parent);
      if (parent && chosen.insert(parent).second)
      {
        games.push_back(parent);
        dependencies.insert(parent);
      }
    }
  }

  std::vector<SetEntry> sets;
  std::unordered_map<std::string, size_t> set_index;
  for (const Database::GameDefinition* game : games)
  {
    SetEntry set = BuildGameSet(*game, &stats, &result->warnings);
    const Database::GameDefinition* const parent = game->parent.empty() ? nullptr : Database::GetGame(game->parent);
    const Database::SystemDefinition* const system = Database::GetSystem(game->system_id);
    const Database::FirmwareDefinition* const bios = system ? Database::ResolveFirmwareProfile(*system) : nullptr;
    if (options.layout == Layout::FullNonMerged)
    {
      if (!game->parent.empty())
      {
        set.comments.push_back(
          fmt::format("Clone of '{}'", parent ? GetArchiveTitle(parent->archive_name) : game->parent));
        if (!parent || !chosen.contains(parent))
          stats.standalone_clones++;
      }

      const std::string_view bios_variant = Database::GetGameBIOSVariant(*game);
      for (const Database::FirmwareDefinition* firmware : Database::GetGameFirmware(*game))
      {
        if (firmware->optional && !options.optional_firmware)
          continue;
        for (const Database::ROMDefinition& rom : firmware->roms)
        {
          if (firmware == bios && !bios_variant.empty() && !rom.bios_variant.empty() &&
              !StringUtil::EqualNoCase(bios_variant, rom.bios_variant))
          {
            continue;
          }
          AddROM(&set, MakeROMEntry(rom), &result->warnings);
        }
        for (const Database::UndumpedROMDefinition& rom : firmware->undumped_roms)
        {
          if (!rom.required.has_value() || rom.required.value())
            AddROM(&set, MakeNoDumpEntry(rom), &result->warnings);
        }
      }
    }
    else if (parent && chosen.contains(parent))
    {
      set.cloneof = GetArchiveTitle(parent->archive_name);
      set.romof = set.cloneof;
    }
    else
    {
      if (!game->parent.empty())
      {
        set.comments.push_back(fmt::format("Clone of '{}', which is not included by the selected filters",
                                           parent ? GetArchiveTitle(parent->archive_name) : game->parent));
        stats.standalone_clones++;
      }
      if (bios)
        set.romof = GetArchiveTitle(bios->archive_name);
    }
    if (dependencies.contains(game))
    {
      set.comments.push_back("Included as the parent of a selected clone");
      stats.parent_dependencies++;
    }

    if (game->parent.empty())
      stats.parents++;
    else
      stats.clones++;

    set_index.emplace(GetLookupKey(set.name), sets.size());
    sets.push_back(std::move(set));
  }
  stats.games = static_cast<u32>(sets.size());

  if (UsesParentSets(options.layout))
  {
    for (SetEntry& set : sets)
    {
      if (set.cloneof.empty())
        continue;
      if (const auto iter = set_index.find(GetLookupKey(set.cloneof)); iter != set_index.end())
        ApplyMerges(&set, sets[iter->second]);
    }
  }

  if (options.layout != Layout::FullNonMerged)
  {
    std::unordered_set<std::string> firmware_archives;
    for (const Database::GameDefinition* game : games)
    {
      const Database::SystemDefinition* const system = Database::GetSystem(game->system_id);
      const Database::FirmwareDefinition* const bios = system ? Database::ResolveFirmwareProfile(*system) : nullptr;
      for (const Database::FirmwareDefinition* firmware : Database::GetGameFirmware(*game))
      {
        if (firmware->optional && !options.optional_firmware)
          continue;

        const std::string key = GetLookupKey(GetArchiveTitle(firmware->archive_name));
        if (!firmware_archives.insert(key).second)
          continue;

        const bool shared = Database::GetDeviceFirmware(firmware->id) == firmware;
        const bool is_bios = firmware == bios;
        if (set_index.contains(key))
        {
          Error::SetStringFmt(error, "Firmware archive '{}' has the same name as a game set.", firmware->archive_name);
          return false;
        }

        set_index.emplace(key, sets.size());
        sets.push_back(BuildFirmwareSet(*firmware, shared ? nullptr : system, is_bios, &result->warnings));
        if (is_bios)
          stats.bios_sets++;
        else
          stats.device_sets++;
      }
    }
  }

  std::sort(sets.begin(), sets.end(),
            [](const SetEntry& a, const SetEntry& b) { return GetLookupKey(a.name) < GetLookupKey(b.name); });

  // ROM managers identify sets by description as well as name, and rename or reject duplicates.
  std::unordered_map<std::string, size_t> description_count;
  for (const SetEntry& set : sets)
    description_count[GetLookupKey(set.description)]++;
  for (SetEntry& set : sets)
  {
    if (description_count[GetLookupKey(set.description)] < 2)
      continue;
    result->warnings.push_back(fmt::format("Set '{}' shares its description '{}' with another set.", set.name,
                                           set.description));
    set.description = fmt::format("{} [{}]", set.description, set.name);
  }

  std::string& xml = result->xml;
  xml.reserve(1024 * 1024);
  xml.append("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
  xml.append("<!DOCTYPE datafile PUBLIC \"-//Logiqx//DTD ROM Management Datafile//EN\" "
             "\"http://www.logiqx.com/Dats/datafile.dtd\">\n");
  xml.append("<datafile>\n\t<header>\n");
  const std::string scope = GetScopeName(systems, options);
  AppendElement(&xml, "\t\t", "name", scope);
  AppendElement(&xml, "\t\t", "description", fmt::format("{} v{}", scope, ARCADEDUCK_SEMANTIC_VERSION));
  AppendElement(&xml, "\t\t", "category", "Arcade");
  AppendElement(&xml, "\t\t", "version", ARCADEDUCK_SEMANTIC_VERSION);
  AppendElement(&xml, "\t\t", "author", "StillJC");
  AppendElement(&xml, "\t\t", "homepage", "ArcadeDuck");
  AppendElement(&xml, "\t\t", "url", "https://github.com/StillJC/ArcadeDuck");

  std::string system_ids;
  for (const Database::SystemDefinition* system : systems)
    system_ids.append(system_ids.empty() ? "" : ", ").append(system->id);
  AppendElement(
    &xml, "\t\t", "comment",
    fmt::format("Generated by ArcadeDuck from arcadedb.yaml {}. Systems: {}. Games: {}. CHD games: {}. Layout: {} "
                "{}. Optional device firmware: {}.",
                Database::GetContentFingerprint(), system_ids, GetGameFilterName(options.games),
                GetCHDFilterName(options.chd), GetLayoutName(options.layout),
                options.layout == Layout::FullNonMerged ? "with embedded BIOS and device firmware" :
                                                          "with separate BIOS and device firmware sets",
                options.optional_firmware ? "included" : "excluded"));
  const bool merged = (options.layout == Layout::Merged);
  const bool split = (options.layout == Layout::Split);
  xml.append("\t\t<clrmamepro");
  AppendAttribute(&xml, "forcemerging", merged ? "full" : (split ? "split" : "none"));
  AppendAttribute(&xml, "forcenodump", "ignore");
  xml.append("/>\n\t\t<romcenter");
  AppendAttribute(&xml, "rommode", merged ? "merged" : (split ? "split" : "unmerged"));
  AppendAttribute(&xml, "biosmode", options.layout == Layout::FullNonMerged ? "unmerged" : "split");
  xml.append("/>\n\t</header>\n");

  for (const SetEntry& set : sets)
  {
    xml.append("\t<game");
    AppendAttribute(&xml, "name", set.name);
    if (set.is_bios)
      AppendAttribute(&xml, "isbios", "yes");
    if (!set.cloneof.empty())
      AppendAttribute(&xml, "cloneof", set.cloneof);
    if (!set.romof.empty())
      AppendAttribute(&xml, "romof", set.romof);
    xml.append(">\n");
    for (const std::string& comment : set.comments)
      AppendElement(&xml, "\t\t", "comment", comment);
    AppendElement(&xml, "\t\t", "description", set.description);
    if (!set.year.empty())
      AppendElement(&xml, "\t\t", "year", set.year);
    if (!set.manufacturer.empty())
      AppendElement(&xml, "\t\t", "manufacturer", set.manufacturer);

    for (const ROMEntry& rom : set.roms)
    {
      xml.append("\t\t<rom");
      AppendAttribute(&xml, "name", rom.name);
      AppendAttribute(&xml, "size", fmt::format("{}", rom.size));
      if (!rom.nodump)
      {
        if (rom.crc32.has_value())
          AppendAttribute(&xml, "crc", fmt::format("{:08x}", *rom.crc32));
        if (!rom.sha1.empty())
          AppendAttribute(&xml, "sha1", rom.sha1);
      }
      if (!rom.merge.empty())
        AppendAttribute(&xml, "merge", rom.merge);
      if (rom.nodump)
        AppendAttribute(&xml, "status", "nodump");
      else if (rom.bad_dump)
        AppendAttribute(&xml, "status", "baddump");
      xml.append("/>\n");

      if (rom.nodump)
        stats.nodump++;
      else
        stats.roms++;
    }

    for (const DiskEntry& disk : set.disks)
    {
      xml.append("\t\t<disk");
      AppendAttribute(&xml, "name", disk.name);
      if (!disk.nodump)
        AppendAttribute(&xml, "sha1", disk.sha1);
      if (!disk.merge.empty())
        AppendAttribute(&xml, "merge", disk.merge);
      if (disk.nodump)
        AppendAttribute(&xml, "status", "nodump");
      else if (disk.bad_dump)
        AppendAttribute(&xml, "status", "baddump");
      xml.append("/>\n");

      if (disk.nodump)
        stats.nodump++;
      else
        stats.disks++;
    }

    xml.append("\t</game>\n");
  }

  xml.append("</datafile>\n");
  return true;
}

bool WriteDAT(const Options& options, const std::string& path, Result* result, Error* error)
{
  if (!Generate(options, result, error))
    return false;

  return WriteTextFile(path, result->xml, error);
}

std::string GetSystemFilename(const Database::SystemDefinition& system)
{
  const std::string name = GetSanitizedName(system.name);
  const auto systems = Database::GetSystems();
  const bool shared = std::count_if(systems.begin(), systems.end(), [&name](const Database::SystemDefinition& other) {
                        return GetSanitizedName(other.name) == name;
                      }) > 1;
  return shared ? fmt::format("{}-{}.dat", name, system.id) : fmt::format("{}.dat", name);
}

// Calls func(path, xml) for each single-system DAT that has games after filtering.
template<typename T>
static bool ForEachSystemDAT(const Options& options, const std::string& directory, Error* error, const T& func)
{
  Result result;
  for (const std::string& id : options.systems)
  {
    const Database::SystemDefinition* const system = Database::GetSystem(id);
    if (!system)
    {
      Error::SetStringFmt(error, "Unknown arcade system '{}'.", id);
      return false;
    }

    Options system_options = options;
    system_options.systems = {system->id};
    if (!Generate(system_options, &result, error))
      return false;
    if (result.stats.games == 0)
      continue;

    const std::string filename = options.layout == Layout::FullNonMerged ?
      fmt::format("{}-Full-Non-Merged.dat", Path::StripExtension(GetSystemFilename(*system))) : GetSystemFilename(*system);
    if (!func(Path::Combine(directory, filename), result.xml))
      return false;
  }
  return true;
}

std::string GetCombinedFilename(const Options& options)
{
  const Database::SystemDefinition* const single_system =
    (options.systems.size() == 1) ? Database::GetSystem(options.systems.front()) : nullptr;
  std::string base;
  if (single_system)
    base = Path::StripExtension(GetSystemFilename(*single_system));
  else if (options.systems.size() == GetAllSystemIds().size())
    base = "ArcadeDuck";
  else
    base = "ArcadeDuck-Custom";

  // Matches the release package names: "-All" only when no other filter applies.
  std::string suffix;
  if (options.games == GameFilter::WorkingOnly)
    suffix += "-Working";
  if (options.chd == CHDFilter::ExcludeRhythm)
    suffix += "-No-CHD-Rhythm";
  else if (options.chd == CHDFilter::ExcludeAll)
    suffix += "-No-CHD";
  if (!options.optional_firmware)
    suffix += "-No-Optional-Firmware";
  if (suffix.empty())
    suffix = "-All";
  if (options.layout == Layout::Split)
    suffix += "-Split";
  else if (options.layout == Layout::Merged)
    suffix += "-Merged";
  else if (options.layout == Layout::FullNonMerged)
    suffix += "-Full-Non-Merged";
  return fmt::format("{}{}.dat", base, suffix);
}

bool GetOutputPaths(const Options& options, const std::string& output_directory, std::string_view combined_name,
                    bool per_system, std::vector<std::string>* paths, Error* error)
{
  const std::string directory = GetNativePath(output_directory);
  if (!combined_name.empty())
    paths->push_back(Path::Combine(directory, combined_name));
  if (!per_system)
    return true;

  return ForEachSystemDAT(options, directory, error, [paths](std::string path, const std::string&) {
    paths->push_back(std::move(path));
    return true;
  });
}

bool WriteDATs(const Options& options, const std::string& output_directory, std::string_view combined_name,
               bool per_system, std::vector<std::string>* written, Error* error)
{
  const std::string directory = GetNativePath(output_directory);
  if (!FileSystem::DirectoryExists(directory.c_str()) && !FileSystem::CreateDirectory(directory.c_str(), true, error))
  {
    Error::AddPrefixFmt(error, "Failed to create '{}': ", directory);
    return false;
  }

  if (!combined_name.empty())
  {
    Result result;
    const std::string path = Path::Combine(directory, combined_name);
    if (!WriteDAT(options, path, &result, error))
      return false;
    written->push_back(path);
  }

  if (!per_system)
    return true;

  return ForEachSystemDAT(options, directory, error, [written, error](std::string path, const std::string& xml) {
    if (!WriteTextFile(path, xml, error))
      return false;
    written->push_back(std::move(path));
    return true;
  });
}

bool WriteReleasePackage(const std::string& directory, std::vector<std::string>* written, Error* error)
{
  Options options;
  options.systems = GetAllSystemIds();
  if (!WriteDATs(options, directory, "ArcadeDuck-All.dat", false, written, error))
    return false;

  options.games = GameFilter::WorkingOnly;
  if (!WriteDATs(options, directory, "ArcadeDuck-Working.dat", false, written, error))
    return false;

  options.games = GameFilter::All;
  options.chd = CHDFilter::ExcludeRhythm;
  if (!WriteDATs(options, directory, "ArcadeDuck-No-CHD-Rhythm.dat", false, written, error))
    return false;

  options.chd = CHDFilter::ExcludeAll;
  if (!WriteDATs(options, directory, "ArcadeDuck-No-CHD.dat", false, written, error))
    return false;

  options.chd = CHDFilter::IncludeAll;
  return WriteDATs(options, Path::Combine(directory, "Systems"), {}, true, written, error);
}

} // namespace Arcade::DATExport
