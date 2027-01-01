// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/arcade_machine_handler.h"

#include "core/arcade/arcade_database.h"
#include "core/arcade/arcade_rom_loader.h"

#include "core/arcade/systems/konami/konami.h"
#include "core/arcade/systems/konami/system573/konami_system573.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle.h"
#include "core/arcade/systems/namco/system10/namco_system10.h"
#include "core/arcade/systems/namco/system11/namco_system11.h"
#include "core/arcade/systems/namco/system12/namco_system12.h"
#include "core/arcade/systems/sony/zn/sony_zn.h"
#include "core/bios.h"
#include "core/bus.h"
#include "core/gpu.h"
#include "core/host.h"
#include "core/settings.h"
#include "core/spu.h"
#include "core/system.h"

#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"
#include "common/path.h"
#include "common/sha1_digest.h"
#include "common/string_util.h"

#include "util/cd_image.h"
#include "util/imgui_manager.h"

#include <array>
#include <memory>
#include <utility>

Log_SetChannel(ArcadeMachineHandler);

namespace Arcade {
namespace {

std::string GetContextPersistenceDirectory(const BootContext& context)
{
  return GetPersistentStorageDirectory(context.nvram_root, context.canonical_game_id);
}

class KonamiGVHandler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition)
    {
      Error::SetStringView(error, "Missing Konami GV game definition.");
      return false;
    }

    m_bios = BIOS::LoadKonamiGVImageFromDirectory(
      EmuFolders::Bios.c_str(), error, Database::GetROMArchiveSearchPaths(context.archive_path, *context.game_definition));
    if (!m_bios.has_value())
      return false;

    m_content = Konami::LoadGVContent(context.archive_path.c_str(), *context.game_definition, error);
    return m_content.has_value();
  }

  void PrepareSharedHardware() const override { GPU::SetGQMode(false); }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || !m_content.has_value())
    {
      Error::SetStringView(error, "Invalid Konami GV boot content.");
      return false;
    }

    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (!Konami::InitializeGV(*m_bios, *m_content, persistence_directory, error))
      return false;

    VERBOSE_LOG("KonamiGV.Loader dispatch_ready canonical_set='{}' chd_path='{}'", context.canonical_game_id,
             m_content->chd_path);
    return true;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override
  {
    // Board profiles whose complete-system state has passed save-state validation.
    return game.hardware_profile == "konamigv_standard" || game.hardware_profile == "konamigv_simpbowl" ||
           game.hardware_profile == "konamigv_btchamp" || game.hardware_profile == "konamigv_kdeadeye" ||
           game.hardware_profile == "konamigv_tokimeki";
  }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    Konami::GetGVNVRAMComponents(components);
  }

  bool DoState(StateWrapper& sw) override { return Konami::DoGVState(sw); }

private:
  std::optional<BIOS::Image> m_bios;
  std::optional<Konami::GVLoadedContent> m_content;
};

class KonamiGQHandler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition)
    {
      Error::SetStringView(error, "Missing Konami GQ game definition.");
      return false;
    }

    m_bios = BIOS::LoadKonamiGQImageFromArchive(context.archive_path.c_str(), *context.game_definition, error);
    if (!m_bios.has_value())
      return false;

    m_content = Konami::LoadGQContent(context.archive_path.c_str(), *context.game_definition, error);
    return m_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override { GPU::SetGQMode(true); }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || !m_content.has_value())
    {
      Error::SetStringView(error, "Invalid Konami GQ boot content.");
      return false;
    }

    const size_t sound_program_size = m_content->sound_program.size();
    const size_t pcm_size = m_content->pcm_samples.size();
    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (!Konami::InitializeGQ(*m_bios, std::move(*m_content), persistence_directory, error))
      return false;

    VERBOSE_LOG("KonamiGQ.Loader dispatch_ready canonical_set='{}' sound_program_size={} pcm_size={} chd_path='{}'",
             context.canonical_game_id, sound_program_size, pcm_size, Konami::GetGQCHDPath());
    return true;
  }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    Konami::GetGQNVRAMComponents(components);
  }

  bool DoState(StateWrapper& sw) override { return Konami::DoGQState(sw); }

private:
  std::optional<BIOS::Image> m_bios;
  std::optional<Konami::GQLoadedContent> m_content;
};

class NamcoSystem10Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition)
    {
      Error::SetStringView(error, "Missing Namco System 10 game definition.");
      return false;
    }

    m_memn_content.reset();
    m_memm_content.reset();

    const std::optional<NamcoSystem10::BoardProfile> profile =
      NamcoSystem10::FindBoardProfile(context.game_definition->hardware_profile);
    if (!profile)
    {
      Error::SetStringFmt(error, "Namco System 10 profile '{}' is not implemented.",
                          context.game_definition->hardware_profile);
      return false;
    }

    switch (profile->kind)
    {
      case NamcoSystem10::BoardKind::MemN:
        m_memn_content =
          NamcoSystem10::LoadMemNContent(context.archive_path.c_str(), *context.game_definition, error);
        return m_memn_content.has_value();

      case NamcoSystem10::BoardKind::MemM:
        m_memm_content =
          NamcoSystem10::LoadMrDriller2Content(context.archive_path.c_str(), *context.game_definition, error);
        return m_memm_content.has_value();

      default:
        Error::SetStringFmt(error, "Namco System 10 board profile '{}' has an unsupported media type.",
                            context.game_definition->hardware_profile);
        return false;
    }
  }

  // System 10's main PCB has 4 MiB of physically populated CPU RAM
  // (two 1M x 16 DRAMs). The guest still selects the 0xF/16 MiB CPU-visible
  // window at runtime; Bus mirrors the smaller physical backing through that
  // wider aperture via g_ram_mask.
  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    // System 10 uses a 101.4912 MHz master oscillator instead of the
    // PlayStation 67.7376 MHz source. Both reduce to the exact 881/588 ratio
    // at the CPU/GPU execution domain. Keep this machine-native ratio separate
    // from the user's optional CPU clock control.
    System::SetMachineCPUClockRatio(881, 588);

    // CXD2938Q is clocked from 101.4912 MHz / 2. Its 44.1 kHz host stream is
    // retained, while voice progression uses the corresponding 66.075 kHz
    // base frequency (again 881/588 of the ordinary PS1 SPU base).
    SPU::SetHardwareClockRatio(881, 588);

    // System 10 uses CXD8561CQ with 2 MiB SGRAM.
    GPU::SetCXD8561CQMode();
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    bool initialized = false;
    if (m_memn_content.has_value())
      initialized = NamcoSystem10::InitializeMemN(std::move(*m_memn_content), error);
    else if (m_memm_content.has_value())
      initialized = NamcoSystem10::InitializeMemM(std::move(*m_memm_content), error);
    else
    {
      Error::SetStringView(error, "Invalid Namco System 10 boot content.");
      return false;
    }

    if (!initialized)
      return false;

    INFO_LOG("NamcoSystem10.Loader active canonical_set='{}' profile='{}' physical_ram={} MiB.",
             context.canonical_game_id, context.game_definition->hardware_profile,
             Bus::RAM_4MB_SIZE / (1024 * 1024));
    return true;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override
  {
    return NamcoSystem10::SupportsSaveStates(game);
  }

  u32 GetStateVersion() const override { return 2; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    NamcoSystem10::GetNVRAMComponents(components);
  }

  bool CanSaveState(Error* error) const override { return NamcoSystem10::CanSaveState(error); }
  bool IsSaveReadinessPending(std::string* message) const override
  {
    return NamcoSystem10::IsSaveReadinessPending(message);
  }

  void AppendStateIdentity(std::string* record) const override { NamcoSystem10::AppendStateIdentity(record); }

  size_t GetExtraStateSize() const override { return NamcoSystem10::GetExtraStateSize(); }

  bool DoState(StateWrapper& sw) override { return NamcoSystem10::DoState(sw); }

