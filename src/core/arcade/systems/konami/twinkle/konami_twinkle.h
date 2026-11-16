// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/devices/video/disc_player.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_security.h"
#include "core/bios.h"
#include "core/types.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Error;
class StateWrapper;

namespace Arcade::Database {
struct GameDefinition;
}

namespace Arcade::SaveState {
struct NVRAMComponent;
}

namespace KonamiTwinkle {

struct LoadedContent
{
  std::string program_cd_path;
  KonamiTwinkleSecurity::Chip security_chip = KonamiTwinkleSecurity::Chip::M24C02;
  std::vector<u8> security_image;
  std::vector<u8> sound_program;
  std::string sound_hdd_path;
  std::string video_disc_path; // Empty if the game has no external video disc.
  bool player_on_sio1 = false; // 1st Style has the player on SIO1, later boards on UART2
  bool supports_link = false;  // A Club kit, linked to a DDR cabinet through its network port
};

/// Loads and validates the main board BIOS from the game's non-merged ZIP.
std::optional<BIOS::Image> LoadBIOS(const char* archive_path, const Arcade::Database::GameDefinition& game,
                                    Error* error);

/// Resolves the companion program CD and loads the security chip image and sound board media for a recognized Twinkle game.
std::optional<LoadedContent> LoadContent(const char* archive_path, const Arcade::Database::GameDefinition& game,
                                         Error* error);

/// External player state and the guest-controlled video overlay enable.
struct ExternalVideoState
{
  bool overlay_enabled;
  DiscPlayer::State player;
};

/// The external player's picture to show through the black pixels of the display. It is only available while the
/// guest has the video overlay enabled.
struct ExternalVideoPlane
{
  const u32* pixels; // RGBA8, valid until the next call
  u32 width;
  u32 height;
  u32 serial; // Changes whenever the picture does
};

bool Initialize(const BIOS::Image& bios, const LoadedContent& content, std::string_view persistence_directory,
                Error* error);
void Reset();
void Shutdown();
/// Returns true when the board watchdog has expired and the system must reset.
bool ProcessFrame();
bool IsActive();
ExternalVideoState GetExternalVideoState();
bool GetExternalVideoPlane(ExternalVideoPlane* plane);

u32 ReadEXP1(u32 width, u32 offset);
void WriteEXP1(u32 width, u32 offset, u32 value);

/// Save states. NVRAM is the RTC's backup RAM and settings; the hard disk and discs are read-only.
void GetNVRAMComponents(std::vector<Arcade::SaveState::NVRAMComponent>* components);
bool CanSaveState(Error* error);
bool CanLoadState(Error* error);
size_t GetExtraStateSize();
bool DoState(StateWrapper& sw);

} // namespace KonamiTwinkle
