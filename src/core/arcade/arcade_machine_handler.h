// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/arcade_database.h"
#include "core/types.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Error;
class StateWrapper;

namespace BIOS {
struct Image;
}

namespace Arcade {

namespace SaveState {
struct NVRAMComponent;
}

enum class VideoTimingStandard : u8
{
  Invalid,
  NTSCDerived,
  PALDerived,
};

/// Immutable database identity plus launch-specific paths for one arcade boot.
/// Database definitions are referenced directly and remain owned by Arcade::Database.
struct BootContext
{
  std::string_view canonical_game_id;
  std::string archive_path;
  const Database::GameDefinition* game_definition = nullptr;
  const Database::SystemDefinition* system_definition = nullptr;
  std::string_view system_id;
  std::string_view machine_handler_id;
  std::string_view bios_profile_id;
  const Database::FirmwareDefinition* firmware_definition = nullptr;
  std::string_view region;
  const Database::DisplayDefinition* display = nullptr;
  std::string nvram_root;
};

BootContext BuildBootContext(std::string_view archive_path, const Database::GameDefinition& game,
                             const Database::SystemDefinition& system, std::string_view nvram_root);

std::string GetPersistentStorageDirectory(std::string_view nvram_root, std::string_view canonical_game_id);

// Arcade boards' host output gain unless a board family sets its own.
inline constexpr s32 DEFAULT_HOST_OUTPUT_GAIN_DB = 12;

class MachineHandler
{
public:
  virtual ~MachineHandler() = default;

  /// Returns true only for games whose complete-system save states have been certified on this handler.
  virtual bool SupportsSaveStates(const Database::GameDefinition& game) const { return false; }

  /// Version of the board section written by DoState(). States with any other version are refused.
  virtual u32 GetStateVersion() const { return 0; }

  /// Host output gain for this board family, before the user's arcade gain adjustment. The shared limiter keeps
  /// boosted output under full scale.
  virtual s32 GetHostOutputGainDB() const { return DEFAULT_HOST_OUTPUT_GAIN_DB; }

  /// Oldest save state format this board can be restored from. An older format that the core still reads may lack
  /// board memory that only a cold boot fills, so a board can raise this above the core's oldest upgradable format.
  virtual u32 GetOldestLoadableSaveStateVersion() const { return 0; }

  /// Lists every persistent NVRAM component. Contents must be the live device memory, not the disk copy.
  virtual void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const {}

  /// The player-facing name of an NVRAM component that is removable media, such as a memory card; empty for the
  /// board's own storage.
  virtual std::string GetRemovableMediaName(std::string_view nvram_id) const { return {}; }

  /// Refuses saving while the board is in a condition that cannot be captured, such as an active network link.
  virtual bool CanSaveState(Error* error) const { return true; }

  /// Refuses loading while the board is in a mode a state cannot be restored into, such as an active network link.
  /// Checked before anything is restored, so the running session is kept.
  virtual bool CanLoadState(Error* error) const { return true; }

  /// Appends configuration chosen at boot that is not visible in the game definition (for example optional
  /// hardware that is absent) to the save-state identity record.
  virtual void AppendStateIdentity(std::string* record) const {}

  /// Bytes the board section may add to a save state beyond the console state, for sizing the state buffer.
  virtual size_t GetExtraStateSize() const { return 0; }

  /// True when CanSaveState() refuses only because the board is busy with something that finishes on its own
  /// (such as programming a cabinet flash). An interactive save may then wait for it; message explains the wait.
  virtual bool IsSaveReadinessPending(std::string* message) const { return false; }

  /// Serializes board state. NVRAM contents are excluded; they are matched by fingerprint instead. When reading,
  /// event activation must match the saved state before the shared Events section is restored, and no
  /// persistence write may occur. Returns false on any invalid value.
  virtual bool DoState(StateWrapper& sw) { return false; }

  /// Selects the base hardware timing before shared GPU construction.
  virtual VideoTimingStandard GetVideoTiming() const = 0;

  /// Validates and retains the board firmware and game content required after shared initialization.
  virtual bool Preflight(const BootContext& context, Error* error) = 0;

  /// Returns a board RAM override, or no value to retain the generic configured RAM size.
  virtual std::optional<u32> GetRAMSizeOverride() const { return std::nullopt; }

  /// Applies board-specific configuration which must precede shared construction.
  /// This includes board-native CPU/SPU clock domains as well as GPU layout.
  virtual void PrepareSharedHardware() const = 0;

  /// Installs board firmware/content and initializes board devices after shared initialization.
  virtual bool Initialize(const BootContext& context, Error* error) = 0;

  /// Returns an installed BIOS whose identity should be published by System, when applicable.
  virtual const BIOS::Image* GetBIOSImageForSystemIdentity() const { return nullptr; }
};

/// Creates a registered machine handler. Returns null for unknown or unsupported handler IDs.
std::unique_ptr<MachineHandler> CreateMachineHandler(std::string_view id);

/// Queries a registered handler's save-state capability for one game without starting the machine.
/// Unknown handlers are unsupported.
bool MachineHandlerSupportsSaveStates(std::string_view id, const Database::GameDefinition& game);

/// Returns whether the ID names a registered handler. All registered handlers must resolve non-merged, split, and
/// merged game archives through the logical game definition.
bool MachineHandlerSupportsSplitMergedSets(std::string_view id);

} // namespace Arcade