private:
  std::optional<NamcoSystem10::MemNLoadedContent> m_memn_content;
  std::optional<NamcoSystem10::MemMLoadedContent> m_memm_content;
};

class KonamiTwinkleHandler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition)
    {
      Error::SetStringView(error, "Missing Konami Twinkle game definition.");
      return false;
    }

    m_bios = KonamiTwinkle::LoadBIOS(context.archive_path.c_str(), *context.game_definition, error);
    if (!m_bios.has_value())
      return false;

    m_content = KonamiTwinkle::LoadContent(context.archive_path.c_str(), *context.game_definition, error);
    return m_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  // The main board has a CXD8561Q GPU with 2 MiB of VRAM.
  void PrepareSharedHardware() const override { GPU::SetCXD8561QMode(true); }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || !m_content.has_value())
    {
      Error::SetStringView(error, "Invalid Konami Twinkle boot content.");
      return false;
    }

    return KonamiTwinkle::Initialize(*m_bios, *m_content, GetContextPersistenceDirectory(context), error);
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  // Version 74 added the RF5C400 RAM below the wave RAM, which the sound CPU only fills at boot. An older state would
  // resume with the coin and system voices silent.
  u32 GetOldestLoadableSaveStateVersion() const override { return 74; }

  // The RF5C400 mix already runs close to full scale (8th Style gameplay about -13 dBFS RMS with peaks over it), so
  // a boost only drives the host limiter.
  s32 GetHostOutputGainDB() const override { return 0; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    KonamiTwinkle::GetNVRAMComponents(components);
  }

  bool CanSaveState(Error* error) const override { return KonamiTwinkle::CanSaveState(error); }

  bool CanLoadState(Error* error) const override { return KonamiTwinkle::CanLoadState(error); }

  size_t GetExtraStateSize() const override { return KonamiTwinkle::GetExtraStateSize(); }

  bool DoState(StateWrapper& sw) override { return KonamiTwinkle::DoState(sw); }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

private:
  std::optional<BIOS::Image> m_bios;
  std::optional<KonamiTwinkle::LoadedContent> m_content;
};

