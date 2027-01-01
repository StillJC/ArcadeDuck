// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/systems/konami/system573/konami_system573_security.h"
#include "core/bios.h"
#include "core/types.h"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class Error;
class CDImage;
class StateWrapper;

namespace Arcade::SaveState {
struct NVRAMComponent;
}

namespace Arcade::Database {
struct FirmwareDefinition;
struct GameDefinition;
struct SystemDefinition;
}

namespace KonamiSystem573 {

inline bool IsPunchMatrixGame(std::string_view serial)
{
  return serial == "fghtmn" || serial == "fghtmna" || serial == "fghtmnk" || serial == "fghtmnu" ||
         serial == "pnchmn" || serial == "pnchmna" || serial == "pnchmn2";
}

using PunchMatrixPixels = std::array<u8, 64 * 16>;
std::optional<PunchMatrixPixels> GetPunchMatrixSnapshot();

// System 573 peripherals are decoded inside the PlayStation EXP1 window
// (physical 0x1F000000-0x1F7FFFFF). Keep the expansion-board window as a
// separate target: hardware at 0x1F640000 varies by machine configuration.
inline constexpr u32 EXP1_WINDOW_SIZE = 0x00800000;
inline constexpr u32 H8_RESPONSE_SIZE = 0x40;
using H8Response = std::array<u8, H8_RESPONSE_SIZE>;

enum class PCCardType : u8
{
  None = 0,
  Flash16MB,
  Flash32MB,
  KonamiDual64MB,
};

// Boards that plug into the main board in addition to the base I/O. AnalogIO, FishingIO and MartialBeatIO have no
// firmware archive; the others are described by a device firmware entry in the database.
enum class SubBoard : u8
{
  AnalogIO = 0,
  DigitalIO,
  Karaoke,
  MemoryCardReader,
  MultiSessionUnit,
  NetworkUnit,
  FishingIO,
  MartialBeatIO,
  GunManiaIO,
};

// The security connector holds one cassette at a time: the game's own or, to install from CD, the install one.
enum class InsertedCassette : u8
{
  Game = 0,
  Install,
};

// DIP switch 4 selects the device the BIOS starts the game from.
enum class StartupDevice : u8
{
  Flash = 0,
  CDROM,
};

struct SecurityCassette
{
  SecurityDeviceType type = SecurityDeviceType::None;
  std::vector<u8> image;
  std::optional<DS2401Serial> serial;
};

// Device content defined by the set. The runtime does not model every device yet, but
// everything the set provides is carried here with its type so nothing is dropped.
struct LoadedStorage
{
  std::vector<u8> internal_flash;
  std::vector<u8> pccard1;
  std::vector<u8> pccard2;
  PCCardType pccard1_type = PCCardType::None;
  PCCardType pccard2_type = PCCardType::None;
  SecurityCassette game_cassette;
  SecurityCassette install_cassette;
  std::optional<DS2401Serial> digital_board_id;
  std::vector<u8> timekeeper_image;
};

struct FirmwareImage
{
  std::string name;
  std::vector<u8> data;
};

struct SubBoardContent
{
  SubBoard board = SubBoard::AnalogIO;
  std::string firmware_id;
  std::vector<FirmwareImage> firmware;
  bool firmware_available = false;
};

// A CD image belonging to the set, located but not opened. Discs without a known dump have a
// name but no path.
struct DiscImage
{
  std::string name;
  std::string path;
  std::string sha1;
  bool present = false;
  bool undumped = false;
  bool required = false;
  bool bad_dump = false;
};

struct SetPeripherals
{
  // MAME input profile of the cabinet wiring (database "inputProfile").
  std::string input_profile;
  // Whether the set's chart follows the DigitalAudioOffsetMs calibration.
  bool chart_timing_offset = false;
  std::vector<SubBoardContent> sub_boards;
  // Link kits fit a security plate to the memory card reader (database "readerSecurityPlate").
  bool reader_security_plate = false;
  // System Link session of the cabinet link on SIO1 (database "clubLinkVersion" for the beatmania IIDX Club link,
  // "sessionLink" for the Guitar Freaks / DrumMania sessions); empty without one.
  std::string link_session;
  // Both cabinet speakers are driven from the board's left output (database "cabinetSpeakers: left_mono").
  bool left_mono_speakers = false;
  DiscImage install_disc;
  DiscImage multisession_disc;
  // Files the game only opens on its undumped multisession disc (database "multisessionUndumpedFiles").
  std::vector<std::string> multisession_undumped_files;
};

enum class EXP1Target : u8
{
  Unmapped = 0,
  Flash,
  BaseIO,
  ATAPICommand,
  ATAPIControl,
  BankControl,
  JVSReadyClear,
  ATAPIReset,
  Watchdog,
  DigitalOutput,
  Timekeeper,
  Expansion,
  JVSData,
  SecurityLatch,
};

[[nodiscard]] constexpr EXP1Target DecodeEXP1Offset(u32 offset)
{
  if (offset >= EXP1_WINDOW_SIZE)
    return EXP1Target::Unmapped;

  const u32 page = offset >> 16;
  if (page <= 0x3f)
    return EXP1Target::Flash;

  switch (page)
  {
    case 0x40:
      return EXP1Target::BaseIO;
    case 0x48:
      return EXP1Target::ATAPICommand;
    case 0x4c:
      return EXP1Target::ATAPIControl;
    case 0x50:
      return EXP1Target::BankControl;
    case 0x52:
      return EXP1Target::JVSReadyClear;
    case 0x56:
      return EXP1Target::ATAPIReset;
    case 0x5c:
      return EXP1Target::Watchdog;
    case 0x60:
      return EXP1Target::DigitalOutput;
    case 0x62:
      return EXP1Target::Timekeeper;
    case 0x64:
      return EXP1Target::Expansion;
    case 0x68:
      return EXP1Target::JVSData;
    case 0x6a:
      return EXP1Target::SecurityLatch;
    default:
      return EXP1Target::Unmapped;
  }
}

// Raw 16-bit values presented by the main-board I/O ASIC read mux.
//
// These are intentionally raw register values rather than title-specific input
// semantics. The BIOS-matched H8 self-test response is overlaid on status bits
// 7:4; JAMMA/JVS/security/ADC devices will populate the remaining fields as
// those subsystems are connected in later milestones.
struct BaseIOInputs
{
  u16 status = 0;
  u16 misc = 0;
  u16 jamma = 0;
  u16 extra_player1 = 0;
  u16 extra_player2 = 0;
};

// Verified main-board I/O register surface at EXP1 + 0x400000.
//
// The base-board path models the register latch/mux plus the verified H8/3644
// startup self-test response. JVS/security/ADC behavior remains separate and is
// added only when those devices have their own lifecycle/state.
class BaseIOASIC
{
public:
  static constexpr u16 CONTROL_ADC_DI = 0x0001;
  static constexpr u16 CONTROL_ADC_CS = 0x0002;
  static constexpr u16 CONTROL_ADC_CLK = 0x0004;
  // Releases ~AMP-MUTE on the main board's power amplifier (System573_MiSTer's memory map; MAME does not model it).
  // Analog cabinets set it before their first sound, and DrumMania clears it on entering Test mode. Digital I/O
  // cabinets take the SPU's I2S output through the digital I/O board, and some of their games never set it.
  static constexpr u16 CONTROL_AMPLIFIER = 0x0020;
  static constexpr u16 CONTROL_H8_CLK = 0x0100;

