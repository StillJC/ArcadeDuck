// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

class Error;
class StateWrapper;

namespace Arcade::Database {
struct GameDefinition;
}
namespace Arcade::SaveState {
struct NVRAMComponent;
}

namespace NamcoSystem12 {

enum class ROMBoardProfile : u8
{
  Ordinary,
  AlternateBank,
  M8F4Protected
};
struct LoadedContent
{
  std::string set_name;
  std::string machine_config;
  std::string state_class;
  std::string input_profile;
  std::string io_board;
  ROMBoardProfile rom_board_profile = ROMBoardProfile::Ordinary;
  std::vector<u8> program_rom;
  std::vector<u8> banked_rom;
  std::vector<u8> sub_program;
  std::vector<u8> c352_samples;
  std::vector<u8> cyberlead_led_firmware;
  std::string cdxa_cdrom_path;
  bool alternate_bank = false;
  bool requires_ram_preserving_boot_reset = false;
  std::string archive_path;
};

std::optional<LoadedContent> LoadSystem12Content(const char* archive_path,
                                                const Arcade::Database::GameDefinition& game, Error* error);

bool Initialize(LoadedContent content, Error* error);
void Reset();
void Shutdown();
bool IsActive();

/// RGB video gain (0..1) that the sub-CPU sets through the board's settings DAC. Returns false when the gain
/// is unity or System 12 is not running.
bool GetVideoGain(std::array<float, 3>* gain);

/// Save states cover every configuration. With the Kart Duel HSC board, saving and loading are refused while it is
/// linked or System Link is enabled.
bool DoState(StateWrapper& sw);
bool CanSaveState(Error* error);
bool CanLoadState(Error* error);

/// The Cyber Lead LED board finishes its handshake, uploads and display-mode transactions on its own, so an
/// interactive save may wait for it.
bool IsSaveReadinessPending(std::string* message);
void AppendStateIdentity(std::string* record);
void GetNVRAMComponents(std::vector<Arcade::SaveState::NVRAMComponent>* components);
void SetVBlank(bool state);
bool BeginMainBoardReset();
void EndMainBoardReset();
void GenerateAudioFrame(s32* left, s32* right);

u32 ReadProgramROM(u32 width, u32 offset);
u32 ReadEXP1(u32 width, u32 offset);
bool WriteEXP1(u32 width, u32 offset, u32 value);
u32 ReadEXP3(u32 width, u32 offset);
bool WriteEXP3(u32 width, u32 offset, u32 value);
u32 ReadBankedROM(u32 width, u32 offset);

void DMARead(u32* destination, u32 word_count);

} // namespace NamcoSystem12