class KonamiSystem573Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition || !context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Konami System 573 game or firmware definition.");
      return false;
    }

    m_bios_variant = Database::GetGameBIOSVariant(*context.game_definition);

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);
    m_bios = KonamiSystem573::LoadFirmwareBIOS(firmware_paths, *context.firmware_definition,
                                                m_bios_variant, error);
    if (!m_bios.has_value())
      return false;

    m_h8_response = KonamiSystem573::LoadH8Response(firmware_paths, *context.firmware_definition,
                                                    m_bios_variant, error);
    if (!m_h8_response.has_value())
      return false;

    m_storage = KonamiSystem573::LoadStorageContent(context.archive_path.c_str(), *context.game_definition, error);
    if (!m_storage.has_value())
      return false;

    m_peripherals = KonamiSystem573::LoadPeripherals(context.archive_path, EmuFolders::Bios, *context.game_definition,
                                                     *context.system_definition, error);
    if (!m_peripherals.has_value())
      return false;

    KonamiSystem573::LogSetContent(*m_storage, *m_peripherals);

    // Installation uses either the runtime CD or a separate install disc, with the install cassette where present.
    // Upgrade kits use the game cassette after the base software has been installed from the runtime CD. Conversion
    // kits install with the game cassette, then check the converted game's (install) cassette from the flash.
    // Disc = auto selects the cassette and startup device from the installed revision; runtime/install use the settings.
    std::string_view disc_role = "runtime";
    bool automatic = false;
    KonamiSystem573::PendingInstall pending = KonamiSystem573::PendingInstall::None;
    const bool has_install_disc = (Database::GetMediaByRole(*context.game_definition, "install") != nullptr);
    const bool has_install_cassette = (m_storage->install_cassette.type != KonamiSystem573::SecurityDeviceType::None &&
                                       !m_storage->install_cassette.image.empty());
    const std::string disc_setting = Host::GetBaseStringSettingValue("ArcadeSystem573", "Disc", "auto");
    if (StringUtil::EqualNoCase(disc_setting, "auto"))
    {
      automatic = has_install_disc || has_install_cassette;
      if (automatic)
      {
        const Database::MediaDefinition* const installer_media =
          Database::GetMediaByRole(*context.game_definition, has_install_disc ? "install" : "runtime");
        const std::string installer_disc_path =
          installer_media ?
            Database::GetCompanionMediaPath(context.archive_path, *context.game_definition, *installer_media) :
            std::string();
        const std::optional<KonamiSystem573::PendingInstall> install = KonamiSystem573::GetPendingInstall(
          *context.game_definition, *m_storage, GetContextPersistenceDirectory(context), installer_disc_path, error);
        if (!install.has_value())
          return false;

        pending = *install;
        if (pending == KonamiSystem573::PendingInstall::ConversionCheck)
        {
          INFO_LOG("System 573 set '{}' has an unverified conversion; starting it with the converted game's cassette.",
                   context.canonical_game_id);
          Host::AddOSDMessage("The conversion is installed but not verified yet: starting it with the cassette of the "
                              "game it converts. Start the game again once it asks for its own cassette.",
                              Host::OSD_INFO_DURATION);
        }
        else if (pending != KonamiSystem573::PendingInstall::None)
        {
          if (has_install_disc && pending != KonamiSystem573::PendingInstall::BaseSoftware)
            disc_role = "install";
          INFO_LOG("System 573 set '{}' is not installed; starting the installer on its {} disc.",
                   context.canonical_game_id, disc_role);
          Host::AddOSDMessage("The game is not installed yet: starting its installer. Start the game again once the "
                              "installer has finished.",
                              Host::OSD_INFO_DURATION);
        }
      }
    }
    else if (StringUtil::EqualNoCase(disc_setting, "install"))
    {
      if (!has_install_disc)
      {
        Error::SetStringFmt(error, "System 573 set '{}' has no install disc.", context.canonical_game_id);
        return false;
      }
      disc_role = "install";
    }
    else if (!StringUtil::EqualNoCase(disc_setting, "runtime"))
    {
      Error::SetStringFmt(error, "Unknown System 573 disc selection '{}' (expected 'auto', 'runtime' or 'install').",
                          disc_setting);
      return false;
    }

    // The connector takes one cassette. Playing uses the game's own; installing from CD needs the install one.
    m_inserted_cassette = KonamiSystem573::InsertedCassette::Game;
    m_startup_device = KonamiSystem573::StartupDevice::Flash;
    if (automatic)
    {
      if (pending == KonamiSystem573::PendingInstall::ConversionCheck)
      {
        if (has_install_cassette)
          m_inserted_cassette = KonamiSystem573::InsertedCassette::Install;
      }
      else if (pending != KonamiSystem573::PendingInstall::None)
      {
        m_startup_device = KonamiSystem573::StartupDevice::CDROM;
        if (has_install_cassette && pending != KonamiSystem573::PendingInstall::Kit &&
            pending != KonamiSystem573::PendingInstall::Conversion)
        {
          m_inserted_cassette = KonamiSystem573::InsertedCassette::Install;
        }
      }
    }
    else
    {
      const std::string cassette_setting = Host::GetBaseStringSettingValue("ArcadeSystem573", "Cassette", "game");
      if (StringUtil::EqualNoCase(cassette_setting, "install"))
      {
        if (!has_install_cassette)
        {
          Error::SetStringFmt(error, "System 573 set '{}' has no install cassette.", context.canonical_game_id);
          return false;
        }
        m_inserted_cassette = KonamiSystem573::InsertedCassette::Install;
      }
      else if (!StringUtil::EqualNoCase(cassette_setting, "game"))
      {
        Error::SetStringFmt(error, "Unknown System 573 cassette selection '{}' (expected 'game' or 'install').",
                            cassette_setting);
        return false;
      }

      // DIP switch 4: a flash that fails its checksum asks for it to be set to the CD-ROM drive before reinstalling.
      const std::string startup_setting =
        Host::GetBaseStringSettingValue("ArcadeSystem573", "StartupDevice", "flash");
      if (StringUtil::EqualNoCase(startup_setting, "cdrom"))
      {
        m_startup_device = KonamiSystem573::StartupDevice::CDROM;
      }
      else if (!StringUtil::EqualNoCase(startup_setting, "flash"))
      {
        Error::SetStringFmt(error, "Unknown System 573 startup device '{}' (expected 'flash' or 'cdrom').",
                            startup_setting);
        return false;
      }
    }

    m_media.reset();
    const Database::MediaDefinition* const disc_media =
      Database::GetMediaByRole(*context.game_definition, disc_role);

    if (disc_media)
    {
      if (disc_media->type != Database::MediaType::CHDCDROM)
      {
        Error::SetStringFmt(error, "System 573 {} media '{}' is not a CHD CD-ROM.", disc_role,
                            disc_media->name);
        return false;
      }

      const std::string media_path =
        Database::GetCompanionMediaPath(context.archive_path, *context.game_definition, *disc_media);

      if (!FileSystem::FileExists(media_path.c_str()))
      {
        if (disc_media->required)
        {
          Error::SetStringFmt(error, "System 573 {} CD for '{}' was not found:\n{}", disc_role,
                              context.canonical_game_id, media_path);
          return false;
        }
      }
      else
      {
        std::unique_ptr<CDImage> media = CDImage::Open(media_path.c_str(), false, error);
        if (!media)
          return false;

        if (!disc_media->sha1.empty())
        {
          std::array<u8, SHA1Digest::DIGEST_SIZE> digest{};
          if (!CDImage::GetCHDImageSHA1(media_path.c_str(), &digest, error))
            return false;

          const std::string digest_string = SHA1Digest::DigestToString(digest);
          if (!StringUtil::EqualNoCase(digest_string, disc_media->sha1) &&
              !AcceptModifiedGameFile(*context.game_definition, media_path, disc_media->sha1, digest_string))
          {
            Error::SetStringFmt(error, "System 573 {} CD '{}' SHA-1 mismatch.\nGot: {}\nExpected: {}",
                                disc_role, media_path, digest_string, disc_media->sha1);
            return false;
          }
        }

        m_media = std::move(media);
        VERBOSE_LOG("KonamiSystem573.Content {}_cd canonical_set='{}' path='{}' sha1='{}'", disc_role,
                    context.canonical_game_id, media_path, disc_media->sha1);
      }
    }

    return true;
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override { GPU::SetCXD8561QMode(true); }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || !m_h8_response.has_value() || !m_storage.has_value() || !m_peripherals.has_value())
    {
      Error::SetStringView(error, "Invalid Konami System 573 boot content.");
      return false;
    }

    if (!KonamiSystem573::Initialize(*m_bios, *m_h8_response, std::move(*m_storage), std::move(*m_peripherals),
                                     std::move(m_media), GetContextPersistenceDirectory(context), m_inserted_cassette,
                                     m_startup_device, error))
    {
      if (error && error->GetDescription().empty())
        Error::SetStringView(error, "Failed to initialize the Konami System 573 base runtime.");
      return false;
    }

    // Installing runs from the CD-ROM or with the install cassette, and writes the flash a state is matched against.
    KonamiSystem573::SetInstallSession(m_startup_device == KonamiSystem573::StartupDevice::CDROM ||
                                       m_inserted_cassette == KonamiSystem573::InsertedCassette::Install);

    VERBOSE_LOG("KonamiSystem573.Loader dispatch_ready canonical_set='{}' profile='{}' bios_variant='{}'",
                context.canonical_game_id, context.game_definition->hardware_profile, m_bios_variant);
    return true;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  // Version 73 is also the System 12 settings DAC format, without the per-block MDEC state that intermediate rhythm
  // development builds wrote in their System 573 version 73 states, so the two cannot be told apart.
  u32 GetOldestLoadableSaveStateVersion() const override { return 74; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    KonamiSystem573::GetNVRAMComponents(components);
  }

  std::string GetRemovableMediaName(std::string_view nvram_id) const override
  {
    return KonamiSystem573::GetMemoryCardName(nvram_id);
  }

  bool CanSaveState(Error* error) const override { return KonamiSystem573::CanSaveState(error); }

  bool CanLoadState(Error* error) const override { return KonamiSystem573::CanLoadState(error); }

  bool IsSaveReadinessPending(std::string* message) const override
  {
    return KonamiSystem573::IsSaveReadinessPending(message);
  }

  size_t GetExtraStateSize() const override { return KonamiSystem573::GetExtraStateSize(); }

  bool DoState(StateWrapper& sw) override { return KonamiSystem573::DoState(sw); }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

private:
  std::string m_bios_variant;
  std::optional<BIOS::Image> m_bios;
  std::optional<KonamiSystem573::H8Response> m_h8_response;
  std::optional<KonamiSystem573::LoadedStorage> m_storage;
  std::optional<KonamiSystem573::SetPeripherals> m_peripherals;
  KonamiSystem573::InsertedCassette m_inserted_cassette = KonamiSystem573::InsertedCassette::Game;
  KonamiSystem573::StartupDevice m_startup_device = KonamiSystem573::StartupDevice::Flash;
  std::unique_ptr<CDImage> m_media;
};