  void Reset();
  void SetH8Response(const H8Response& response) { m_h8_response = response; }

  [[nodiscard]] u16 ReadRegister16(u32 byte_offset) const;
  [[nodiscard]] bool WriteRegister16(u32 byte_offset, u16 value);

  void SetInputs(const BaseIOInputs& inputs) { m_inputs = inputs; }

  [[nodiscard]] const BaseIOInputs& GetInputs() const { return m_inputs; }
  [[nodiscard]] u16 GetControl() const { return m_control; }

  [[nodiscard]] bool GetADCDI() const { return (m_control & CONTROL_ADC_DI) != 0; }
  [[nodiscard]] bool GetADCCS() const { return (m_control & CONTROL_ADC_CS) != 0; }
  [[nodiscard]] bool GetADCClock() const { return (m_control & CONTROL_ADC_CLK) != 0; }
  [[nodiscard]] bool GetH8Clock() const { return (m_control & CONTROL_H8_CLK) != 0; }
  [[nodiscard]] bool IsAmplifierEnabled() const { return (m_control & CONTROL_AMPLIFIER) != 0; }

  // The control latch and the self-test response position. Inputs are sampled from the host again.
  bool DoState(StateWrapper& sw);

private:
  u16 m_control = 0;
  BaseIOInputs m_inputs{};
  H8Response m_h8_response{};
  u32 m_h8_response_index = 0;
};

// Loads one validated System 573 BIOS variant from the structured sys573
// firmware archive definition.
std::optional<BIOS::Image> LoadFirmwareBIOS(std::span<const std::string> firmware_paths,
                                            const Arcade::Database::FirmwareDefinition& firmware,
                                            std::string_view bios_variant, Error* error);

// Loads the BIOS-matched 64-byte host-visible H8/3644 self-test response.
std::optional<H8Response> LoadH8Response(std::span<const std::string> firmware_paths,
                                         const Arcade::Database::FirmwareDefinition& firmware,
                                         std::string_view bios_variant, Error* error);

// Loads the device content defined by the set: flash and PCMCIA images, security cassettes,
// DS2401 identities and the M48T58 image. Regions the loader does not recognise are an error.
std::optional<LoadedStorage> LoadStorageContent(const char* archive_path,
                                                const Arcade::Database::GameDefinition& game, Error* error);

// Locates the set's secondary CD images and loads the firmware of each required sub-board.
// Sub-board firmware is searched next to the set, in bios_directory, then in the game/parent archives.
std::optional<SetPeripherals> LoadPeripherals(std::string_view archive_path, std::string_view bios_directory,
                                              const Arcade::Database::GameDefinition& game,
                                              const Arcade::Database::SystemDefinition& system, Error* error);

enum class PendingInstall : u8
{
  None,
  Software,        // the runtime or install disc installs the software of the set's revision
  BaseSoftware,    // the runtime disc installs the base software the install disc's upgrade kit goes on
  Kit,             // the install disc's upgrade kit goes on the installed base software
  Conversion,      // the runtime disc installs a conversion kit, which checks its own cassette
  ConversionCheck, // the installed conversion kit, started from the flash, checks the converted game's cassette
};

// What the persistent storage in persistence_directory still needs installed before the set's revision can be
// played. installer_disc_path is the disc the set installs its software from. A PC card that holds only part of the
// disc file its installer copies to it is moved aside, so it is installed again. Empty on error.
std::optional<PendingInstall> GetPendingInstall(const Arcade::Database::GameDefinition& game,
                                                const LoadedStorage& storage, std::string_view persistence_directory,
                                                std::string_view installer_disc_path, Error* error);

// Logs what the set provides, one line, once the content has been loaded.
void LogSetContent(const LoadedStorage& storage, const SetPeripherals& peripherals);

// System 573 runtime boundary. Initialize() installs the already validated BIOS,
// H8 self-test response and raw storage images after shared Bus/GPU initialization,
// then activates the EXP1 dispatcher.
bool Initialize(const BIOS::Image& bios, const H8Response& h8_response, LoadedStorage&& storage,
                SetPeripherals&& peripherals, std::unique_ptr<CDImage> media, std::string_view persistence_directory,
                InsertedCassette inserted_cassette, StartupDevice startup_device, Error* error);
void Reset();
void Shutdown();
[[nodiscard]] bool IsActive();

// Whether the game is bit-banging the security cassette's DS2401. Its slot timing comes from CPU polling loops run
// with interrupts disabled, so DMA must not take the bus from the CPU for long while this is true.
[[nodiscard]] bool IsSecurityOneWireActive();

// Exchanges the linked cabinets' serial traffic once per frame.
void ProcessFrame();

// Routes one frame of the drive's CD audio to the line outputs according to its audio control page.
void MixCDAudioFrame(s16 left, s16 right, s32* output_left, s32* output_right);

// One 44.1 kHz frame of the digital I/O board's MP3 decoder.
void GenerateAudioFrame(s32* left, s32* right);

// Silences the main board's amplified output (SPU and CD audio) while OUT0's amplifier enable is clear. With a
// digital I/O board fitted, the cabinet audio leaves through that board and is not affected. On sets whose cabinet
// drives both speakers from the left output, the right output then carries the left at full level.
void ApplyAmplifierEnable(s32* left, s32* right);

// Memory cards in the GE885 reader's two ports, numbered from 0 (Player 1). The game's [ArcadeSystem573] MemoryCard1
// and MemoryCard2 settings name the card each port holds at power-on; insertion and ejection while running use the
// same names. Ejecting stores the card's writes first and keeps the card when they cannot be stored. These run on the
// CPU thread and report their outcome on screen.
[[nodiscard]] bool GameHasMemoryCardReader(const Arcade::Database::GameDefinition& game);

// Sets whose chart the DigitalAudioOffsetMs calibration moves. All others read the play counter unshifted.
[[nodiscard]] bool GameSupportsChartTimingOffset(const Arcade::Database::GameDefinition& game);
[[nodiscard]] bool HasMemoryCardReader();
// The file of the card in a port, if one is inserted.
[[nodiscard]] std::optional<std::string> GetInsertedMemoryCard(u32 slot);
bool InsertMemoryCard(u32 slot, std::string_view path);
bool EjectMemoryCard(u32 slot);
// Ejects the card in a port, or inserts the one the game's settings name.
void ToggleMemoryCard(u32 slot);
// Why the inserted card in a port could not be saved, while its last save attempt has failed.
struct MemoryCardSaveFailure
{
  std::string reason;
  // Another program changed the file after it was inserted; saving again fails until the file is restored or
  // replaced with ReplaceMemoryCardFile().
  bool changed_externally = false;
  // The file holding the game's unsaved data, once one has been written.
  std::string recovery_path;
};
[[nodiscard]] std::optional<MemoryCardSaveFailure> GetMemoryCardSaveFailure(u32 slot);
// Overwrites a card file that another program changed with the game's data. The other program's file is first kept
// beside it as <card>.external.mcd.
bool ReplaceMemoryCardFile(u32 slot, Error* error);
// "Player 1 memory card" for the save-state NVRAM component of a port; empty for other components.
[[nodiscard]] std::string GetMemoryCardName(std::string_view nvram_id);
// Writes a formatted, empty PlayStation memory card image. The file of a card inserted in the running game is refused.
bool CreateBlankMemoryCard(std::string_view path, Error* error);

// Save states. NVRAM is the flash, the PC cards, the timekeeper's RAM, the security cassettes and the memory cards;
// the installed software lives in the flash, so a state only loads over the same installation.
void GetNVRAMComponents(std::vector<Arcade::SaveState::NVRAMComponent>* components);
// The machine was started to install software (from the CD-ROM or with the install cassette). Saving is refused
// until it runs the installed game.
void SetInstallSession(bool installing);
bool CanSaveState(Error* error);
bool CanLoadState(Error* error);
bool IsSaveReadinessPending(std::string* message);
size_t GetExtraStateSize();
bool DoState(StateWrapper& sw);

void DMARead(u32* words, u32 word_count);

[[nodiscard]] u32 ReadEXP1(u32 width, u32 offset);
[[nodiscard]] bool WriteEXP1(u32 width, u32 offset, u32 value);

} // namespace KonamiSystem573
