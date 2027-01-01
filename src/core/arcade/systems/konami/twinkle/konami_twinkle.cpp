// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/twinkle/konami_twinkle.h"

#include "core/arcade/arcade_bemanitools.h"
#include "core/arcade/arcade_database.h"
#include "core/arcade/arcade_input.h"
#include "core/arcade/arcade_output.h"
#include "core/arcade/arcade_rom_loader.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_link.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_rtc.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_scsi.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_security.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_sio1.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_sound.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_uart.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_video.h"
#include "core/arcade/arcade_save_state.h"
#include "core/bus.h"
#include "core/cpu_core.h"
#include "core/host.h"
#include "core/settings.h"
#include "core/sio.h"
#include "core/system.h"

#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"
#include "common/md5_digest.h"
#include "common/path.h"
#include "common/string_util.h"

#include "util/state_wrapper.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>

Log_SetChannel(KonamiTwinkle);

namespace KonamiTwinkle {
namespace {

// EXP1 offsets. Twinkle decodes the NCR53CF96 on an 8-bit bus, so register N sits at 0x1F200000 + N * 2.
constexpr u32 NCR_REGISTER_OFFSET = 0x200000;
constexpr u32 NCR_REGISTER_WINDOW_SIZE = 0x20;
constexpr u32 NCR_TRANSFER_COUNT_ALIAS_OFFSET = 0x20A01C;
constexpr u32 DPRAM_OFFSET = 0x000000;
constexpr u32 DPRAM_SIZE = 0x800;
constexpr u32 SUPER_IO_OFFSET = 0x210000;
constexpr u32 SUPER_IO_SIZE = 0x800;
constexpr u32 UART2_OFFSET = SUPER_IO_OFFSET + (0x2F8 * 2); // The Super I/O sits at ISA address N * 2.
constexpr u32 UART2_SIZE = 0x10;
constexpr u32 WATCHDOG_OFFSET = 0x218000;

// LTC1232 TD=VCC allows a 0.5-2.0 s timeout. Twinkle's first-boot backup clear goes up to 1.83 s between strobes.
constexpr u64 WATCHDOG_TIMEOUT_MS = 2000;
constexpr u32 CABINET_IO_OFFSET = 0x220000;
constexpr u32 CABINET_IO_SIZE = 0x8;
constexpr u32 LED_CONTROL_OFFSET = 0x230000;
constexpr u32 IN6_OFFSET = 0x240000;
constexpr u32 KEY_LED_OFFSET = 0x250000;
constexpr u32 VIDEO_SERIAL_OFFSET = 0x260000;
constexpr u32 SECURITY_OUTPUT_OFFSET = 0x270000;
constexpr u32 SECURITY_INPUT_OFFSET = 0x280000;
constexpr u32 RTC_OFFSET = 0x290000;
constexpr u32 XRAM_OFFSET = 0x2A0000;
constexpr u32 RTC_WINDOW_SIZE = 0x80; // RTC and backup RAM: chip address N sits at offset N * 2.
constexpr u32 VIDEO_MIXER_OFFSET = 0x2B0000;
constexpr u32 VIDEO_MIXER_SIZE = 0x100;
constexpr u32 VIDEO_MIXER_CONTROL_OFFSET = VIDEO_MIXER_OFFSET + 0x10;
constexpr u32 VIDEO_MIXER_EXTERNAL_VIDEO = 0x02;

constexpr u32 CABINET_IO_INPUT_OFFSET = CABINET_IO_OFFSET + 4;
constexpr u32 CABINET_IO_STATUS_OFFSET = CABINET_IO_OFFSET + 6;
constexpr u32 CABINET_IO_IDLE_INPUT = 0xFF;
constexpr u32 CABINET_IO_INDEX_OFFSET = CABINET_IO_OFFSET + 2;
constexpr u32 CABINET_IO_INDEX_FRONT_PANEL = 0x07;
// The 2P table is read at 0x0F and the 1P table at 0x17. The knobs (VOL 1 to 5 in the service menu) share three bytes.
constexpr u32 CABINET_IO_INDEX_TURNTABLE_2P = 0x0F;
constexpr u32 CABINET_IO_INDEX_TURNTABLE_1P = 0x17;
constexpr u32 CABINET_IO_INDEX_KNOBS_0_1 = 0x1F;
constexpr u32 CABINET_IO_INDEX_KNOBS_2_3 = 0x27;
constexpr u32 CABINET_IO_INDEX_KNOB_4 = 0x2F;
constexpr u32 KNOB_MAX = 0x0F;
constexpr u32 IN6_IDLE_INPUT = 0xFFFF;
constexpr u32 IN6_COIN = 0x4000;
constexpr u32 KEYS_PER_PLAYER = 7;
constexpr u32 OPEN_BUS = UINT32_C(0xFFFFFFFF);

// Cabinet outputs behind the I/O port, written at CABINET_IO_OFFSET after the index. All are active low.
constexpr u32 CABINET_IO_INDEX_PANEL_LAMPS = 0x37;
constexpr u32 CABINET_IO_INDEX_DISPLAY_FIRST = 0x3F; // Nine characters, one every 8 indices
constexpr u32 CABINET_IO_INDEX_SPOTLIGHTS = 0x87;
constexpr u32 CABINET_IO_INDEX_NEON = 0x8F;
constexpr u32 DISPLAY_CHARACTERS = 9;

// The cabinet's 16-segment display decodes 7-bit ASCII. Segment masks use MAME's twinkle.cpp layout (A1 0x0001,
// A2 0x0002, B 0x0004, C 0x0008, D1 0x0010, D2 0x0020, E 0x0040, F 0x0080, G1 0x0100, G2 0x0200, I 0x0400, L 0x0800,
// M 0x1000, H 0x2000, J 0x4000, K 0x8000) and its character table, which leaves characters it has not seen blank.
constexpr std::array<u16, 128> DISPLAY_SEGMENTS = {{
  0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
  0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
  0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x4422, 0x0404, 0x0000, 0x0000, 0x0000, 0xF03B,
  0x0000, 0xC000, 0x3000, 0xFF00, 0x0000, 0x0000, 0x0300, 0x0000, 0x5000, 0x50FF, 0x000C, 0x0377, 0x033F,
  0x038C, 0x03BB, 0x03FB, 0x008F, 0x03FF, 0x03BF, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x4023, 0x0000,
  0x03CF, 0xC1F3, 0x00F3, 0x037C, 0x03F3, 0x03C3, 0x02FB, 0x03CC, 0x0C33, 0x0C23, 0xC1C0, 0x00F0, 0x60CC,
  0xA0CC, 0x00FF, 0x03C7, 0x80FF, 0x83C7, 0x03BB, 0x0C03, 0x00FC, 0x50C0, 0x90CC, 0xF000, 0x6800, 0x5033,
  0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0xFFFF,
  0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0020, 0x0000, 0x0000, 0x0000, 0x4000, 0x0000, 0x0000, 0x0000,
  0x1000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
}};

// Output names follow MAME's twinkle.cpp, listed in register bit order.
constexpr std::array<const char*, 5> PANEL_LAMP_NAMES = {"1p", "2p", "vefx", "effect", "credit"};
constexpr std::array<const char*, 8> SPOTLIGHT_NAMES = {"spotlight3", "spotlight2", "spotlight1", "spotlight0",
                                                        "spotlight4", "spotlight5", "spotlight6", "spotlight7"};
constexpr std::array<const char*, 3> NEON_NAMES = {"neonlamp", "unknown1", "unknown2"};
constexpr std::array<const char*, 9> MAIN_LED_NAMES = {"main_led0", "main_led1", "main_led2", "main_led3", "main_led4",
                                                       "main_led5", "main_led6", "main_led7", "main_led8"};
constexpr std::array<const char*, 16> KEY_LED_NAMES = {"key1-1", "key1-2", "key1-3",   "key1-4",  "key1-5", "key1-6",
                                                       "key1-7", "key2-1", "key2-2",   "key2-3",  "key2-4", "key2-5",
                                                       "key2-6", "key2-7", "unknown3", "unknown4"};
constexpr std::array<const char*, DISPLAY_CHARACTERS> DISPLAY_NAMES = {"led0", "led1", "led2", "led3", "led4",
                                                                       "led5", "led6", "led7", "led8"};
constexpr const char* OUTPUT_SOURCE = "Konami Twinkle";

// Output latches as last written. The power-on values are all lamps off and a blank display; nothing is published
// until the game writes a latch.
struct CabinetOutputs
{
  u8 panel_lamps = 0xFF;
  u8 spotlights = 0xFF;
  u8 neon = 0xFF;
  std::array<u8, DISPLAY_CHARACTERS> display = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  u16 main_leds = 0xFFFF; // EXP1 0x1F230000, bits 0-8, active low
  u16 key_leds = 0x0000;  // EXP1 0x1F250000, active high
};

// Hardware that is not emulated yet. Each is reported on first access so the next one to add is visible.
struct Region
{
  u32 offset;
  u32 size;
  const char* name;
};

constexpr std::array<Region, 1> UNIMPLEMENTED_REGIONS = {{
  {SUPER_IO_OFFSET, SUPER_IO_SIZE, "Super I/O"},
}};

bool s_active = false;
bool s_player_on_sio1 = false;
u32 s_cabinet_io_index = 0;
u64 s_watchdog_strobe_ticks = 0;
std::array<u32, 2> s_turntable_origin = {};
std::array<bool, 2> s_turntable_origin_set = {};
bool s_external_video_enabled = false;
std::array<bool, UNIMPLEMENTED_REGIONS.size()> s_region_reported = {};
CabinetOutputs s_outputs;
u32 s_outputs_published = 0; // Latches published since the last reset or state load, one bit each

enum : u32
{
  PUBLISHED_PANEL_LAMPS = 1u << 0,
  PUBLISHED_SPOTLIGHTS = 1u << 1,
  PUBLISHED_NEON = 1u << 2,
  PUBLISHED_MAIN_LEDS = 1u << 3,
  PUBLISHED_KEY_LEDS = 1u << 4,
  PUBLISHED_DISPLAY = 1u << 5, // Shifted left by the character index
  PUBLISHED_ALL = (PUBLISHED_DISPLAY << DISPLAY_CHARACTERS) - 1,
};

// Host cabinet I/O through a Bemanitools iidxio library. These are host settings, not machine state.
bool s_cabinet_io = false;
bool s_cabinet_lights = false;
bool s_cabinet_display = false;
bool s_cabinet_standard_inputs = false;

bool InRange(u32 offset, u32 base, u32 size)
{
  return offset >= base && offset < (base + size);
}

// Split and merged sets leave the ROMs they share with the board out of the set archive, so a ROM is looked for in
// the set, its parent sets and then the BIOS archive. Members are matched by name or checksum.
bool LoadSetROM(const char* archive_path, const Arcade::Database::GameDefinition& game,
                const Arcade::Database::ROMDefinition& rom, std::vector<u8>* data, Error* error)
{
  std::vector<std::string> archive_paths = Arcade::Database::GetROMArchiveSearchPaths(archive_path, game);
  const auto add_path = [&archive_paths](std::string path) {
    if (path.empty() || !FileSystem::FileExists(path.c_str()))
      return;

    const bool duplicate = std::any_of(archive_paths.begin(), archive_paths.end(), [&path](const std::string& other) {
      return StringUtil::EqualNoCase(other, path);
    });
    if (!duplicate)
      archive_paths.push_back(std::move(path));
  };

  const Arcade::Database::SystemDefinition* const system = Arcade::Database::GetSystem(game.system_id);
  const Arcade::Database::FirmwareDefinition* const firmware =
    system ? Arcade::Database::ResolveFirmwareProfile(*system) : nullptr;
  if (firmware)
  {
    add_path(Path::Combine(EmuFolders::Bios, Path::ReplaceExtension(firmware->archive_name, "zip")));
    add_path(Path::Combine(EmuFolders::Bios, Path::ReplaceExtension(firmware->archive_name, "7z")));
    add_path(Arcade::Database::GetIndexedArchivePath(firmware->archive_name));
  }

  return Arcade::LoadGameROM(archive_paths, game, rom, data, error);
}

// Write-only ports whose effects (watchdog, video DAC and mixer) are not emulated.
bool IsWriteOnlyPort(u32 offset)
{
  return offset == WATCHDOG_OFFSET || offset == VIDEO_SERIAL_OFFSET ||
         InRange(offset, VIDEO_MIXER_OFFSET, VIDEO_MIXER_SIZE) || InRange(offset, NCR_TRANSFER_COUNT_ALIAS_OFFSET, 4);
}

// The turntables are free-running 8-bit counters. The game differences consecutive samples once per frame, so the
// cabinet's absolute positions are read as they are.
u32 ReadTurntable(u32 player)
{
  if (s_cabinet_io)
    return Arcade::Bemanitools::GetIIDXInputs().turntables[player];

  const u32 counter = ArcadeInput::GetRotaryCounter(player);
  if (!s_turntable_origin_set[player])
  {
    s_turntable_origin[player] = counter;
    s_turntable_origin_set[player] = true;
  }
  return (counter - s_turntable_origin[player]) & 0xFF;
}

// The effect panel sliders read as 4-bit values, two to a byte. They start at the top, the panel's idle reading.
u32 ReadKnob(u32 knob)
{
  if (s_cabinet_io)
    return Arcade::Bemanitools::GetIIDXInputs().sliders[knob];

  constexpr std::array<const char*, 5> KNOB_KEYS = {"VolumeKnob1", "VolumeKnob2", "VolumeKnob3", "VolumeKnob4",
                                                    "VolumeKnob5"};
  const float value = std::clamp(ArcadeInput::GetAnalogValue(0, KNOB_KEYS[knob]), 0.0f, 1.0f);
  return static_cast<u32>(std::lround(value * KNOB_MAX));
}

// Buttons read as 0 while pressed.
u32 ReadCabinetInput()
{
  u32 value = CABINET_IO_IDLE_INPUT;
  switch (s_cabinet_io_index)
  {
    case CABINET_IO_INDEX_TURNTABLE_1P:
      return ReadTurntable(0);
    case CABINET_IO_INDEX_TURNTABLE_2P:
      return ReadTurntable(1);
    case CABINET_IO_INDEX_KNOBS_0_1:
      return ReadKnob(0) | (ReadKnob(1) << 4);
    case CABINET_IO_INDEX_KNOBS_2_3:
      return ReadKnob(2) | (ReadKnob(3) << 4);
    case CABINET_IO_INDEX_KNOB_4:
      return ReadKnob(4) | 0xF0;
    case CABINET_IO_INDEX_FRONT_PANEL:
      break;
    default:
      return value;
  }

  // iidxio's panel bits match bits 0-3, and its Test and Service bits match bits 4-5.
  if (s_cabinet_io)
  {
    const Arcade::Bemanitools::IIDXInputs cabinet = Arcade::Bemanitools::GetIIDXInputs();
    value &= ~(static_cast<u32>(cabinet.panel & 0x0F) | (static_cast<u32>(cabinet.sys & 0x03) << 4));
  }

  if (!s_cabinet_io || s_cabinet_standard_inputs)
  {
    if (ArcadeInput::IsDigitalPressed(0, "Start"))
      value &= ~0x01u;
    if (ArcadeInput::IsDigitalPressed(1, "Start"))
      value &= ~0x02u;
    if (ArcadeInput::IsDigitalPressed(0, "VEFX"))
      value &= ~0x04u;
    if (ArcadeInput::IsDigitalPressed(0, "Effect"))
      value &= ~0x08u;
  }
  if (ArcadeInput::IsOperatorPressed("Test"))
    value &= ~0x10u;
  if (ArcadeInput::IsOperatorPressed("Service"))
    value &= ~0x20u;
  return value;
}

// Keys read as 0 while pressed: player 1's seven keys in bits 0-6, player 2's in bits 7-13, then the coin switch.
u32 ReadIN6()
{
  constexpr std::array<const char*, KEYS_PER_PLAYER> KEY_NAMES = {
    "Button1", "Button2", "Button3", "Button4", "Button5", "Button6", "Button7"};

  u32 value = IN6_IDLE_INPUT;

  // iidxio's 14 key bits are laid out as bits 0-13.
  if (s_cabinet_io)
  {
    const Arcade::Bemanitools::IIDXInputs cabinet = Arcade::Bemanitools::GetIIDXInputs();
    value &= ~static_cast<u32>(cabinet.keys & 0x3FFF);
    if (cabinet.sys & 0x04)
      value &= ~IN6_COIN;
    if (!s_cabinet_standard_inputs)
      return value;
  }

  for (u32 player = 0; player < 2; player++)
  {
    for (u32 key = 0; key < KEYS_PER_PLAYER; key++)
    {
      if (ArcadeInput::IsDigitalPressed(player, KEY_NAMES[key]))
        value &= ~(1u << ((player * KEYS_PER_PLAYER) + key));
    }
  }

  if (ArcadeInput::IsDigitalPressed(0, "Coin") || ArcadeInput::IsDigitalPressed(1, "Coin"))
    value &= ~IN6_COIN;
  return value;
}

void PublishBits(std::span<const char* const> names, u32 active)
{
  for (size_t bit = 0; bit < names.size(); bit++)
    Arcade::Output::SetValue(names[bit], static_cast<s32>((active >> bit) & 1), OUTPUT_SOURCE);
}

char GetDisplayCharacter(u32 index)
{
  return static_cast<char>((s_outputs.display[index] ^ 0xFF) & 0x7F);
}

void PublishDisplayCharacter(u32 index)
{
  Arcade::Output::SetValue(DISPLAY_NAMES[index], DISPLAY_SEGMENTS[static_cast<u8>(GetDisplayCharacter(index))],
                           OUTPUT_SOURCE);
}

// The cabinet I/O library receives the same latches in iidxio's layout. The spotlight latch is passed through in bit
// order, as the Bemanitools MAME plugin does; a BIO2 cabinet lights the spotlights in the same order as under MAME.
void UpdateCabinetIOOutputs()
{
  if (!s_cabinet_io)
    return;

  Arcade::Bemanitools::IIDXOutputs outputs;
  if (s_cabinet_lights)
  {
    outputs.deck_lights = s_outputs.key_leds & 0x3FFF;
    outputs.panel_lights = static_cast<u8>(~s_outputs.panel_lamps & 0x0F);
    outputs.top_lamps = static_cast<u8>(~s_outputs.spotlights);
    outputs.top_neons = (s_outputs.neon & 0x01) == 0;
  }
  if (s_cabinet_display)
  {
    for (u32 i = 0; i < DISPLAY_CHARACTERS; i++)
      outputs.text[i] = GetDisplayCharacter(i);
  }
  Arcade::Bemanitools::SetIIDXOutputs(outputs);
}

void PublishAllOutputs()
{
  PublishBits(PANEL_LAMP_NAMES, ~static_cast<u32>(s_outputs.panel_lamps));
  PublishBits(SPOTLIGHT_NAMES, ~static_cast<u32>(s_outputs.spotlights));
  PublishBits(NEON_NAMES, ~static_cast<u32>(s_outputs.neon));
  PublishBits(MAIN_LED_NAMES, ~static_cast<u32>(s_outputs.main_leds));
  PublishBits(KEY_LED_NAMES, s_outputs.key_leds);
  for (u32 i = 0; i < DISPLAY_CHARACTERS; i++)
    PublishDisplayCharacter(i);
  s_outputs_published = PUBLISHED_ALL;
  UpdateCabinetIOOutputs();
}

// Returns true when the latch has to be published: its value changed, or it has not been published yet.
template<typename T>
bool UpdateLatch(T& latch, T value, u32 published_bit)
{
  if (latch == value && (s_outputs_published & published_bit))
    return false;

  latch = value;
  s_outputs_published |= published_bit;
  return true;
}

void WriteCabinetOutput(u32 index, u8 data)
{
  if (index == CABINET_IO_INDEX_PANEL_LAMPS)
  {
    if (UpdateLatch(s_outputs.panel_lamps, data, PUBLISHED_PANEL_LAMPS))
    {
      PublishBits(PANEL_LAMP_NAMES, ~static_cast<u32>(data));
      UpdateCabinetIOOutputs();
    }
  }
  else if (index == CABINET_IO_INDEX_SPOTLIGHTS)
  {
    if (UpdateLatch(s_outputs.spotlights, data, PUBLISHED_SPOTLIGHTS))
    {
      PublishBits(SPOTLIGHT_NAMES, ~static_cast<u32>(data));
      UpdateCabinetIOOutputs();
    }
  }
  else if (index == CABINET_IO_INDEX_NEON)
  {
    if (UpdateLatch(s_outputs.neon, data, PUBLISHED_NEON))
    {
      PublishBits(NEON_NAMES, ~static_cast<u32>(data));
      UpdateCabinetIOOutputs();
    }
  }
  else if (index >= CABINET_IO_INDEX_DISPLAY_FIRST && ((index - CABINET_IO_INDEX_DISPLAY_FIRST) % 8) == 0 &&
           ((index - CABINET_IO_INDEX_DISPLAY_FIRST) / 8) < DISPLAY_CHARACTERS)
  {
    const u32 character = (index - CABINET_IO_INDEX_DISPLAY_FIRST) / 8;
    if (UpdateLatch(s_outputs.display[character], data, PUBLISHED_DISPLAY << character))
    {
      PublishDisplayCharacter(character);
      UpdateCabinetIOOutputs();
    }
  }
}

void ReportFirstAccess(bool is_write, u32 width, u32 offset, u32 value)
{
  for (size_t i = 0; i < UNIMPLEMENTED_REGIONS.size(); i++)
  {
    const Region& region = UNIMPLEMENTED_REGIONS[i];
    if (!InRange(offset, region.offset, region.size))
      continue;

    if (!s_region_reported[i])
    {
      s_region_reported[i] = true;
      INFO_LOG("[TWINKLE] first EXP1 {} {} offset=0x{:06X} width={} value=0x{:08X} pc=0x{:08X}", region.name,
               is_write ? "write" : "read", offset, width, value, CPU::g_state.pc);
    }
    return;
  }

  WARNING_LOG("[TWINKLE] unmapped EXP1 {} offset=0x{:06X} width={} value=0x{:08X} pc=0x{:08X}",
              is_write ? "write" : "read", offset, width, value, CPU::g_state.pc);
}

// An unimplemented NCR53CF96 or SCSI command would otherwise leave the BIOS waiting on a
// response that never comes, so stop the machine and say why.
void StopOnUnsupportedSCSI()
{
  const KonamiTwinkleScsi::DeferredStopReason reason = KonamiTwinkleScsi::ConsumeDeferredStopRequest();
  if (reason == KonamiTwinkleScsi::DeferredStopReason::None)
    return;

  std::string message;
  if (reason == KonamiTwinkleScsi::DeferredStopReason::UnsupportedControllerCommand)
    message = fmt::format("Konami Twinkle NCR53CF96 encountered an unimplemented controller command 0x{:02X}.",
                          KonamiTwinkleScsi::GetActiveCommand());
  else if (reason == KonamiTwinkleScsi::DeferredStopReason::UnsupportedTargetCommand)
    message = fmt::format("Konami Twinkle SCSI encountered target command 0x{:02X}, which is not implemented yet.",
                          KonamiTwinkleScsi::GetTargetCommandOpcode());
  else
    message = "Konami Twinkle NCR53CF96 could not capture a complete SCSI command.";

  Host::ReportErrorAsync("Konami Twinkle SCSI", message);
  System::ShutdownSystem(false);
  CPU::ExitExecution();
}

} // namespace

std::optional<BIOS::Image> LoadBIOS(const char* archive_path, const Arcade::Database::GameDefinition& game,
                                    Error* error)
{
  const Arcade::Database::ROMDefinition* bios_rom = Arcade::Database::GetROMByRole(game, "maincpu_rom_001");
  if (!bios_rom || bios_rom->size != BIOS::BIOS_SIZE)
  {
    Error::SetStringFmt(error, "Konami Twinkle game '{}' has no 512 KiB main BIOS definition.", game.id);
    return std::nullopt;
  }

  std::vector<u8> data;
  if (!LoadSetROM(archive_path, game, *bios_rom, &data, error))
    return std::nullopt;

  BIOS::Image image{};
  image.data.resize(BIOS::BIOS_SIZE);
  std::memcpy(image.data.data(), data.data(), BIOS::BIOS_SIZE);
  image.hash = MD5Digest::HashData(image.data);
  return image;
}

std::optional<LoadedContent> LoadContent(const char* archive_path, const Arcade::Database::GameDefinition& game,
                                         Error* error)
{
  const Arcade::Database::MediaDefinition* program_cd = Arcade::Database::GetMediaByRole(game, "cdrom");
  if (!program_cd)
  {
    Error::SetStringFmt(error, "Konami Twinkle game '{}' has no program CD definition.", game.id);
    return std::nullopt;
  }

  LoadedContent content;
  content.program_cd_path = Arcade::Database::GetCompanionMediaPath(archive_path, game, *program_cd);
  if (!FileSystem::FileExists(content.program_cd_path.c_str()))
  {
    Error::SetStringFmt(error, "Konami Twinkle program CD '{}' was not found.", content.program_cd_path);
    return std::nullopt;
  }

  content.player_on_sio1 = game.hardware_profile == "twinklex";
  content.supports_link = game.supports_system_link;

  // 1st Style and the substream releases carry an X76F041 secure flash, 2nd Style and later an M24C02 EEPROM.
  if (game.hardware_profile == "twinklex" || game.hardware_profile == "twinklex2")
    content.security_chip = KonamiTwinkleSecurity::Chip::X76F041;
  else if (game.hardware_profile == "twinklei")
    content.security_chip = KonamiTwinkleSecurity::Chip::M24C02;
  else
  {
    Error::SetStringFmt(error, "Konami Twinkle game '{}' has unknown hardware profile '{}'.", game.id,
                        game.hardware_profile);
    return std::nullopt;
  }

  {
    const u32 security_size = KonamiTwinkleSecurity::ImageSize(content.security_chip);
    const Arcade::Database::ROMDefinition* security = Arcade::Database::GetROMByRole(game, "security_001");
    if (!security || security->size != security_size)
    {
      Error::SetStringFmt(error, "Konami Twinkle game '{}' has no {} byte security image definition.", game.id,
                          security_size);
      return std::nullopt;
    }

    if (!LoadSetROM(archive_path, game, *security, &content.security_image, error))
      return std::nullopt;
  }

  const Arcade::Database::ROMDefinition* sound_program = Arcade::Database::GetROMByRole(game, "audiocpu_001");
  const Arcade::Database::MediaDefinition* sound_hdd = Arcade::Database::GetMediaByRole(game, "ata_0_hdd");
  if (!sound_program || !sound_hdd)
  {
    Error::SetStringFmt(error, "Konami Twinkle game '{}' has no sound program or sound HDD definition.", game.id);
    return std::nullopt;
  }

  if (!LoadSetROM(archive_path, game, *sound_program, &content.sound_program, error))
    return std::nullopt;

  // The sound program is stored with each pair of bytes swapped relative to the 68000's byte order.
  if (sound_program->word_swap)
  {
    for (size_t i = 0; i + 1 < content.sound_program.size(); i += 2)
      std::swap(content.sound_program[i], content.sound_program[i + 1]);
  }

  content.sound_hdd_path = Arcade::Database::GetCompanionMediaPath(archive_path, game, *sound_hdd);
  if (!FileSystem::FileExists(content.sound_hdd_path.c_str()))
  {
    Error::SetStringFmt(error, "Konami Twinkle sound HDD '{}' was not found.", content.sound_hdd_path);
    return std::nullopt;
  }

  const Arcade::Database::MediaDefinition* video_disc = Arcade::Database::GetMediaByRole(game, "cdrom1");
  if (video_disc)
  {
    content.video_disc_path = Arcade::Database::GetCompanionMediaPath(archive_path, game, *video_disc);
    if (!FileSystem::FileExists(content.video_disc_path.c_str()))
    {
      Error::SetStringFmt(error, "Konami Twinkle video disc '{}' was not found.", content.video_disc_path);
      return std::nullopt;
    }
  }

  return content;
}

bool Initialize(const BIOS::Image& bios, const LoadedContent& content, std::string_view persistence_directory,
                Error* error)
{
  Shutdown();

  if (!KonamiTwinkleRTC::Initialize(persistence_directory, error) ||
      !KonamiTwinkleScsi::Initialize(content.program_cd_path.c_str(), error) ||
      !KonamiTwinkleSound::Initialize(content.sound_program, content.sound_hdd_path.c_str(), error))
  {
    Shutdown();
    return false;
  }

  // The disc decides how the player takes chapter numbers, so it is opened before the player's link is set up.
  if (!content.video_disc_path.empty() && !KonamiTwinkleVideo::Initialize(content.video_disc_path.c_str(), error))
  {
    Shutdown();
    return false;
  }

  // The player and the network share the two serial ports, swapped between 1st Style and later boards.
  const u32 seek_digits = KonamiTwinkleVideo::GetSeekDigits();
  s_player_on_sio1 = content.player_on_sio1;
  KonamiTwinkleUART::Initialize(s_player_on_sio1 ? KonamiTwinkleUART::Role::Network : KonamiTwinkleUART::Role::Player,
                                seek_digits);
  if (s_player_on_sio1)
    KonamiTwinkleSIO1::Initialize(seek_digits);
  if (content.supports_link)
    KonamiTwinkleLink::Initialize(s_player_on_sio1 ? KonamiTwinkleLink::Port::UART2 : KonamiTwinkleLink::Port::SIO1);

  KonamiTwinkleSecurity::Initialize(content.security_chip, content.security_image);

  s_outputs = {};
  s_outputs_published = 0;
  if (const Arcade::Bemanitools::GameSettings io = Arcade::Bemanitools::GetGameSettings(); io.enabled)
  {
    Error io_error;
    if (!Arcade::Bemanitools::OpenIIDX(io.library, io.poll_interval_ms, &io_error))
    {
      Error::SetStringFmt(error,
                          TRANSLATE_FS("KonamiTwinkle",
                                       "Cabinet I/O is enabled for this game but could not be started.\n{}\n\nTo play "
                                       "without the cabinet, turn off Bemanitools 5 (BT5) I/O in the game's Controls "
                                       "settings."),
                          io_error.GetDescription());
      Shutdown();
      return false;
    }

    s_cabinet_io = true;
    s_cabinet_lights = io.lights;
    s_cabinet_display = io.display;
    s_cabinet_standard_inputs = io.standard_inputs;
    UpdateCabinetIOOutputs();
  }

  std::memcpy(Bus::g_bios, bios.data.data(), BIOS::BIOS_SIZE);
  s_active = true;
  s_cabinet_io_index = 0;
  s_watchdog_strobe_ticks = static_cast<u64>(System::GetGlobalTickCounter());
  s_turntable_origin_set.fill(false);
  s_external_video_enabled = false;
  s_region_reported.fill(false);
  INFO_LOG("[TWINKLE] initialized program_cd='{}'", content.program_cd_path);
  return true;
}

void Reset()
{
  KonamiTwinkleScsi::Reset();
  KonamiTwinkleSound::Reset();
  KonamiTwinkleUART::Reset();
  if (s_player_on_sio1)
    KonamiTwinkleSIO1::Reset();
  KonamiTwinkleLink::Reset();
  KonamiTwinkleVideo::Reset();
  KonamiTwinkleSecurity::Reset();
  KonamiTwinkleRTC::Reset();
  s_cabinet_io_index = 0;
  s_watchdog_strobe_ticks = static_cast<u64>(System::GetGlobalTickCounter());
  s_turntable_origin_set.fill(false);
  s_external_video_enabled = false;
  s_region_reported.fill(false);

  // The host output list was cleared before the reset; the cabinet goes dark until the game writes the latches.
  s_outputs = {};
  s_outputs_published = 0;
  UpdateCabinetIOOutputs();
  INFO_LOG("[TWINKLE] reset");
}

void Shutdown()
{
  if (s_cabinet_io)
  {
    Arcade::Bemanitools::CloseIIDX();
    s_cabinet_io = false;
  }

  KonamiTwinkleLink::Shutdown();
  KonamiTwinkleUART::Shutdown();
  if (s_player_on_sio1)
    KonamiTwinkleSIO1::Shutdown();
  s_player_on_sio1 = false;
  KonamiTwinkleVideo::Shutdown();
  KonamiTwinkleSound::Shutdown();
  KonamiTwinkleScsi::Shutdown();
  KonamiTwinkleRTC::Shutdown();
  s_active = false;
}

bool ProcessFrame()
{
  KonamiTwinkleLink::ProcessFrame();

  const u64 elapsed = static_cast<u64>(System::GetGlobalTickCounter()) - s_watchdog_strobe_ticks;
  if (elapsed * 1000 < WATCHDOG_TIMEOUT_MS * static_cast<u64>(System::GetTicksPerSecond()))
    return false;

  INFO_LOG("[TWINKLE] watchdog expired; resetting");
  s_watchdog_strobe_ticks = static_cast<u64>(System::GetGlobalTickCounter());
  return true;
}

bool IsActive()
{
  return s_active;
}

ExternalVideoState GetExternalVideoState()
{
  return {s_external_video_enabled,
          s_player_on_sio1 ? KonamiTwinkleSIO1::GetPlayerState() : KonamiTwinkleUART::GetPlayerState()};
}

bool GetExternalVideoPlane(ExternalVideoPlane* plane)
{
  // The picture keeps up with the player even while it is hidden, so showing it later does not have to catch up.
  KonamiTwinkleVideo::Frame frame;
  if (!s_active || !KonamiTwinkleVideo::UpdateFrame(&frame) || !s_external_video_enabled)
    return false;

  *plane = {frame.pixels, frame.width, frame.height, frame.serial};
  return true;
}

u32 ReadEXP1(u32 width, u32 offset)
{
  if (InRange(offset, DPRAM_OFFSET, DPRAM_SIZE))
    return KonamiTwinkleSound::ReadDPRAM(offset - DPRAM_OFFSET);

  if (InRange(offset, NCR_REGISTER_OFFSET, NCR_REGISTER_WINDOW_SIZE))
  {
    const u32 value = KonamiTwinkleScsi::ReadRegister(width, offset - NCR_REGISTER_OFFSET);
    StopOnUnsupportedSCSI();
    return value;
  }

  if (InRange(offset, UART2_OFFSET, UART2_SIZE))
    return KonamiTwinkleUART::ReadRegister((offset - UART2_OFFSET) / 2);

  if (offset == CABINET_IO_INPUT_OFFSET)
    return ReadCabinetInput();
  if (offset == CABINET_IO_STATUS_OFFSET)
    return 0;

  if (offset == IN6_OFFSET)
    return ReadIN6();

  if (offset == SECURITY_INPUT_OFFSET)
    return KonamiTwinkleSecurity::ReadInput();

  if (InRange(offset, RTC_OFFSET, RTC_WINDOW_SIZE))
    return KonamiTwinkleRTC::ReadClock((offset - RTC_OFFSET) / 2);
  if (InRange(offset, XRAM_OFFSET, RTC_WINDOW_SIZE))
    return KonamiTwinkleRTC::ReadXRAM((offset - XRAM_OFFSET) / 2);

  ReportFirstAccess(false, width, offset, OPEN_BUS);
  return OPEN_BUS;
}

void WriteEXP1(u32 width, u32 offset, u32 value)
{
  if (offset == WATCHDOG_OFFSET)
    s_watchdog_strobe_ticks = static_cast<u64>(System::GetGlobalTickCounter());

  if (InRange(offset, DPRAM_OFFSET, DPRAM_SIZE))
  {
    KonamiTwinkleSound::WriteDPRAM(offset - DPRAM_OFFSET, value);
    return;
  }

  if (InRange(offset, NCR_REGISTER_OFFSET, NCR_REGISTER_WINDOW_SIZE))
  {
    KonamiTwinkleScsi::WriteRegister(width, offset - NCR_REGISTER_OFFSET, value, CPU::g_state.pc);
    StopOnUnsupportedSCSI();
    return;
  }

  if (InRange(offset, UART2_OFFSET, UART2_SIZE))
  {
    KonamiTwinkleUART::WriteRegister((offset - UART2_OFFSET) / 2, value);
    return;
  }

  if (InRange(offset, CABINET_IO_OFFSET, CABINET_IO_SIZE))
  {
    if (offset == CABINET_IO_INDEX_OFFSET)
      s_cabinet_io_index = value;
    else if (offset == CABINET_IO_OFFSET)
      WriteCabinetOutput(s_cabinet_io_index & 0xFF, static_cast<u8>(value));
    return;
  }

  if (offset == LED_CONTROL_OFFSET)
  {
    if (UpdateLatch(s_outputs.main_leds, static_cast<u16>(value), PUBLISHED_MAIN_LEDS))
      PublishBits(MAIN_LED_NAMES, ~value);
    return;
  }

  // The key lamps are written with a byte store; the register carries the whole word.
  if (offset == KEY_LED_OFFSET)
  {
    if (UpdateLatch(s_outputs.key_leds, static_cast<u16>(value), PUBLISHED_KEY_LEDS))
    {
      PublishBits(KEY_LED_NAMES, value);
      UpdateCabinetIOOutputs();
    }
    return;
  }

  if (offset == SECURITY_OUTPUT_OFFSET)
  {
    KonamiTwinkleSecurity::WriteOutput(value);
    return;
  }

  if (InRange(offset, RTC_OFFSET, RTC_WINDOW_SIZE))
  {
    KonamiTwinkleRTC::WriteClock((offset - RTC_OFFSET) / 2, value);
    return;
  }

  if (InRange(offset, XRAM_OFFSET, RTC_WINDOW_SIZE))
  {
    KonamiTwinkleRTC::WriteXRAM((offset - XRAM_OFFSET) / 2, value);
    return;
  }

  // Bit 1 of the video mixer control register shows the external player's picture. The rest of the mixer is not
  // emulated.
  if (offset == VIDEO_MIXER_CONTROL_OFFSET)
  {
    s_external_video_enabled = (value & VIDEO_MIXER_EXTERNAL_VIDEO) != 0;
    return;
  }

  if (IsWriteOnlyPort(offset))
    return;

  ReportFirstAccess(true, width, offset, value);
}

void GetNVRAMComponents(std::vector<Arcade::SaveState::NVRAMComponent>* components)
{
  KonamiTwinkleRTC::GetNVRAMComponents(components);
}

bool CanSaveState(Error* error)
{
  if (KonamiTwinkleLink::IsActive())
  {
    Error::SetStringView(error, TRANSLATE_SV("System", "Save states are not available while System Link is enabled "
                                                       "for this game. Turn System Link off in the game's properties "
                                                       "to save or load."));
    return false;
  }
  return true;
}

bool CanLoadState(Error* error)
{
  return CanSaveState(error);
}

size_t GetExtraStateSize()
{
  return KonamiTwinkleSound::GetStateSize() + DPRAM_SIZE + 0x10000;
}

bool DoState(StateWrapper& sw)
{
  if (!s_active)
    return false;

  sw.Do(&s_cabinet_io_index);
  sw.Do(&s_watchdog_strobe_ticks);
  sw.Do(&s_external_video_enabled);
  bool player_on_sio1 = s_player_on_sio1;
  sw.Do(&player_on_sio1);
  if (sw.HasError() || player_on_sio1 != s_player_on_sio1)
    return false;

  if (sw.IsReading())
  {
    // The turntables take their origin from the next host reading, as they do after a reset.
    s_turntable_origin_set.fill(false);
  }

  if (!sw.DoMarker("TwinkleRTC") || !KonamiTwinkleRTC::DoState(sw))
    return false;
  if (!sw.DoMarker("TwinkleSCSI") || !KonamiTwinkleScsi::DoState(sw))
    return false;
  if (!sw.DoMarker("TwinkleSound") || !KonamiTwinkleSound::DoState(sw))
    return false;
  if (!sw.DoMarker("TwinkleVideo") || !KonamiTwinkleVideo::DoState(sw))
    return false;
  if (!sw.DoMarker("TwinkleUART") || !KonamiTwinkleUART::DoState(sw))
    return false;
  if (s_player_on_sio1 && (!sw.DoMarker("TwinkleSIO1") || !KonamiTwinkleSIO1::DoState(sw)))
    return false;
  if (!sw.DoMarker("TwinkleSIOLine") || !SIO::DoLineState(sw))
    return false;
  if (!sw.DoMarker("TwinkleSecurity") || !KonamiTwinkleSecurity::DoState(sw))
    return false;

  if (sw.GetVersion() >= 78)
  {
    if (!sw.DoMarker("TwinkleCabinetOutputs"))
      return false;
    sw.Do(&s_outputs.panel_lamps);
    sw.Do(&s_outputs.spotlights);
    sw.Do(&s_outputs.neon);
    sw.DoArray(s_outputs.display.data(), s_outputs.display.size());
    sw.Do(&s_outputs.main_leds);
    sw.Do(&s_outputs.key_leds);
  }
  else if (sw.IsReading())
  {
    s_outputs = {};
  }

  if (sw.HasError())
    return false;

  // The host outputs and the cabinet follow the loaded latches.
  if (sw.IsReading())
    PublishAllOutputs();
  return true;
}

} // namespace KonamiTwinkle