class NamcoSystem11Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition)
    {
      Error::SetStringView(error, "Missing Namco System 11 game definition.");
      return false;
    }

    // Tekken and the older Tekken 2 revisions use COH-100/CXD8538Q.
    // Later System 11 profiles use COH-110/CXD8561Q; both boards have 2 MiB VRAM.
    m_coh100 = (context.game_definition->hardware_profile == "tekken" ||
                context.game_definition->hardware_profile == "tekken2o");
    if (!context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Namco System 11 C76 firmware definition.");
      return false;
    }

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);

    m_content = NamcoSystem11::LoadSystem11Content(context.archive_path.c_str(), *context.game_definition,
                                                firmware_paths, *context.firmware_definition, error);
    return m_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    if (m_coh100)
    {
      // COH-100 uses the CXD8538Q/type-1 register layout with 2 MiB VRAM.
      GPU::SetGQMode(true);
    }
    else
    {
      // COH-110 uses the CXD8561Q/type-2 register layout with 2 MiB VRAM.
      GPU::SetCXD8561QMode(true);
    }
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_content.has_value())
    {
      Error::SetStringView(error, "Invalid Namco System 11 boot content.");
      return false;
    }

    if (!NamcoSystem11::Initialize(std::move(*m_content), error))
      return false;

    VERBOSE_LOG("NamcoSystem11.Loader dispatch_ready canonical_set='{}' profile='{}'", context.canonical_game_id,
             context.game_definition->hardware_profile);
    return true;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    NamcoSystem11::GetNVRAMComponents(components);
  }

  bool DoState(StateWrapper& sw) override { return NamcoSystem11::DoState(sw); }

private:
  bool m_coh100 = false;
  std::optional<NamcoSystem11::LoadedContent> m_content;
};

class NamcoSystem12Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition)
    {
      Error::SetStringView(error, "Missing Namco System 12 game definition.");
      return false;
    }

    const std::string& profile = context.game_definition->hardware_profile;
        m_content = NamcoSystem12::LoadSystem12Content(context.archive_path.c_str(), *context.game_definition, error);
    if (!m_content.has_value())
      return false;

    m_coh716 = (m_content->machine_config == "coh716" || profile == "coh716");
    return true;
  }

  std::optional<u32> GetRAMSizeOverride() const override
  {
    return m_coh716 ? Bus::RAM_16MB_SIZE : Bus::RAM_4MB_SIZE;
  }

  void PrepareSharedHardware() const override
  {
    // COH-700/CXD8654Q and COH-716/CXD8561CQ use the shared arcade type-2 GPU path.
    GPU::SetCXD8561QMode(true);
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_content.has_value())
    {
      Error::SetStringView(error, "Invalid Namco System 12 boot content.");
      return false;
    }

    if (!NamcoSystem12::Initialize(std::move(*m_content), error))
      return false;

    VERBOSE_LOG("NamcoSystem12.Loader dispatch_ready canonical_set='{}' profile='{}'",
                context.canonical_game_id, context.game_definition->hardware_profile);
    return true;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    NamcoSystem12::GetNVRAMComponents(components);
  }

  bool CanSaveState(Error* error) const override { return NamcoSystem12::CanSaveState(error); }
  bool CanLoadState(Error* error) const override { return NamcoSystem12::CanLoadState(error); }
  bool IsSaveReadinessPending(std::string* message) const override
  {
    return NamcoSystem12::IsSaveReadinessPending(message);
  }

  void AppendStateIdentity(std::string* record) const override { NamcoSystem12::AppendStateIdentity(record); }

  bool DoState(StateWrapper& sw) override { return NamcoSystem12::DoState(sw); }

private:
  bool m_coh716 = false;
  std::optional<NamcoSystem12::LoadedContent> m_content;
};

class CapcomZN1Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition || !context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Capcom ZN-1 game or firmware definition.");
      return false;
    }

    // Capcom ZN-1 spans two board populations: COH-1000C has 1 MiB VRAM,
    // while COH-1002C has the second 1 MiB VRAM populated.
    const bool supported_coh1000c =
      context.canonical_game_id == "ts2" || context.canonical_game_id == "ts2u" ||
      context.canonical_game_id == "ts2ua" || context.canonical_game_id == "ts2j" ||
      context.canonical_game_id == "ts2ja" || context.canonical_game_id == "starglad" ||
      context.canonical_game_id == "stargladj" || context.canonical_game_id == "glpracr" ||
      context.canonical_game_id == "glpracrj";
    const bool supported_coh1002c =
      context.canonical_game_id == "sfex" || context.canonical_game_id == "sfexu" ||
      context.canonical_game_id == "sfexa" || context.canonical_game_id == "sfexj" ||
      context.canonical_game_id == "sfexp" || context.canonical_game_id == "sfexpu1" ||
      context.canonical_game_id == "sfexpj" || context.canonical_game_id == "sfexpj1" ||
      context.canonical_game_id == "sfex01" || context.canonical_game_id == "sfexp01";

    const bool profile_matches =
      (supported_coh1000c && context.game_definition->hardware_profile == "coh1000c") ||
      (supported_coh1002c && context.game_definition->hardware_profile == "coh1002c");
    if (!profile_matches)
    {
      Error::SetStringFmt(
        error,
        "Capcom ZN-1 supports TS2/Star Gladiator/Gallop Racer on COH-1000C and "
        "Street Fighter EX/EX Plus on COH-1002C; requested '{}' with profile '{}'.",
        context.canonical_game_id, context.game_definition->hardware_profile);
      return false;
    }

    m_use_2mb_vram = supported_coh1002c;

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);

    m_bios = SonyZN::LoadFirmwareBIOS(firmware_paths, *context.firmware_definition,
                                      Database::GetGameBIOSVariant(*context.game_definition), error);
    if (!m_bios.has_value())
      return false;

    m_content = SonyZN::LoadCapcomZNContent(context.archive_path.c_str(), *context.game_definition,
                                            firmware_paths, *context.firmware_definition, error);
    return m_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    // Both boards use CXD8561Q/type-2 GPU behavior. COH-1002C populates the
    // second 1 MiB VRAM device; COH-1000C leaves it unpopulated.
    GPU::SetCXD8561QMode(m_use_2mb_vram);
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || !m_content.has_value())
    {
      Error::SetStringView(error, "Invalid Capcom ZN-1 boot content.");
      return false;
    }

    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (!SonyZN::InitializeCapcomZN(*m_bios, std::move(*m_content), persistence_directory, error))
      return false;

    VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}'", context.canonical_game_id,
             context.game_definition->hardware_profile);
    return true;
  }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    SonyZN::GetNVRAMComponents(components);
  }

  bool DoState(StateWrapper& sw) override { return SonyZN::DoState(sw); }

private:
  bool m_use_2mb_vram = false;
  std::optional<BIOS::Image> m_bios;
  std::optional<SonyZN::CapcomZNContent> m_content;
};

class CapcomZN2Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition || !context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Capcom ZN-2 game or firmware definition.");
      return false;
    }

    if (context.game_definition->hardware_profile != "coh3002c")
    {
      Error::SetStringFmt(error, "Capcom ZN-2 handler requires COH-3002C; requested '{}' with profile '{}'.",
                          context.canonical_game_id, context.game_definition->hardware_profile);
      return false;
    }

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);

    m_bios = SonyZN::LoadFirmwareBIOS(firmware_paths, *context.firmware_definition, "", error);
    if (!m_bios.has_value())
      return false;

    m_content = SonyZN::LoadCapcomZNContent(context.archive_path.c_str(), *context.game_definition,
                                           firmware_paths, *context.firmware_definition, error);
    return m_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    // COH-3002C uses the ZN-2 CXD8654Q-class GPU with the full 2 MiB VRAM population.
    // ArcadeDuck's existing CXD8561Q/type-2 mode supplies the required 2 MiB PSX GPU-visible aperture.
    GPU::SetCXD8561QMode(true);
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || !m_content.has_value() || !m_content->is_zn2)
    {
      Error::SetStringView(error, "Invalid Capcom ZN-2 boot content.");
      return false;
    }

    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (!SonyZN::InitializeCapcomZN(*m_bios, std::move(*m_content), persistence_directory, error))
      return false;

    VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}' family='capcom_zn2'",
                context.canonical_game_id, context.game_definition->hardware_profile);
    return true;
  }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    SonyZN::GetNVRAMComponents(components);
  }

  bool DoState(StateWrapper& sw) override { return SonyZN::DoState(sw); }

private:
  std::optional<BIOS::Image> m_bios;
  std::optional<SonyZN::CapcomZNContent> m_content;
};

class TaitoGNetHandler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition || !context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Taito G-Net game or firmware definition.");
      return false;
    }

    const bool use_zn1_motherboard = (context.game_definition->hardware_profile == "coh1002t");
    if (!use_zn1_motherboard && context.game_definition->hardware_profile != "coh3002t" &&
        context.game_definition->hardware_profile != "coh3002t_comm")
    {
      Error::SetStringFmt(error, "Taito G-Net handler does not support '{}' with profile '{}'.",
                          context.canonical_game_id, context.game_definition->hardware_profile);
      return false;
    }

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);

    m_bios = SonyZN::LoadFirmwareBIOS(firmware_paths, *context.firmware_definition, "", error);
    if (!m_bios.has_value())
      return false;

    m_content = SonyZN::LoadTaitoGNetContent(context.archive_path.c_str(), *context.game_definition,
                                             firmware_paths, *context.firmware_definition, error);
    return m_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    // COH-1002T is ZN-1 class and COH-3002T is ZN-2 class, but both populate
    // the full 2 MiB VRAM aperture. ArcadeDuck uses the shared type-2 GPU path
    // for both while SonyZN keeps their motherboard-generation behavior distinct.
    GPU::SetCXD8561QMode(true);
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || !m_content.has_value())
    {
      Error::SetStringView(error, "Invalid Taito G-Net boot content.");
      return false;
    }

    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (!SonyZN::InitializeTaitoGNet(*m_bios, std::move(*m_content), persistence_directory, error))
      return false;

    VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}' family='taito_gnet'",
                context.canonical_game_id, context.game_definition->hardware_profile);
    return true;
  }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

  // The communication board (coh3002t_comm) is refused at save and load time while System Link attaches it.
  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    SonyZN::GetNVRAMComponents(components);
  }

  bool CanSaveState(Error* error) const override { return SonyZN::CanSaveState(error); }
  bool CanLoadState(Error* error) const override { return SonyZN::CanLoadState(error); }

  bool DoState(StateWrapper& sw) override { return SonyZN::DoState(sw); }

private:
  std::optional<BIOS::Image> m_bios;
  std::optional<SonyZN::TaitoGNetContent> m_content;
};
class VideoSystemZN1Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition || !context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Video System ZN-1 game or firmware definition.");
      return false;
    }

    const bool supported = context.canonical_game_id == "aerofgts" || context.canonical_game_id == "aerofgtst" ||
                           context.canonical_game_id == "sncwgltd";
    if (!supported || context.game_definition->hardware_profile != "coh1002v")
    {
      Error::SetStringFmt(error, "Unsupported Video System ZN-1 set '{}' with profile '{}'.",
                          context.canonical_game_id, context.game_definition->hardware_profile);
      return false;
    }

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);

    m_bios = SonyZN::LoadFirmwareBIOS(firmware_paths, *context.firmware_definition, "", error);
    if (!m_bios.has_value())
      return false;

    m_content = SonyZN::LoadVideoSystemZN1Content(context.archive_path.c_str(), *context.game_definition,
                                                  firmware_paths, *context.firmware_definition, error);
    return m_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    // COH-1002V uses the CXD8561Q/type-2 GPU with both 1 MiB VRAM devices populated.
    GPU::SetCXD8561QMode(true);
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || !m_content.has_value())
    {
      Error::SetStringView(error, "Invalid Video System ZN-1 boot content.");
      return false;
    }

    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (!SonyZN::InitializeVideoSystemZN1(*m_bios, std::move(*m_content), persistence_directory, error))
      return false;

    VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}' family='video_system_zn1'",
             context.canonical_game_id, context.game_definition->hardware_profile);
    return true;
  }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    SonyZN::GetNVRAMComponents(components);
  }

  bool DoState(StateWrapper& sw) override { return SonyZN::DoState(sw); }

private:
  std::optional<BIOS::Image> m_bios;
  std::optional<SonyZN::VideoSystemZN1Content> m_content;
};

class AtlusZN1Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition || !context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Atlus ZN-1 game or firmware definition.");
      return false;
    }

    if (context.canonical_game_id != "hvnsgate" || context.game_definition->hardware_profile != "coh1001l")
    {
      Error::SetStringFmt(error, "Unsupported Atlus ZN-1 set '{}' with profile '{}'.",
                          context.canonical_game_id, context.game_definition->hardware_profile);
      return false;
    }

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);

    m_bios = SonyZN::LoadFirmwareBIOS(firmware_paths, *context.firmware_definition, "", error);
    if (!m_bios.has_value())
      return false;

    m_content = SonyZN::LoadAtlusZN1Content(context.archive_path.c_str(), *context.game_definition,
                                           firmware_paths, *context.firmware_definition, error);
    return m_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    // COH-1001L uses the ZN-1 type-2 GPU path with both 1 MiB VRAM devices populated.
    GPU::SetCXD8561QMode(true);
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || !m_content.has_value())
    {
      Error::SetStringView(error, "Invalid Atlus ZN-1 boot content.");
      return false;
    }

    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (!SonyZN::InitializeAtlusZN1(*m_bios, std::move(*m_content), persistence_directory, error))
      return false;

    VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}' family='atlus_zn1'",
             context.canonical_game_id, context.game_definition->hardware_profile);
    return true;
  }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    SonyZN::GetNVRAMComponents(components);
  }

  bool DoState(StateWrapper& sw) override { return SonyZN::DoState(sw); }

private:
  std::optional<BIOS::Image> m_bios;
  std::optional<SonyZN::AtlusZN1Content> m_content;
};

class EightingRaizingZN1Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition || !context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Eighting/Raizing ZN-1 game or firmware definition.");
      return false;
    }

    m_use_bam2 = false;
    m_content.reset();
    m_bam2_content.reset();

    const bool bam2_hdd =
      context.canonical_game_id == "bam2" && context.game_definition->hardware_profile == "bam2hdd";
    const bool bam2_cdrom =
      context.canonical_game_id == "bam2a" && context.game_definition->hardware_profile == "bam2cdrom";
    m_use_bam2 = bam2_hdd || bam2_cdrom;

    const bool supported_eighting = context.canonical_game_id == "beastrzr" ||
                                    context.canonical_game_id == "beastrzra" ||
                                    context.canonical_game_id == "bldyroar" ||
                                    context.canonical_game_id == "bldyror2" ||
                                    context.canonical_game_id == "bldyror2u" ||
                                    context.canonical_game_id == "bldyror2a" ||
                                    context.canonical_game_id == "bldyror2j";
    if (!m_use_bam2 && (!supported_eighting || context.game_definition->hardware_profile != "coh1002e"))
    {
      Error::SetStringFmt(error, "Eighting/Raizing ZN-1 does not support '{}' with profile '{}'.",
                          context.canonical_game_id, context.game_definition->hardware_profile);
      return false;
    }

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);

    m_bios = SonyZN::LoadFirmwareBIOS(firmware_paths, *context.firmware_definition, "", error);
    if (!m_bios.has_value())
      return false;

    if (m_use_bam2)
    {
      m_bam2_content = SonyZN::LoadBustAMove2ZN1Content(
        context.archive_path.c_str(), *context.game_definition, firmware_paths,
        *context.firmware_definition, error);
      return m_bam2_content.has_value();
    }

    m_content = SonyZN::LoadEightingRaizingZN1Content(context.archive_path.c_str(), *context.game_definition,
                                                      firmware_paths, *context.firmware_definition,
                                                      error);
    return m_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    // COH-1002E uses the CXD8561Q/type-2 GPU with both 1 MiB VRAM devices populated.
    GPU::SetCXD8561QMode(true);
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || (m_use_bam2 ? !m_bam2_content.has_value() : !m_content.has_value()))
    {
      Error::SetStringView(error, "Invalid Eighting/Raizing ZN-1 boot content.");
      return false;
    }

    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (m_use_bam2)
    {
      if (!SonyZN::InitializeBustAMove2ZN1(*m_bios, std::move(*m_bam2_content), persistence_directory, error))
        return false;

      VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}' family='eighting_raizing_zn1/bam2'",
               context.canonical_game_id, context.game_definition->hardware_profile);
      return true;
    }

    if (!SonyZN::InitializeEightingRaizingZN1(*m_bios, std::move(*m_content), persistence_directory, error))
      return false;

    VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}' family='eighting_raizing_zn1'",
             context.canonical_game_id, context.game_definition->hardware_profile);
    return true;
  }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override
  {
    return game.hardware_profile == "coh1002e" || game.hardware_profile == "bam2hdd" ||
           game.hardware_profile == "bam2cdrom";
  }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    SonyZN::GetNVRAMComponents(components);
  }

  bool DoState(StateWrapper& sw) override { return SonyZN::DoState(sw); }

private:
  std::optional<BIOS::Image> m_bios;
  std::optional<SonyZN::EightingRaizingZN1Content> m_content;
  std::optional<SonyZN::BustAMove2ZN1Content> m_bam2_content;
  bool m_use_bam2 = false;
};

class TimeWarnerZN1Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition || !context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Time Warner ZN-1 game or firmware definition.");
      return false;
    }

    if (context.canonical_game_id != "primrag2" || context.game_definition->hardware_profile != "coh1000w")
    {
      Error::SetStringFmt(error, "Unsupported Time Warner ZN-1 set '{}' with profile '{}'.",
                          context.canonical_game_id, context.game_definition->hardware_profile);
      return false;
    }

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);

    m_bios = SonyZN::LoadFirmwareBIOS(firmware_paths, *context.firmware_definition, "", error);
    if (!m_bios.has_value())
      return false;

    m_content = SonyZN::LoadTimeWarnerZN1Content(context.archive_path.c_str(), *context.game_definition,
                                                firmware_paths, *context.firmware_definition, error);
    return m_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_8MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    // COH-1000W uses the CXD8561Q/type-2 GPU with 2 MiB VRAM populated.
    GPU::SetCXD8561QMode(true);
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || !m_content.has_value())
    {
      Error::SetStringView(error, "Invalid Time Warner ZN-1 boot content.");
      return false;
    }

    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (!SonyZN::InitializeTimeWarnerZN1(*m_bios, std::move(*m_content), persistence_directory, error))
      return false;

    VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}' family='time_warner_zn1'",
             context.canonical_game_id, context.game_definition->hardware_profile);
    return true;
  }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    SonyZN::GetNVRAMComponents(components);
  }

  bool DoState(StateWrapper& sw) override { return SonyZN::DoState(sw); }

private:
  std::optional<BIOS::Image> m_bios;
  std::optional<SonyZN::TimeWarnerZN1Content> m_content;
};

class AcclaimZN1Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition || !context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Acclaim ZN-1 game or firmware definition.");
      return false;
    }

    const bool supported =
      context.canonical_game_id == "nbajamex" || context.canonical_game_id == "nbajamexa" ||
      context.canonical_game_id == "jdredd" || context.canonical_game_id == "jdreddb";
    const bool profile_matches =
      (context.game_definition->hardware_profile == "nbajamex" &&
       (context.canonical_game_id == "nbajamex" || context.canonical_game_id == "nbajamexa")) ||
      (context.game_definition->hardware_profile == "jdredd" &&
       (context.canonical_game_id == "jdredd" || context.canonical_game_id == "jdreddb"));
    if (!supported || !profile_matches)
    {
      Error::SetStringFmt(error, "Unsupported Acclaim ZN-1 set '{}' with profile '{}'.",
                          context.canonical_game_id, context.game_definition->hardware_profile);
      return false;
    }

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);

    m_bios = SonyZN::LoadFirmwareBIOS(firmware_paths, *context.firmware_definition, "", error);
    if (!m_bios.has_value())
      return false;

    m_content = SonyZN::LoadAcclaimZN1Content(context.archive_path.c_str(), *context.game_definition,
                                             firmware_paths, *context.firmware_definition, error);
    return m_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    // COH-1000A uses the CXD8561Q/type-2 GPU with both 1 MiB VRAM devices populated.
    GPU::SetCXD8561QMode(true);
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() || !m_content.has_value())
    {
      Error::SetStringView(error, "Invalid Acclaim ZN-1 boot content.");
      return false;
    }

    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (!SonyZN::InitializeAcclaimZN1(*m_bios, std::move(*m_content), persistence_directory, error))
      return false;

    VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}' family='acclaim_zn1'",
             context.canonical_game_id, context.game_definition->hardware_profile);
    return true;
  }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    SonyZN::GetNVRAMComponents(components);
  }

  bool DoState(StateWrapper& sw) override { return SonyZN::DoState(sw); }

private:
  std::optional<BIOS::Image> m_bios;
  std::optional<SonyZN::AcclaimZN1Content> m_content;
};

class TecmoTPSHandler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition || !context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Tecmo TPS game or firmware definition.");
      return false;
    }

    // Ordinary COH-1002M uses the base board path. CBAJ adds its separate Z80/YMZ/FIFO sound board.
    // Brave Blade is the documented hybrid: COH-1002M/MG01 motherboard BIOS and security with the
    // Eighting/Raizing PS9805 game/sound board and Raizing bank select.
    m_use_eighting_hybrid = false;
    m_content.reset();
    m_rom_identity.clear();
    m_eighting_content.reset();

    const bool ordinary_supported =
      context.canonical_game_id == "glpracr2" || context.canonical_game_id == "glpracr2j" ||
      context.canonical_game_id == "doapp" || context.canonical_game_id == "doappk" ||
      context.canonical_game_id == "doapp01" || context.canonical_game_id == "doapp02" ||
      context.canonical_game_id == "shngmtkb" || context.canonical_game_id == "tondemo" ||
      context.canonical_game_id == "glpracr3" || context.canonical_game_id == "glpracr3j" ||
      context.canonical_game_id == "flamegun" || context.canonical_game_id == "flamegunj" ||
      context.canonical_game_id == "lpadv" || context.canonical_game_id == "tblkkuzu" ||
      context.canonical_game_id == "1on1gov" || context.canonical_game_id == "twcupmil" ||
      context.canonical_game_id == "mfjump";
    const bool cbaj_supported =
      context.canonical_game_id == "cbaj" || context.canonical_game_id == "cbajbl";
    const bool brave_blade_supported =
      context.canonical_game_id == "brvblade" || context.canonical_game_id == "brvbladeu" ||
      context.canonical_game_id == "brvbladea" || context.canonical_game_id == "brvbladej";
    const bool link_supported = context.canonical_game_id == "glpracr2l";
    const bool profile_matches =
      (ordinary_supported && context.game_definition->hardware_profile == "coh1002m") ||
      (cbaj_supported && context.game_definition->hardware_profile == "cbaj") ||
      (brave_blade_supported && context.game_definition->hardware_profile == "coh1002e") ||
      (link_supported && context.game_definition->hardware_profile == "coh1002ml");
    if (!profile_matches)
    {
      Error::SetStringFmt(error,
                          "Tecmo TPS handler does not yet support '{}' with profile '{}'.",
                          context.canonical_game_id, context.game_definition->hardware_profile);
      return false;
    }

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);

    m_bios = SonyZN::LoadFirmwareBIOS(firmware_paths, *context.firmware_definition, "", error);
    if (!m_bios.has_value())
      return false;

    if (brave_blade_supported)
    {
      m_use_eighting_hybrid = true;
      m_eighting_content = SonyZN::LoadEightingRaizingZN1Content(
        context.archive_path.c_str(), *context.game_definition, firmware_paths,
        *context.firmware_definition, error);
      return m_eighting_content.has_value();
    }

    m_content = SonyZN::LoadTecmoTPSContent(context.archive_path.c_str(), *context.game_definition,
                                            firmware_paths, *context.firmware_definition, error);
    if (!m_content.has_value())
      return false;

    m_rom_identity = std::move(m_content->rom_identity);
    return true;
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    // COH-1002M uses the CXD8561Q/type-2 GPU with both 1 MiB VRAM devices populated.
    GPU::SetCXD8561QMode(true);
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value() ||
        (m_use_eighting_hybrid ? !m_eighting_content.has_value() : !m_content.has_value()))
    {
      Error::SetStringView(error, "Invalid Tecmo TPS boot content.");
      return false;
    }

    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (m_use_eighting_hybrid)
    {
      if (!SonyZN::InitializeEightingRaizingZN1(*m_bios, std::move(*m_eighting_content), persistence_directory, error))
        return false;

      VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}' family='tecmo_tps/brave_blade_hybrid'",
               context.canonical_game_id, context.game_definition->hardware_profile);
      return true;
    }

    if (!SonyZN::InitializeTecmoTPS(*m_bios, std::move(*m_content), persistence_directory, error))
      return false;

    VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}' family='tecmo_tps'",
             context.canonical_game_id, context.game_definition->hardware_profile);
    return true;
  }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

  // The GR2 link board (coh1002ml) is refused at save and load time while System Link attaches it.
  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void AppendStateIdentity(std::string* record) const override { record->append(m_rom_identity); }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    SonyZN::GetNVRAMComponents(components);
  }

  bool CanSaveState(Error* error) const override { return SonyZN::CanSaveState(error); }
  bool CanLoadState(Error* error) const override { return SonyZN::CanLoadState(error); }

  bool DoState(StateWrapper& sw) override { return SonyZN::DoState(sw); }

private:
  std::optional<BIOS::Image> m_bios;
  std::optional<SonyZN::TecmoTPSContent> m_content;
  std::string m_rom_identity;
  std::optional<SonyZN::EightingRaizingZN1Content> m_eighting_content;
  bool m_use_eighting_hybrid = false;
};

class TaitoFX1Handler final : public MachineHandler
{
public:
  VideoTimingStandard GetVideoTiming() const override { return VideoTimingStandard::NTSCDerived; }

  bool Preflight(const BootContext& context, Error* error) override
  {
    if (!context.game_definition || !context.firmware_definition)
    {
      Error::SetStringView(error, "Missing Taito FX-1 game or firmware definition.");
      return false;
    }

    const bool supported_taito_fx1a_family =
      context.canonical_game_id == "psyforce" || context.canonical_game_id == "psyforcej" ||
      context.canonical_game_id == "psyforcex" || context.canonical_game_id == "sfchamp" ||
      context.canonical_game_id == "sfchampo" || context.canonical_game_id == "sfchampu" ||
      context.canonical_game_id == "sfchampj" || context.canonical_game_id == "mgcldate" ||
      context.canonical_game_id == "mgcldtex";

    const bool supported_raystorm_family =
      context.canonical_game_id == "raystorm" || context.canonical_game_id == "raystormo" ||
      context.canonical_game_id == "raystormu" || context.canonical_game_id == "raystormj";

    const bool supported_ftimpact_family =
      context.canonical_game_id == "ftimpact" || context.canonical_game_id == "ftimpactu" ||
      context.canonical_game_id == "ftimpactj" || context.canonical_game_id == "ftimpcta";

    const bool supported_gdarius_family =
      context.canonical_game_id == "gdarius" || context.canonical_game_id == "gdariusu" ||
      context.canonical_game_id == "gdariusj" || context.canonical_game_id == "gdarius2";

    if (supported_taito_fx1a_family && context.game_definition->hardware_profile == "coh1000ta")
    {
      m_family = Family::FX1A;
      m_use_2mb_vram = false;
    }
    else if ((supported_raystorm_family || supported_ftimpact_family) &&
             context.game_definition->hardware_profile == "coh1000tb")
    {
      m_family = Family::FX1B;
      m_use_2mb_vram = false;
    }
    else if (supported_gdarius_family && context.game_definition->hardware_profile == "coh1002tb")
    {
      m_family = Family::FX1B;
      m_use_2mb_vram = true;
    }
    else
    {
      Error::SetStringFmt(
        error,
        "Taito FX-1 support covers the FX-1A families on COH-1000TA; RayStorm and Fighters' Impact "
        "families on COH-1000TB; and G-Darius on COH-1002TB; requested '{}' with profile '{}'.",
        context.canonical_game_id, context.game_definition->hardware_profile);
      return false;
    }

    const std::vector<std::string> firmware_paths = GetFirmwareArchiveSearchPaths(
      context.archive_path, *context.game_definition, EmuFolders::Bios, context.firmware_definition->archive_name);

    m_bios = SonyZN::LoadFirmwareBIOS(firmware_paths, *context.firmware_definition, "", error);
    if (!m_bios.has_value())
      return false;

    if (m_family == Family::FX1A)
    {
      m_fx1a_content = SonyZN::LoadTaitoFX1AContent(context.archive_path.c_str(), *context.game_definition,
                                                   firmware_paths, *context.firmware_definition, error);
      return m_fx1a_content.has_value();
    }

    m_fx1b_content = SonyZN::LoadTaitoFX1BContent(context.archive_path.c_str(), *context.game_definition,
                                                 firmware_paths, *context.firmware_definition, error);
    return m_fx1b_content.has_value();
  }

  std::optional<u32> GetRAMSizeOverride() const override { return Bus::RAM_4MB_SIZE; }

  void PrepareSharedHardware() const override
  {
    // COH-1000TA/COH-1000TB use 1 MiB VRAM. G-Darius uses COH-1002TB
    // with the second 1 MiB VRAM device populated.
    GPU::SetCXD8561QMode(m_use_2mb_vram);
  }

  bool Initialize(const BootContext& context, Error* error) override
  {
    if (!m_bios.has_value())
    {
      Error::SetStringView(error, "Invalid Taito FX-1 boot content.");
      return false;
    }

    const std::string persistence_directory = GetContextPersistenceDirectory(context);
    if (m_family == Family::FX1A)
    {
      if (!m_fx1a_content.has_value())
      {
        Error::SetStringView(error, "Invalid Taito FX-1A boot content.");
        return false;
      }

      if (!SonyZN::InitializeTaitoFX1A(*m_bios, std::move(*m_fx1a_content), persistence_directory, error))
        return false;
    }
    else if (m_family == Family::FX1B)
    {
      if (!m_fx1b_content.has_value())
      {
        Error::SetStringView(error, "Invalid Taito FX-1B boot content.");
        return false;
      }

      if (!SonyZN::InitializeTaitoFX1B(*m_bios, std::move(*m_fx1b_content), persistence_directory, error))
        return false;
    }
    else
    {
      Error::SetStringView(error, "Taito FX-1 handler has no selected hardware family.");
      return false;
    }

    VERBOSE_LOG("SonyZN.Loader dispatch_ready canonical_set='{}' profile='{}' family='{}'",
             context.canonical_game_id, context.game_definition->hardware_profile,
             m_family == Family::FX1A ? "taito_fx1a" : "taito_fx1b");
    return true;
  }

  const BIOS::Image* GetBIOSImageForSystemIdentity() const override
  {
    return m_bios.has_value() ? &m_bios.value() : nullptr;
  }

  bool SupportsSaveStates(const Database::GameDefinition& game) const override { return true; }

  u32 GetStateVersion() const override { return 1; }

  void GetNVRAMComponents(std::vector<SaveState::NVRAMComponent>* components) const override
  {
    SonyZN::GetNVRAMComponents(components);
  }

  bool DoState(StateWrapper& sw) override { return SonyZN::DoState(sw); }

private:
  enum class Family : u8
  {
    None,
    FX1A,
    FX1B,
  };

  Family m_family = Family::None;
  bool m_use_2mb_vram = false;
  std::optional<BIOS::Image> m_bios;
  std::optional<SonyZN::TaitoFX1AContent> m_fx1a_content;
  std::optional<SonyZN::TaitoFX1BContent> m_fx1b_content;
};
} // namespace

BootContext BuildBootContext(std::string_view archive_path, const Database::GameDefinition& game,
                             const Database::SystemDefinition& system, std::string_view nvram_root)
{
  BootContext context;
  context.canonical_game_id = game.id;
  context.archive_path.assign(archive_path);
  context.game_definition = &game;
  context.system_definition = &system;
  context.system_id = game.system_id;
  context.machine_handler_id = system.machine_handler;
  context.bios_profile_id = system.bios_profile;
  context.firmware_definition = Database::ResolveFirmwareProfile(system);
  context.region = game.region;
  context.display = &game.display;
  context.nvram_root.assign(nvram_root);

  return context;
}

std::string GetPersistentStorageDirectory(std::string_view nvram_root, std::string_view canonical_game_id)
{
  return Path::Combine(nvram_root, canonical_game_id);
}

std::unique_ptr<MachineHandler> CreateMachineHandler(std::string_view id)
{
  if (id == "konami_gv")
    return std::make_unique<KonamiGVHandler>();
  if (id == "konami_gq")
    return std::make_unique<KonamiGQHandler>();
  if (id == "namco_system10")
    return std::make_unique<NamcoSystem10Handler>();
  if (id == "konami_twinkle")
    return std::make_unique<KonamiTwinkleHandler>();
  if (id == "konami_system573")
    return std::make_unique<KonamiSystem573Handler>();
  if (id == "namco_system11")
    return std::make_unique<NamcoSystem11Handler>();
  if (id == "namco_system12")
    return std::make_unique<NamcoSystem12Handler>();
  if (id == "capcom_zn1")
    return std::make_unique<CapcomZN1Handler>();
  if (id == "capcom_zn2")
    return std::make_unique<CapcomZN2Handler>();
  if (id == "taito_gnet")
    return std::make_unique<TaitoGNetHandler>();
  if (id == "video_system_zn1")
    return std::make_unique<VideoSystemZN1Handler>();
  if (id == "atlus_zn1")
    return std::make_unique<AtlusZN1Handler>();
  if (id == "eighting_raizing_zn1")
    return std::make_unique<EightingRaizingZN1Handler>();
  if (id == "acclaim_zn1")
    return std::make_unique<AcclaimZN1Handler>();
  if (id == "time_warner_zn1")
    return std::make_unique<TimeWarnerZN1Handler>();
  if (id == "tecmo_tps")
    return std::make_unique<TecmoTPSHandler>();
  if (id == "taito_fx1")
    return std::make_unique<TaitoFX1Handler>();

  return {};
}

bool MachineHandlerSupportsSaveStates(std::string_view id, const Database::GameDefinition& game)
{
  const std::unique_ptr<MachineHandler> handler = CreateMachineHandler(id);
  return handler && handler->SupportsSaveStates(game);
}

bool MachineHandlerSupportsSplitMergedSets(std::string_view id)
{
  // Every registered arcade handler is required to resolve logical game content from non-merged, split, and merged
  // archive layouts. Keep this tied to handler registration so new systems cannot silently omit clone launching.
  return CreateMachineHandler(id) != nullptr;
}

} // namespace Arcade
