// SPDX-FileCopyrightText: 2019-2024 Connor McLaughlin <stenzek@gmail.com>
// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only
//
// Modified for ArcadeDuck by StillJC, 2026.

#include "system.h"
#include "achievements.h"
#include "bios.h"
#include "bus.h"
#include "cdrom.h"
#include "cpu_code_cache.h"
#include "cpu_core.h"
#include "cpu_pgxp.h"
#include "dma.h"
#include "fullscreen_ui.h"
#include "game_database.h"
#include "game_list.h"
#include "gpu.h"
#include "gte.h"
#include "host.h"
#include "host_interface_progress_callback.h"
#include "imgui_overlays.h"
#include "interrupt_controller.h"
#include "core/arcade/arcade_control_registry.h"
#include "core/arcade/arcade_database.h"
#include "core/arcade/arcade_input.h"
#include "core/arcade/arcade_machine_handler.h"
#include "core/arcade/arcade_output.h"
#include "core/arcade/arcade_rom_loader.h"
#include "core/arcade/arcade_save_state.h"
#include "core/arcade/systems/konami/konami.h"
#include "core/arcade/systems/konami/system573/konami_system573.h"
#include "core/arcade/systems/namco/system10/namco_system10.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle.h"
#include "core/arcade/systems/namco/system11/namco_system11.h"
#include "core/arcade/systems/namco/system12/namco_system12.h"
#include "core/arcade/systems/sony/zn/sony_zn.h"
#include "legacy_pad_state.h"
#include "mame_cheat_package.h"
#include "mame_cheat_runtime.h"
#include "mdec.h"
#include "save_state_version.h"
#include "sio.h"
#include "spu.h"
#include "texture_replacements.h"
#include "timers.h"

#include "scmversion/arcadeduck_version.h"
#include "scmversion/scmversion.h"

#include "util/audio_stream.h"
#include "util/cd_image.h"
#include "util/gpu_device.h"
#include "util/imgui_manager.h"
#include "util/ini_settings_interface.h"
#include "util/input_manager.h"
#include "util/iso_reader.h"
#include "util/media_capture.h"
#include "util/platform_misc.h"
#include "util/postprocessing.h"
#include "util/sockets.h"
#include "util/state_wrapper.h"

#include "common/align.h"
#include "common/binary_reader_writer.h"
#include "common/dynamic_library.h"
#include "common/error.h"
#include "common/file_system.h"
#include "common/layered_settings_interface.h"
#include "common/log.h"
#include "common/path.h"
#include "common/string_util.h"
#include "common/threading.h"

#include "IconsEmoji.h"
#include "IconsFontAwesome5.h"

#include "cpuinfo.h"
#include "fmt/chrono.h"
#include "fmt/format.h"
#include "imgui.h"
#include "xxhash.h"

#include <algorithm>
#include <cstring>
#include <cctype>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <deque>
#include <fstream>
#include <limits>
#include <numeric>
#include <string_view>
#include <thread>
#include <vector>
#include <zlib.h>
#include <zstd.h>
#include <zstd_errors.h>

Log_SetChannel(System);

#ifdef _WIN32
#include "common/windows_headers.h"
#include <Objbase.h>
#include <mmsystem.h>
#include <objbase.h>
#endif

// CMake builds pass ENABLE_DISCORD_PRESENCE=0/1 from the build option.
#ifndef ENABLE_DISCORD_PRESENCE
#define ENABLE_DISCORD_PRESENCE 1
#endif
#define ENABLE_GDB_SERVER 1
#define ENABLE_SOCKET_MULTIPLEXER 1
#include "gdb_server.h"

// #define PROFILE_MEMORY_SAVE_STATES 1

SystemBootParameters::SystemBootParameters() = default;

SystemBootParameters::SystemBootParameters(const SystemBootParameters&) = default;

SystemBootParameters::SystemBootParameters(SystemBootParameters&& other) = default;

SystemBootParameters::SystemBootParameters(std::string filename_) : filename(std::move(filename_))
{
}

SystemBootParameters::~SystemBootParameters() = default;

namespace System {
/// Memory save states - only for internal use.
namespace {
struct SaveStateBuffer
{
  std::string serial;
  std::string title;
  std::string media_path;
  u32 media_subimage_index;
  u32 version;
  RGBA8Image screenshot;
  DynamicHeapArray<u8> state_data;
  size_t state_size;
  bool arcade = false;
  std::vector<u8> arcade_metadata;
};
struct MemorySaveState
{
  std::unique_ptr<GPUTexture> vram_texture;
  DynamicHeapArray<u8> state_data;
#ifdef PROFILE_MEMORY_SAVE_STATES
  size_t state_size;
#endif
};
} // namespace

static void CheckCacheLineSize();
static void LogStartupInformation();

static LayeredSettingsInterface GetControllerSettingsLayers(std::unique_lock<std::mutex>& lock);
static LayeredSettingsInterface GetHotkeySettingsLayer(std::unique_lock<std::mutex>& lock);

static std::string GetExecutableNameForImage(IsoReader& iso, bool strip_subdirectories);
static bool ReadExecutableFromImage(IsoReader& iso, std::string* out_executable_name,
                                    std::vector<u8>* out_executable_data);
static GameHash GetGameHashFromBuffer(std::string_view exe_name, std::span<const u8> exe_buffer,
                                      const IsoReader::ISOPrimaryVolumeDescriptor& iso_pvd, u32 track_1_length);

/// Checks for settings changes, std::move() the old settings away for comparing beforehand.
static void CheckForSettingsChanges(const Settings& old_settings);
static void WarnAboutUnsafeSettings();
static void LogUnsafeSettingsToConsole(const SmallStringBase& messages);

static bool Initialize(bool force_software_renderer, u32 ram_size, Error* error);
static bool LoadBIOS(Error* error);
static bool SetBootMode(BootMode new_boot_mode, Error* error);
static void InternalReset();
static void ClearRunningGame();
static void DestroySystem();
static void LoadMAMECheats();
static void ClearMAMECheats(bool execute_off_scripts);

static bool CreateGPU(GPURenderer renderer, bool is_switching, Error* error);
static bool RecreateGPU(GPURenderer renderer, bool force_recreate_device = false, bool update_display = true);

/// Updates the throttle period, call when target emulation speed changes.
static void UpdateThrottlePeriod();
static void ResetThrottler();

/// Throttles the system, i.e. sleeps until it's time to execute the next frame.
static void Throttle(Common::Timer::Value current_time);
static void UpdatePerformanceCounters();
static void StepArcadeInputFrame();
static void AccumulatePreFrameSleepTime();
static void UpdatePreFrameSleepTime();
static void UpdateDisplayVSync();
static void ResetPerformanceCounters();

static bool UpdateGameSettingsLayer();
static void UpdateRunningGame(const std::string_view path, CDImage* image, bool booting,
                              const Arcade::Database::GameDefinition* arcade_game_override = nullptr);
static bool CheckForSBIFile(CDImage* image, Error* error);

/// Returns the maximum size of a save state, considering the current configuration.
static size_t GetMaxSaveStateSize();

static std::string GetMediaPathFromSaveState(const char* path);
static bool SaveUndoLoadState();
static void UpdateMemorySaveStateSettings();
static bool LoadRewindState(u32 skip_saves = 0, bool consume_state = true);
static bool SaveMemoryState(MemorySaveState* mss);
static bool LoadMemoryState(const MemorySaveState& mss);
static bool LoadStateFromBuffer(const SaveStateBuffer& buffer, Error* error, bool update_display);
static bool LoadStateBufferFromFile(SaveStateBuffer* buffer, std::FILE* fp, Error* error, bool read_title,
                                    bool read_media_path, bool read_screenshot, bool read_data);
static bool ReadAndDecompressStateData(std::FILE* fp, std::span<u8> dst, u32 file_offset, u32 compressed_size,
                                       SAVE_STATE_HEADER::CompressionType method, Error* error);
static bool SaveStateToBuffer(SaveStateBuffer* buffer, Error* error, u32 screenshot_size = 256);
static bool CheckSaveStateSupport(Error* error);
static bool SaveStateBufferToFile(const SaveStateBuffer& buffer, std::FILE* fp, Error* error,
                                  SaveStateCompressionMode compression_mode);
static u32 CompressAndWriteStateData(std::FILE* fp, std::span<const u8> src, SaveStateCompressionMode method,
                                     u32* header_type, Error* error);
static bool DoState(StateWrapper& sw, GPUTexture** host_texture, bool update_display, bool is_memory_state);

static bool SupportsMemoryStates();
static bool DoArcadeState(StateWrapper& sw);
static std::string BuildArcadeIdentityRecord(const Arcade::BootContext& context);
static Arcade::SaveState::Hash GetArcadeIdentity(u32 state_version = SAVE_STATE_VERSION);
static void GetArcadeNVRAMComponents(std::vector<Arcade::SaveState::NVRAMComponent>* components);
static bool IsGlobalSaveStatePath(std::string_view path);
static bool SaveArcadeState(const char* path, s32 slot, std::string_view label, bool backup_existing_save, Error* error,
                            bool check_readiness = true);
static bool LoadArcadeState(const char* path, Error* error);
static void ProcessPendingArcadeSave();
static void CancelPendingArcadeSave(std::string_view reason);
static bool QueueArcadeSaveIfPending(const char* path, s32 slot, std::string_view label, bool backup_existing_save,
                                     bool named);
static bool PreflightArcadeState(const SaveStateBuffer& buffer, const Arcade::SaveState::Metadata& metadata,
                                 Error* error);
static void RejectArcadeLoad(std::string_view message, Error* error);

static bool IsExecutionInterrupted();
static void CheckForAndExitExecution();

static void SetRewinding(bool enabled);
static bool SaveRewindState();
static void DoRewind();

static void SaveRunaheadState();
static bool DoRunahead();

static void UpdateSessionTime(const std::string& prev_serial);

static void SetTimerResolutionIncreased(bool enabled);

#if ENABLE_DISCORD_PRESENCE
static void InitializeDiscordPresence();
static void ShutdownDiscordPresence();
static void PollDiscordPresence();
#endif
} // namespace System

static constexpr const float PERFORMANCE_COUNTER_UPDATE_INTERVAL = 1.0f;
static constexpr const char FALLBACK_EXE_NAME[] = "PSX.EXE";
static constexpr const char SAVE_STATE_UNSUPPORTED_MESSAGE[] =
  "Save states are not yet implemented for this arcade system and are currently under investigation.";
static constexpr u32 MAX_SKIPPED_DUPLICATE_FRAME_COUNT = 2; // 20fps minimum
static constexpr u32 MAX_SKIPPED_TIMEOUT_FRAME_COUNT = 1;   // 30fps minimum

static std::unique_ptr<INISettingsInterface> s_game_settings_interface;
static std::unique_ptr<INISettingsInterface> s_input_settings_interface;
static std::string s_input_profile_name;

static System::State s_state = System::State::Shutdown;
static std::atomic_bool s_startup_cancelled{false};
static bool s_keep_gpu_device_on_shutdown = false;

static ConsoleRegion s_region = ConsoleRegion::NTSC_U;
static Arcade::VideoTimingStandard s_active_video_timing = Arcade::VideoTimingStandard::Invalid;
static bool s_active_video_timing_is_arcade = false;
static u32 s_machine_cpu_clock_numerator = 1;
static u32 s_machine_cpu_clock_denominator = 1;
u32 System::g_cpu_clock_numerator = 1;
u32 System::g_cpu_clock_denominator = 1;
TickCount System::g_ticks_per_second = System::MASTER_CLOCK;
static TickCount s_max_slice_ticks = System::MASTER_CLOCK / 10;
static u32 s_frame_number = 1;
static u32 s_internal_frame_number = 1;
static u32 s_guest_frame_number = 0; // refreshes that showed a frame the game presented, for the FPS statistic
static const BIOS::ImageInfo* s_bios_image_info = nullptr;
static BIOS::ImageInfo::Hash s_bios_hash = {};

static std::string s_running_game_path;
static std::string s_running_game_serial;
static std::string s_running_game_title;
static const GameDatabase::Entry* s_running_game_entry = nullptr;
static System::GameHash s_running_game_hash;
static System::BootMode s_boot_mode = System::BootMode::None;
static bool s_running_game_custom_title = false;
static bool s_save_states_supported = true;
static bool s_memory_states_supported = true;
static bool s_load_rejection_reported = false;

// Retained for the session only when the running arcade game supports save states.
static std::unique_ptr<Arcade::MachineHandler> s_arcade_machine_handler;
static std::string s_arcade_handler_id;
static std::string s_arcade_archive_base;
static std::string s_arcade_identity_record;

static bool s_system_executing = false;
static bool s_system_interrupted = false;
static bool s_frame_host_work_after_exit = false;

namespace {
struct PendingArcadeSave
{
  std::string path;
  std::string label;
  s32 slot;
  bool backup_existing_save;
  bool named;
  u32 frames_left;

  // The target file as it was when the request was queued. The save is only written if it is still the same file.
  bool target_existed;
  Arcade::SaveState::Hash target_save_id;
};
} // namespace

// About 30 seconds. Cyber Lead boards that keep re-uploading identical data are idle at least every ~16 seconds.
static constexpr u32 PENDING_ARCADE_SAVE_FRAMES = 1800;
static std::optional<PendingArcadeSave> s_pending_arcade_save;
static bool s_frame_step_request = false;
static bool s_fast_forward_enabled = false;
static bool s_turbo_enabled = false;
static bool s_throttler_enabled = false;
static bool s_optimal_frame_pacing = false;
static bool s_pre_frame_sleep = false;
static bool s_can_sync_to_host = false;
static bool s_syncing_to_host = false;
static bool s_syncing_to_host_with_vsync = false;
static bool s_skip_presenting_duplicate_frames = false;
static u32 s_skipped_frame_count = 0;
static u32 s_last_presented_internal_frame_number = 0;

static float s_throttle_frequency = 0.0f;
static float s_target_speed = 0.0f;

static Common::Timer::Value s_frame_period = 0;
static Common::Timer::Value s_next_frame_time = 0;

static Common::Timer::Value s_frame_start_time = 0;
static Common::Timer::Value s_last_active_frame_time = 0;
static Common::Timer::Value s_pre_frame_sleep_time = 0;
static Common::Timer::Value s_max_active_frame_time = 0;

static float s_average_frame_time_accumulator = 0.0f;
static float s_minimum_frame_time_accumulator = 0.0f;
static float s_maximum_frame_time_accumulator = 0.0f;

static float s_vps = 0.0f;
static float s_fps = 0.0f;
static float s_speed = 0.0f;
static float s_minimum_frame_time = 0.0f;
static float s_maximum_frame_time = 0.0f;
static float s_average_frame_time = 0.0f;
static float s_cpu_thread_usage = 0.0f;
static float s_cpu_thread_time = 0.0f;
static float s_sw_thread_usage = 0.0f;
static float s_sw_thread_time = 0.0f;
static float s_average_gpu_time = 0.0f;
static float s_accumulated_gpu_time = 0.0f;
static float s_gpu_usage = 0.0f;
static System::FrameTimeHistory s_frame_time_history;
static u32 s_frame_time_history_pos = 0;
static u32 s_last_frame_number = 0;
static u32 s_last_internal_frame_number = 0;
static u32 s_last_guest_frame_number = 0;
static GlobalTicks s_last_global_tick_counter = 0;
static u64 s_last_cpu_time = 0;
static u64 s_last_sw_time = 0;
static u32 s_presents_since_last_update = 0;
static Common::Timer s_fps_timer;
static Common::Timer s_frame_timer;
static Threading::ThreadHandle s_cpu_thread_handle;

static MAMECheats::MainCPUMemoryAccess s_mame_cheat_memory;
static std::unique_ptr<MAMECheats::RuntimeList> s_mame_cheat_runtime;
static std::unique_ptr<MediaCapture> s_media_capture;

// temporary save state, created when loading, used to undo load state
static std::optional<System::SaveStateBuffer> s_undo_load_state;

static bool s_memory_saves_enabled = false;

static std::deque<System::MemorySaveState> s_rewind_states;
static s32 s_rewind_load_frequency = -1;
static s32 s_rewind_load_counter = -1;
static s32 s_rewind_save_frequency = -1;
static s32 s_rewind_save_counter = -1;
static bool s_rewinding_first_save = false;

static std::deque<System::MemorySaveState> s_runahead_states;
static bool s_runahead_replay_pending = false;
static u32 s_runahead_frames = 0;
static u32 s_runahead_replay_frames = 0;

// Used to track play time. We use a monotonic timer here, in case of clock changes.
static u64 s_session_start_time = 0;

#ifdef ENABLE_SOCKET_MULTIPLEXER
static std::unique_ptr<SocketMultiplexer> s_socket_multiplexer;
#endif

#if ENABLE_DISCORD_PRESENCE
static bool s_discord_presence_active = false;
static time_t s_discord_presence_time_epoch;
#endif

static struct tm FormatLocalTime(time_t t)
{
  struct tm lt = {};
#ifdef _MSC_VER
  localtime_s(&lt, &t);
#else
  localtime_r(&t, &lt);
#endif
  return lt;
}

static TinyString GetTimestampStringForFileName()
{
  return TinyString::from_format("{:%Y-%m-%d-%H-%M-%S}", FormatLocalTime(std::time(nullptr)));
}

bool System::Internal::PerformEarlyHardwareChecks(Error* error)
{
  // This shouldn't fail... if it does, just hope for the best.
  cpuinfo_initialize();

#ifdef CPU_ARCH_X64
  if (!cpuinfo_has_x86_sse4_1())
  {
    Error::SetStringFmt(error, "Your CPU does not support the SSE4.1 instruction set.\n"
                               "A CPU from 2008 or newer is required to run ArcadeDuck.");
    return false;
  }
#endif

  // Check page size. If it doesn't match, it is a fatal error.
  const size_t runtime_host_page_size = PlatformMisc::GetRuntimePageSize();
  if (runtime_host_page_size == 0)
  {
    Error::SetStringFmt(error, "Cannot determine size of page. Continuing with expectation of {} byte pages.",
                        runtime_host_page_size);
  }
  else if (HOST_PAGE_SIZE != runtime_host_page_size)
  {
    Error::SetStringFmt(
      error, "Page size mismatch. This build was compiled with {} byte pages, but the system has {} byte pages.",
      HOST_PAGE_SIZE, runtime_host_page_size);
    CPUThreadShutdown();
    return false;
  }

  return true;
}

void System::CheckCacheLineSize()
{
  u32 max_line_size = 0;
  if (cpuinfo_initialize())
  {
    const u32 num_l1is = cpuinfo_get_l1i_caches_count();
    const u32 num_l1ds = cpuinfo_get_l1d_caches_count();
    const u32 num_l2s = cpuinfo_get_l2_caches_count();
    for (u32 i = 0; i < num_l1is; i++)
    {
      const cpuinfo_cache* cache = cpuinfo_get_l1i_cache(i);
      if (cache)
        max_line_size = std::max(max_line_size, cache->line_size);
    }
    for (u32 i = 0; i < num_l1ds; i++)
    {
      const cpuinfo_cache* cache = cpuinfo_get_l1d_cache(i);
      if (cache)
        max_line_size = std::max(max_line_size, cache->line_size);
    }
    for (u32 i = 0; i < num_l2s; i++)
    {
      const cpuinfo_cache* cache = cpuinfo_get_l2_cache(i);
      if (cache)
        max_line_size = std::max(max_line_size, cache->line_size);
    }
  }

  if (max_line_size == 0)
  {
    ERROR_LOG("Cannot determine size of cache line. Continuing with expectation of {} byte lines.",
              HOST_CACHE_LINE_SIZE);
  }
  else if (HOST_CACHE_LINE_SIZE != max_line_size)
  {
    // Not fatal, but does have performance implications.
    WARNING_LOG(
      "Cache line size mismatch. This build was compiled with {} byte lines, but the system has {} byte lines.",
      HOST_CACHE_LINE_SIZE, max_line_size);
  }
}

void System::LogStartupInformation()
{
  INFO_LOG("{}", g_scm_version_str);
  INFO_LOG("SCM Revision: {} ({}, {})", g_scm_hash_str, g_scm_branch_str, g_scm_tag_str);
  INFO_LOG("SCM Timestamp: {}", g_scm_date_str);
  INFO_LOG("GPL baseline: {}", ARCADEDUCK_GPL_BASELINE_HASH);
  INFO_LOG("Build Timestamp: {} {}", __DATE__, __TIME__);
  if (const cpuinfo_package* package = cpuinfo_get_package(0)) [[likely]]
  {
    INFO_LOG("Host CPU: {}", package->name);
    INFO_LOG("CPU has {} logical processor(s) and {} core(s) across {} cluster(s).", package->processor_count,
             package->core_count, package->cluster_count);
  }
}

bool System::Internal::ProcessStartup(Error* error)
{
  Common::Timer timer;

  // Allocate JIT memory as soon as possible.
  if (!CPU::CodeCache::ProcessStartup(error))
    return false;

  // g_settings is not valid at this point, query global config directly.
  const bool export_shared_memory = Host::GetBoolSettingValue("Hacks", "ExportSharedMemory", false);

  // Fastmem alloc *must* come after JIT alloc, otherwise it tends to eat the 4GB region after the executable on MacOS.
  if (!Bus::AllocateMemory(export_shared_memory, error))
  {
    CPU::CodeCache::ProcessShutdown();
    return false;
  }

  VERBOSE_LOG("Memory allocation took {} ms.", timer.GetTimeMilliseconds());

  CheckCacheLineSize();

  return true;
}

void System::Internal::ProcessShutdown()
{
  Bus::ReleaseMemory();
  CPU::CodeCache::ProcessShutdown();
}

bool System::Internal::CPUThreadInitialize(Error* error)
{
  Threading::SetNameOfCurrentThread("CPU Thread");

#ifdef _WIN32
  // On Win32, we have a bunch of things which use COM (e.g. SDL, Cubeb, etc).
  // We need to initialize COM first, before anything else does, because otherwise they might
  // initialize it in single-threaded/apartment mode, which can't be changed to multithreaded.
  HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(hr))
  {
    Error::SetHResult(error, "CoInitializeEx() failed: ", hr);
    return false;
  }
#endif

  // This will call back to Host::LoadSettings() -> ReloadSources().
  LoadSettings(false);

  LogStartupInformation();

  if (g_settings.achievements_enabled)
    Achievements::Initialize();

#if ENABLE_DISCORD_PRESENCE
  if (g_settings.enable_discord_presence)
    InitializeDiscordPresence();
#endif


  return true;
}

void System::Internal::CPUThreadShutdown()
{

#if ENABLE_DISCORD_PRESENCE
  ShutdownDiscordPresence();
#endif

  Achievements::Shutdown(false);

  InputManager::CloseSources();

#ifdef _WIN32
  CoUninitialize();
#endif
}

void System::Internal::IdlePollUpdate()
{
  InputManager::PollSources();

#if ENABLE_DISCORD_PRESENCE
  PollDiscordPresence();
#endif

  Achievements::IdleUpdate();

#ifdef ENABLE_SOCKET_MULTIPLEXER
  if (s_socket_multiplexer)
    s_socket_multiplexer->PollEventsWithTimeout(0);
#endif
}

System::State System::GetState()
{
  return s_state;
}

void System::SetState(State new_state)
{
  if (s_state == new_state)
    return;

  Assert(s_state == State::Paused || s_state == State::Running);
  Assert(new_state == State::Paused || new_state == State::Running);
  s_state = new_state;
}

bool System::IsRunning()
{
  return s_state == State::Running;
}

ALWAYS_INLINE bool System::IsExecutionInterrupted()
{
  return s_state != State::Running || s_system_interrupted;
}

ALWAYS_INLINE_RELEASE void System::CheckForAndExitExecution()
{
  if (IsExecutionInterrupted()) [[unlikely]]
  {
    s_system_interrupted = false;

    TimingEvents::CancelRunningEvent();
    CPU::ExitExecution();
  }
}

bool System::IsPaused()
{
  return s_state == State::Paused;
}

bool System::IsShutdown()
{
  return s_state == State::Shutdown;
}

bool System::IsValid()
{
  return s_state == State::Running || s_state == State::Paused;
}

bool System::IsValidOrInitializing()
{
  return s_state == State::Starting || s_state == State::Running || s_state == State::Paused;
}

bool System::IsExecuting()
{
  DebugAssert(s_state != State::Shutdown);
  return s_system_executing;
}

bool System::IsStartupCancelled()
{
  return s_startup_cancelled.load();
}

void System::CancelPendingStartup()
{
  if (s_state == State::Starting)
    s_startup_cancelled.store(true);
}

void System::InterruptExecution()
{
  if (s_system_executing)
    s_system_interrupted = true;
}

ConsoleRegion System::GetRegion()
{
  return s_region;
}

bool System::IsPALVideoTiming()
{
  return s_active_video_timing == Arcade::VideoTimingStandard::PALDerived;
}

bool System::IsArcadeVideoTiming()
{
  return s_active_video_timing_is_arcade;
}

static void ClearActiveVideoTiming()
{
  s_active_video_timing = Arcade::VideoTimingStandard::Invalid;
  s_active_video_timing_is_arcade = false;
}

static void SetActiveVideoTimingForConsoleRegion(ConsoleRegion region)
{
  s_active_video_timing = (region == ConsoleRegion::PAL) ? Arcade::VideoTimingStandard::PALDerived :
                                                          Arcade::VideoTimingStandard::NTSCDerived;
  s_active_video_timing_is_arcade = false;
}

static void RecomputeEffectiveCPUClockRatio()
{
  u64 numerator = std::max<u64>(s_machine_cpu_clock_numerator, 1u);
  u64 denominator = std::max<u64>(s_machine_cpu_clock_denominator, 1u);

  if (g_settings.cpu_overclock_active)
  {
    numerator *= std::max<u64>(g_settings.cpu_overclock_numerator, 1u);
    denominator *= std::max<u64>(g_settings.cpu_overclock_denominator, 1u);
  }

  const u64 divisor = std::gcd(numerator, denominator);
  numerator /= divisor;
  denominator /= divisor;

  DebugAssert(numerator <= std::numeric_limits<u32>::max());
  DebugAssert(denominator <= std::numeric_limits<u32>::max());
  System::g_cpu_clock_numerator = static_cast<u32>(numerator);
  System::g_cpu_clock_denominator = static_cast<u32>(denominator);
}

void System::SetMachineCPUClockRatio(u32 numerator, u32 denominator)
{
  s_machine_cpu_clock_numerator = std::max(numerator, 1u);
  s_machine_cpu_clock_denominator = std::max(denominator, 1u);
  RecomputeEffectiveCPUClockRatio();

  const double effective_mhz =
    (static_cast<double>(MASTER_CLOCK) * static_cast<double>(g_cpu_clock_numerator) /
     static_cast<double>(g_cpu_clock_denominator)) /
    1000000.0;

  INFO_LOG("CPU clock domain: machine={}/{} user={}/{} effective={}/{} ({:.6f} MHz)",
           s_machine_cpu_clock_numerator, s_machine_cpu_clock_denominator,
           g_settings.cpu_overclock_active ? g_settings.cpu_overclock_numerator : 1u,
           g_settings.cpu_overclock_active ? g_settings.cpu_overclock_denominator : 1u,
           g_cpu_clock_numerator, g_cpu_clock_denominator, effective_mhz);
}

TickCount System::GetMaxSliceTicks()
{
  return s_max_slice_ticks;
}

void System::UpdateOverclock()
{
  // Sony ZN daughterboards which derive time from the global CPU tick counter
  // must settle/capture the old clock domain before g_ticks_per_second changes.
  const bool sony_zn_active = SonyZN::IsActive();
  if (sony_zn_active)
    SonyZN::PrepareForCPUClockChange();

  RecomputeEffectiveCPUClockRatio();
  g_ticks_per_second = ScaleTicksToOverclock(MASTER_CLOCK);
  s_max_slice_ticks = ScaleTicksToOverclock(MASTER_CLOCK / 10);

  if (sony_zn_active)
    SonyZN::CompleteCPUClockChange();

  // CPUClockChanged() retires pending SPU sample ticks using the conversion
  // state under which they were scheduled, then installs the new ratio.
  SPU::CPUClockChanged();
  CDROM::CPUClockChanged();
  g_gpu->CPUClockChanged();
  Timers::CPUClocksChanged();
  UpdateThrottlePeriod();
}

GlobalTicks System::GetGlobalTickCounter()
{
  // When running events, the counter actually goes backwards, because the pending ticks are added in chunks.
  // So, we need to return the counter with all pending ticks added in such cases.
  return TimingEvents::IsRunningEvents() ? TimingEvents::GetEventRunTickCounter() :
                                           (TimingEvents::GetGlobalTickCounter() + CPU::GetPendingTicks());
}

u32 System::GetFrameNumber()
{
  return s_frame_number;
}

u32 System::GetInternalFrameNumber()
{
  return s_internal_frame_number;
}

const std::string& System::GetDiscPath()
{
  return s_running_game_path;
}
const std::string& System::GetGameSerial()
{
  return s_running_game_serial;
}

const std::string& System::GetGameTitle()
{
  return s_running_game_title;
}

const GameDatabase::Entry* System::GetGameDatabaseEntry()
{
  return s_running_game_entry;
}

System::GameHash System::GetGameHash()
{
  return s_running_game_hash;
}

bool System::IsRunningUnknownGame()
{
  return !s_running_game_entry;
}

bool System::SupportsSaveStates()
{
  return s_save_states_supported;
}

bool System::SupportsMemoryStates()
{
  return s_save_states_supported && s_memory_states_supported;
}

bool System::WasLoadRejectionReported()
{
  return s_load_rejection_reported;
}

bool System::IsArcadeSaveStateSession()
{
  return static_cast<bool>(s_arcade_machine_handler);
}

const char* System::GetSaveStateUnsupportedMessage()
{
  return SAVE_STATE_UNSUPPORTED_MESSAGE;
}

bool System::CheckSaveStateSupport(Error* error)
{
  if (SupportsSaveStates())
    return true;

  Error::SetStringView(error, SAVE_STATE_UNSUPPORTED_MESSAGE);
  return false;
}

const BIOS::ImageInfo* System::GetBIOSImageInfo()
{
  return s_bios_image_info;
}

float System::GetFPS()
{
  return s_fps;
}
float System::GetVPS()
{
  return s_vps;
}
float System::GetEmulationSpeed()
{
  return s_speed;
}
float System::GetAverageFrameTime()
{
  return s_average_frame_time;
}
float System::GetMinimumFrameTime()
{
  return s_minimum_frame_time;
}
float System::GetMaximumFrameTime()
{
  return s_maximum_frame_time;
}
float System::GetThrottleFrequency()
{
  return s_throttle_frequency;
}
float System::GetCPUThreadUsage()
{
  return s_cpu_thread_usage;
}
float System::GetCPUThreadAverageTime()
{
  return s_cpu_thread_time;
}
float System::GetSWThreadUsage()
{
  return s_sw_thread_usage;
}
float System::GetSWThreadAverageTime()
{
  return s_sw_thread_time;
}
float System::GetGPUUsage()
{
  return s_gpu_usage;
}
float System::GetGPUAverageTime()
{
  return s_average_gpu_time;
}
const System::FrameTimeHistory& System::GetFrameTimeHistory()
{
  return s_frame_time_history;
}
u32 System::GetFrameTimeHistoryPos()
{
  return s_frame_time_history_pos;
}

bool System::IsSaveStateFilename(std::string_view path)
{
  return StringUtil::EndsWithNoCase(path, ".sav");
}

ConsoleRegion System::GetConsoleRegionForDiscRegion(DiscRegion region)
{
  switch (region)
  {
    case DiscRegion::NTSC_J:
      return ConsoleRegion::NTSC_J;

    case DiscRegion::NTSC_U:
    case DiscRegion::Other:
    case DiscRegion::NonPS1:
    default:
      return ConsoleRegion::NTSC_U;

    case DiscRegion::PAL:
      return ConsoleRegion::PAL;
  }
}

std::string System::GetGameHashId(GameHash hash)
{
  return fmt::format("HASH-{:X}", hash);
}

bool System::GetGameDetailsFromImage(CDImage* cdi, std::string* out_id, GameHash* out_hash)
{
  IsoReader iso;
  if (!iso.Open(cdi, 1))
  {
    if (out_id)
      out_id->clear();
    if (out_hash)
      *out_hash = 0;
    return false;
  }

  std::string id;
  std::string exe_name;
  std::vector<u8> exe_buffer;
  if (!ReadExecutableFromImage(iso, &exe_name, &exe_buffer))
  {
    if (out_id)
      out_id->clear();
    if (out_hash)
      *out_hash = 0;
    return false;
  }

  // Always compute the hash.
  const GameHash hash = GetGameHashFromBuffer(exe_name, exe_buffer, iso.GetPVD(), cdi->GetTrackLength(1));
  DEV_LOG("Hash for '{}' - {:016X}", exe_name, hash);

  if (exe_name != FALLBACK_EXE_NAME)
  {
    // Strip off any subdirectories.
    const std::string::size_type slash = exe_name.rfind('\\');
    if (slash != std::string::npos)
      id = std::string_view(exe_name).substr(slash + 1);
    else
      id = exe_name;

    // SCES_123.45 -> SCES-12345
    for (std::string::size_type pos = 0; pos < id.size();)
    {
      if (id[pos] == '.')
      {
        id.erase(pos, 1);
        continue;
      }

      if (id[pos] == '_')
        id[pos] = '-';
      else
        id[pos] = static_cast<char>(std::toupper(id[pos]));

      pos++;
    }
  }

  if (out_id)
  {
    if (id.empty())
      *out_id = GetGameHashId(hash);
    else
      *out_id = std::move(id);
  }

  if (out_hash)
    *out_hash = hash;

  return true;
}

std::string System::GetExecutableNameForImage(IsoReader& iso, bool strip_subdirectories)
{
  // Read SYSTEM.CNF
  std::vector<u8> system_cnf_data;
  if (!iso.ReadFile("SYSTEM.CNF", &system_cnf_data))
    return FALLBACK_EXE_NAME;

  // Parse lines
  std::vector<std::pair<std::string, std::string>> lines;
  std::pair<std::string, std::string> current_line;
  bool reading_value = false;
  for (size_t pos = 0; pos < system_cnf_data.size(); pos++)
  {
    const char ch = static_cast<char>(system_cnf_data[pos]);
    if (ch == '\r' || ch == '\n')
    {
      if (!current_line.first.empty())
      {
        lines.push_back(std::move(current_line));
        current_line = {};
        reading_value = false;
      }
    }
    else if (ch == ' ' || (ch >= 0x09 && ch <= 0x0D))
    {
      continue;
    }
    else if (ch == '=' && !reading_value)
    {
      reading_value = true;
    }
    else
    {
      if (reading_value)
        current_line.second.push_back(ch);
      else
        current_line.first.push_back(ch);
    }
  }

  if (!current_line.first.empty())
    lines.push_back(std::move(current_line));

  // Find the BOOT line
  auto iter = std::find_if(lines.begin(), lines.end(),
                           [](const auto& it) { return StringUtil::Strcasecmp(it.first.c_str(), "boot") == 0; });
  if (iter == lines.end())
  {
    // Fallback to PSX.EXE
    return FALLBACK_EXE_NAME;
  }

  std::string code = iter->second;
  std::string::size_type pos;
  if (strip_subdirectories)
  {
    // cdrom:\SCES_123.45;1
    pos = code.rfind('\\');
    if (pos != std::string::npos)
    {
      code.erase(0, pos + 1);
    }
    else
    {
      // cdrom:SCES_123.45;1
      pos = code.rfind(':');
      if (pos != std::string::npos)
        code.erase(0, pos + 1);
    }
  }
  else
  {
    if (code.compare(0, 6, "cdrom:") == 0)
      code.erase(0, 6);
    else
      WARNING_LOG("Unknown prefix in executable path: '{}'", code);

    // remove leading slashes
    while (code[0] == '/' || code[0] == '\\')
      code.erase(0, 1);
  }

  // strip off ; or version number
  pos = code.rfind(';');
  if (pos != std::string::npos)
    code.erase(pos);

  return code;
}

std::string System::GetExecutableNameForImage(CDImage* cdi, bool strip_subdirectories)
{
  IsoReader iso;
  if (!iso.Open(cdi, 1))
    return {};

  return GetExecutableNameForImage(iso, strip_subdirectories);
}

bool System::ReadExecutableFromImage(CDImage* cdi, std::string* out_executable_name,
                                     std::vector<u8>* out_executable_data)
{
  IsoReader iso;
  if (!iso.Open(cdi, 1))
    return false;

  return ReadExecutableFromImage(iso, out_executable_name, out_executable_data);
}

bool System::ReadExecutableFromImage(IsoReader& iso, std::string* out_executable_name,
                                     std::vector<u8>* out_executable_data)
{
  std::string executable_path = GetExecutableNameForImage(iso, false);
  DEV_LOG("Executable path: '{}'", executable_path);
  if (!executable_path.empty() && out_executable_data)
  {
    if (!iso.ReadFile(executable_path, out_executable_data))
    {
      ERROR_LOG("Failed to read executable '{}' from disc", executable_path);
      return false;
    }
  }

  if (out_executable_name)
    *out_executable_name = std::move(executable_path);

  return true;
}

System::GameHash System::GetGameHashFromBuffer(std::string_view exe_name, std::span<const u8> exe_buffer,
                                               const IsoReader::ISOPrimaryVolumeDescriptor& iso_pvd, u32 track_1_length)
{
  XXH64_state_t* state = XXH64_createState();
  XXH64_reset(state, 0x4242D00C);
  XXH64_update(state, exe_name.data(), exe_name.size());
  XXH64_update(state, exe_buffer.data(), exe_buffer.size());
  XXH64_update(state, &iso_pvd, sizeof(IsoReader::ISOPrimaryVolumeDescriptor));
  XXH64_update(state, &track_1_length, sizeof(track_1_length));
  const GameHash hash = XXH64_digest(state);
  XXH64_freeState(state);
  return hash;
}

DiscRegion System::GetRegionForSerial(const std::string_view serial)
{
  static constexpr const std::pair<const char*, DiscRegion> region_prefixes[] = {
    {"sces", DiscRegion::PAL},    {"sced", DiscRegion::PAL},    {"sles", DiscRegion::PAL},
    {"sled", DiscRegion::PAL},

    {"scps", DiscRegion::NTSC_J}, {"slps", DiscRegion::NTSC_J}, {"slpm", DiscRegion::NTSC_J},
    {"sczs", DiscRegion::NTSC_J}, {"papx", DiscRegion::NTSC_J},

    {"scus", DiscRegion::NTSC_U}, {"slus", DiscRegion::NTSC_U},
  };

  for (const auto& [prefix, region] : region_prefixes)
  {
    if (StringUtil::StartsWithNoCase(serial, prefix))
      return region;
  }

  return DiscRegion::Other;
}

DiscRegion System::GetRegionFromSystemArea(CDImage* cdi)
{
  // The license code is on sector 4 of the disc.
  u8 sector[CDImage::DATA_SECTOR_SIZE];
  if (!cdi->Seek(1, 4) || cdi->Read(CDImage::ReadMode::DataOnly, 1, sector) != 1)
    return DiscRegion::Other;

  static constexpr char ntsc_u_string[] = "          Licensed  by          Sony Computer Entertainment Amer  ica ";
  static constexpr char ntsc_j_string[] = "          Licensed  by          Sony Computer Entertainment Inc.";
  static constexpr char pal_string[] = "          Licensed  by          Sony Computer Entertainment Euro pe";

  // subtract one for the terminating null
  if (std::equal(ntsc_u_string, ntsc_u_string + countof(ntsc_u_string) - 1, sector))
    return DiscRegion::NTSC_U;
  else if (std::equal(ntsc_j_string, ntsc_j_string + countof(ntsc_j_string) - 1, sector))
    return DiscRegion::NTSC_J;
  else if (std::equal(pal_string, pal_string + countof(pal_string) - 1, sector))
    return DiscRegion::PAL;
  else
    return DiscRegion::Other;
}

DiscRegion System::GetRegionForImage(CDImage* cdi)
{
  const DiscRegion system_area_region = GetRegionFromSystemArea(cdi);
  if (system_area_region != DiscRegion::Other)
    return system_area_region;

  IsoReader iso;
  if (!iso.Open(cdi, 1))
    return DiscRegion::NonPS1;

  // The executable must exist, because this just returns PSX.EXE if it doesn't.
  const std::string exename = GetExecutableNameForImage(iso, false);
  if (exename.empty() || !iso.FileExists(exename.c_str()))
    return DiscRegion::NonPS1;

  // Strip off any subdirectories.
  const std::string::size_type slash = exename.rfind('\\');
  if (slash != std::string::npos)
    return GetRegionForSerial(std::string_view(exename).substr(slash + 1));
  else
    return GetRegionForSerial(exename);
}

std::string System::GetGameSettingsPath(std::string_view game_serial)
{
  return Path::Combine(EmuFolders::GameSettings, fmt::format("{}.ini", Path::SanitizeFileName(game_serial)));
}

std::unique_ptr<INISettingsInterface> System::LoadGameSettings(std::string_view game_serial, Error* error)
{
  auto settings_lock = Host::GetSettingsLock();
  auto settings = std::make_unique<INISettingsInterface>(GetGameSettingsPath(game_serial));
  const bool exists = FileSystem::FileExists(settings->GetFileName().c_str());
  if (exists)
  {
    INFO_LOG("Loading game settings from '{}'...", Path::GetFileName(settings->GetFileName()));
    if (!settings->Load(error))
      return nullptr;
  }

  const Arcade::Database::GameDefinition* game = Arcade::Database::GetGame(game_serial);
  const Arcade::ArcadeGameControlProfile* profile = game ? Arcade::GetArcadeGameControlProfile(game->id) : nullptr;
  if (!profile)
    return settings;

  bool changed = !exists;
  const Arcade::ArcadeGameControlProfile* parent_profile = nullptr;
  if (!exists && !game->parent.empty())
  {
    const std::string parent_path = GetGameSettingsPath(game->parent);
    if (FileSystem::FileExists(parent_path.c_str()))
    {
      INISettingsInterface parent_settings(parent_path);
      if (!parent_settings.Load(error))
      {
        Error::AddPrefixFmt(error, "Failed to load settings for parent '{}': ", game->parent);
        return nullptr;
      }

      parent_profile = Arcade::GetArcadeGameControlProfile(game->parent);
      settings->CopyFrom(parent_settings);
      for (u32 port = 0; port < Arcade::NUM_ARCADE_CONTROLLER_PORTS; port++)
        settings->ClearSection(fmt::format("ArcadeControllerPort{}", port + 1).c_str());
      ArcadeInput::CopyControllerConfiguration(settings.get(), parent_settings, profile);
    }
  }

  if (!settings->GetKeyValueList("ControllerPorts").empty() || !settings->GetKeyValueList("Pad").empty())
  {
    Settings::RemoveStandardControllerConfig(*settings);
    changed = true;
  }

  // Import a formerly active profile once, without seeding controls from global settings.
  const std::string profile_name = settings->GetStringValue("ArcadeProfiles", "InputProfileName", "");
  if (!settings->GetBoolValue("ArcadeProfiles", "UseGameSettingsForArcadeInput", false) && !profile_name.empty())
  {
    INISettingsInterface legacy_profile(GetInputProfilePath(profile_name));
    Error profile_error;
    if (!FileSystem::FileExists(legacy_profile.GetFileName().c_str()))
    {
      // A deleted profile must not block the game's settings. Its name is dropped below.
      WARNING_LOG("Arcade input profile '{}' for '{}' no longer exists.", profile_name, game->id);
    }
    else if (legacy_profile.Load(&profile_error))
    {
      for (u32 port = 0; port < Arcade::NUM_ARCADE_CONTROLLER_PORTS; port++)
        settings->ClearSection(fmt::format("ArcadeControllerPort{}", port + 1).c_str());
      ArcadeInput::CopyControllerConfiguration(settings.get(), legacy_profile, profile);
      INFO_LOG("Imported arcade input profile '{}' for '{}'.", profile_name, game->id);
      changed = true;
    }
    else
    {
      Error::SetStringFmt(error, "Could not import arcade input profile '{}' for '{}': {}",
                          profile_name, game->id, profile_error.GetDescription());
      return nullptr;
    }
  }

  if (parent_profile)
  {
    for (u32 port = 0; port < Arcade::NUM_ARCADE_CONTROLLER_PORTS; port++)
    {
      const Arcade::ArcadePortProfile& source_port = parent_profile->ports[port];
      const Arcade::ArcadePortProfile& target_port = profile->ports[port];
      if (source_port.controller_type != target_port.controller_type ||
          source_port.game_layout_key != target_port.game_layout_key)
      {
        settings->ClearSection(fmt::format("ArcadeControllerPort{}", port + 1).c_str());
      }
    }
  }

  if (ArcadeInput::NormalizeGameControllerConfiguration(*settings, *profile))
    changed = true;
  if (changed)
  {
    if (!settings->Save(error))
      return nullptr;

    INFO_LOG("Initialized arcade settings for '{}'.", game->id);
  }
  return settings;
}

std::string System::GetInputProfilePath(std::string_view name)
{
  return Path::Combine(EmuFolders::InputProfiles, fmt::format("{}.ini", name));
}

bool System::RecreateGPU(GPURenderer renderer, bool force_recreate_device, bool update_display /* = true*/)
{
  ClearMemorySaveStates();
  g_gpu->RestoreDeviceContext();

  // save current state
  DynamicHeapArray<u8> state_data(GetMaxSaveStateSize());
  {
    StateWrapper sw(state_data.span(), StateWrapper::Mode::Write, SAVE_STATE_VERSION);
    if (!g_gpu->DoState(sw, nullptr, false) || !TimingEvents::DoState(sw))
    {
      ERROR_LOG("Failed to save old GPU state when switching renderers");
      state_data.deallocate();
    }
  }

  // create new renderer
  g_gpu.reset();
  if (force_recreate_device)
  {
    PostProcessing::Shutdown();
    Host::ReleaseGPUDevice();
  }

  Error error;
  if (!CreateGPU(renderer, true, &error))
  {
    if (!IsStartupCancelled())
      Host::ReportErrorAsync("Error", error.GetDescription());

    DestroySystem();
    return false;
  }

  if (!state_data.empty())
  {
    StateWrapper sw(state_data.span(), StateWrapper::Mode::Read, SAVE_STATE_VERSION);
    g_gpu->RestoreDeviceContext();
    g_gpu->DoState(sw, nullptr, update_display);
    TimingEvents::DoState(sw);
  }

  // fix up vsync etc
  UpdateSpeedLimiterState();
  return true;
}

void System::LoadSettings(bool display_osd_messages)
{
  std::unique_lock<std::mutex> lock = Host::GetSettingsLock();
  SettingsInterface& si = *Host::GetSettingsInterface();
  LayeredSettingsInterface controller_si = GetControllerSettingsLayers(lock);
  LayeredSettingsInterface hotkey_si = GetHotkeySettingsLayer(lock);
  g_settings.Load(si, controller_si, *Host::Internal::GetBaseSettingsLayer());

  const Arcade::Database::GameDefinition* const arcade_game = Arcade::Database::GetGame(s_running_game_serial);
  const Arcade::Database::SystemDefinition* const arcade_system =
    arcade_game ? Arcade::Database::GetSystem(arcade_game->system_id) : nullptr;
  if (arcade_game)
  {
    SettingsInterface* const game_settings = Host::Internal::GetGameSettingsLayer();
    std::string rotation_name;
    const std::optional<DisplayRotation> game_rotation =
      (game_settings && game_settings->GetStringValue("Display", "Rotation", &rotation_name)) ?
        Settings::ParseDisplayRotation(rotation_name.c_str()) :
        std::nullopt;
    if (game_rotation.has_value())
    {
      g_settings.display_rotation = game_rotation.value();
      INFO_LOG("Arcade display rotation game='{}' override='{}'.", arcade_game->id,
               Settings::GetDisplayRotationName(g_settings.display_rotation));
    }
    else if (const auto default_rotation = arcade_game->display.GetDefaultRotation(g_settings.display_vertical_rotation);
             default_rotation.has_value())
    {
      g_settings.display_rotation = default_rotation.value();
      INFO_LOG("Arcade display rotation game='{}' rotation='{}' vertical_rotation='{}'.", arcade_game->id,
               Settings::GetDisplayRotationName(g_settings.display_rotation),
               Settings::GetDisplayVerticalRotationName(g_settings.display_vertical_rotation));
    }

    if (!game_settings || !game_settings->ContainsValue("Display", "ArcadeMonitorCropTop"))
      g_settings.display_arcade_monitor_crop_top = arcade_game->display.monitor_crop_top;
    if (!game_settings || !game_settings->ContainsValue("Display", "ArcadeMonitorCropBottom"))
      g_settings.display_arcade_monitor_crop_bottom = arcade_game->display.monitor_crop_bottom;
    if (!game_settings || !game_settings->ContainsValue("Display", "ArcadeMonitorOffsetX"))
      g_settings.display_arcade_monitor_offset_x = arcade_game->display.monitor_offset_x;

    if (g_settings.display_arcade_monitor_crop_top != 0 || g_settings.display_arcade_monitor_crop_bottom != 0 ||
        g_settings.display_arcade_monitor_offset_x != 0)
    {
      INFO_LOG("Arcade monitor presentation game='{}' crop_top={} crop_bottom={} offset_x={}.", arcade_game->id,
               g_settings.display_arcade_monitor_crop_top, g_settings.display_arcade_monitor_crop_bottom,
               g_settings.display_arcade_monitor_offset_x);
    }
  }

  g_settings.UpdateLogSettings();

  Host::LoadSettings(si, lock);
  InputManager::ReloadSources(controller_si, lock);
  InputManager::ReloadBindings(controller_si, hotkey_si);
  WarnAboutUnsafeSettings();

  const u16 arcade_cpu_clock_percent =
    arcade_game ? ((arcade_game->cpu_clock_percent != 100) ? arcade_game->cpu_clock_percent :
                   (arcade_system ? arcade_system->cpu_clock_percent : 100)) :
                  100;
  if (arcade_game && arcade_cpu_clock_percent != 100)
  {
    SettingsInterface* const game_settings = Host::Internal::GetGameSettingsLayer();
    const bool has_game_cpu_clock_override =
      game_settings &&
      (game_settings->ContainsValue("CPU", "OverclockEnable") ||
       game_settings->ContainsValue("CPU", "OverclockNumerator") ||
       game_settings->ContainsValue("CPU", "OverclockDenominator"));
    if (!has_game_cpu_clock_override)
    {
      g_settings.cpu_overclock_enable = true;
      g_settings.SetCPUOverclockPercent(arcade_cpu_clock_percent);
      g_settings.UpdateOverclockActive();
      INFO_LOG("Arcade CPU clock game='{}' default={}% source='{}'.", arcade_game->id, arcade_cpu_clock_percent,
               arcade_game->cpu_clock_percent != 100 ? "game" : "system");
    }
  }

  // apply compatibility settings
  if (g_settings.apply_compatibility_settings && !s_running_game_serial.empty())
  {
    const GameDatabase::Entry* entry = GameDatabase::GetEntryForSerial(s_running_game_serial);
    if (entry)
      entry->ApplySettings(g_settings, display_osd_messages);
  }

  g_settings.FixIncompatibleSettings(display_osd_messages);
}

void System::ReloadInputSources()
{
  std::unique_lock<std::mutex> lock = Host::GetSettingsLock();
  LayeredSettingsInterface controller_si = GetControllerSettingsLayers(lock);
  InputManager::ReloadSources(controller_si, lock);

  // skip loading bindings if we're not running, since it'll get done on startup anyway
  if (IsValid())
  {
    LayeredSettingsInterface hotkey_si = GetHotkeySettingsLayer(lock);
    InputManager::ReloadBindings(controller_si, hotkey_si);
  }
}

void System::ReloadInputBindings()
{
  // skip loading bindings if we're not running, since it'll get done on startup anyway
  if (!IsValid())
    return;

  std::unique_lock<std::mutex> lock = Host::GetSettingsLock();
  LayeredSettingsInterface controller_si = GetControllerSettingsLayers(lock);
  LayeredSettingsInterface hotkey_si = GetHotkeySettingsLayer(lock);
  InputManager::ReloadBindings(controller_si, hotkey_si);
}

LayeredSettingsInterface System::GetControllerSettingsLayers(std::unique_lock<std::mutex>& lock)
{
  LayeredSettingsInterface ret;
  ret.SetLayer(LayeredSettingsInterface::Layer::LAYER_BASE, Host::Internal::GetBaseSettingsLayer());

  // Arcade gameplay bindings are registered directly from the game settings layer.
  // Input sources and host pointer options remain global.
  if (Arcade::Database::GetGame(s_running_game_serial))
    return ret;

  // Select input profile _or_ game settings, not both.
  if (SettingsInterface* isi = Host::Internal::GetInputSettingsLayer())
  {
    ret.SetLayer(LayeredSettingsInterface::Layer::LAYER_INPUT, isi);
  }
  else if (SettingsInterface* gsi = Host::Internal::GetGameSettingsLayer();
           gsi && gsi->GetBoolValue("ArcadeProfiles", "UseGameSettingsForArcadeInput", false))
  {
    ret.SetLayer(LayeredSettingsInterface::Layer::LAYER_GAME, gsi);
  }

  return ret;
}

LayeredSettingsInterface System::GetHotkeySettingsLayer(std::unique_lock<std::mutex>& lock)
{
  LayeredSettingsInterface ret;
  ret.SetLayer(LayeredSettingsInterface::Layer::LAYER_BASE, Host::Internal::GetBaseSettingsLayer());

  if (Arcade::Database::GetGame(s_running_game_serial))
    return ret;

  // Only add input profile layer if the option is enabled.
  if (SettingsInterface* isi = Host::Internal::GetInputSettingsLayer();
      isi && isi->GetBoolValue("ArcadeProfiles", "UseProfileHotkeyBindings", false))
  {
    ret.SetLayer(LayeredSettingsInterface::Layer::LAYER_INPUT, Host::Internal::GetInputSettingsLayer());
  }

  return ret;
}

void System::SetDefaultSettings(SettingsInterface& si)
{
  Settings temp;

  // we don't want to reset some things (e.g. OSD)
  temp.display_show_osd_messages = g_settings.display_show_osd_messages;
  temp.display_show_fps = g_settings.display_show_fps;
  temp.display_show_speed = g_settings.display_show_speed;
  temp.display_show_gpu_stats = g_settings.display_show_gpu_stats;
  temp.display_show_resolution = g_settings.display_show_resolution;
  temp.display_show_cpu_usage = g_settings.display_show_cpu_usage;
  temp.display_show_gpu_usage = g_settings.display_show_gpu_usage;
  temp.display_show_frame_times = g_settings.display_show_frame_times;

  temp.Save(si, false);

  si.SetStringValue("MediaCapture", "Backend", MediaCapture::GetBackendName(Settings::DEFAULT_MEDIA_CAPTURE_BACKEND));
  si.SetStringValue("MediaCapture", "Container", Settings::DEFAULT_MEDIA_CAPTURE_CONTAINER);
  si.SetBoolValue("MediaCapture", "VideoCapture", true);
  si.SetUIntValue("MediaCapture", "VideoWidth", Settings::DEFAULT_MEDIA_CAPTURE_VIDEO_WIDTH);
  si.SetUIntValue("MediaCapture", "VideoHeight", Settings::DEFAULT_MEDIA_CAPTURE_VIDEO_HEIGHT);
  si.SetBoolValue("MediaCapture", "VideoAutoSize", false);
  si.SetUIntValue("MediaCapture", "VideoBitrate", Settings::DEFAULT_MEDIA_CAPTURE_VIDEO_BITRATE);
  si.SetStringValue("MediaCapture", "VideoCodec", "");
  si.SetBoolValue("MediaCapture", "VideoCodecUseArgs", false);
  si.SetStringValue("MediaCapture", "VideoCodecArgs", "");
  si.SetBoolValue("MediaCapture", "AudioCapture", true);
  si.SetUIntValue("MediaCapture", "AudioBitrate", Settings::DEFAULT_MEDIA_CAPTURE_AUDIO_BITRATE);
  si.SetStringValue("MediaCapture", "AudioCodec", "");
  si.SetBoolValue("MediaCapture", "AudioCodecUseArgs", false);
  si.SetStringValue("MediaCapture", "AudioCodecArgs", "");
}

void System::ApplySettings(bool display_osd_messages)
{
  DEV_LOG("Applying settings...");

  const Settings old_config(std::move(g_settings));
  g_settings = Settings();
  LoadSettings(display_osd_messages);

  // If we've disabled/enabled game settings, we need to reload without it.
  if (g_settings.apply_game_settings != old_config.apply_game_settings)
  {
    UpdateGameSettingsLayer();
    LoadSettings(display_osd_messages);
  }

  CheckForSettingsChanges(old_config);
  Host::CheckForSettingsChanges(old_config);

  if (IsValid())
  {
    ResetPerformanceCounters();
    InterruptExecution();
  }
}

bool System::ReloadGameSettings(bool display_osd_messages)
{
  if (!IsValid() || !UpdateGameSettingsLayer())
    return false;

  ApplySettings(display_osd_messages);
  return true;
}

bool System::UpdateGameSettingsLayer()
{
  std::unique_ptr<INISettingsInterface> new_interface;
  if (g_settings.apply_game_settings && !s_running_game_serial.empty())
  {
    if (Arcade::Database::GetGame(s_running_game_serial) ||
        FileSystem::FileExists(GetGameSettingsPath(s_running_game_serial).c_str()))
    {
      Error error;
      new_interface = LoadGameSettings(s_running_game_serial, &error);
      if (!new_interface)
        ERROR_LOG("Failed to load game settings for '{}': {}", s_running_game_serial, error.GetDescription());
    }
  }

  std::string input_profile_name;
  if (new_interface && !Arcade::Database::GetGame(s_running_game_serial))
  {
    if (!new_interface->GetBoolValue("ArcadeProfiles", "UseGameSettingsForArcadeInput", false))
      new_interface->GetStringValue("ArcadeProfiles", "InputProfileName", &input_profile_name);
  }

  if (!s_game_settings_interface && !new_interface && s_input_profile_name == input_profile_name)
    return false;

  auto lock = Host::GetSettingsLock();
  Host::Internal::SetGameSettingsLayer(new_interface.get(), lock);
  s_game_settings_interface = std::move(new_interface);

  std::unique_ptr<INISettingsInterface> input_interface;
  if (!input_profile_name.empty())
  {
    std::string filename = GetInputProfilePath(input_profile_name);
    if (FileSystem::FileExists(filename.c_str()))
    {
      INFO_LOG("Loading input profile from '{}'...", Path::GetFileName(filename));
      input_interface = std::make_unique<INISettingsInterface>(std::move(filename));
      if (!input_interface->Load())
      {
        ERROR_LOG("Failed to parse input profile ini '{}'", Path::GetFileName(input_interface->GetFileName()));
        input_interface.reset();
        input_profile_name = {};
      }
    }
    else
    {
      WARNING_LOG("No input profile found (tried '{}')", Path::GetFileName(filename));
      input_profile_name = {};
    }
  }

  Host::Internal::SetInputSettingsLayer(input_interface.get(), lock);
  s_input_settings_interface = std::move(input_interface);
  s_input_profile_name = std::move(input_profile_name);
  return true;
}

void System::ResetSystem()
{
  if (!IsValid())
    return;

  CancelPendingArcadeSave(TRANSLATE_SV("System", "the system was reset"));

  if (!Achievements::ConfirmSystemReset())
    return;

  if (Konami::IsGQActive())
    Konami::ResetGQ();
  if (Konami::IsGVActive())
    Konami::ResetGV();

  if (Achievements::ResetHardcoreMode(false))
  {
    // Make sure pre-existing cheats aren't active after enabling HC mode.
    ClearMAMECheats(true);
    ApplySettings(false);
  }

  if (SonyZN::IsActive())
    SonyZN::PrepareForTimingEpochReset();

  InternalReset();

  if (NamcoSystem10::IsActive())
    NamcoSystem10::Reset();

  // These machine resets schedule or timestamp work against the global timing
  // epoch, so restart them only after InternalReset() has reset that epoch.
  if (KonamiSystem573::IsActive())
    KonamiSystem573::Reset();
  if (NamcoSystem11::IsActive())
    NamcoSystem11::Reset();
  if (NamcoSystem12::IsActive())
    NamcoSystem12::Reset();
  if (SonyZN::IsActive())
    SonyZN::Reset();
  if (KonamiTwinkle::IsActive())
    KonamiTwinkle::Reset();

  // Reset boot mode/reload BIOS if needed.
  const BootMode new_boot_mode =
    g_settings.bios_patch_fast_boot ? BootMode::FastBoot : BootMode::FullBoot;
  if (Error error; !SetBootMode(new_boot_mode, &error))
    ERROR_LOG("Failed to reload BIOS on boot mode change, the system may be unstable: {}", error.GetDescription());

  ResetPerformanceCounters();
  ResetThrottler();
  Host::AddIconOSDMessage("system_reset", ICON_FA_POWER_OFF, TRANSLATE_STR("OSDMessage", "System reset."),
                          Host::OSD_QUICK_DURATION);

  InterruptExecution();
}

void System::PauseSystem(bool paused)
{
  if (paused == IsPaused() || !IsValid())
    return;

  SetState(paused ? State::Paused : State::Running);
  SPU::GetOutputStream()->SetPaused(paused);

  if (paused)
  {
    // Make sure the GPU is flushed, otherwise the VB might still be mapped.
    g_gpu->FlushRender();

    FullscreenUI::OnSystemPaused();

    InputManager::UpdateHostMouseMode();


    if (g_settings.inhibit_screensaver)
      PlatformMisc::ResumeScreensaver();

#ifdef ENABLE_GDB_SERVER
    GDBServer::OnSystemPaused();
#endif

    Host::OnSystemPaused();
    Host::OnIdleStateChanged();
    UpdateDisplayVSync();
    InvalidateDisplay();
  }
  else
  {
    FullscreenUI::OnSystemResumed();

    InputManager::UpdateHostMouseMode();


    if (g_settings.inhibit_screensaver)
      PlatformMisc::SuspendScreensaver();

#ifdef ENABLE_GDB_SERVER
    GDBServer::OnSystemResumed();
#endif

    Host::OnSystemResumed();
    Host::OnIdleStateChanged();

    UpdateDisplayVSync();
    ResetPerformanceCounters();
    ResetThrottler();
  }
}

bool System::SaveResumeState(Error* error)
{
  if (!CheckSaveStateSupport(error))
    return false;

  if (s_running_game_serial.empty())
  {
    Error::SetStringView(error, "Cannot save resume state without serial.");
    return false;
  }

  const std::string path(GetGameSaveStateFileName(s_running_game_serial, -1));
  return SaveState(path.c_str(), error, false);
}

bool System::BootSystem(SystemBootParameters parameters, Error* error)
{
  Assert(s_state == State::Shutdown);
  ClearActiveVideoTiming();
  Arcade::Output::Reset();

  std::optional<Arcade::BootContext> arcade_boot_context;
  std::unique_ptr<Arcade::MachineHandler> arcade_machine_handler;
  Arcade::VideoTimingStandard arcade_video_timing = Arcade::VideoTimingStandard::Invalid;
  if (!parameters.save_state.empty() && parameters.boot_intent == SystemBootIntent::InternalCompatibility)
  {
    // loading a state, so pull the media path from the save state to avoid a double change
    std::string state_media(GetMediaPathFromSaveState(parameters.save_state.c_str()));
    if (FileSystem::FileExists(state_media.c_str()))
      parameters.filename = std::move(state_media);
  }

  if (parameters.boot_intent == SystemBootIntent::PublicArcade)
  {
    Path::ToNativePath(&parameters.filename);
    Path::Canonicalize(&parameters.filename);
  }

  if (parameters.filename.empty())
    INFO_LOG("Boot Filename: <BIOS/Shell>");
  else
    INFO_LOG("Boot Filename: {}", parameters.filename);

  const Arcade::Database::GameDefinition* arcade_game = nullptr;
  if (parameters.boot_intent == SystemBootIntent::PublicArcade)
  {
    if (parameters.filename.empty())
    {
      Error::SetStringView(error, "An ArcadeDuck arcade set archive or G-Net CHD is required for a public launch.");
      return false;
    }
    if (!FileSystem::FileExists(parameters.filename.c_str()))
    {
      Error::SetStringFmt(error, "Arcade launch path '{}' does not exist.", parameters.filename);
      return false;
    }
    if (!Arcade::Database::IsArchivePath(parameters.filename) &&
        !StringUtil::EqualNoCase(Path::GetExtension(parameters.filename), "chd"))
    {
      Error::SetStringFmt(error, "File '{}' is not a supported ArcadeDuck arcade archive or G-Net CHD.", parameters.filename);
      return false;
    }

    const std::string real_path(Path::RealPath(parameters.filename));
    if (!real_path.empty())
      parameters.filename = real_path;

    const Arcade::Database::GameDefinition* const archive_game =
      Arcade::Database::IdentifyGamePath(parameters.filename);
    if (!archive_game)
    {
      Error::SetStringFmt(error, "File '{}' is not a recognized ArcadeDuck archive or G-Net CHD.",
                          Path::GetFileName(parameters.filename));
      return false;
    }

    arcade_game = archive_game;
    if (!parameters.arcade_game_id.empty())
    {
      arcade_game = Arcade::Database::GetGame(parameters.arcade_game_id);
      if (!arcade_game)
      {
        Error::SetStringFmt(error, "Arcade game '{}' is not present in arcadedb.yaml.", parameters.arcade_game_id);
        return false;
      }

      if (!Arcade::Database::IsArchivePath(parameters.filename) && arcade_game != archive_game)
      {
        Error::SetStringFmt(error, "G-Net CHD '{}' belongs to '{}', not '{}'.",
                            Path::GetFileName(parameters.filename), archive_game->id, arcade_game->id);
        return false;
      }

      const Arcade::Database::GameDefinition* current = arcade_game;
      for (size_t depth = 0; current && current->id != archive_game->id && depth < Arcade::Database::GetGames().size();
           depth++)
      {
        current = current->parent.empty() ? nullptr : Arcade::Database::GetGame(current->parent);
      }

      if (!current || current->id != archive_game->id)
      {
        Error::SetStringFmt(error, "Arcade game '{}' cannot be launched from archive '{}'.", arcade_game->id,
                            Path::GetFileName(parameters.filename));
        return false;
      }
    }
  }
  else if (Arcade::Database::IsArchivePath(parameters.filename))
  {
    arcade_game = Arcade::Database::IdentifyArchive(parameters.filename);
    if (!arcade_game)
    {
      Error::SetStringFmt(error, "Arcade archive '{}' is not present in arcadedb.yaml.",
                          Path::GetFileName(parameters.filename));
      return false;
    }
  }
  else if (const auto* game = Arcade::Database::IdentifyGNetCHD(parameters.filename))
  {
    arcade_game = game;
  }

  if (arcade_game)
  {
    const Arcade::Database::SystemDefinition* const arcade_system = Arcade::Database::GetSystem(arcade_game->system_id);
    if (!arcade_system)
    {
      Error::SetStringFmt(error, "Arcade game '{}' references unknown system '{}'.", arcade_game->id,
                          arcade_game->system_id);
      return false;
    }

    parameters.boot_classification = SystemBootClassification::Arcade;
    arcade_boot_context.emplace(
      Arcade::BuildBootContext(parameters.filename, *arcade_game, *arcade_system, EmuFolders::NVRAM));
    Arcade::Output::SetContext(arcade_boot_context->canonical_game_id, arcade_boot_context->system_id);

    INFO_LOG("ArcadeDatabase.Loader candidate_archive='{}' canonical_set='{}' title='{}' system='{}' handler='{}'",
             parameters.filename, arcade_game->id, arcade_game->title, arcade_system->name,
             arcade_system->machine_handler);

    arcade_machine_handler = Arcade::CreateMachineHandler(arcade_boot_context->machine_handler_id);
    if (!arcade_machine_handler)
    {
      Error::SetStringFmt(error, "Arcade machine handler '{}' is not registered for game '{}'.",
                          arcade_system->machine_handler, arcade_game->id);
      return false;
    }

    arcade_video_timing = arcade_machine_handler->GetVideoTiming();
    if (arcade_video_timing == Arcade::VideoTimingStandard::Invalid)
    {
      Error::SetStringFmt(error,
                          "Arcade machine handler '{}' returned invalid video timing for game '{}' on system '{}'.",
                          arcade_system->machine_handler, arcade_game->id, arcade_system->id);
      return false;
    }

    Arcade::ClearROMArchiveCache();
    Arcade::ResetModifiedGameFiles();
    const bool preflight_succeeded = arcade_machine_handler->Preflight(*arcade_boot_context, error);
    Arcade::ClearROMArchiveCache();
    if (!preflight_succeeded)
    {
      // Loader errors list only the archives that exist, so name a missing firmware archive here. Only for a failure on a
      // firmware ROM: games that carry their firmware fail on other files without needing the BIOS folder.
      const Arcade::Database::FirmwareDefinition* const firmware = arcade_boot_context->firmware_definition;
      if (firmware && error &&
          std::any_of(firmware->roms.begin(), firmware->roms.end(),
                      [description = error->GetDescription()](const Arcade::Database::ROMDefinition& rom) {
                        return description.find(fmt::format("'{}'", rom.name)) != std::string::npos;
                      }))
      {
        const std::string_view firmware_title = Path::GetFileTitle(firmware->archive_name);
        const std::vector<std::string> paths = Arcade::GetFirmwareArchiveSearchPaths(
          parameters.filename, *arcade_game, EmuFolders::Bios, firmware->archive_name);
        if (std::none_of(paths.begin(), paths.end(), [firmware_title](const std::string& path) {
              return StringUtil::EqualNoCase(Path::GetFileTitle(path), firmware_title);
            }))
        {
          Error::AddSuffixFmt(error, "\nFirmware archive '{}' was not found in the BIOS folder '{}'.",
                              firmware->archive_name, EmuFolders::Bios);
        }
      }
      return false;
    }
  }

  const bool supports_save_states =
    !arcade_machine_handler || arcade_machine_handler->SupportsSaveStates(*arcade_boot_context->game_definition);
  if (!parameters.save_state.empty() && !supports_save_states)
  {
    Error::SetStringView(error, SAVE_STATE_UNSUPPORTED_MESSAGE);
    return false;
  }

  s_state = State::Starting;
  s_startup_cancelled.store(false);
  s_keep_gpu_device_on_shutdown = static_cast<bool>(g_gpu_device);
  s_region = g_settings.region;
  Host::OnSystemStarting();

  // Load CD image up and detect region.
  std::unique_ptr<CDImage> disc;
  DiscRegion disc_region = DiscRegion::NonPS1;
  BootMode boot_mode = BootMode::FullBoot;
  if (!parameters.filename.empty() && parameters.boot_classification == SystemBootClassification::Standard)
  {
    INFO_LOG("Loading CD image '{}'...", Path::GetFileName(parameters.filename));
    disc = CDImage::Open(parameters.filename.c_str(), g_settings.cdrom_load_image_patches, error);
    if (!disc)
    {
      Error::AddPrefixFmt(error, "Failed to open CD image '{}':\n", Path::GetFileName(parameters.filename));
      s_state = State::Shutdown;
      Host::OnSystemDestroyed();
      Host::OnIdleStateChanged();
      return false;
    }

    disc_region = GetRegionForImage(disc.get());
    if (s_region == ConsoleRegion::Auto)
    {
      if (disc_region != DiscRegion::Other)
      {
        s_region = GetConsoleRegionForDiscRegion(disc_region);
        INFO_LOG("Auto-detected console {} region for '{}' (region {})", Settings::GetConsoleRegionName(s_region),
                 parameters.filename, Settings::GetDiscRegionName(disc_region));
      }
      else
      {
        s_region = ConsoleRegion::NTSC_U;
        WARNING_LOG("Could not determine console region for disc region {}. Defaulting to {}.",
                    Settings::GetDiscRegionName(disc_region), Settings::GetConsoleRegionName(s_region));
      }
    }

    if (g_settings.bios_patch_fast_boot)
    {
      if (disc_region == DiscRegion::NonPS1)
        ERROR_LOG("Not fast booting non-PS1 disc.");
      else
        boot_mode = BootMode::FastBoot;
    }
  }
  else if (parameters.boot_classification == SystemBootClassification::Standard)
  {
    // Default to NTSC for BIOS boot.
    if (s_region == ConsoleRegion::Auto)
      s_region = ConsoleRegion::NTSC_U;
  }

  if (parameters.boot_classification == SystemBootClassification::Standard)
    INFO_LOG("Compatibility Region: {}", Settings::GetConsoleRegionName(s_region));

  // Update running game, this will apply settings as well.
  UpdateRunningGame(disc ? disc->GetFileName().c_str() : parameters.filename.c_str(), disc.get(), true, arcade_game);

  // Check for SBI.
  if (!CheckForSBIFile(disc.get(), error))
  {
    s_state = State::Shutdown;
    ClearRunningGame();
    Host::OnSystemDestroyed();
    Host::OnIdleStateChanged();
    return false;
  }

  // Check for resuming with hardcore mode.
  if (parameters.disable_achievements_hardcore_mode)
    Achievements::DisableHardcoreMode();
  if (!parameters.save_state.empty() && Achievements::IsHardcoreModeActive())
  {
    bool cancelled;
    if (FullscreenUI::IsInitialized())
    {
      Achievements::ConfirmHardcoreModeDisableAsync(TRANSLATE("Achievements", "Resuming state"),
                                                    [parameters = std::move(parameters)](bool approved) mutable {
                                                      if (approved)
                                                      {
                                                        parameters.disable_achievements_hardcore_mode = true;
                                                        BootSystem(std::move(parameters), nullptr);
                                                      }
                                                    });
      cancelled = true;
    }
    else
    {
      cancelled = !Achievements::ConfirmHardcoreModeDisable(TRANSLATE("Achievements", "Resuming state"));
    }

    if (cancelled)
    {
      s_state = State::Shutdown;
      ClearRunningGame();
      Host::OnSystemDestroyed();
      Host::OnIdleStateChanged();

      // Technically a failure, but user-initiated. Returning false here would try to display a non-existent error.
      return true;
    }
  }

  // Arcade boards supply and install their own BIOS after Bus initialization.
  if (parameters.boot_classification == SystemBootClassification::Standard && !SetBootMode(boot_mode, error))
  {
    s_state = State::Shutdown;
    ClearRunningGame();
    Host::OnSystemDestroyed();
    Host::OnIdleStateChanged();
    return false;
  }

  const u32 configured_ram_size = g_settings.enable_8mb_ram ? Bus::RAM_8MB_SIZE : Bus::RAM_2MB_SIZE;
  const u32 ram_size = arcade_machine_handler ?
                         arcade_machine_handler->GetRAMSizeOverride().value_or(configured_ram_size) :
                         configured_ram_size;
  s_save_states_supported = supports_save_states;
  s_memory_states_supported = !arcade_machine_handler;

  if (arcade_machine_handler)
  {
    DebugAssert(arcade_boot_context.has_value());
    s_active_video_timing = arcade_video_timing;
    s_active_video_timing_is_arcade = true;
    INFO_LOG("Arcade video timing game='{}' system='{}' handler='{}' standard='{}'.",
             arcade_boot_context->canonical_game_id, arcade_boot_context->system_id,
             arcade_boot_context->machine_handler_id,
             IsPALVideoTiming() ? "PAL-derived" : "NTSC-derived");
  }
  else
  {
    SetActiveVideoTimingForConsoleRegion(s_region);
  }

  // Reset pre-construction hardware clock profiles on every boot. Individual
  // arcade handlers may replace these defaults in PrepareSharedHardware().
  SetMachineCPUClockRatio(1, 1);
  SPU::SetHardwareClockRatio(1, 1);

  // Shared GPU/SPU/system construction occurs inside Initialize(), so select
  // all board-specific hardware profiles before those devices are created.
  if (arcade_machine_handler)
    arcade_machine_handler->PrepareSharedHardware();
  else
    GPU::SetGQMode(false);

  // Component setup.
  if (!Initialize(parameters.force_software_renderer, ram_size, error))
  {
    ClearActiveVideoTiming();
    s_boot_mode = System::BootMode::None;
    s_state = State::Shutdown;
    ClearRunningGame();
    Host::OnSystemDestroyed();
    Host::OnIdleStateChanged();
    return false;
  }

  if (arcade_machine_handler)
  {
    DebugAssert(arcade_boot_context.has_value());
    if (!arcade_machine_handler->Initialize(*arcade_boot_context, error))
    {
      DestroySystem();
      return false;
    }

    if (const BIOS::Image* const bios_identity = arcade_machine_handler->GetBIOSImageForSystemIdentity())
    {
      s_bios_hash = bios_identity->hash;
      s_bios_image_info = bios_identity->info;
    }

    s_boot_mode = BootMode::FullBoot;
    s_running_game_path = arcade_boot_context->archive_path;
    s_running_game_serial = arcade_boot_context->canonical_game_id;
    s_running_game_title = arcade_boot_context->game_definition->title;

    if (supports_save_states)
    {
      s_arcade_handler_id = arcade_boot_context->machine_handler_id;
      s_arcade_archive_base = Path::GetFileTitle(arcade_boot_context->archive_path);
      s_arcade_identity_record = BuildArcadeIdentityRecord(*arcade_boot_context);
      s_arcade_machine_handler = std::move(arcade_machine_handler);
    }
  }

  // Attach boot media.
  if (disc)
    CDROM::InsertMedia(std::move(disc), disc_region);

  // Publish the final running identity after every boot classification has completed.
  // Platform loaders may replace the preliminary path, serial, or title during startup.
  UpdateRichPresence(false);
  Host::OnGameChanged(s_running_game_path, s_running_game_serial, s_running_game_title);

  InternalReset();

  // Texture replacement preloading.
  // TODO: Move this and everything else below OnSystemStarted().
  TextureReplacements::SetGameID(s_running_game_serial);

  // Good to go.
  s_state = State::Running;
  SPU::GetOutputStream()->SetPaused(false);

  FullscreenUI::OnSystemStarted();

  InputManager::UpdateHostMouseMode();

  if (g_settings.inhibit_screensaver)
    PlatformMisc::SuspendScreensaver();

#ifdef ENABLE_GDB_SERVER
  if (g_settings.debugging.enable_gdb_server)
    GDBServer::Initialize(g_settings.debugging.gdb_server_port);
#endif

  Host::OnSystemStarted();
  Host::OnIdleStateChanged();

  if (arcade_boot_context.has_value() && !Arcade::GetModifiedGameFiles().empty())
  {
    Host::AddIconOSDMessage(
      "modified_game_files", ICON_EMOJI_WARNING,
      TRANSLATE_PLURAL_STR("System", "%n modified game file(s) loaded. Modified game files are not supported.", "",
                           static_cast<int>(Arcade::GetModifiedGameFiles().size())),
      Host::OSD_WARNING_DURATION);
  }

  // try to load the state, if it fails, bail out. A refused arcade state keeps the freshly booted machine, since
  // the refusal has already been shown to the user.
  if (!parameters.save_state.empty() && !LoadState(parameters.save_state.c_str(), error, false) &&
      !(s_arcade_machine_handler && s_load_rejection_reported))
  {
    Error::AddPrefixFmt(error, "Failed to load save state file '{}' for booting:\n",
                        Path::GetFileName(parameters.save_state));
    DestroySystem();
    return false;
  }

  if (g_settings.cdrom_load_image_to_ram)
    CDROM::PrecacheMedia();

  if (parameters.start_media_capture)
    StartMediaCapture({});

  if (g_settings.start_paused || parameters.override_start_paused.value_or(false))
    PauseSystem(true);

  UpdateSpeedLimiterState();
  ResetPerformanceCounters();
  return true;
}

bool System::Initialize(bool force_software_renderer, u32 ram_size, Error* error)
{
  g_ticks_per_second = ScaleTicksToOverclock(MASTER_CLOCK);
  s_max_slice_ticks = ScaleTicksToOverclock(MASTER_CLOCK / 10);
  s_frame_number = 1;
  s_internal_frame_number = 1;

  s_target_speed = g_settings.emulation_speed;
  s_throttle_frequency = 60.0f;
  s_frame_period = 0;
  s_next_frame_time = 0;
  s_turbo_enabled = false;
  s_fast_forward_enabled = false;

  s_rewind_load_frequency = -1;
  s_rewind_load_counter = -1;
  s_rewinding_first_save = true;

  s_average_frame_time_accumulator = 0.0f;
  s_minimum_frame_time_accumulator = 0.0f;
  s_maximum_frame_time_accumulator = 0.0f;

  s_vps = 0.0f;
  s_fps = 0.0f;
  s_speed = 0.0f;
  s_minimum_frame_time = 0.0f;
  s_maximum_frame_time = 0.0f;
  s_average_frame_time = 0.0f;
  s_cpu_thread_usage = 0.0f;
  s_cpu_thread_time = 0.0f;
  s_sw_thread_usage = 0.0f;
  s_sw_thread_time = 0.0f;
  s_average_gpu_time = 0.0f;
  s_accumulated_gpu_time = 0.0f;
  s_gpu_usage = 0.0f;
  s_last_frame_number = 0;
  s_last_internal_frame_number = 0;
  s_last_guest_frame_number = s_guest_frame_number;
  s_last_global_tick_counter = 0;
  s_presents_since_last_update = 0;
  s_last_cpu_time = 0;
  s_fps_timer.Reset();
  s_frame_timer.Reset();
  s_frame_time_history.fill(0.0f);
  s_frame_time_history_pos = 0;

  TimingEvents::Initialize();

  CPU::Initialize();

  if (!Bus::Initialize(ram_size))
  {
    CPU::Shutdown();
    return false;
  }

  CPU::CodeCache::Initialize();

  if (!CreateGPU(force_software_renderer ? GPURenderer::Software : g_settings.gpu_renderer, false, error))
  {
    Bus::Shutdown();
    CPU::Shutdown();
    return false;
  }

  GTE::UpdateAspectRatio();

  if (g_settings.gpu_pgxp_enable)
    CPU::PGXP::Initialize();

  // Was startup cancelled? (e.g. shading compilers took too long and the user closed the application)
  if (IsStartupCancelled())
  {
    g_gpu.reset();
    if (!s_keep_gpu_device_on_shutdown)
    {
      Host::ReleaseGPUDevice();
      Host::ReleaseRenderWindow();
    }
    if (g_settings.gpu_pgxp_enable)
      CPU::PGXP::Shutdown();
    CPU::Shutdown();
    Bus::Shutdown();
    return false;
  }

  DMA::Initialize();
  CDROM::Initialize();
  Timers::Initialize();
  SPU::Initialize();
  MDEC::Initialize();
  SIO::Initialize();
  PostProcessing::Initialize();

  s_cpu_thread_handle = Threading::ThreadHandle::GetForCallingThread();

  UpdateThrottlePeriod();
  UpdateMemorySaveStateSettings();
  return true;
}

void System::DestroySystem()
{
  DebugAssert(!s_system_executing);
  if (s_state == State::Shutdown)
    return;

  CancelPendingArcadeSave(TRANSLATE_SV("System", "the game was closed"));

  if (s_media_capture)
    StopMediaCapture();

  s_undo_load_state.reset();

#ifdef ENABLE_GDB_SERVER
  GDBServer::Shutdown();
#endif

  Host::ClearOSDMessages();

  PostProcessing::Shutdown();

  SaveStateSelectorUI::Clear();
  FullscreenUI::OnSystemDestroyed();

  InputManager::UpdateHostMouseMode();

  if (g_settings.inhibit_screensaver)
    PlatformMisc::ResumeScreensaver();

  SetTimerResolutionIncreased(false);

  s_cpu_thread_usage = {};

  ClearMemorySaveStates();
  ClearMAMECheats(false);

  TextureReplacements::Shutdown();

  // Publish an inactive state before board/device teardown. This is also the
  // safety behavior future external-output transports will inherit.
  Arcade::Output::ClearValues();
  Arcade::Output::Shutdown();

  SIO::Shutdown();
  MDEC::Shutdown();
  SPU::Shutdown();
  Timers::Shutdown();
  CDROM::Shutdown();
  g_gpu.reset();
  Konami::ShutdownGQ();
  NamcoSystem10::Shutdown();
  KonamiTwinkle::Shutdown();
  KonamiSystem573::Shutdown();
  NamcoSystem11::Shutdown();
  NamcoSystem12::Shutdown();
  SonyZN::Shutdown();
  DMA::Shutdown();
  CPU::PGXP::Shutdown();
  CPU::CodeCache::Shutdown();
  Konami::ShutdownGV();
  Bus::Shutdown();
  CPU::Shutdown();
  TimingEvents::Shutdown();
  ClearRunningGame();

  // Restore present-all-frames behavior.
  if (s_keep_gpu_device_on_shutdown && g_gpu_device)
  {
    UpdateDisplayVSync();
  }
  else
  {
    Host::ReleaseGPUDevice();
    Host::ReleaseRenderWindow();
  }

  s_bios_hash = {};
  s_bios_image_info = nullptr;
  s_boot_mode = BootMode::None;
  ClearActiveVideoTiming();

  s_state = State::Shutdown;

  Host::OnSystemDestroyed();
  Host::OnIdleStateChanged();
}

void System::ClearRunningGame()
{
  UpdateSessionTime(s_running_game_serial);

  s_running_game_serial.clear();
  s_running_game_path.clear();
  s_running_game_title.clear();
  s_running_game_entry = nullptr;
  s_running_game_hash = 0;
  s_save_states_supported = true;
  s_memory_states_supported = true;
  s_arcade_machine_handler.reset();
  s_arcade_handler_id.clear();
  s_arcade_archive_base.clear();
  s_arcade_identity_record.clear();

  Host::OnGameChanged(s_running_game_path, s_running_game_serial, s_running_game_title);

  Achievements::GameChanged(s_running_game_path, nullptr);

  UpdateRichPresence(true);
}

void System::Execute()
{
  for (;;)
  {
    switch (s_state)
    {
      case State::Running:
      {
        s_system_executing = true;

        // TODO: Purge reset/restore
        g_gpu->RestoreDeviceContext();
        TimingEvents::CommitLeftoverTicks();

        if (s_rewind_load_counter >= 0)
          DoRewind();
        else
          CPU::Execute();

        s_system_executing = false;
        if (s_frame_host_work_after_exit)
        {
          s_frame_host_work_after_exit = false;
          RunFrameHostWork();
        }
        continue;
      }

      case State::Stopping:
      {
        DestroySystem();
        return;
      }

      case State::Paused:
      default:
        return;
    }
  }
}

void System::FrameDone()
{
  s_frame_number++;

  // Vertex buffer is shared, need to flush what we have.
  g_gpu->FlushRender();

  // Generate any pending samples from the SPU before sleeping, this way we reduce the chances of underruns.
  // TODO: when running ahead, we can skip this (and the flush above)
  SPU::GeneratePendingSamples();

  if (s_mame_cheat_runtime && !Achievements::IsHardcoreModeActive())
    s_mame_cheat_runtime->FrameUpdate();

  if (Achievements::IsActive())
    Achievements::FrameUpdate();

  if (NamcoSystem12::BeginMainBoardReset())
  {
    std::vector<u8> preserved_ram;
    if (Bus::g_ram && Bus::g_ram_size != 0)
      preserved_ram.assign(Bus::g_ram, Bus::g_ram + Bus::g_ram_size);

    INFO_LOG("Namco System 12 requested RAM-preserving main-board reset ({} bytes).",
             preserved_ram.size());

    InternalReset();

    if (!preserved_ram.empty() && Bus::g_ram && Bus::g_ram_size == preserved_ram.size())
      std::memcpy(Bus::g_ram, preserved_ram.data(), preserved_ram.size());

    NamcoSystem12::EndMainBoardReset();
    ResetPerformanceCounters();
    ResetThrottler();
    InterruptExecution();
    return;
  }
  if (NamcoSystem11::BeginMainBoardReset())
  {
    INFO_LOG("Namco System 11 full board reset requested by C76.");
    InternalReset();
    NamcoSystem11::EndMainBoardReset();
    ResetPerformanceCounters();
    ResetThrottler();
    InterruptExecution();
    return;
  }

  if (SonyZN::BeginMainBoardReset())
  {
    INFO_LOG("Sony ZN full board reset requested by Taito MB3773.");
    SonyZN::PrepareForTimingEpochReset();
    InternalReset();
    SonyZN::EndMainBoardReset();
    ResetPerformanceCounters();
    ResetThrottler();
    InterruptExecution();
    return;
  }

  if (SonyZN::IsActive())
    SonyZN::ProcessFrame();

  if (KonamiSystem573::IsActive())
    KonamiSystem573::ProcessFrame();

  if (KonamiTwinkle::IsActive() && KonamiTwinkle::ProcessFrame())
  {
    ResetSystem();
    return;
  }

  if (Konami::IsGVActive() && Konami::ProcessGVFrame())
  {
    ResetSystem();
    return;
  }

  if (NamcoSystem10::IsActive() && NamcoSystem10::ProcessFrame())
  {
    ResetSystem();
    return;
  }

#if ENABLE_DISCORD_PRESENCE
  PollDiscordPresence();
#endif

#ifdef ENABLE_SOCKET_MULTIPLEXER
  if (s_socket_multiplexer)
    s_socket_multiplexer->PollEventsWithTimeout(0);
#endif

  Host::FrameDone();

  if (s_frame_step_request)
  {
    s_frame_step_request = false;
    PauseSystem(true);
  }

  // Save states for rewind and runahead.
  if (s_rewind_save_counter >= 0)
  {
    if (s_rewind_save_counter == 0)
    {
      SaveRewindState();
      s_rewind_save_counter = s_rewind_save_frequency;
    }
    else
    {
      s_rewind_save_counter--;
    }
  }
  else if (s_runahead_frames > 0)
  {
    // We don't want to poll during replay, because otherwise we'll lose frames.
    if (s_runahead_replay_frames == 0)
    {
      // For runahead, poll input early, that way we can use the remainder of this frame to replay.
      // *technically* this means higher input latency (by less than a frame), but runahead itself
      // counter-acts that.
      Host::PumpMessagesOnCPUThread();
      InputManager::PollSources();
      g_gpu->RestoreDeviceContext();
      CheckForAndExitExecution();
    }

    if (DoRunahead())
    {
      // running ahead, get it done as soon as possible
      return;
    }

    SaveRunaheadState();
  }

  // Kick off media capture early, might take a while.
  if (s_media_capture && s_media_capture->IsCapturingVideo()) [[unlikely]]
  {
    if (s_media_capture->GetVideoFPS() != GetThrottleFrequency()) [[unlikely]]
    {
      const std::string next_capture_path = s_media_capture->GetNextCapturePath();
      INFO_LOG("Video frame rate changed, switching to new capture file {}", Path::GetFileName(next_capture_path));

      const bool was_capturing_audio = s_media_capture->IsCapturingAudio();
      StopMediaCapture();
      if (StartMediaCapture(std::move(next_capture_path), true, was_capturing_audio) &&
          !g_gpu->SendDisplayToMediaCapture(s_media_capture.get())) [[unlikely]]
      {
        StopMediaCapture();
      }
    }
    else
    {
      if (!g_gpu->SendDisplayToMediaCapture(s_media_capture.get())) [[unlikely]]
        StopMediaCapture();
    }
  }

  Common::Timer::Value current_time = Common::Timer::GetCurrentValue();

  // pre-frame sleep accounting (input lag reduction)
  const Common::Timer::Value pre_frame_sleep_until = s_next_frame_time + s_pre_frame_sleep_time;
  s_last_active_frame_time = current_time - s_frame_start_time;
  if (s_pre_frame_sleep)
    AccumulatePreFrameSleepTime();

  // explicit present (frame pacing)
  const bool is_unique_frame = (s_last_presented_internal_frame_number != s_internal_frame_number);
  s_last_presented_internal_frame_number = s_internal_frame_number;

  const bool skip_this_frame = (((s_skip_presenting_duplicate_frames && !is_unique_frame &&
                                  s_skipped_frame_count < MAX_SKIPPED_DUPLICATE_FRAME_COUNT) ||
                                 (!s_optimal_frame_pacing && current_time > s_next_frame_time &&
                                  s_skipped_frame_count < MAX_SKIPPED_TIMEOUT_FRAME_COUNT) ||
                                 g_gpu_device->ShouldSkipPresentingFrame()) &&
                                !s_syncing_to_host_with_vsync && !IsExecutionInterrupted());
  if (!skip_this_frame)
  {
    s_skipped_frame_count = 0;

    const bool throttle_before_present = (s_optimal_frame_pacing && s_throttler_enabled && !IsExecutionInterrupted());
    const bool explicit_present = (throttle_before_present && g_gpu_device->GetFeatures().explicit_present);
    if (explicit_present)
    {
      const bool do_present = PresentDisplay(false, true);
      Throttle(current_time);
      if (do_present)
        g_gpu_device->SubmitPresent();
    }
    else
    {
      if (throttle_before_present)
        Throttle(current_time);

      PresentDisplay(false, false);

      if (!throttle_before_present && s_throttler_enabled && !IsExecutionInterrupted())
        Throttle(current_time);
    }
  }
  else
  {
    DEBUG_LOG("Skipping displaying frame");
    s_skipped_frame_count++;
    if (s_throttler_enabled)
      Throttle(current_time);
  }

  // pre-frame sleep (input lag reduction)
  current_time = Common::Timer::GetCurrentValue();
  if (s_pre_frame_sleep)
  {
    // don't sleep if it's under 1ms, because we're just going to overshoot (or spin).
    if (pre_frame_sleep_until > current_time &&
        Common::Timer::ConvertValueToMilliseconds(pre_frame_sleep_until - current_time) >= 1)
    {
      Common::Timer::SleepUntil(pre_frame_sleep_until, true);
      current_time = Common::Timer::GetCurrentValue();
    }
  }

  s_frame_start_time = current_time;

  // Input poll already done above
  if (s_runahead_frames == 0)
  {
    if (!s_system_executing)
    {
      RunFrameHostWork();
    }
    else if (IsExecutionInterrupted())
    {
      // A board reset requested from an event callback leaves that event loop running on the previous timeline
      // until the next frame end exits execution. Exit here as before, and run the host work once the CPU has
      // stopped, so a queued save or load never sees this point.
      s_frame_host_work_after_exit = true;
      CheckForAndExitExecution();
    }
    else
    {
      TimingEvents::DeferFrameHostWork();
    }
  }

  // The host work above may have shut the system down.
  if (!g_gpu)
    return;

  g_gpu->RestoreDeviceContext();

  // Update perf counters *after* throttling, we want to measure from start-of-frame
  // to start-of-frame, not end-of-frame to end-of-frame (will be noisy due to different
  // amounts of computation happening in each frame).
  System::UpdatePerformanceCounters();
}

void System::RunFrameHostWork()
{
  ProcessPendingArcadeSave();
  Host::PumpMessagesOnCPUThread();

  // A queued shutdown runs from the message pump, and destroys the system at once when the CPU is not executing.
  if (!g_gpu)
    return;

  InputManager::PollSources();
  StepArcadeInputFrame();
  g_gpu->RestoreDeviceContext();
  if (s_system_executing)
    CheckForAndExitExecution();
}

// Arcade controls that move once per frame (rotary counters, trackballs, axis- and button-driven motion, sliders) are
// stepped right after the frame's input poll, so the frame about to run sees input that arrived before it.
void System::StepArcadeInputFrame()
{
  if (NamcoSystem10::IsActive() || NamcoSystem11::IsActive() || NamcoSystem12::IsActive() || SonyZN::IsActive() ||
      KonamiSystem573::IsActive() || KonamiTwinkle::IsActive() || Konami::IsGVActive() || Konami::IsGQActive())
  {
    ArcadeInput::Update();
  }
}

void System::SetThrottleFrequency(float frequency)
{
  if (s_throttle_frequency == frequency)
    return;

  s_throttle_frequency = frequency;
  UpdateThrottlePeriod();
}

void System::UpdateThrottlePeriod()
{
  if (s_target_speed > std::numeric_limits<double>::epsilon())
  {
    const double target_speed = std::max(static_cast<double>(s_target_speed), std::numeric_limits<double>::epsilon());
    s_frame_period =
      Common::Timer::ConvertSecondsToValue(1.0 / (static_cast<double>(s_throttle_frequency) * target_speed));
  }
  else
  {
    s_frame_period = 1;
  }

  ResetThrottler();
}

void System::ResetThrottler()
{
  s_next_frame_time = Common::Timer::GetCurrentValue() + s_frame_period;
  s_pre_frame_sleep_time = 0;
}

void System::Throttle(Common::Timer::Value current_time)
{
  // If we're running too slow, advance the next frame time based on the time we lost. Effectively skips
  // running those frames at the intended time, because otherwise if we pause in the debugger, we'll run
  // hundreds of frames when we resume.
  if (current_time > s_next_frame_time)
  {
    const Common::Timer::Value diff = static_cast<s64>(current_time) - static_cast<s64>(s_next_frame_time);
    s_next_frame_time += (diff / s_frame_period) * s_frame_period + s_frame_period;
    return;
  }

#ifdef ENABLE_SOCKET_MULTIPLEXER
  // If we are using the socket multiplier, and have clients, then use it to sleep instead.
  // That way in a query->response->query->response chain, we don't process only one message per frame.
  if (s_socket_multiplexer && s_socket_multiplexer->HasAnyClientSockets())
  {
    Common::Timer::Value poll_start_time = current_time;
    for (;;)
    {
      const u32 sleep_ms =
        static_cast<u32>(Common::Timer::ConvertValueToMilliseconds(s_next_frame_time - poll_start_time));
      s_socket_multiplexer->PollEventsWithTimeout(sleep_ms);
      poll_start_time = Common::Timer::GetCurrentValue();
      if (poll_start_time >= s_next_frame_time || (!g_settings.display_optimal_frame_pacing && sleep_ms == 0))
        break;
    }
  }
  else
  {
    // Use a spinwait if we undersleep. Linux also seems to do a much better job of waking up at the requested time.
#if !defined(__linux__)
    Common::Timer::SleepUntil(s_next_frame_time, g_settings.display_optimal_frame_pacing);
#else
    Common::Timer::SleepUntil(s_next_frame_time, false);
#endif
  }
#else
  Common::Timer::SleepUntil(s_next_frame_time, false);
#endif

#if 0
  DEV_LOG("Asked for {:.2f} ms, slept for {:.2f} ms, {:.2f} ms late",
          Common::Timer::ConvertValueToMilliseconds(s_next_frame_time - current_time),
          Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - current_time),
          Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - s_next_frame_time));
#endif

  s_next_frame_time += s_frame_period;
}

void System::SingleStepCPU()
{
  CPU::SetSingleStepFlag();

  // If this gets called when the system is executing, we're not going to end up here..
  if (IsPaused())
    PauseSystem(false);
}

void System::IncrementInternalFrameNumber()
{
  s_internal_frame_number++;
}

void System::IncrementGuestFrameNumber()
{
  s_guest_frame_number++;
}

bool System::CreateGPU(GPURenderer renderer, bool is_switching, Error* error)
{
  const RenderAPI api = Settings::GetRenderAPIForRenderer(renderer);

  if (!g_gpu_device ||
      (renderer != GPURenderer::Software && !GPUDevice::IsSameRenderAPI(g_gpu_device->GetRenderAPI(), api)))
  {
    if (g_gpu_device)
    {
      WARNING_LOG("Recreating GPU device, expecting {} got {}", GPUDevice::RenderAPIToString(api),
                  GPUDevice::RenderAPIToString(g_gpu_device->GetRenderAPI()));
      PostProcessing::Shutdown();
    }

    Host::ReleaseGPUDevice();
    if (!Host::CreateGPUDevice(api, error))
    {
      Host::ReleaseRenderWindow();
      return false;
    }

    if (is_switching)
      PostProcessing::Initialize();
  }

  if (renderer == GPURenderer::Software)
    g_gpu = GPU::CreateSoftwareRenderer();
  else
    g_gpu = GPU::CreateHardwareRenderer();

  if (!g_gpu)
  {
    ERROR_LOG("Failed to initialize {} renderer, falling back to software renderer",
              Settings::GetRendererName(renderer));
    Host::AddOSDMessage(
      fmt::format(TRANSLATE_FS("System", "Failed to initialize {} renderer, falling back to software renderer."),
                  Settings::GetRendererName(renderer)),
      Host::OSD_CRITICAL_ERROR_DURATION);
    g_gpu.reset();
    g_gpu = GPU::CreateSoftwareRenderer();
    if (!g_gpu)
    {
      ERROR_LOG("Failed to create fallback software renderer.");
      if (!s_keep_gpu_device_on_shutdown)
      {
        PostProcessing::Shutdown();
        Host::ReleaseGPUDevice();
        Host::ReleaseRenderWindow();
      }
      return false;
    }
  }

  return true;
}

bool System::DoState(StateWrapper& sw, GPUTexture** host_texture, bool update_display, bool is_memory_state)
{
  if (!sw.DoMarker("System"))
    return false;

  sw.Do(&s_region);
  if (sw.IsReading() && !s_active_video_timing_is_arcade)
    SetActiveVideoTimingForConsoleRegion(s_region);
  sw.Do(&s_frame_number);
  sw.Do(&s_internal_frame_number);

  // Don't bother checking this at all for memory states, since they won't have a different BIOS...
  if (!is_memory_state)
  {
    BIOS::ImageInfo::Hash bios_hash = s_bios_hash;
    sw.DoBytesEx(bios_hash.data(), BIOS::ImageInfo::HASH_SIZE, 58, s_bios_hash.data());
    if (bios_hash != s_bios_hash)
    {
      WARNING_LOG("BIOS hash mismatch: System: {} | State: {}", BIOS::ImageInfo::GetHashString(s_bios_hash),
                  BIOS::ImageInfo::GetHashString(bios_hash));
      Host::AddIconOSDMessage(
        "StateBIOSMismatch", ICON_FA_EXCLAMATION_TRIANGLE,
        TRANSLATE_STR("System", "This save state was created with a different BIOS. This may cause stability issues."),
        Host::OSD_WARNING_DURATION);
    }
  }

  if (!sw.DoMarker("CPU") || !CPU::DoState(sw))
    return false;

  if (sw.IsReading())
  {
    if (is_memory_state)
      CPU::CodeCache::InvalidateAllRAMBlocks();
    else
      CPU::CodeCache::Reset();
  }

  // only reset pgxp if we're not runahead-rollbacking. the value checks will save us from broken rendering, and it
  // saves using imprecise values for a frame in 30fps games.
  if (sw.IsReading() && g_settings.gpu_pgxp_enable && !is_memory_state)
    CPU::PGXP::Reset();

  if (!sw.DoMarker("Bus") || !Bus::DoState(sw))
    return false;

  if (!sw.DoMarker("DMA") || !DMA::DoState(sw))
    return false;

  if (!sw.DoMarker("InterruptController") || !InterruptController::DoState(sw))
    return false;

  g_gpu->RestoreDeviceContext();
  if (!sw.DoMarker("GPU") || !g_gpu->DoState(sw, host_texture, update_display))
    return false;

  if (!sw.DoMarker("CDROM") || !CDROM::DoState(sw))
    return false;

  if (!sw.DoMarker("Pad") || !LegacyPadState::DoState(sw))
    return false;

  if (!sw.DoMarker("Timers") || !Timers::DoState(sw))
    return false;

  if (!sw.DoMarker("SPU") || !SPU::DoState(sw))
    return false;

  if (!sw.DoMarker("MDEC") || !MDEC::DoState(sw))
    return false;

  if (!sw.DoMarker("SIO") || !SIO::DoState(sw))
    return false;

  const bool arcade_state = (s_arcade_machine_handler && !is_memory_state);
  if (arcade_state && (!sw.DoMarker("Arcade") || !DoArcadeState(sw)))
    return false;

  if (!sw.DoMarker("Events") || !TimingEvents::DoState(sw, arcade_state))
    return false;

  if (!sw.DoMarker("Overclock"))
    return false;

  bool cpu_overclock_active = g_settings.cpu_overclock_active;
  u32 cpu_overclock_numerator = g_settings.cpu_overclock_numerator;
  u32 cpu_overclock_denominator = g_settings.cpu_overclock_denominator;
  sw.Do(&cpu_overclock_active);
  sw.Do(&cpu_overclock_numerator);
  sw.Do(&cpu_overclock_denominator);

  if (sw.IsReading() && sw.GetVersion() < 72)
  {
    // v71 and older predate the cached SPU clock-domain fields. Their pending
    // TimingEvent timestamps belong to the ratio stored in this Overclock block,
    // so reconstruct that saved domain before any transition to current settings.
    SPU::RestoreLegacyClockDomainFromState(cpu_overclock_active, cpu_overclock_numerator,
                                           cpu_overclock_denominator);
  }

  if (sw.IsReading() && (cpu_overclock_active != g_settings.cpu_overclock_active ||
                         (cpu_overclock_active && (g_settings.cpu_overclock_numerator != cpu_overclock_numerator ||
                                                   g_settings.cpu_overclock_denominator != cpu_overclock_denominator))))
  {
    Host::AddIconOSDMessage(
      "state_overclock_difference", ICON_FA_EXCLAMATION_TRIANGLE,
      fmt::format(TRANSLATE_FS("System", "WARNING: CPU overclock ({}%) was different in save state ({}%)."),
                  g_settings.cpu_overclock_enable ? g_settings.GetCPUOverclockPercent() : 100u,
                  cpu_overclock_active ?
                    Settings::CPUOverclockFractionToPercent(cpu_overclock_numerator, cpu_overclock_denominator) :
                    100u),
      Host::OSD_WARNING_DURATION);
    UpdateOverclock();
  }

  if (!is_memory_state)
  {
    if (sw.GetVersion() >= 56) [[unlikely]]
    {
      if (!sw.DoMarker("Cheevos"))
        return false;

      if (!Achievements::DoState(sw))
        return false;
    }
    else
    {
      // loading an old state without cheevos, so reset the runtime
      Achievements::ResetClient();
    }
  }

  return !sw.HasError();
}

bool System::LoadBIOS(Error* error)
{
  std::optional<BIOS::Image> bios_image = BIOS::GetBIOSImage(s_region, error);
  if (!bios_image.has_value())
    return false;

  s_bios_image_info = bios_image->info;
  s_bios_hash = bios_image->hash;
  if (s_bios_image_info)
    INFO_LOG("Using BIOS: {}", s_bios_image_info->description);
  else
    WARNING_LOG("Using an unknown BIOS: {}", BIOS::ImageInfo::GetHashString(s_bios_hash));

  std::memcpy(Bus::g_bios, bios_image->data.data(), Bus::BIOS_SIZE);
  return true;
}

void System::InternalReset()
{
  if (IsShutdown())
    return;

  // Cabinet outputs are host-visible actuator/lamp state, not persistent machine state.
  // Reset them before the emulated board reinitializes and republishes its outputs.
  Arcade::Output::ClearValues();

  TimingEvents::Reset();
  CPU::Reset();
  CPU::CodeCache::Reset();
  if (g_settings.gpu_pgxp_enable)
    CPU::PGXP::Initialize();

  Bus::Reset();
  DMA::Reset();
  InterruptController::Reset();
  g_gpu->Reset(true);
  CDROM::Reset();
  Timers::Reset();
  SPU::Reset();
  MDEC::Reset();
  SIO::Reset();
  Achievements::ResetClient();
  s_frame_number = 1;
  s_internal_frame_number = 0;
}

bool System::SetBootMode(BootMode new_boot_mode, Error* error)
{
  // Can we actually fast boot? If starting, s_bios_image_info won't be valid.
  const bool can_fast_boot =
    (CDROM::IsMediaPS1Disc() &&
     (s_state == State::Starting || (s_bios_image_info && s_bios_image_info->SupportsFastBoot())));
  const System::BootMode actual_new_boot_mode =
    (new_boot_mode == BootMode::FastBoot) ? (can_fast_boot ? BootMode::FastBoot : BootMode::FullBoot) : new_boot_mode;
  if (actual_new_boot_mode == s_boot_mode)
    return true;

  // Need to reload the BIOS to wipe out the patching.
  if (!LoadBIOS(error))
    return false;

  s_boot_mode = actual_new_boot_mode;
  if (s_boot_mode == BootMode::FastBoot)
  {
    if (s_bios_image_info && s_bios_image_info->SupportsFastBoot())
    {
      // Patch BIOS, this sucks.
      INFO_LOG("Patching BIOS for fast boot.");
      if (!BIOS::PatchBIOSFastBoot(Bus::g_bios, Bus::BIOS_SIZE, s_bios_image_info->fastboot_patch))
        s_boot_mode = BootMode::FullBoot;
    }
    else
    {
      ERROR_LOG("Cannot fast boot, BIOS is incompatible.");
      s_boot_mode = BootMode::FullBoot;
    }
  }

  return true;
}

size_t System::GetMaxSaveStateSize()
{
  // 5 megabytes is sufficient for now, at the moment they're around 4.3MB, or 10.3MB with 8MB RAM enabled.
  static constexpr u32 MAX_2MB_SAVE_STATE_SIZE = 5 * 1024 * 1024;
  static constexpr u32 MAX_8MB_SAVE_STATE_SIZE = 11 * 1024 * 1024;
  const bool is_8mb_ram = (System::IsValid() ? (Bus::g_ram_size > Bus::RAM_2MB_SIZE) : g_settings.enable_8mb_ram);
  const size_t size = is_8mb_ram ? MAX_8MB_SAVE_STATE_SIZE : MAX_2MB_SAVE_STATE_SIZE;

  // Arcade boards can carry large RAM of their own (System 10 MEM(P3) holds 8 MiB).
  const size_t extra = s_arcade_machine_handler ? s_arcade_machine_handler->GetExtraStateSize() : 0;
  return std::min<size_t>(size + extra, SAVE_STATE_HEADER::MAX_SAVE_STATE_SIZE);
}

std::string System::GetMediaPathFromSaveState(const char* path)
{
  SaveStateBuffer buffer;
  auto fp = FileSystem::OpenManagedCFile(path, "rb", nullptr);
  if (fp)
    LoadStateBufferFromFile(&buffer, fp.get(), nullptr, false, true, false, false);

  return std::move(buffer.media_path);
}

bool System::LoadState(const char* path, Error* error, bool save_undo_state)
{
  s_load_rejection_reported = false;
  if (!CheckSaveStateSupport(error))
    return false;

  if (!IsValid())
  {
    Error::SetStringView(error, "System is not booted.");
    return false;
  }

  if (s_arcade_machine_handler)
    return LoadArcadeState(path, error);

  if (Achievements::IsHardcoreModeActive())
  {
    Achievements::ConfirmHardcoreModeDisableAsync(TRANSLATE("Achievements", "Loading state"),
                                                  [path = std::string(path), save_undo_state](bool approved) {
                                                    if (approved)
                                                      LoadState(path.c_str(), nullptr, save_undo_state);
                                                  });
    return true;
  }

  Common::Timer load_timer;

  auto fp = FileSystem::OpenManagedCFile(path, "rb", error);
  if (!fp)
  {
    Error::AddPrefixFmt(error, "Failed to open '{}': ", Path::GetFileName(path));
    return false;
  }

  INFO_LOG("Loading state from '{}'...", path);

  Host::AddIconOSDMessage(
    "load_state", ICON_EMOJI_OPEN_THE_FOLDER,
    fmt::format(TRANSLATE_FS("OSDMessage", "Loading state from '{}'..."), Path::GetFileName(path)),
    Host::OSD_INFO_DURATION);

  if (save_undo_state)
    SaveUndoLoadState();

  SaveStateBuffer buffer;
  if (!LoadStateBufferFromFile(&buffer, fp.get(), error, false, true, false, true) ||
      (buffer.arcade && (Error::SetStringView(error, "This save state belongs to an arcade game."), true)) ||
      !LoadStateFromBuffer(buffer, error, true))
  {
    if (save_undo_state)
      UndoLoadState();

    return false;
  }

  ResetPerformanceCounters();
  ResetThrottler();

  if (IsPaused())
    InvalidateDisplay();

  VERBOSE_LOG("Loading state took {:.2f} msec", load_timer.GetTimeMilliseconds());
  return true;
}

bool System::LoadStateFromBuffer(const SaveStateBuffer& buffer, Error* error, bool update_display)
{
  if (!CheckSaveStateSupport(error))
    return false;

  Assert(IsValid());

  std::unique_ptr<CDImage> media;
  std::unique_ptr<CDImage> old_media = CDROM::RemoveMedia(false);
  std::string_view media_path = buffer.media_path;
  u32 media_subimage_index = buffer.media_subimage_index;
  if (old_media && old_media->GetFileName() == buffer.media_path)
  {
    INFO_LOG("Re-using same media '{}'", buffer.media_path);
    media = std::move(old_media);
  }
  else if (!buffer.media_path.empty())
  {
    Error local_error;
    media = CDImage::Open(buffer.media_path.c_str(), g_settings.cdrom_load_image_patches, error ? error : &local_error);
    if (!media)
    {
      if (old_media)
      {
        Host::AddOSDMessage(
          fmt::format(TRANSLATE_FS("OSDMessage", "Failed to open CD image from save state '{}': {}.\nUsing "
                                                 "existing image '{}', this may result in instability."),
                      buffer.media_path, error ? error->GetDescription() : local_error.GetDescription(),
                      old_media->GetFileName()),
          Host::OSD_CRITICAL_ERROR_DURATION);
        media = std::move(old_media);
        media_path = media->GetFileName();
        media_subimage_index = media->GetCurrentSubImage();
      }
      else
      {
        Error::AddPrefixFmt(error, TRANSLATE_FS("System", "Failed to open CD image '{}' used by save state:\n"),
                            Path::GetFileName(buffer.media_path));
        return false;
      }
    }
  }

  if (media && buffer.version >= 51)
  {
    const u32 num_subimages = media->HasSubImages() ? media->GetSubImageCount() : 1;
    if (media_subimage_index >= num_subimages ||
        (media->HasSubImages() && media->GetCurrentSubImage() != media_subimage_index &&
         !media->SwitchSubImage(media_subimage_index, error)))
    {
      Error::AddPrefixFmt(
        error, TRANSLATE_FS("System", "Failed to switch to subimage {} in CD image '{}' used by save state:\n"),
        media_subimage_index + 1u, Path::GetFileName(media_path));
      return false;
    }
    else
    {
      INFO_LOG("Switched to subimage {} in '{}'", media_subimage_index, buffer.media_path.c_str());
    }
  }

  // Skip updating media if there is none, and none in the state. That way we don't wipe out EXE boot.
  if (media)
    UpdateRunningGame(media_path, media.get(), false);

  CDROM::Reset();
  if (media)
  {
    const DiscRegion region = GetRegionForImage(media.get());
    CDROM::InsertMedia(std::move(media), region);
    if (g_settings.cdrom_load_image_to_ram)
      CDROM::PrecacheMedia();
  }

  ClearMemorySaveStates();

  // Updating game/loading settings can turn on hardcore mode. Catch this.
  Achievements::DisableHardcoreMode();

  StateWrapper sw(buffer.state_data.cspan(0, buffer.state_size), StateWrapper::Mode::Read, buffer.version);
  if (!DoState(sw, nullptr, update_display, false))
  {
    Error::SetStringView(error, "Save state stream is corrupted.");
    return false;
  }

  InterruptExecution();
  ResetPerformanceCounters();
  ResetThrottler();
  return true;
}

bool System::LoadStateBufferFromFile(SaveStateBuffer* buffer, std::FILE* fp, Error* error, bool read_title,
                                     bool read_media_path, bool read_screenshot, bool read_data)
{
  const s64 file_size = FileSystem::FSize64(fp, error);
  if (file_size < 0)
    return false;

  DebugAssert(FileSystem::FTell64(fp) == 0);

  SAVE_STATE_HEADER header;
  if (std::fread(&header, sizeof(header), 1, fp) != 1) [[unlikely]]
  {
    Error::SetErrno(error, "fread() for header failed: ", errno);
    return false;
  }

  if (header.magic != SAVE_STATE_MAGIC && header.magic != ARCADE_SAVE_STATE_MAGIC) [[unlikely]]
  {
    Error::SetStringView(error, "File is not a save state.");
    return false;
  }

  if (header.version < SAVE_STATE_MINIMUM_VERSION)
  {
    Error::SetStringFmt(
      error, TRANSLATE_FS("System", "Save state is incompatible: minimum version is {0} but state is version {1}."),
      SAVE_STATE_MINIMUM_VERSION, header.version);
    return false;
  }

  if (header.version > SAVE_STATE_VERSION)
  {
    Error::SetStringFmt(
      error, TRANSLATE_FS("System", "Save state is incompatible: maximum version is {0} but state is version {1}."),
      SAVE_STATE_VERSION, header.version);
    return false;
  }

  // Validate offsets.
  if ((static_cast<s64>(header.offset_to_media_path) + header.media_path_length) > file_size ||
      (static_cast<s64>(header.offset_to_screenshot) + header.screenshot_compressed_size) > file_size ||
      header.screenshot_width >= 32768 || header.screenshot_height >= 32768 ||
      (static_cast<s64>(header.offset_to_data) + header.data_compressed_size) > file_size ||
      header.data_uncompressed_size > SAVE_STATE_HEADER::MAX_SAVE_STATE_SIZE ||
      (header.magic == ARCADE_SAVE_STATE_MAGIC && header.media_path_length > Arcade::SaveState::MAX_METADATA_SIZE))
    [[unlikely]]
  {
    Error::SetStringView(error, "Save state header is corrupted.");
    return false;
  }

  buffer->version = header.version;
  buffer->arcade = (header.magic == ARCADE_SAVE_STATE_MAGIC);

  if (read_title)
  {
    buffer->title.assign(header.title, StringUtil::Strnlen(header.title, std::size(header.title)));
    buffer->serial.assign(header.serial, StringUtil::Strnlen(header.serial, std::size(header.serial)));
  }

  // Read media path, or the arcade metadata stored in its place.
  if (read_media_path)
  {
    buffer->media_subimage_index = header.media_subimage_index;
    void* dst;
    if (buffer->arcade)
    {
      buffer->media_path.clear();
      buffer->arcade_metadata.resize(header.media_path_length);
      dst = buffer->arcade_metadata.data();
    }
    else
    {
      buffer->media_path.resize(header.media_path_length);
      dst = buffer->media_path.data();
    }

    if (header.media_path_length > 0)
    {
      if (!FileSystem::FSeek64(fp, header.offset_to_media_path, SEEK_SET, error)) [[unlikely]]
        return false;

      if (std::fread(dst, header.media_path_length, 1, fp) != 1) [[unlikely]]
      {
        Error::SetErrno(error, "fread() for media path failed: ", errno);
        return false;
      }
    }
  }

  // Read screenshot if requested.
  if (read_screenshot)
  {
    buffer->screenshot.SetSize(header.screenshot_width, header.screenshot_height);
    const u32 uncompressed_size = buffer->screenshot.GetPitch() * buffer->screenshot.GetHeight();
    const u32 compressed_size = (header.version >= 69) ? header.screenshot_compressed_size : uncompressed_size;
    const SAVE_STATE_HEADER::CompressionType compression_type =
      (header.version >= 69) ? static_cast<SAVE_STATE_HEADER::CompressionType>(header.screenshot_compression_type) :
                               SAVE_STATE_HEADER::CompressionType::None;
    if (!ReadAndDecompressStateData(
          fp, std::span<u8>(reinterpret_cast<u8*>(buffer->screenshot.GetPixels()), uncompressed_size),
          header.offset_to_screenshot, compressed_size, compression_type, error)) [[unlikely]]
    {
      return false;
    }
  }

  // Decompress state data.
  if (read_data)
  {
    buffer->state_data.resize(header.data_uncompressed_size);
    buffer->state_size = header.data_uncompressed_size;
    if (!ReadAndDecompressStateData(fp, buffer->state_data.span(), header.offset_to_data, header.data_compressed_size,
                                    static_cast<SAVE_STATE_HEADER::CompressionType>(header.data_compression_type),
                                    error)) [[unlikely]]
    {
      return false;
    }
  }

  return true;
}

bool System::ReadAndDecompressStateData(std::FILE* fp, std::span<u8> dst, u32 file_offset, u32 compressed_size,
                                        SAVE_STATE_HEADER::CompressionType method, Error* error)
{
  if (!FileSystem::FSeek64(fp, file_offset, SEEK_SET, error))
    return false;

  if (method == SAVE_STATE_HEADER::CompressionType::None)
  {
    // Feed through.
    if (std::fread(dst.data(), dst.size(), 1, fp) != 1) [[unlikely]]
    {
      Error::SetErrno(error, "fread() failed: ", errno);
      return false;
    }

    return true;
  }

  DynamicHeapArray<u8> compressed_data(compressed_size);
  if (std::fread(compressed_data.data(), compressed_data.size(), 1, fp) != 1)
  {
    Error::SetErrno(error, "fread() failed: ", errno);
    return false;
  }

  if (method == SAVE_STATE_HEADER::CompressionType::Deflate)
  {
    uLong source_len = compressed_size;
    uLong dest_len = static_cast<uLong>(dst.size());
    const int err = uncompress2(dst.data(), &dest_len, compressed_data.data(), &source_len);
    if (err != Z_OK) [[unlikely]]
    {
      Error::SetStringFmt(error, "uncompress2() failed: ", err);
      return false;
    }
    else if (dest_len < dst.size()) [[unlikely]]
    {
      Error::SetStringFmt(error, "Only decompressed {} of {} bytes", dest_len, dst.size());
      return false;
    }

    if (source_len < compressed_size) [[unlikely]]
      WARNING_LOG("Only consumed {} of {} compressed bytes", source_len, compressed_size);

    return true;
  }
  else if (method == SAVE_STATE_HEADER::CompressionType::Zstandard)
  {
    const size_t result = ZSTD_decompress(dst.data(), dst.size(), compressed_data.data(), compressed_size);
    if (ZSTD_isError(result)) [[unlikely]]
    {
      const char* errstr = ZSTD_getErrorString(ZSTD_getErrorCode(result));
      Error::SetStringFmt(error, "ZSTD_decompress() failed: {}", errstr ? errstr : "<unknown>");
      return false;
    }
    else if (result < dst.size())
    {
      Error::SetStringFmt(error, "Only decompressed {} of {} bytes", result, dst.size());
      return false;
    }

    return true;
  }
  else [[unlikely]]
  {
    Error::SetStringView(error, "Unknown method.");
    return false;
  }
}

// Writes a copy of an existing save to its .bak name. The save itself stays at its path until a new one replaces it.
// The copy is a new file, so it stays writable when the save is read-only and the next backup can replace it.
static void BackupSaveStateFile(const char* path)
{
  const std::string backup_path = Path::ReplaceExtension(path, "bak");
  Error error;
  const std::optional<DynamicHeapArray<u8>> data = FileSystem::ReadBinaryFile(path, &error);
  if (!data.has_value() || !FileSystem::WriteAtomicRenamedFile(backup_path, data->data(), data->size(), &error))
  {
    WARNING_LOG("Failed to back up save state '{}' to '{}': {}", Path::GetFileName(path),
                Path::GetFileName(backup_path), error.GetDescription());
  }
}

bool System::SaveState(const char* path, Error* error, bool backup_existing_save)
{
  if (!CheckSaveStateSupport(error))
    return false;

  if (s_arcade_machine_handler)
    return SaveArcadeState(path, Arcade::SaveState::GetSlotFromFileName(path), {}, backup_existing_save, error);

  Common::Timer save_timer;

  SaveStateBuffer buffer;
  if (!SaveStateToBuffer(&buffer, error, 256))
    return false;

  // TODO: Do this on a thread pool

  // The previous save stays at its path until the new file is complete; the backup is a copy.
  if (backup_existing_save && FileSystem::FileExists(path))
    BackupSaveStateFile(path);

  auto fp = FileSystem::CreateAtomicRenamedFile(path, "wb", error);
  if (!fp)
  {
    Error::AddPrefixFmt(error, "Cannot open '{}': ", Path::GetFileName(path));
    return false;
  }

  INFO_LOG("Saving state to '{}'...", path);

  if (!SaveStateBufferToFile(buffer, fp.get(), error, g_settings.save_state_compression))
  {
    FileSystem::DiscardAtomicRenamedFile(fp);
    return false;
  }

  if (!FileSystem::CommitAtomicRenamedFile(fp, error))
  {
    Error::AddPrefixFmt(error, "Cannot replace '{}': ", Path::GetFileName(path));
    return false;
  }

  Host::AddIconOSDMessage("save_state", ICON_EMOJI_FLOPPY_DISK,
                          fmt::format(TRANSLATE_FS("OSDMessage", "State saved to '{}'."), Path::GetFileName(path)),
                          5.0f);

  VERBOSE_LOG("Saving state took {:.2f} msec", save_timer.GetTimeMilliseconds());
  return true;
}

bool System::SaveStateToBuffer(SaveStateBuffer* buffer, Error* error, u32 screenshot_size /* = 256 */)
{
  if (!CheckSaveStateSupport(error))
    return false;

  if (IsShutdown()) [[unlikely]]
  {
    Error::SetStringView(error, "System is invalid.");
    return 0;
  }

  buffer->title = s_running_game_title;
  buffer->serial = s_running_game_serial;
  buffer->version = SAVE_STATE_VERSION;
  buffer->media_subimage_index = 0;

  if (CDROM::HasMedia())
  {
    buffer->media_path = CDROM::GetMediaFileName();
    buffer->media_subimage_index = CDROM::GetMedia()->HasSubImages() ? CDROM::GetMedia()->GetCurrentSubImage() : 0;
  }

  // save screenshot
  if (screenshot_size > 0)
  {
    // assume this size is the width
    GSVector4i screenshot_display_rect, screenshot_draw_rect;
    g_gpu->CalculateDrawRect(screenshot_size, screenshot_size, true, true, &screenshot_display_rect,
                             &screenshot_draw_rect);

    const u32 screenshot_width = static_cast<u32>(screenshot_display_rect.width());
    const u32 screenshot_height = static_cast<u32>(screenshot_display_rect.height());
    screenshot_draw_rect = screenshot_draw_rect.sub32(screenshot_display_rect.xyxy());
    screenshot_display_rect = screenshot_display_rect.sub32(screenshot_display_rect.xyxy());
    VERBOSE_LOG("Saving {}x{} screenshot for state", screenshot_width, screenshot_height);

    std::vector<u32> screenshot_buffer;
    u32 screenshot_stride;
    GPUTexture::Format screenshot_format;
    if (g_gpu->RenderScreenshotToBuffer(screenshot_width, screenshot_height, screenshot_display_rect,
                                        screenshot_draw_rect, false, &screenshot_buffer, &screenshot_stride,
                                        &screenshot_format) &&
        GPUTexture::ConvertTextureDataToRGBA8(screenshot_width, screenshot_height, screenshot_buffer, screenshot_stride,
                                              screenshot_format))
    {
      if (screenshot_stride != (screenshot_width * sizeof(u32)))
      {
        WARNING_LOG("Failed to save {}x{} screenshot for save state due to incorrect stride({})", screenshot_width,
                    screenshot_height, screenshot_stride);
      }
      else
      {
        if (g_gpu_device->UsesLowerLeftOrigin())
        {
          GPUTexture::FlipTextureDataRGBA8(screenshot_width, screenshot_height,
                                           reinterpret_cast<u8*>(screenshot_buffer.data()), screenshot_stride);
        }

        buffer->screenshot.SetPixels(screenshot_width, screenshot_height, std::move(screenshot_buffer));
      }
    }
    else
    {
      WARNING_LOG("Failed to save {}x{} screenshot for save state due to render/conversion failure", screenshot_width,
                  screenshot_height);
    }
  }

  // write data
  if (buffer->state_data.empty())
    buffer->state_data.resize(GetMaxSaveStateSize());

  g_gpu->RestoreDeviceContext();
  StateWrapper sw(buffer->state_data.span(), StateWrapper::Mode::Write, SAVE_STATE_VERSION);
  if (!DoState(sw, nullptr, false, false))
  {
    Error::SetStringView(error, "DoState() failed");
    return false;
  }

  buffer->state_size = sw.GetPosition();
  return true;
}

bool System::SaveStateBufferToFile(const SaveStateBuffer& buffer, std::FILE* fp, Error* error,
                                   SaveStateCompressionMode compression)
{
  // Header gets rewritten below.
  SAVE_STATE_HEADER header = {};
  header.magic = buffer.arcade ? ARCADE_SAVE_STATE_MAGIC : SAVE_STATE_MAGIC;
  header.version = SAVE_STATE_VERSION;
  StringUtil::Strlcpy(header.title, s_running_game_title.c_str(), sizeof(header.title));
  StringUtil::Strlcpy(header.serial, s_running_game_serial.c_str(), sizeof(header.serial));

  u32 file_position = 0;
  DebugAssert(FileSystem::FTell64(fp) == static_cast<s64>(file_position));
  if (std::fwrite(&header, sizeof(header), 1, fp) != 1)
  {
    Error::SetErrno(error, "fwrite() for header failed: ", errno);
    return false;
  }
  file_position += sizeof(header);

  const std::span<const u8> media_region =
    buffer.arcade ?
      std::span<const u8>(buffer.arcade_metadata) :
      std::span<const u8>(reinterpret_cast<const u8*>(buffer.media_path.data()), buffer.media_path.size());
  if (!media_region.empty())
  {
    DebugAssert(FileSystem::FTell64(fp) == static_cast<s64>(file_position));
    header.media_path_length = static_cast<u32>(media_region.size());
    header.offset_to_media_path = file_position;
    if (std::fwrite(media_region.data(), media_region.size(), 1, fp) != 1)
    {
      Error::SetErrno(error, "fwrite() for media path failed: ", errno);
      return false;
    }
    file_position += static_cast<u32>(media_region.size());
  }

  if (buffer.screenshot.IsValid())
  {
    DebugAssert(FileSystem::FTell64(fp) == static_cast<s64>(file_position));
    header.screenshot_width = buffer.screenshot.GetWidth();
    header.screenshot_height = buffer.screenshot.GetHeight();
    header.offset_to_screenshot = file_position;
    header.screenshot_compressed_size =
      CompressAndWriteStateData(fp,
                                std::span<const u8>(reinterpret_cast<const u8*>(buffer.screenshot.GetPixels()),
                                                    buffer.screenshot.GetPitch() * buffer.screenshot.GetHeight()),
                                compression, &header.screenshot_compression_type, error);
    if (header.screenshot_compressed_size == 0)
      return false;
    file_position += header.screenshot_compressed_size;
  }

  DebugAssert(buffer.state_size > 0);
  header.offset_to_data = file_position;
  header.data_uncompressed_size = static_cast<u32>(buffer.state_size);
  header.data_compressed_size = CompressAndWriteStateData(fp, buffer.state_data.cspan(0, buffer.state_size),
                                                          compression, &header.data_compression_type, error);
  if (header.data_compressed_size == 0)
    return false;

  INFO_LOG("Save state compression: screenshot {} => {} bytes, data {} => {} bytes",
           buffer.screenshot.GetPitch() * buffer.screenshot.GetHeight(), header.screenshot_compressed_size,
           buffer.state_size, header.data_compressed_size);

  if (!FileSystem::FSeek64(fp, 0, SEEK_SET, error))
    return false;

  // re-write header
  if (std::fwrite(&header, sizeof(header), 1, fp) != 1 || std::fflush(fp) != 0)
  {
    Error::SetErrno(error, "fwrite()/fflush() to rewrite header failed: {}", errno);
    return false;
  }

  return true;
}

u32 System::CompressAndWriteStateData(std::FILE* fp, std::span<const u8> src, SaveStateCompressionMode method,
                                      u32* header_type, Error* error)
{
  if (method == SaveStateCompressionMode::Uncompressed)
  {
    if (std::fwrite(src.data(), src.size(), 1, fp) != 1) [[unlikely]]
    {
      Error::SetStringFmt(error, "fwrite() failed: {}", errno);
      return 0;
    }

    *header_type = static_cast<u32>(SAVE_STATE_HEADER::CompressionType::None);
    return static_cast<u32>(src.size());
  }

  DynamicHeapArray<u8> buffer;
  u32 write_size;
  if (method >= SaveStateCompressionMode::DeflateLow && method <= SaveStateCompressionMode::DeflateHigh)
  {
    const size_t buffer_size = compressBound(static_cast<uLong>(src.size()));
    buffer.resize(buffer_size);

    uLongf compressed_size = static_cast<uLongf>(buffer_size);
    const int level =
      ((method == SaveStateCompressionMode::DeflateLow) ?
         Z_BEST_SPEED :
         ((method == SaveStateCompressionMode::DeflateHigh) ? Z_BEST_COMPRESSION : Z_DEFAULT_COMPRESSION));
    const int err = compress2(buffer.data(), &compressed_size, src.data(), static_cast<uLong>(src.size()), level);
    if (err != Z_OK) [[unlikely]]
    {
      Error::SetStringFmt(error, "compress2() failed: {}", err);
      return 0;
    }

    *header_type = static_cast<u32>(SAVE_STATE_HEADER::CompressionType::Deflate);
    write_size = static_cast<u32>(compressed_size);
  }
  else if (method >= SaveStateCompressionMode::ZstLow && method <= SaveStateCompressionMode::ZstHigh)
  {
    const size_t buffer_size = ZSTD_compressBound(src.size());
    buffer.resize(buffer_size);

    const int level =
      ((method == SaveStateCompressionMode::ZstLow) ? 1 : ((method == SaveStateCompressionMode::ZstHigh) ? 19 : 0));
    const size_t compressed_size = ZSTD_compress(buffer.data(), buffer_size, src.data(), src.size(), level);
    if (ZSTD_isError(compressed_size)) [[unlikely]]
    {
      const char* errstr = ZSTD_getErrorString(ZSTD_getErrorCode(compressed_size));
      Error::SetStringFmt(error, "ZSTD_compress() failed: {}", errstr ? errstr : "<unknown>");
      return 0;
    }

    *header_type = static_cast<u32>(SAVE_STATE_HEADER::CompressionType::Zstandard);
    write_size = static_cast<u32>(compressed_size);
  }
  else [[unlikely]]
  {
    Error::SetStringView(error, "Unknown method.");
    return 0;
  }

  if (std::fwrite(buffer.data(), write_size, 1, fp) != 1) [[unlikely]]
  {
    Error::SetStringFmt(error, "fwrite() failed: {}", errno);
    return 0;
  }

  return write_size;
}

float System::GetTargetSpeed()
{
  return s_target_speed;
}

float System::GetAudioNominalRate()
{
  return (s_throttler_enabled || s_syncing_to_host_with_vsync) ? s_target_speed : 1.0f;
}

void System::UpdatePerformanceCounters()
{
  const float frame_time = static_cast<float>(s_frame_timer.GetTimeMillisecondsAndReset());
  s_minimum_frame_time_accumulator =
    (s_minimum_frame_time_accumulator == 0.0f) ? frame_time : std::min(s_minimum_frame_time_accumulator, frame_time);
  s_average_frame_time_accumulator += frame_time;
  s_maximum_frame_time_accumulator = std::max(s_maximum_frame_time_accumulator, frame_time);
  s_frame_time_history[s_frame_time_history_pos] = frame_time;
  s_frame_time_history_pos = (s_frame_time_history_pos + 1) % NUM_FRAME_TIME_SAMPLES;

  // update fps counter
  const Common::Timer::Value now_ticks = Common::Timer::GetCurrentValue();
  const Common::Timer::Value ticks_diff = now_ticks - s_fps_timer.GetStartValue();
  const float time = static_cast<float>(Common::Timer::ConvertValueToSeconds(ticks_diff));
  if (time < PERFORMANCE_COUNTER_UPDATE_INTERVAL)
    return;

  const u32 frames_run = s_frame_number - s_last_frame_number;
  const float frames_runf = static_cast<float>(frames_run);
  const GlobalTicks global_tick_counter = GetGlobalTickCounter();

  // TODO: Make the math here less rubbish
  const double pct_divider =
    100.0 * (1.0 / ((static_cast<double>(ticks_diff) * static_cast<double>(Threading::GetThreadTicksPerSecond())) /
                    Common::Timer::GetFrequency() / 1000000000.0));
  const double time_divider = 1000.0 * (1.0 / static_cast<double>(Threading::GetThreadTicksPerSecond())) *
                              (1.0 / static_cast<double>(frames_runf));

  s_minimum_frame_time = std::exchange(s_minimum_frame_time_accumulator, 0.0f);
  s_average_frame_time = std::exchange(s_average_frame_time_accumulator, 0.0f) / frames_runf;
  s_maximum_frame_time = std::exchange(s_maximum_frame_time_accumulator, 0.0f);

  s_vps = static_cast<float>(frames_runf / time);
  s_last_frame_number = s_frame_number;
  s_fps = static_cast<float>(s_guest_frame_number - s_last_guest_frame_number) / time;
  s_last_internal_frame_number = s_internal_frame_number;
  s_last_guest_frame_number = s_guest_frame_number;
  s_speed = static_cast<float>(static_cast<double>(global_tick_counter - s_last_global_tick_counter) /
                               (static_cast<double>(g_ticks_per_second) * time)) *
            100.0f;
  s_last_global_tick_counter = global_tick_counter;

  const Threading::Thread* sw_thread = g_gpu->GetSWThread();
  const u64 cpu_time = s_cpu_thread_handle ? s_cpu_thread_handle.GetCPUTime() : 0;
  const u64 sw_time = sw_thread ? sw_thread->GetCPUTime() : 0;
  const u64 cpu_delta = cpu_time - s_last_cpu_time;
  const u64 sw_delta = sw_time - s_last_sw_time;
  s_last_cpu_time = cpu_time;
  s_last_sw_time = sw_time;

  s_cpu_thread_usage = static_cast<float>(static_cast<double>(cpu_delta) * pct_divider);
  s_cpu_thread_time = static_cast<float>(static_cast<double>(cpu_delta) * time_divider);
  s_sw_thread_usage = static_cast<float>(static_cast<double>(sw_delta) * pct_divider);
  s_sw_thread_time = static_cast<float>(static_cast<double>(sw_delta) * time_divider);

  if (s_media_capture)
    s_media_capture->UpdateCaptureThreadUsage(pct_divider, time_divider);

  s_fps_timer.ResetTo(now_ticks);

  if (g_gpu_device->IsGPUTimingEnabled())
  {
    s_average_gpu_time = s_accumulated_gpu_time / static_cast<float>(std::max(s_presents_since_last_update, 1u));
    s_gpu_usage = s_accumulated_gpu_time / (time * 10.0f);
  }
  s_accumulated_gpu_time = 0.0f;
  s_presents_since_last_update = 0;

  if (g_settings.display_show_gpu_stats)
    g_gpu->UpdateStatistics(frames_run);

  if (s_pre_frame_sleep)
    UpdatePreFrameSleepTime();

  VERBOSE_LOG("FPS: {:.2f} VPS: {:.2f} CPU: {:.2f} GPU: {:.2f} Average: {:.2f}ms Min: {:.2f}ms Max: {:.2f}ms", s_fps,
              s_vps, s_cpu_thread_usage, s_gpu_usage, s_average_frame_time, s_minimum_frame_time, s_maximum_frame_time);

  Host::OnPerformanceCountersUpdated();
}

void System::ResetPerformanceCounters()
{
  s_last_frame_number = s_frame_number;
  s_last_internal_frame_number = s_internal_frame_number;
  s_last_guest_frame_number = s_guest_frame_number;
  s_last_global_tick_counter = GetGlobalTickCounter();
  s_last_cpu_time = s_cpu_thread_handle ? s_cpu_thread_handle.GetCPUTime() : 0;
  if (const Threading::Thread* sw_thread = g_gpu->GetSWThread(); sw_thread)
    s_last_sw_time = sw_thread->GetCPUTime();
  else
    s_last_sw_time = 0;

  s_average_frame_time_accumulator = 0.0f;
  s_minimum_frame_time_accumulator = 0.0f;
  s_maximum_frame_time_accumulator = 0.0f;
  s_frame_timer.Reset();
  s_fps_timer.Reset();
  ResetThrottler();
}

void System::AccumulatePreFrameSleepTime()
{
  DebugAssert(s_pre_frame_sleep);

  s_max_active_frame_time = std::max(s_max_active_frame_time, s_last_active_frame_time);

  // in case one frame runs over, adjust to compensate
  const Common::Timer::Value max_sleep_time_for_this_frame =
    s_frame_period - std::min(s_last_active_frame_time, s_frame_period);
  if (max_sleep_time_for_this_frame < s_pre_frame_sleep_time)
  {
    s_pre_frame_sleep_time = Common::AlignDown(max_sleep_time_for_this_frame,
                                               static_cast<unsigned int>(Common::Timer::ConvertMillisecondsToValue(1)));
    DEV_LOG("Adjust pre-frame time to {} ms due to overrun of {} ms",
            Common::Timer::ConvertValueToMilliseconds(s_pre_frame_sleep_time),
            Common::Timer::ConvertValueToMilliseconds(s_last_active_frame_time));
  }
}

void System::UpdatePreFrameSleepTime()
{
  DebugAssert(s_pre_frame_sleep);

  const Common::Timer::Value expected_frame_time =
    s_max_active_frame_time + Common::Timer::ConvertMillisecondsToValue(g_settings.display_pre_frame_sleep_buffer);
  s_pre_frame_sleep_time = Common::AlignDown(s_frame_period - std::min(expected_frame_time, s_frame_period),
                                             static_cast<unsigned int>(Common::Timer::ConvertMillisecondsToValue(1)));
  DEV_LOG("Set pre-frame time to {} ms (expected frame time of {} ms)",
          Common::Timer::ConvertValueToMilliseconds(s_pre_frame_sleep_time),
          Common::Timer::ConvertValueToMilliseconds(expected_frame_time));

  s_max_active_frame_time = 0;
}

void System::FormatLatencyStats(SmallStringBase& str)
{
  AudioStream* audio_stream = SPU::GetOutputStream();
  const u32 audio_latency =
    AudioStream::GetMSForBufferSize(audio_stream->GetSampleRate(), audio_stream->GetBufferedFramesRelaxed());

  const double active_frame_time = std::ceil(Common::Timer::ConvertValueToMilliseconds(s_last_active_frame_time));
  const double pre_frame_time = std::ceil(Common::Timer::ConvertValueToMilliseconds(s_pre_frame_sleep_time));
  const double input_latency = std::ceil(
    Common::Timer::ConvertValueToMilliseconds(s_frame_period - s_pre_frame_sleep_time) -
    Common::Timer::ConvertValueToMilliseconds(static_cast<Common::Timer::Value>(s_runahead_frames) * s_frame_period));

  str.format("AF: {:.0f}ms | PF: {:.0f}ms | IL: {:.0f}ms | AL: {}ms", active_frame_time, pre_frame_time, input_latency,
             audio_latency);
}

void System::UpdateSpeedLimiterState()
{
  DebugAssert(IsValid());

  s_target_speed = s_turbo_enabled ?
                     g_settings.turbo_speed :
                     (s_fast_forward_enabled ? g_settings.fast_forward_speed : g_settings.emulation_speed);
  s_throttler_enabled = (s_target_speed != 0.0f);
  s_optimal_frame_pacing = (s_throttler_enabled && g_settings.display_optimal_frame_pacing);
  s_skip_presenting_duplicate_frames = s_throttler_enabled && g_settings.display_skip_presenting_duplicate_frames;
  s_pre_frame_sleep = s_optimal_frame_pacing && g_settings.display_pre_frame_sleep;
  s_can_sync_to_host = false;
  s_syncing_to_host = false;
  s_syncing_to_host_with_vsync = false;

  if (g_settings.sync_to_host_refresh_rate)
  {
    const float host_refresh_rate = g_gpu_device->GetWindowInfo().surface_refresh_rate;
    if (host_refresh_rate > 0.0f)
    {
      const float ratio = host_refresh_rate / System::GetThrottleFrequency();
      s_can_sync_to_host = (ratio >= 0.95f && ratio <= 1.05f);
      INFO_LOG("Refresh rate: Host={}hz Guest={}hz Ratio={} - {}", host_refresh_rate, System::GetThrottleFrequency(),
               ratio, s_can_sync_to_host ? "can sync" : "can't sync");

      s_syncing_to_host = (s_can_sync_to_host && g_settings.sync_to_host_refresh_rate && s_target_speed == 1.0f);
      if (s_syncing_to_host)
      {
        s_target_speed = ratio;

        // When syncing to host and using vsync, we don't need to sleep.
        s_syncing_to_host_with_vsync = g_settings.display_vsync;
        if (s_syncing_to_host_with_vsync)
        {
          INFO_LOG("Using host vsync for throttling.");
          s_throttler_enabled = false;
        }
      }
    }
  }

  VERBOSE_LOG("Target speed: {}%", s_target_speed * 100.0f);
  VERBOSE_LOG("Preset timing: {}", s_optimal_frame_pacing ? "consistent" : "immediate");

  // Update audio output.
  AudioStream* stream = SPU::GetOutputStream();
  stream->SetOutputVolume(GetAudioOutputVolume(), GetAudioOutputGainDB());
  stream->SetNominalRate(GetAudioNominalRate());

  UpdateThrottlePeriod();
  ResetThrottler();
  UpdateDisplayVSync();

  if (g_settings.increase_timer_resolution)
    SetTimerResolutionIncreased(s_throttler_enabled);
}

void System::UpdateDisplayVSync()
{
  static constexpr std::array<const char*, static_cast<size_t>(GPUVSyncMode::Count)> vsync_modes = {{
    "Disabled",
    "FIFO",
    "Mailbox",
  }};

  // Avoid flipping vsync on and off by manually throttling when vsync is on.
  const GPUVSyncMode vsync_mode = GetEffectiveVSyncMode();
  const bool allow_present_throttle = ShouldAllowPresentThrottle();
  VERBOSE_LOG("VSync: {}{}{}", vsync_modes[static_cast<size_t>(vsync_mode)],
              s_syncing_to_host_with_vsync ? " (for throttling)" : "",
              allow_present_throttle ? " (present throttle allowed)" : "");

  g_gpu_device->SetVSyncMode(vsync_mode, allow_present_throttle);
}

GPUVSyncMode System::GetEffectiveVSyncMode()
{
  // Vsync off => always disabled.
  if (!g_settings.display_vsync)
    return GPUVSyncMode::Disabled;

  // If there's no VM, or we're using vsync for timing, then we always use double-buffered (blocking).
  // Try to keep the same present mode whether we're running or not, since it'll avoid flicker.
  const bool valid_vm = (s_state != State::Shutdown && s_state != State::Stopping);
  if (s_can_sync_to_host || (!valid_vm && g_settings.sync_to_host_refresh_rate) ||
      g_settings.display_disable_mailbox_presentation)
  {
    return GPUVSyncMode::FIFO;
  }

  // For PAL games, we always want to triple buffer, because otherwise we'll be tearing.
  // Or for when we aren't using sync-to-host-refresh, to avoid dropping frames.
  // Allow present skipping when running outside of normal speed, if mailbox isn't supported.
  return GPUVSyncMode::Mailbox;
}

bool System::ShouldAllowPresentThrottle()
{
  const bool valid_vm = (s_state != State::Shutdown && s_state != State::Stopping);
  return !valid_vm || IsRunningAtNonStandardSpeed();
}

bool System::IsFastForwardEnabled()
{
  return s_fast_forward_enabled;
}

void System::SetFastForwardEnabled(bool enabled)
{
  if (!IsValid())
    return;

  s_fast_forward_enabled = enabled;
  UpdateSpeedLimiterState();
}

bool System::IsTurboEnabled()
{
  return s_turbo_enabled;
}

void System::SetTurboEnabled(bool enabled)
{
  if (!IsValid())
    return;

  s_turbo_enabled = enabled;
  UpdateSpeedLimiterState();
}

void System::SetRewindState(bool enabled)
{
  if (!System::IsValid())
    return;

  if (!SupportsMemoryStates())
  {
    SetRewinding(false);
    return;
  }

  if (!g_settings.rewind_enable)
  {
    if (enabled)
      Host::AddKeyedOSDMessage("SetRewindState", TRANSLATE_STR("OSDMessage", "Rewinding is not enabled."), 5.0f);

    return;
  }

  if (Achievements::IsHardcoreModeActive() && enabled)
  {
    Achievements::ConfirmHardcoreModeDisableAsync("Rewinding", [](bool approved) {
      if (approved)
        SetRewindState(true);
    });
    return;
  }

  System::SetRewinding(enabled);
  UpdateSpeedLimiterState();
}

void System::DoFrameStep()
{
  if (!IsValid())
    return;

  if (Achievements::IsHardcoreModeActive())
  {
    Achievements::ConfirmHardcoreModeDisableAsync("Frame stepping", [](bool approved) {
      if (approved)
        DoFrameStep();
    });
    return;
  }

  s_frame_step_request = true;
  PauseSystem(false);
}

void System::DoToggleCheats()
{
  if (!System::IsValid() || Achievements::IsHardcoreModeActive())
    return;

  if (!s_mame_cheat_runtime)
  {
    Host::AddKeyedOSDMessage("CheatsToggle", TRANSLATE_STR("OSDMessage", "No MAME cheats are available for this game."),
                             Host::OSD_INFO_DURATION);
    return;
  }

  const bool enabled = !s_mame_cheat_runtime->IsEnabled();
  s_mame_cheat_runtime->SetEnabled(enabled);
  Host::AddKeyedOSDMessage("CheatsToggle",
                           enabled ? TRANSLATE_STR("OSDMessage", "Cheats enabled.") :
                                     TRANSLATE_STR("OSDMessage", "Cheats disabled."),
                           Host::OSD_INFO_DURATION);
}

#if 0
// currently not used until EXP1 is implemented

bool SetExpansionROM(const char* filename)
{
  std::FILE* fp = FileSystem::OpenCFile(filename, "rb");
  if (!fp)
  {
    ERROR_LOG("Failed to open '{}'", Path::GetFileName(filename));
    return false;
  }

  std::fseek(fp, 0, SEEK_END);
  const u32 size = static_cast<u32>(std::ftell(fp));
  std::fseek(fp, 0, SEEK_SET);

  std::vector<u8> data(size);
  if (std::fread(data.data(), size, 1, fp) != 1)
  {
    ERROR_LOG("Failed to read ROM data from '{}'", Path::GetFileName(filename))
    std::fclose(fp);
    return false;
  }

  std::fclose(fp);

  INFO_LOG("Loaded expansion ROM from '{}': {} bytes", Path::GetFileName(filename), size);
  Bus::SetExpansionROM(std::move(data));
  return true;
}

#endif

bool System::DumpRAM(const char* filename)
{
  if (!IsValid())
    return false;

  return FileSystem::WriteBinaryFile(filename, Bus::g_unprotected_ram, Bus::g_ram_size);
}

bool System::DumpVRAM(const char* filename)
{
  if (!IsValid())
    return false;

  g_gpu->RestoreDeviceContext();
  return g_gpu->DumpVRAMToFile(filename);
}

bool System::DumpSPURAM(const char* filename)
{
  if (!IsValid())
    return false;

  return FileSystem::WriteBinaryFile(filename, SPU::GetRAM().data(), SPU::RAM_SIZE);
}

void System::UpdateRunningGame(const std::string_view path, CDImage* image, bool booting,
                               const Arcade::Database::GameDefinition* arcade_game_override)
{
  if (!booting && s_running_game_path == path)
    return;

  const std::string prev_serial = std::move(s_running_game_serial);

  s_running_game_path.clear();
  s_running_game_serial = {};
  s_running_game_title.clear();
  s_running_game_entry = nullptr;
  s_running_game_hash = 0;
  s_running_game_custom_title = false;

  if (!path.empty())
  {
    s_running_game_path = path;
    s_running_game_title = GameList::GetCustomTitleForPath(s_running_game_path);
    s_running_game_custom_title = !s_running_game_title.empty();

    // Resolve arcade identity directly from the universal database, then use the game list for custom metadata.
    const bool should_resolve_game_identity =
      (!image || image->GetTrack(1).mode != CDImage::TrackMode::Audio);
    if (should_resolve_game_identity)
    {
      const Arcade::Database::GameDefinition* const arcade_game =
        arcade_game_override ? arcade_game_override : Arcade::Database::IdentifyGamePath(s_running_game_path);
      if (arcade_game)
      {
        s_running_game_serial = arcade_game->id;
        if (s_running_game_title.empty())
          s_running_game_title = arcade_game->title;
      }

      const auto lock = GameList::GetLock();
      if (const GameList::Entry* const entry = GameList::GetEntryForPath(s_running_game_path))
      {
        if (s_running_game_serial.empty())
          s_running_game_serial = entry->serial;
        if (s_running_game_title.empty())
          s_running_game_title = entry->title;
      }

      if (!s_running_game_serial.empty())
        s_running_game_entry = GameDatabase::GetEntryForSerial(s_running_game_serial);
    }

    // Check for an audio CD. Those shouldn't set any title.
    if (image && image->GetTrack(1).mode != CDImage::TrackMode::Audio)
    {
      std::string id;
      GetGameDetailsFromImage(image, &id, &s_running_game_hash);

      s_running_game_entry = GameDatabase::GetEntryForGameDetails(id, s_running_game_hash);
      if (s_running_game_entry)
      {
        s_running_game_serial = s_running_game_entry->serial;
        if (s_running_game_title.empty())
          s_running_game_title = s_running_game_entry->title;
      }
      else
      {
        s_running_game_serial = std::move(id);
        if (s_running_game_title.empty())
          s_running_game_title = Path::GetFileTitle(FileSystem::GetDisplayNameFromPath(path));
      }

      if (image->HasSubImages())
      {
        std::string image_title = image->GetMetadata("title");
        if (!image_title.empty())
        {
          s_running_game_title = std::move(image_title);
          s_running_game_custom_title = false;
        }
      }
    }
    // Direct launches may not have a populated game-list entry yet.
    if (s_running_game_title.empty() && should_resolve_game_identity)
      s_running_game_title = Path::GetFileTitle(FileSystem::GetDisplayNameFromPath(path));
  }

  if (!booting)
    TextureReplacements::SetGameID(s_running_game_serial);

  if (booting)
    Achievements::ResetHardcoreMode(true);

  Achievements::GameChanged(s_running_game_path, image);

  UpdateGameSettingsLayer();
  ApplySettings(true);

  ClearMAMECheats(!booting);
  LoadMAMECheats();

  if (s_running_game_serial != prev_serial)
    UpdateSessionTime(prev_serial);

  if (SaveStateSelectorUI::IsOpen())
    SaveStateSelectorUI::RefreshList(s_running_game_serial);
  else
    SaveStateSelectorUI::ClearList();

  UpdateRichPresence(booting);

  Host::OnGameChanged(s_running_game_path, s_running_game_serial, s_running_game_title);
}

template<typename T>
static bool AppendMAMECheatOutputValue(std::string* text, const std::string& format, T value)
{
  char local_buffer[128];
  const int length = std::snprintf(local_buffer, sizeof(local_buffer), format.c_str(), value);
  if (length < 0)
    return false;

  if (static_cast<size_t>(length) < sizeof(local_buffer))
  {
    text->append(local_buffer, static_cast<size_t>(length));
    return true;
  }

  std::vector<char> buffer(static_cast<size_t>(length) + 1);
  if (std::snprintf(buffer.data(), buffer.size(), format.c_str(), value) != length)
    return false;

  text->append(buffer.data(), static_cast<size_t>(length));
  return true;
}

// The XML parser has already validated MAME's integer-only printf subset; format one argument at a time
// so host printf width differences cannot consume the following cheat arguments.
static bool FormatMAMECheatOutput(const MAMECheats::RuntimeOutput& output, std::string* text)
{
  text->clear();
  text->reserve(output.format.size() + 32);

  static constexpr std::string_view FORMAT_ATTRIBUTES = "lh0123456789.-+ #";

  size_t source_position = 0;
  u32 argument_index = 0;
  while (source_position < output.format.size())
  {
    const size_t specifier_start = output.format.find('%', source_position);
    if (specifier_start == std::string::npos)
    {
      text->append(output.format, source_position, std::string::npos);
      break;
    }

    text->append(output.format, source_position, specifier_start - source_position);

    size_t type_position = specifier_start + 1;
    while (type_position < output.format.size() &&
           FORMAT_ATTRIBUTES.find(output.format[type_position]) != std::string_view::npos)
    {
      type_position++;
    }
    if (type_position >= output.format.size() || argument_index >= output.argument_count)
      return false;

    std::string specifier = output.format.substr(specifier_start, (type_position - specifier_start) + 1);
    const char type = output.format[type_position];
    const u64 value = output.arguments[argument_index++];
    const bool long_long_value = (specifier.find("ll") != std::string::npos);
    const bool long_value = !long_long_value && (specifier.find('l') != std::string::npos);
    const bool char_value = (specifier.find("hh") != std::string::npos);
    const bool short_value = !char_value && (specifier.find('h') != std::string::npos);

    bool formatted = false;
    switch (type)
    {
      case 'c':
      {
        specifier.erase(std::remove(specifier.begin(), specifier.end(), 'l'), specifier.end());
        specifier.erase(std::remove(specifier.begin(), specifier.end(), 'h'), specifier.end());
        formatted = AppendMAMECheatOutputValue(text, specifier, static_cast<int>(static_cast<u8>(value)));
        break;
      }

      case 'd':
      case 'i':
      {
        if (long_long_value)
          formatted = AppendMAMECheatOutputValue(text, specifier, static_cast<long long>(value));
        else if (long_value)
          formatted = AppendMAMECheatOutputValue(text, specifier, static_cast<long>(value));
        else if (char_value)
          formatted = AppendMAMECheatOutputValue(text, specifier, static_cast<int>(static_cast<s8>(value)));
        else if (short_value)
          formatted = AppendMAMECheatOutputValue(text, specifier, static_cast<int>(static_cast<s16>(value)));
        else
          formatted = AppendMAMECheatOutputValue(text, specifier, static_cast<s32>(value));
        break;
      }

      case 'o':
      case 'u':
      case 'x':
      case 'X':
      {
        if (long_long_value)
          formatted = AppendMAMECheatOutputValue(text, specifier, static_cast<unsigned long long>(value));
        else if (long_value)
          formatted = AppendMAMECheatOutputValue(text, specifier, static_cast<unsigned long>(value));
        else if (char_value)
          formatted = AppendMAMECheatOutputValue(text, specifier, static_cast<unsigned int>(static_cast<u8>(value)));
        else if (short_value)
          formatted = AppendMAMECheatOutputValue(text, specifier, static_cast<unsigned int>(static_cast<u16>(value)));
        else
          formatted = AppendMAMECheatOutputValue(text, specifier, static_cast<u32>(value));
        break;
      }

      default:
        return false;
    }

    if (!formatted)
      return false;
    source_position = type_position + 1;
  }

  return argument_index == output.argument_count;
}

void System::LoadMAMECheats()
{
  ClearMAMECheats(false);

  if (Achievements::IsHardcoreModeActive() || s_running_game_serial.empty())
    return;

  const Arcade::Database::GameDefinition* const arcade_game = Arcade::Database::GetGame(s_running_game_serial);
  if (!arcade_game)
    return;

  MAMECheats::List list;
  MAMECheats::PackageLoadInfo load_info;
  Error error;
  const MAMECheats::PackageLoadStatus status =
    MAMECheats::LoadForGame(EmuFolders::Cheats, arcade_game->id, arcade_game->parent, &list, &load_info, &error);
  if (status == MAMECheats::PackageLoadStatus::NotFound)
  {
    VERBOSE_LOG("No MAME cheat package entry found for '{}'.", arcade_game->id);
    return;
  }
  if (status == MAMECheats::PackageLoadStatus::Error)
  {
    ERROR_LOG("Failed to load MAME cheats for '{}': {}", arcade_game->id, error.GetDescription());
    return;
  }

  s_mame_cheat_runtime = std::make_unique<MAMECheats::RuntimeList>();
  s_mame_cheat_runtime->Initialize(list, &s_mame_cheat_memory);

  u32 invalid_entries = 0;
  for (u32 i = 0; i < s_mame_cheat_runtime->GetEntryCount(); i++)
  {
    const MAMECheats::RuntimeEntry& entry = s_mame_cheat_runtime->GetEntry(i);
    if (entry.IsValid())
      continue;

    invalid_entries++;
    WARNING_LOG("MAME cheat '{}' disabled: {}", entry.GetSource().description, entry.GetError());
  }

  INFO_LOG("Loaded {} MAME cheat entries for '{}' from '{}'{}.", s_mame_cheat_runtime->GetEntryCount(),
           arcade_game->id, load_info.source_path, load_info.used_parent ? " using parent fallback" : "");
  if (invalid_entries > 0)
    WARNING_LOG("{} MAME cheat entries were disabled because they use unsupported expressions or memory spaces.",
                invalid_entries);
}

void System::ClearMAMECheats(bool execute_off_scripts)
{
  if (!s_mame_cheat_runtime)
    return;

  if (execute_off_scripts)
    s_mame_cheat_runtime->SetEnabled(false);
  s_mame_cheat_runtime.reset();
}

std::vector<System::MAMECheatInfo> System::GetMAMECheatInfo()
{
  std::vector<MAMECheatInfo> result;
  if (!s_mame_cheat_runtime || Achievements::IsHardcoreModeActive())
    return result;

  const u32 count = s_mame_cheat_runtime->GetEntryCount();
  result.reserve(count);
  for (u32 i = 0; i < count; i++)
  {
    const MAMECheats::RuntimeEntry& entry = s_mame_cheat_runtime->GetEntry(i);
    const MAMECheats::Entry& source = entry.GetSource();

    MAMECheatInfo info;
    info.index = i;
    info.description = source.description;
    info.comment = source.comment;
    info.error = entry.GetError();
    info.valid = entry.IsValid();
    info.active = (entry.GetState() != MAMECheats::ScriptState::Off);

    if (source.IsTextOnly())
    {
      info.type = MAMECheatType::TextOnly;
    }
    else if (source.IsOneShot())
    {
      info.type = MAMECheatType::OneShot;
      info.value = "Activate";
    }
    else if (source.IsOneShotParameter())
    {
      info.type = MAMECheatType::OneShotParameter;
    }
    else if (source.IsOnOff())
    {
      info.type = MAMECheatType::OnOff;
      info.value = info.active ? "On" : "Off";
    }
    else if (source.IsItemListParameter())
    {
      info.type = MAMECheatType::ItemListParameter;
    }
    else
    {
      info.type = MAMECheatType::ValueParameter;
    }

    if (entry.HasParameter())
    {
      if (!info.active && !source.IsOneShotParameter())
      {
        info.value = "Off";
      }
      else if (!info.active && source.IsOneShotParameter() && source.parameter->HasItemList())
      {
        info.value = source.parameter->items.front().text;
      }
      else if (const char* item_text = entry.GetParameterItemText())
      {
        info.value = item_text;
      }
      else
      {
        const u64 parameter_value = !info.active && source.IsOneShotParameter() ?
                                      source.parameter->minimum.value : entry.GetParameterValue();
        const MAMECheats::NumberFormat format = source.parameter->minimum.format;
        if (format == MAMECheats::NumberFormat::HexDollar)
          info.value = fmt::format("${:X}", parameter_value);
        else if (format == MAMECheats::NumberFormat::HexC)
          info.value = fmt::format("0x{:X}", parameter_value);
        else
          info.value = fmt::format("{}", parameter_value);
      }
    }

    if (source.IsOneShot() || source.IsOneShotParameter())
    {
      const MAMECheats::ActivationResult activation_result = entry.GetActivationResult();
      if (activation_result != MAMECheats::ActivationResult::None)
      {
        info.value = source.IsOneShot() ? "Activated" : fmt::format("{} (Activated)", info.value);
      }
    }

    if (!info.valid)
    {
      info.value = "Unsupported";
    }
    else
    {
      info.can_activate = source.IsOneShot() || source.IsOneShotParameter();
      info.can_previous = !source.IsOneShot() && info.active;
      info.can_next =
        source.IsOnOff() ? !info.active :
        (entry.HasParameter() && (!info.active || !entry.IsParameterMaximum()));
    }

    result.push_back(std::move(info));
  }

  return result;
}

std::vector<System::MAMECheatOutputInfo> System::GetMAMECheatOutputs()
{
  std::vector<MAMECheatOutputInfo> result;
  if (!s_mame_cheat_runtime || Achievements::IsHardcoreModeActive())
    return result;

  const std::vector<MAMECheats::RuntimeOutput>& outputs = s_mame_cheat_runtime->GetOutputs();
  result.reserve(outputs.size());
  for (const MAMECheats::RuntimeOutput& output : outputs)
  {
    MAMECheatOutputInfo info;
    if (!FormatMAMECheatOutput(output, &info.text))
      continue;

    info.line = output.line;
    switch (output.alignment)
    {
      case MAMECheats::OutputAlignment::Center:
        info.alignment = MAMECheatOutputAlignment::Center;
        break;
      case MAMECheats::OutputAlignment::Right:
        info.alignment = MAMECheatOutputAlignment::Right;
        break;
      default:
        info.alignment = MAMECheatOutputAlignment::Left;
        break;
    }
    result.push_back(std::move(info));
  }

  return result;
}

bool System::ActivateMAMECheat(u32 index)
{
  if (!s_mame_cheat_runtime || Achievements::IsHardcoreModeActive() ||
      index >= s_mame_cheat_runtime->GetEntryCount())
  {
    return false;
  }

  return s_mame_cheat_runtime->GetEntry(index).Activate();
}

bool System::SelectPreviousMAMECheatState(u32 index)
{
  if (!s_mame_cheat_runtime || Achievements::IsHardcoreModeActive() ||
      index >= s_mame_cheat_runtime->GetEntryCount())
  {
    return false;
  }

  return s_mame_cheat_runtime->GetEntry(index).SelectPreviousState();
}

bool System::SelectNextMAMECheatState(u32 index)
{
  if (!s_mame_cheat_runtime || Achievements::IsHardcoreModeActive() ||
      index >= s_mame_cheat_runtime->GetEntryCount())
  {
    return false;
  }

  return s_mame_cheat_runtime->GetEntry(index).SelectNextState();
}

bool System::CheckForSBIFile(CDImage* image, Error* error)
{
  if (!s_running_game_entry || !s_running_game_entry->HasTrait(GameDatabase::Trait::IsLibCryptProtected) || !image ||
      image->HasNonStandardSubchannel())
  {
    return true;
  }

  WARNING_LOG("SBI file missing but required for {} ({})", s_running_game_serial, s_running_game_title);

  if (Host::GetBoolSettingValue("CDROM", "AllowBootingWithoutSBIFile", false))
  {
    if (Host::ConfirmMessage(
          "Confirm Unsupported Configuration",
          LargeString::from_format(
            TRANSLATE_FS("System", "You are attempting to run a libcrypt protected game without an SBI file:\n\n{0}: "
                                   "{1}\n\nThe game will likely not run properly.\n\nPlease check the README for "
                                   "instructions on how to add an SBI file.\n\nDo you wish to continue?"),
            s_running_game_serial, s_running_game_title)))
    {
      return true;
    }
  }
  Error::SetStringFmt(
    error,
    TRANSLATE_FS("System", "You are attempting to run a libcrypt protected game without an SBI file:\n\n{0}: "
                           "{1}\n\nYour dump is incomplete, you must add the SBI file to run this game. \n\nThe "
                           "name of the SBI file must match the name of the disc image."),
    s_running_game_serial, s_running_game_title);

  return false;
}

void System::CheckForSettingsChanges(const Settings& old_settings)
{
  if (IsValid() &&
      (g_settings.gpu_renderer != old_settings.gpu_renderer ||
       g_settings.gpu_use_debug_device != old_settings.gpu_use_debug_device ||
       g_settings.gpu_threaded_presentation != old_settings.gpu_threaded_presentation ||
       g_settings.gpu_disable_shader_cache != old_settings.gpu_disable_shader_cache ||
       g_settings.gpu_disable_dual_source_blend != old_settings.gpu_disable_dual_source_blend ||
       g_settings.gpu_disable_framebuffer_fetch != old_settings.gpu_disable_framebuffer_fetch ||
       g_settings.gpu_disable_texture_buffers != old_settings.gpu_disable_texture_buffers ||
       g_settings.gpu_disable_texture_copy_to_self != old_settings.gpu_disable_texture_copy_to_self ||
       g_settings.gpu_disable_memory_import != old_settings.gpu_disable_memory_import ||
       g_settings.gpu_disable_raster_order_views != old_settings.gpu_disable_raster_order_views ||
       g_settings.display_exclusive_fullscreen_control != old_settings.display_exclusive_fullscreen_control))
  {
    // if debug device/threaded presentation change, we need to recreate the whole display
    const bool recreate_device =
      (g_settings.gpu_use_debug_device != old_settings.gpu_use_debug_device ||
       g_settings.gpu_threaded_presentation != old_settings.gpu_threaded_presentation ||
       g_settings.gpu_disable_shader_cache != old_settings.gpu_disable_shader_cache ||
       g_settings.gpu_disable_dual_source_blend != old_settings.gpu_disable_dual_source_blend ||
       g_settings.gpu_disable_framebuffer_fetch != old_settings.gpu_disable_framebuffer_fetch ||
       g_settings.gpu_disable_texture_buffers != old_settings.gpu_disable_texture_buffers ||
       g_settings.gpu_disable_texture_copy_to_self != old_settings.gpu_disable_texture_copy_to_self ||
       g_settings.gpu_disable_memory_import != old_settings.gpu_disable_memory_import ||
       g_settings.gpu_disable_raster_order_views != old_settings.gpu_disable_raster_order_views ||
       g_settings.display_exclusive_fullscreen_control != old_settings.display_exclusive_fullscreen_control);

    Host::AddIconOSDMessage("RendererSwitch", ICON_FA_PAINT_ROLLER,
                            fmt::format(TRANSLATE_FS("OSDMessage", "Switching to {}{} GPU renderer."),
                                        Settings::GetRendererName(g_settings.gpu_renderer),
                                        g_settings.gpu_use_debug_device ? " (debug)" : ""),
                            Host::OSD_INFO_DURATION);
    RecreateGPU(g_settings.gpu_renderer, recreate_device);
  }

  if (IsValid())
  {
    ClearMemorySaveStates();

    if (g_settings.cpu_overclock_active != old_settings.cpu_overclock_active ||
        (g_settings.cpu_overclock_active &&
         (g_settings.cpu_overclock_numerator != old_settings.cpu_overclock_numerator ||
          g_settings.cpu_overclock_denominator != old_settings.cpu_overclock_denominator)))
    {
      UpdateOverclock();
    }

    if (g_settings.audio_backend != old_settings.audio_backend ||
        g_settings.audio_driver != old_settings.audio_driver ||
        g_settings.audio_output_device != old_settings.audio_output_device)
    {
      if (g_settings.audio_backend != old_settings.audio_backend)
      {
        Host::AddIconOSDMessage("AudioBackendSwitch", ICON_FA_HEADPHONES,
                                fmt::format(TRANSLATE_FS("OSDMessage", "Switching to {} audio backend."),
                                            AudioStream::GetBackendDisplayName(g_settings.audio_backend)),
                                Host::OSD_INFO_DURATION);
      }

      SPU::RecreateOutputStream();
    }
    if (g_settings.audio_stream_parameters.stretch_mode != old_settings.audio_stream_parameters.stretch_mode)
      SPU::GetOutputStream()->SetStretchMode(g_settings.audio_stream_parameters.stretch_mode);
    if (g_settings.audio_stream_parameters != old_settings.audio_stream_parameters)
    {
      SPU::RecreateOutputStream();
      UpdateSpeedLimiterState();
    }

    if (g_settings.emulation_speed != old_settings.emulation_speed)
      UpdateThrottlePeriod();

    if (g_settings.cpu_execution_mode != old_settings.cpu_execution_mode ||
        g_settings.cpu_fastmem_mode != old_settings.cpu_fastmem_mode)
    {
      Host::AddIconOSDMessage("CPUExecutionModeSwitch", ICON_FA_MICROCHIP,
                              fmt::format(TRANSLATE_FS("OSDMessage", "Switching to {} CPU execution mode."),
                                          TRANSLATE_SV("CPUExecutionMode", Settings::GetCPUExecutionModeDisplayName(
                                                                             g_settings.cpu_execution_mode))),
                              Host::OSD_INFO_DURATION);
      CPU::ExecutionModeChanged();
      if (old_settings.cpu_execution_mode != CPUExecutionMode::Interpreter)
        CPU::CodeCache::Shutdown();
      if (g_settings.cpu_execution_mode != CPUExecutionMode::Interpreter)
        CPU::CodeCache::Initialize();
    }

    if (CPU::CodeCache::IsUsingAnyRecompiler() &&
        (g_settings.cpu_recompiler_memory_exceptions != old_settings.cpu_recompiler_memory_exceptions ||
         g_settings.cpu_recompiler_block_linking != old_settings.cpu_recompiler_block_linking ||
         g_settings.cpu_recompiler_icache != old_settings.cpu_recompiler_icache ||
         g_settings.bios_tty_logging != old_settings.bios_tty_logging))
    {
      Host::AddIconOSDMessage("CPUFlushAllBlocks", ICON_FA_MICROCHIP,
                              TRANSLATE_STR("OSDMessage", "Recompiler options changed, flushing all blocks."),
                              Host::OSD_INFO_DURATION);
      CPU::ExecutionModeChanged();
    }
    else if (g_settings.cpu_execution_mode == CPUExecutionMode::Interpreter &&
             g_settings.bios_tty_logging != old_settings.bios_tty_logging)
    {
      CPU::UpdateDebugDispatcherFlag();
    }

    UpdateVolume();

    if (g_settings.gpu_resolution_scale != old_settings.gpu_resolution_scale ||
        g_settings.gpu_multisamples != old_settings.gpu_multisamples ||
        g_settings.gpu_per_sample_shading != old_settings.gpu_per_sample_shading ||
        g_settings.gpu_use_thread != old_settings.gpu_use_thread ||
        g_settings.gpu_use_software_renderer_for_readbacks != old_settings.gpu_use_software_renderer_for_readbacks ||
        g_settings.gpu_fifo_size != old_settings.gpu_fifo_size ||
        g_settings.gpu_max_run_ahead != old_settings.gpu_max_run_ahead ||
        g_settings.gpu_true_color != old_settings.gpu_true_color ||
        g_settings.gpu_debanding != old_settings.gpu_debanding ||
        g_settings.gpu_scaled_dithering != old_settings.gpu_scaled_dithering ||
        g_settings.gpu_force_round_texcoords != old_settings.gpu_force_round_texcoords ||
        g_settings.gpu_accurate_blending != old_settings.gpu_accurate_blending ||
        g_settings.gpu_texture_filter != old_settings.gpu_texture_filter ||
        g_settings.gpu_sprite_texture_filter != old_settings.gpu_sprite_texture_filter ||
        g_settings.gpu_line_detect_mode != old_settings.gpu_line_detect_mode ||
        g_settings.gpu_disable_interlacing != old_settings.gpu_disable_interlacing ||
        g_settings.gpu_force_ntsc_timings != old_settings.gpu_force_ntsc_timings ||
        g_settings.gpu_downsample_mode != old_settings.gpu_downsample_mode ||
        g_settings.gpu_downsample_scale != old_settings.gpu_downsample_scale ||
        g_settings.gpu_wireframe_mode != old_settings.gpu_wireframe_mode ||
        g_settings.display_deinterlacing_mode != old_settings.display_deinterlacing_mode ||
        g_settings.display_24bit_chroma_smoothing != old_settings.display_24bit_chroma_smoothing ||
        g_settings.display_crop_mode != old_settings.display_crop_mode ||
        g_settings.display_aspect_ratio != old_settings.display_aspect_ratio ||
        g_settings.display_rotation != old_settings.display_rotation ||
        g_settings.display_scaling != old_settings.display_scaling ||
        g_settings.display_show_gpu_usage != old_settings.display_show_gpu_usage ||
        g_settings.gpu_pgxp_enable != old_settings.gpu_pgxp_enable ||
        g_settings.gpu_pgxp_texture_correction != old_settings.gpu_pgxp_texture_correction ||
        g_settings.gpu_pgxp_color_correction != old_settings.gpu_pgxp_color_correction ||
        g_settings.gpu_pgxp_depth_buffer != old_settings.gpu_pgxp_depth_buffer ||
        g_settings.display_active_start_offset != old_settings.display_active_start_offset ||
        g_settings.display_active_end_offset != old_settings.display_active_end_offset ||
        g_settings.display_line_start_offset != old_settings.display_line_start_offset ||
        g_settings.display_line_end_offset != old_settings.display_line_end_offset ||
        g_settings.rewind_enable != old_settings.rewind_enable ||
        g_settings.runahead_frames != old_settings.runahead_frames)
    {
      g_gpu->UpdateSettings(old_settings);
      if (IsPaused())
        InvalidateDisplay();
    }

    if (g_settings.gpu_widescreen_hack != old_settings.gpu_widescreen_hack ||
        g_settings.display_aspect_ratio != old_settings.display_aspect_ratio ||
        (g_settings.display_aspect_ratio == DisplayAspectRatio::Custom &&
         (g_settings.display_aspect_ratio_custom_numerator != old_settings.display_aspect_ratio_custom_numerator ||
          g_settings.display_aspect_ratio_custom_denominator != old_settings.display_aspect_ratio_custom_denominator)))
    {
      GTE::UpdateAspectRatio();
    }

    if (g_settings.gpu_pgxp_enable != old_settings.gpu_pgxp_enable ||
        (g_settings.gpu_pgxp_enable && (g_settings.gpu_pgxp_culling != old_settings.gpu_pgxp_culling ||
                                        g_settings.gpu_pgxp_vertex_cache != old_settings.gpu_pgxp_vertex_cache ||
                                        g_settings.gpu_pgxp_cpu != old_settings.gpu_pgxp_cpu)))
    {
      if (old_settings.gpu_pgxp_enable)
        CPU::PGXP::Shutdown();

      if (g_settings.gpu_pgxp_enable)
        CPU::PGXP::Initialize();

      CPU::CodeCache::Reset();
    }

    if (g_settings.display_show_gpu_stats != old_settings.display_show_gpu_stats)
      g_gpu->ResetStatistics();

    if (g_settings.cdrom_readahead_sectors != old_settings.cdrom_readahead_sectors)
      CDROM::SetReadaheadSectors(g_settings.cdrom_readahead_sectors);

    if (g_settings.rewind_enable != old_settings.rewind_enable ||
        g_settings.rewind_save_frequency != old_settings.rewind_save_frequency ||
        g_settings.rewind_save_slots != old_settings.rewind_save_slots ||
        g_settings.runahead_frames != old_settings.runahead_frames)
    {
      UpdateMemorySaveStateSettings();
    }

    if (g_settings.texture_replacements.enable_vram_write_replacements !=
          old_settings.texture_replacements.enable_vram_write_replacements ||
        g_settings.texture_replacements.preload_textures != old_settings.texture_replacements.preload_textures)
    {
      TextureReplacements::Reload();
    }

    if (g_settings.audio_backend != old_settings.audio_backend ||
        g_settings.increase_timer_resolution != old_settings.increase_timer_resolution ||
        g_settings.emulation_speed != old_settings.emulation_speed ||
        g_settings.fast_forward_speed != old_settings.fast_forward_speed ||
        g_settings.display_optimal_frame_pacing != old_settings.display_optimal_frame_pacing ||
        g_settings.display_skip_presenting_duplicate_frames != old_settings.display_skip_presenting_duplicate_frames ||
        g_settings.display_pre_frame_sleep != old_settings.display_pre_frame_sleep ||
        g_settings.display_pre_frame_sleep_buffer != old_settings.display_pre_frame_sleep_buffer ||
        g_settings.display_vsync != old_settings.display_vsync ||
        g_settings.display_disable_mailbox_presentation != old_settings.display_disable_mailbox_presentation ||
        g_settings.sync_to_host_refresh_rate != old_settings.sync_to_host_refresh_rate)
    {
      UpdateSpeedLimiterState();
    }

    if (g_settings.inhibit_screensaver != old_settings.inhibit_screensaver)
    {
      if (g_settings.inhibit_screensaver)
        PlatformMisc::SuspendScreensaver();
      else
        PlatformMisc::ResumeScreensaver();
    }

    PostProcessing::UpdateSettings();

#ifdef ENABLE_GDB_SERVER
    if (g_settings.debugging.enable_gdb_server != old_settings.debugging.enable_gdb_server ||
        g_settings.debugging.gdb_server_port != old_settings.debugging.gdb_server_port)
    {
      GDBServer::Shutdown();
      if (g_settings.debugging.enable_gdb_server)
        GDBServer::Initialize(g_settings.debugging.gdb_server_port);
    }
#endif
  }
  else
  {
    if (g_gpu_device)
    {
      if (g_settings.display_vsync != old_settings.display_vsync ||
          g_settings.display_disable_mailbox_presentation != old_settings.display_disable_mailbox_presentation)
      {
        UpdateDisplayVSync();
      }
    }
  }

  if (g_gpu_device)
  {
    if (g_settings.display_osd_scale != old_settings.display_osd_scale)
      ImGuiManager::SetGlobalScale(g_settings.display_osd_scale / 100.0f);
    if (g_settings.display_show_osd_messages != old_settings.display_show_osd_messages)
      ImGuiManager::SetShowOSDMessages(g_settings.display_show_osd_messages);
  }

  Achievements::UpdateSettings(old_settings);

  FullscreenUI::CheckForConfigChanges(old_settings);

#if ENABLE_DISCORD_PRESENCE
  if (g_settings.enable_discord_presence != old_settings.enable_discord_presence)
  {
    if (g_settings.enable_discord_presence)
      InitializeDiscordPresence();
    else
      ShutdownDiscordPresence();
  }
#endif


  if (g_settings.export_shared_memory != old_settings.export_shared_memory) [[unlikely]]
  {
    Error error;
    if (!Bus::ReallocateMemoryMap(g_settings.export_shared_memory, &error)) [[unlikely]]
    {
      ERROR_LOG(error.GetDescription());
      Panic("Failed to reallocate memory map. The log may contain more information.");
    }
  }

  if (g_settings.log_level != old_settings.log_level || g_settings.log_filter != old_settings.log_filter ||
      g_settings.log_timestamps != old_settings.log_timestamps ||
      g_settings.enable_debug_logging != old_settings.enable_debug_logging ||
      g_settings.log_to_console != old_settings.log_to_console ||
      g_settings.log_to_debug != old_settings.log_to_debug || g_settings.log_to_window != old_settings.log_to_window ||
      g_settings.log_to_file != old_settings.log_to_file)
  {
    g_settings.UpdateLogSettings();
  }
}

void System::WarnAboutUnsafeSettings()
{
  LargeString messages;
  auto append = [&messages](const char* icon, std::string_view msg) { messages.append_format("{} {}\n", icon, msg); };

  if (!g_settings.disable_all_enhancements)
  {
    if (g_settings.cpu_overclock_active)
    {
      append(ICON_EMOJI_WARNING,
             SmallString::from_format(
               TRANSLATE_FS("System", "CPU clock speed is set to {}% ({} / {}). This may crash games."),
               g_settings.GetCPUOverclockPercent(), g_settings.cpu_overclock_numerator,
               g_settings.cpu_overclock_denominator));
    }
    if (g_settings.cdrom_read_speedup > 1)
    {
      append(ICON_EMOJI_WARNING,
             SmallString::from_format(
               TRANSLATE_FS("System", "CD-ROM read speedup set to {}x (effective speed {}x). This may crash games."),
               g_settings.cdrom_read_speedup, g_settings.cdrom_read_speedup * 2));
    }
    if (g_settings.cdrom_seek_speedup != 1)
    {
      append(ICON_EMOJI_WARNING,
             SmallString::from_format(TRANSLATE_FS("System", "CD-ROM seek speedup set to {}. This may crash games."),
                                      (g_settings.cdrom_seek_speedup == 0) ?
                                        TinyString(TRANSLATE_SV("System", "Instant")) :
                                        TinyString::from_format("{}x", g_settings.cdrom_seek_speedup)));
    }
    if (g_settings.gpu_force_ntsc_timings)
    {
      append(ICON_FA_TV, TRANSLATE_SV("System", "Force NTSC timings is enabled. Games may run at incorrect speeds."));
    }
    if (!g_settings.IsUsingSoftwareRenderer())
    {
      if (g_settings.gpu_multisamples != 1)
      {
        append(ICON_EMOJI_WARNING,
               TRANSLATE_SV("System", "Multisample anti-aliasing is enabled, some games may not render correctly."));
      }
      if (g_settings.gpu_resolution_scale > 1 && g_settings.gpu_force_round_texcoords)
      {
        append(
          ICON_EMOJI_WARNING,
          TRANSLATE_SV("System", "Round upscaled texture coordinates is enabled. This may cause rendering errors."));
      }
    }
    if (g_settings.enable_8mb_ram)
    {
      append(ICON_EMOJI_WARNING,
        TRANSLATE_SV("System", "8MB RAM is enabled, this may be incompatible with some games."));
    }
  }
  else
  {
    append(ICON_FA_COGS, TRANSLATE_SV("System", "All enhancements are currently disabled."));
  }

  if (!g_settings.apply_compatibility_settings)
  {
    append(ICON_EMOJI_WARNING,
           TRANSLATE_STR("System", "Compatibility settings are not enabled. Some games may not function correctly."));
  }

  if (!messages.empty())
  {
    if (messages.back() == '\n')
      messages.pop_back();

    LogUnsafeSettingsToConsole(messages);
    Host::AddKeyedOSDMessage("performance_settings_warning", std::string(messages.view()), Host::OSD_WARNING_DURATION);
  }
  else
  {
    Host::RemoveKeyedOSDMessage("performance_settings_warning");
  }
}

void System::LogUnsafeSettingsToConsole(const SmallStringBase& messages)
{
  // a not-great way of getting rid of the icons for the console message
  LargeString console_messages = messages;
  for (;;)
  {
    const s32 pos = console_messages.find("\xef");
    if (pos >= 0)
    {
      console_messages.erase(pos, 3);
      console_messages.insert(pos, "[Unsafe Settings]");
    }
    else
    {
      break;
    }
  }
  WARNING_LOG(console_messages);
}

void System::CalculateRewindMemoryUsage(u32 num_saves, u32 resolution_scale, u64* ram_usage, u64* vram_usage)
{
  const u64 real_resolution_scale = std::max<u64>(g_settings.gpu_resolution_scale, 1u);
  *ram_usage = GetMaxSaveStateSize() * static_cast<u64>(num_saves);
  *vram_usage = ((VRAM_WIDTH * real_resolution_scale) * (g_vram_height * real_resolution_scale) * 4) *
                static_cast<u64>(g_settings.gpu_multisamples) * static_cast<u64>(num_saves);
}

void System::ClearMemorySaveStates()
{
  s_rewind_states.clear();
  s_runahead_states.clear();
}

void System::UpdateMemorySaveStateSettings()
{
  ClearMemorySaveStates();

  if (!SupportsMemoryStates())
  {
    s_memory_saves_enabled = false;
    s_rewind_save_frequency = -1;
    s_rewind_save_counter = -1;
    s_rewind_load_frequency = -1;
    s_rewind_load_counter = -1;
    s_rewinding_first_save = true;
    s_runahead_frames = 0;
    s_runahead_replay_frames = 0;
    s_runahead_replay_pending = false;
    return;
  }

  s_memory_saves_enabled = g_settings.rewind_enable;

  if (g_settings.rewind_enable)
  {
    s_rewind_save_frequency = static_cast<s32>(std::ceil(g_settings.rewind_save_frequency * s_throttle_frequency));
    s_rewind_save_counter = 0;

    u64 ram_usage, vram_usage;
    CalculateRewindMemoryUsage(g_settings.rewind_save_slots, g_settings.gpu_resolution_scale, &ram_usage, &vram_usage);
    INFO_LOG("Rewind is enabled, saving every {} frames, with {} slots and {}MB RAM and {}MB VRAM usage",
             std::max(s_rewind_save_frequency, 1), g_settings.rewind_save_slots, ram_usage / 1048576,
             vram_usage / 1048576);
  }
  else
  {
    s_rewind_save_frequency = -1;
    s_rewind_save_counter = -1;
  }

  s_rewind_load_frequency = -1;
  s_rewind_load_counter = -1;

  s_runahead_frames = g_settings.runahead_frames;
  s_runahead_replay_pending = false;
  if (s_runahead_frames > 0)
    INFO_LOG("Runahead is active with {} frames", s_runahead_frames);
}

bool System::LoadMemoryState(const MemorySaveState& mss)
{
  if (!SupportsMemoryStates())
    return false;

  StateWrapper sw(mss.state_data.cspan(), StateWrapper::Mode::Read, SAVE_STATE_VERSION);
  GPUTexture* host_texture = mss.vram_texture.get();
  if (!DoState(sw, &host_texture, true, true)) [[unlikely]]
  {
    Host::ReportErrorAsync("Error", "Failed to load memory save state, resetting.");
    ResetSystem();
    return false;
  }

  return true;
}

bool System::SaveMemoryState(MemorySaveState* mss)
{
  if (!SupportsMemoryStates())
    return false;

  if (mss->state_data.empty())
    mss->state_data.resize(GetMaxSaveStateSize());

  GPUTexture* host_texture = mss->vram_texture.release();
  StateWrapper sw(mss->state_data.span(), StateWrapper::Mode::Write, SAVE_STATE_VERSION);
  if (!DoState(sw, &host_texture, false, true))
  {
    ERROR_LOG("Failed to create rewind state.");
    delete host_texture;
    return false;
  }

#ifdef PROFILE_MEMORY_SAVE_STATES
  mss->state_size = sw.GetPosition();
#endif

  mss->vram_texture.reset(host_texture);
  return true;
}

bool System::SaveRewindState()
{
  if (!SupportsMemoryStates())
    return false;

#ifdef PROFILE_MEMORY_SAVE_STATES
  Common::Timer save_timer;
#endif

  // try to reuse the frontmost slot
  const u32 save_slots = g_settings.rewind_save_slots;
  MemorySaveState mss;
  while (s_rewind_states.size() >= save_slots)
  {
    mss = std::move(s_rewind_states.front());
    s_rewind_states.pop_front();
  }

  if (!SaveMemoryState(&mss))
    return false;

  s_rewind_states.push_back(std::move(mss));

#ifdef PROFILE_MEMORY_SAVE_STATES
  DEV_LOG("Saved rewind state ({} bytes, took {:.4f} ms)", s_rewind_states.back().state_size,
          save_timer.GetTimeMilliseconds());
#endif

  return true;
}

bool System::LoadRewindState(u32 skip_saves /*= 0*/, bool consume_state /*=true */)
{
  if (!SupportsMemoryStates())
    return false;

  while (skip_saves > 0 && !s_rewind_states.empty())
  {
    g_gpu_device->RecycleTexture(std::move(s_rewind_states.back().vram_texture));
    s_rewind_states.pop_back();
    skip_saves--;
  }

  if (s_rewind_states.empty())
    return false;

#ifdef PROFILE_MEMORY_SAVE_STATES
  Common::Timer load_timer;
#endif

  if (!LoadMemoryState(s_rewind_states.back()))
    return false;

  if (consume_state)
    s_rewind_states.pop_back();

#ifdef PROFILE_MEMORY_SAVE_STATES
  DEV_LOG("Rewind load took {:.4f} ms", load_timer.GetTimeMilliseconds());
#endif

  return true;
}

bool System::IsRewinding()
{
  return (s_rewind_load_frequency >= 0);
}

void System::SetRewinding(bool enabled)
{
  if (enabled && !SupportsMemoryStates())
    return;

  if (enabled)
  {
    const bool was_enabled = IsRewinding();

    // Try to rewind at the replay speed, or one per second maximum.
    const float load_frequency = std::min(g_settings.rewind_save_frequency, 1.0f);
    s_rewind_load_frequency = static_cast<s32>(std::ceil(load_frequency * s_throttle_frequency));
    s_rewind_load_counter = 0;

    if (!was_enabled && s_system_executing)
      s_system_interrupted = true;
  }
  else
  {
    s_rewind_load_frequency = -1;
    s_rewind_load_counter = -1;
    s_rewinding_first_save = true;
  }
}

void System::DoRewind()
{
  if (s_rewind_load_counter == 0)
  {
    const u32 skip_saves = BoolToUInt32(!s_rewinding_first_save);
    s_rewinding_first_save = false;
    LoadRewindState(skip_saves, false);
    ResetPerformanceCounters();
    s_rewind_load_counter = s_rewind_load_frequency;
  }
  else
  {
    s_rewind_load_counter--;
  }

  InvalidateDisplay();
  Host::PumpMessagesOnCPUThread();
  Internal::IdlePollUpdate();

  Throttle(Common::Timer::GetCurrentValue());
}

void System::SaveRunaheadState()
{
  if (!SupportsMemoryStates())
    return;

  // try to reuse the frontmost slot
  MemorySaveState mss;
  while (s_runahead_states.size() >= s_runahead_frames)
  {
    mss = std::move(s_runahead_states.front());
    s_runahead_states.pop_front();
  }

  if (!SaveMemoryState(&mss))
  {
    ERROR_LOG("Failed to save runahead state.");
    return;
  }

  s_runahead_states.push_back(std::move(mss));
}

bool System::DoRunahead()
{
  if (!SupportsMemoryStates())
    return false;

#ifdef PROFILE_MEMORY_SAVE_STATES
  static Common::Timer replay_timer;
#endif

  if (s_runahead_replay_pending)
  {
#ifdef PROFILE_MEMORY_SAVE_STATES
    DEV_LOG("runahead starting at frame {}", s_frame_number);
    replay_timer.Reset();
#endif

    // we need to replay and catch up - load the state,
    s_runahead_replay_pending = false;
    if (s_runahead_states.empty() || !LoadMemoryState(s_runahead_states.front()))
    {
      s_runahead_states.clear();
      return false;
    }

    // figure out how many frames we need to run to catch up
    s_runahead_replay_frames = static_cast<u32>(s_runahead_states.size());

    // and throw away all the states, forcing us to catch up below
    s_runahead_states.clear();

    // run the frames with no audio
    SPU::SetAudioOutputMuted(true);

#ifdef PROFILE_MEMORY_SAVE_STATES
    VERBOSE_LOG("Rewound to frame {}, took {:.2f} ms", s_frame_number, replay_timer.GetTimeMilliseconds());
#endif

    // we don't want to save the frame we just loaded. but we are "one frame ahead", because the frame we just tossed
    // was never saved, so return but don't decrement the counter
    InterruptExecution();
    CheckForAndExitExecution();
    return true;
  }
  else if (s_runahead_replay_frames == 0)
  {
    return false;
  }

  s_runahead_replay_frames--;
  if (s_runahead_replay_frames > 0)
  {
    // keep running ahead
    SaveRunaheadState();
    return true;
  }

#ifdef PROFILE_MEMORY_SAVE_STATES
  VERBOSE_LOG("Running {} frames to catch up took {:.2f} ms", s_runahead_frames, replay_timer.GetTimeMilliseconds());
#endif

  // we're all caught up. this frame gets saved in DoMemoryStates().
  SPU::SetAudioOutputMuted(false);

#ifdef PROFILE_MEMORY_SAVE_STATES
  DEV_LOG("runahead ending at frame {}, took {:.2f} ms", s_frame_number, replay_timer.GetTimeMilliseconds());
#endif

  return false;
}

void System::SetRunaheadReplayFlag()
{
  if (!SupportsMemoryStates() || s_runahead_frames == 0 || s_runahead_states.empty())
    return;

#ifdef PROFILE_MEMORY_SAVE_STATES
  DEV_LOG("Runahead rewind pending...");
#endif

  s_runahead_replay_pending = true;
}

void System::ShutdownSystem(bool save_resume_state)
{
  if (!IsValid())
    return;

  if (save_resume_state && SupportsSaveStates())
  {
    Error error;
    if (!SaveResumeState(&error))
    {
      Host::ReportErrorAsync(
        TRANSLATE_SV("System", "Error"),
        fmt::format(TRANSLATE_FS("System", "Failed to save resume state: {}"), error.GetDescription()));
    }
  }

  s_state = State::Stopping;
  if (!s_system_executing)
    DestroySystem();
}

bool System::CanUndoLoadState()
{
  return SupportsMemoryStates() && s_undo_load_state.has_value();
}

std::optional<ExtendedSaveStateInfo> System::GetUndoSaveStateInfo()
{
  std::optional<ExtendedSaveStateInfo> ssi;
  if (SupportsMemoryStates() && s_undo_load_state.has_value())
  {
    ssi.emplace();
    ssi->title = s_undo_load_state->title;
    ssi->serial = s_undo_load_state->serial;
    ssi->media_path = s_undo_load_state->media_path;
    ssi->screenshot = s_undo_load_state->screenshot;
    ssi->timestamp = 0;
  }

  return ssi;
}

bool System::UndoLoadState()
{
  if (!SupportsMemoryStates() || !s_undo_load_state.has_value())
    return false;

  Assert(IsValid());

  Error error;
  if (!LoadStateFromBuffer(s_undo_load_state.value(), &error, true))
  {
    Host::ReportErrorAsync("Error",
                           fmt::format("Failed to load undo state, resetting system:\n", error.GetDescription()));
    s_undo_load_state.reset();
    ResetSystem();
    return false;
  }

  INFO_LOG("Loaded undo save state.");
  s_undo_load_state.reset();
  return true;
}

bool System::SaveUndoLoadState()
{
  if (!SupportsMemoryStates())
    return false;

  if (!s_undo_load_state.has_value())
    s_undo_load_state.emplace();

  Error error;
  if (!SaveStateToBuffer(&s_undo_load_state.value(), &error))
  {
    Host::AddOSDMessage(
      fmt::format(TRANSLATE_FS("OSDMessage", "Failed to save undo load state:\n{}"), error.GetDescription()),
      Host::OSD_CRITICAL_ERROR_DURATION);
    s_undo_load_state.reset();
    return false;
  }

  INFO_LOG("Saved undo load state: {} bytes", s_undo_load_state->state_size);
  return true;
}

bool System::IsRunningAtNonStandardSpeed()
{
  if (!IsValid())
    return false;

  return (s_target_speed != 1.0f && !s_syncing_to_host);
}

s32 System::GetAudioOutputVolume()
{
  return g_settings.GetAudioOutputVolume(IsRunningAtNonStandardSpeed());
}

s32 System::GetAudioOutputGainDB()
{
  if (!IsArcadeVideoTiming())
    return 0;

  const s32 board_gain_db =
    s_arcade_machine_handler ? s_arcade_machine_handler->GetHostOutputGainDB() : Arcade::DEFAULT_HOST_OUTPUT_GAIN_DB;
  return board_gain_db + g_settings.audio_arcade_gain_adjustment_db;
}

void System::UpdateVolume()
{
  if (!IsValid())
    return;

  SPU::GetOutputStream()->SetOutputVolume(GetAudioOutputVolume(), GetAudioOutputGainDB());
}

bool System::SaveScreenshot(const char* filename, DisplayScreenshotMode mode, DisplayScreenshotFormat format,
                            u8 quality, bool compress_on_thread)
{
  if (!System::IsValid())
    return false;

  std::string auto_filename;
  if (!filename)
  {
    const std::string sanitized_name = Path::SanitizeFileName(System::GetGameTitle());
    const char* extension = Settings::GetDisplayScreenshotFormatExtension(format);
    std::string basename;
    if (sanitized_name.empty())
      basename = fmt::format("{}", GetTimestampStringForFileName());
    else
      basename = fmt::format("{} {}", sanitized_name, GetTimestampStringForFileName());

    auto_filename = fmt::format("{}" FS_OSPATH_SEPARATOR_STR "{}.{}", EmuFolders::Screenshots, basename, extension);

    // handle quick screenshots to the same filename
    u32 next_suffix = 1;
    while (FileSystem::FileExists(auto_filename.c_str()))
    {
      auto_filename = fmt::format("{}" FS_OSPATH_SEPARATOR_STR "{} ({}).{}", EmuFolders::Screenshots, basename,
                                  next_suffix, extension);
      next_suffix++;
    }

    filename = auto_filename.c_str();
  }

  return g_gpu->RenderScreenshotToFile(filename, mode, quality, compress_on_thread, true);
}

static std::string_view GetCaptureTypeForMessage(bool capture_video, bool capture_audio)
{
  return capture_video ? (capture_audio ? TRANSLATE_SV("System", "capturing audio and video") :
                                          TRANSLATE_SV("System", "capturing video")) :
                         TRANSLATE_SV("System", "capturing audio");
}

MediaCapture* System::GetMediaCapture()
{
  return s_media_capture.get();
}

std::string System::GetNewMediaCapturePath(const std::string_view title, const std::string_view container)
{
  const std::string sanitized_name = Path::SanitizeFileName(title);
  std::string path;
  if (sanitized_name.empty())
  {
    path = Path::Combine(EmuFolders::Videos, fmt::format("{}.{}", GetTimestampStringForFileName(), container));
  }
  else
  {
    path = Path::Combine(EmuFolders::Videos,
                         fmt::format("{} {}.{}", sanitized_name, GetTimestampStringForFileName(), container));
  }

  return path;
}

bool System::StartMediaCapture(std::string path)
{
  const bool capture_video = Host::GetBaseBoolSettingValue("MediaCapture", "VideoCapture", true);
  const bool capture_audio = Host::GetBaseBoolSettingValue("MediaCapture", "AudioCapture", true);
  return StartMediaCapture(std::move(path), capture_video, capture_audio);
}

bool System::StartMediaCapture(std::string path, bool capture_video, bool capture_audio)
{
  if (!IsValid())
    return false;

  if (s_media_capture)
    StopMediaCapture();

  // Need to work out the size.
  u32 capture_width =
    Host::GetBaseUIntSettingValue("MediaCapture", "VideoWidth", Settings::DEFAULT_MEDIA_CAPTURE_VIDEO_WIDTH);
  u32 capture_height =
    Host::GetBaseUIntSettingValue("MediaCapture", "VideoHeight", Settings::DEFAULT_MEDIA_CAPTURE_VIDEO_HEIGHT);
  const GPUTexture::Format capture_format =
    g_gpu_device->HasSurface() ? g_gpu_device->GetWindowFormat() : GPUTexture::Format::RGBA8;
  const float fps = System::GetThrottleFrequency();
  if (capture_video)
  {
    // TODO: This will be a mess with GPU thread.
    if (Host::GetBaseBoolSettingValue("MediaCapture", "VideoAutoSize", false))
    {
      GSVector4i unused_display_rect, unused_draw_rect;
      g_gpu->CalculateScreenshotSize(DisplayScreenshotMode::InternalResolution, &capture_width, &capture_height,
                                     &unused_display_rect, &unused_draw_rect);
    }

    MediaCapture::AdjustVideoSize(&capture_width, &capture_height);
  }

  // TODO: Render anamorphic capture instead?
  constexpr float aspect = 1.0f;

  if (path.empty())
  {
    path = GetNewMediaCapturePath(
      GetGameTitle(),
      Host::GetBaseStringSettingValue("MediaCapture", "Container", Settings::DEFAULT_MEDIA_CAPTURE_CONTAINER));
  }

  const MediaCaptureBackend backend =
    MediaCapture::ParseBackendName(
      Host::GetBaseStringSettingValue("MediaCapture", "Backend",
                                      MediaCapture::GetBackendName(Settings::DEFAULT_MEDIA_CAPTURE_BACKEND))
        .c_str())
      .value_or(Settings::DEFAULT_MEDIA_CAPTURE_BACKEND);

  Error error;
  s_media_capture = MediaCapture::Create(backend, &error);
  if (!s_media_capture ||
      !s_media_capture->BeginCapture(
        fps, aspect, capture_width, capture_height, capture_format, SPU::SAMPLE_RATE, std::move(path), capture_video,
        Host::GetBaseSmallStringSettingValue("MediaCapture", "VideoCodec"),
        Host::GetBaseUIntSettingValue("MediaCapture", "VideoBitrate", Settings::DEFAULT_MEDIA_CAPTURE_VIDEO_BITRATE),
        Host::GetBaseBoolSettingValue("MediaCapture", "VideoCodecUseArgs", false) ?
          Host::GetBaseStringSettingValue("MediaCapture", "VideoCodecArgs") :
          std::string(),
        capture_audio, Host::GetBaseSmallStringSettingValue("MediaCapture", "AudioCodec"),
        Host::GetBaseUIntSettingValue("MediaCapture", "AudioBitrate", Settings::DEFAULT_MEDIA_CAPTURE_AUDIO_BITRATE),
        Host::GetBaseBoolSettingValue("MediaCapture", "AudioCodecUseArgs", false) ?
          Host::GetBaseStringSettingValue("MediaCapture", "AudioCodecArgs") :
          std::string(),
        &error))
  {
    Host::AddIconOSDMessage(
      "MediaCapture", ICON_FA_EXCLAMATION_TRIANGLE,
      fmt::format(TRANSLATE_FS("System", "Failed to create media capture: {0}"), error.GetDescription()),
      Host::OSD_ERROR_DURATION);
    s_media_capture.reset();
    Host::OnMediaCaptureStopped();
    return false;
  }

  Host::AddIconOSDMessage(
    "MediaCapture", ICON_FA_CAMERA,
    fmt::format(TRANSLATE_FS("System", "Starting {0} to '{1}'."),
                GetCaptureTypeForMessage(s_media_capture->IsCapturingVideo(), s_media_capture->IsCapturingAudio()),
                Path::GetFileName(s_media_capture->GetPath())),
    Host::OSD_INFO_DURATION);

  Host::OnMediaCaptureStarted();
  return true;
}

void System::StopMediaCapture()
{
  if (!s_media_capture)
    return;

  const bool was_capturing_audio = s_media_capture->IsCapturingAudio();
  const bool was_capturing_video = s_media_capture->IsCapturingVideo();

  Error error;
  if (s_media_capture->EndCapture(&error))
  {
    Host::AddIconOSDMessage("MediaCapture", ICON_FA_CAMERA,
                            fmt::format(TRANSLATE_FS("System", "Stopped {0} to '{1}'."),
                                        GetCaptureTypeForMessage(was_capturing_video, was_capturing_audio),
                                        Path::GetFileName(s_media_capture->GetPath())),
                            Host::OSD_INFO_DURATION);
  }
  else
  {
    Host::AddIconOSDMessage(
      "MediaCapture", ICON_FA_EXCLAMATION_TRIANGLE,
      fmt::format(TRANSLATE_FS("System", "Stopped {0}: {1}."),
                  GetCaptureTypeForMessage(s_media_capture->IsCapturingVideo(), s_media_capture->IsCapturingAudio()),
                  error.GetDescription()),
      Host::OSD_INFO_DURATION);
  }
  s_media_capture.reset();

  Host::OnMediaCaptureStopped();
}

static constexpr const char ARCADE_LOAD_REJECTED_TITLE[] = "Cannot Load Save State";
static constexpr const char ARCADE_NVRAM_MISMATCH_MESSAGE[] =
  "This save state was created with different NVRAM data. Cabinet settings or bookkeeping may have changed since "
  "it was saved, including through the test menu. Loading has been blocked to preserve your current data.";

std::string System::BuildArcadeIdentityRecord(const Arcade::BootContext& context)
{
  std::string record;
  const auto out = std::back_inserter(record);
  const Arcade::Database::GameDefinition& game = *context.game_definition;
  fmt::format_to(out, "handler={}\ngame={}\nsystem={}\nbios_profile={}\nregion={}\nhardware_profile={}\n",
                 context.machine_handler_id, context.canonical_game_id, context.system_id, context.bios_profile_id,
                 context.region, game.hardware_profile);
  for (const Arcade::Database::ROMDefinition& rom : game.roms)
  {
    fmt::format_to(out, "rom={}:{}:{}:{}:{:08x}:{}\n", rom.role, rom.region, rom.name, rom.size, rom.crc32, rom.sha1);
  }
  for (const Arcade::Database::MediaDefinition& media : game.media)
    fmt::format_to(out, "media={}:{}:{}\n", media.role, media.name, media.sha1);
  // Modified files tie a state to the exact files it was saved with. Original files add nothing.
  for (const std::string& file : Arcade::GetModifiedGameFiles())
    fmt::format_to(out, "modified_file={}\n", file);
  // The Konami GV BIOS gained a database definition after GV save states existed. Its image is identified by
  // bios_hash below, so leaving it out keeps those states loadable.
  if (context.firmware_definition && context.machine_handler_id != "konami_gv")
  {
    fmt::format_to(out, "firmware={}\n", context.firmware_definition->id);
    for (const Arcade::Database::ROMDefinition& rom : context.firmware_definition->roms)
      fmt::format_to(out, "firmware_rom={}:{}:{}:{:08x}:{}\n", rom.role, rom.name, rom.size, rom.crc32, rom.sha1);
  }
  fmt::format_to(out, "bios_hash={}\nram_size={}\nvram_height={}\n", BIOS::ImageInfo::GetHashString(s_bios_hash),
                 Bus::g_ram_size, g_vram_height);
  return record;
}

Arcade::SaveState::Hash System::GetArcadeIdentity(u32 state_version)
{
  // A save made by an older format that this build upgrades on load carries that format's identity.
  std::string record = s_arcade_identity_record;
  fmt::format_to(std::back_inserter(record), "state_version={}\n", state_version);

  // The CPU clock can change during a session, and pending event timestamps depend on it.
  s_arcade_machine_handler->AppendStateIdentity(&record);
  fmt::format_to(std::back_inserter(record), "cpu_clock={}:{}:{}\n", static_cast<bool>(g_settings.cpu_overclock_active),
                 g_settings.cpu_overclock_numerator, g_settings.cpu_overclock_denominator);
  return Arcade::SaveState::HashBytes(std::span<const u8>(reinterpret_cast<const u8*>(record.data()), record.size()));
}

void System::GetArcadeNVRAMComponents(std::vector<Arcade::SaveState::NVRAMComponent>* components)
{
  components->clear();
  s_arcade_machine_handler->GetNVRAMComponents(components);
}

bool System::DoArcadeState(StateWrapper& sw)
{
  std::string handler_id = s_arcade_handler_id;
  u32 version = s_arcade_machine_handler->GetStateVersion();
  sw.Do(&handler_id);
  sw.Do(&version);
  if (sw.IsReading() && (handler_id != s_arcade_handler_id || version != s_arcade_machine_handler->GetStateVersion()))
  {
    ERROR_LOG("Arcade state section is for '{}' v{}, running '{}' v{}.", handler_id, version, s_arcade_handler_id,
              s_arcade_machine_handler->GetStateVersion());
    return false;
  }

  if (sw.HasError() || !s_arcade_machine_handler->DoState(sw))
  {
    ERROR_LOG("Arcade board state for '{}' failed to {}.", s_arcade_handler_id, sw.IsReading() ? "load" : "save");
    return false;
  }

  return sw.DoMarker("ArcadeEnd");
}

bool System::IsGlobalSaveStatePath(std::string_view path)
{
  const std::string_view name = Path::GetFileName(path);
  if (StringUtil::EqualNoCase(name, Path::GetFileName(GetGlobalSaveStateFileName(-1))))
    return true;

  for (s32 i = 1; i <= GLOBAL_SAVE_STATE_SLOTS; i++)
  {
    if (StringUtil::EqualNoCase(name, Path::GetFileName(GetGlobalSaveStateFileName(i))))
      return true;
  }

  return false;
}

bool System::SaveArcadeState(const char* path, s32 slot, std::string_view label, bool backup_existing_save,
                             Error* error, bool check_readiness)
{
  if (IsGlobalSaveStatePath(path))
  {
    Error::SetStringView(error, TRANSLATE_SV("System", "Global save slots are not available for arcade games."));
    return false;
  }

  if (check_readiness && !s_arcade_machine_handler->CanSaveState(error))
    return false;

  Common::Timer save_timer;

  // Overwriting a save of this game keeps its slot and label; slot ownership lives in the metadata.
  Arcade::SaveState::Metadata existing;
  const bool exists = FileSystem::FileExists(path);
  const bool owned = exists && Arcade::SaveState::ReadFileMetadata(path, &existing, nullptr) &&
                     StringUtil::EqualNoCase(existing.game_id, s_running_game_serial);
  if (owned)
  {
    slot = existing.slot;
    label = existing.label;
  }

  if (slot != Arcade::SaveState::SLOT_NONE)
  {
    for (const Arcade::SaveState::Entry& entry : Arcade::SaveState::FindSaves(s_running_game_serial))
    {
      if (entry.metadata.slot != slot)
        continue;

      if (entry.duplicate_slot)
      {
        Error::SetStringFmt(error,
                            TRANSLATE_FS("System", "More than one save claims {}. Resolve the duplicate from the "
                                                   "Load State menu before saving to it."),
                            Arcade::SaveState::GetSlotDisplayName(slot));
        return false;
      }

      if (!StringUtil::EqualNoCase(Path::Canonicalize(entry.path), Path::Canonicalize(path)))
      {
        Error::SetStringFmt(error, TRANSLATE_FS("System", "{} is already used by '{}'."),
                            Arcade::SaveState::GetSlotDisplayName(slot), Path::GetFileName(entry.path));
        return false;
      }
    }
  }

  Arcade::SaveState::Metadata metadata;
  metadata.handler_id = s_arcade_handler_id;
  metadata.handler_state_version = s_arcade_machine_handler->GetStateVersion();
  metadata.game_id = s_running_game_serial;
  metadata.game_title = s_running_game_title;
  metadata.archive_base = s_arcade_archive_base;
  metadata.identity = GetArcadeIdentity();
  metadata.created_time = static_cast<u64>(std::time(nullptr));
  metadata.slot = slot;
  metadata.label = (slot == Arcade::SaveState::SLOT_NONE && label.empty()) ? Path::GetFileTitle(path) : label;
  metadata.save_id = Arcade::SaveState::GenerateSaveID();

  // Board state and NVRAM fingerprints are captured at the same emulated instant.
  std::vector<Arcade::SaveState::NVRAMComponent> components;
  GetArcadeNVRAMComponents(&components);
  metadata.nvram = Arcade::SaveState::FingerprintNVRAM(components);
  metadata.cpu_execution_mode = static_cast<u8>(g_settings.cpu_execution_mode);

  SaveStateBuffer buffer;
  if (!SaveStateToBuffer(&buffer, error, 256))
    return false;

  buffer.arcade = true;
  buffer.media_path.clear();
  if (!Arcade::SaveState::SerializeMetadata(metadata, &buffer.arcade_metadata, error))
    return false;

  // The previous save stays at its path until the new file is complete; the backup is a copy.
  if (backup_existing_save && exists)
    BackupSaveStateFile(path);

  auto fp = FileSystem::CreateAtomicRenamedFile(path, "wb", error);
  if (!fp)
  {
    Error::AddPrefixFmt(error, "Cannot open '{}': ", Path::GetFileName(path));
    return false;
  }

  if (!SaveStateBufferToFile(buffer, fp.get(), error, g_settings.save_state_compression))
  {
    FileSystem::DiscardAtomicRenamedFile(fp);
    return false;
  }

  // Committing replaces the previous save only when the new file is complete; confirm the file at the path is the one
  // just written.
  Error commit_error;
  if (!FileSystem::CommitAtomicRenamedFile(fp, &commit_error))
  {
    Error::SetStringFmt(error, TRANSLATE_FS("System", "Failed to write '{}'. Any previous save there is unchanged."),
                        Path::GetFileName(path));
    Error::AddSuffixFmt(error, " ({})", commit_error.GetDescription());
    return false;
  }

  // The previous save has been replaced at this point, so a file that does not read back is reported as such.
  Arcade::SaveState::Metadata written;
  if (!Arcade::SaveState::ReadFileMetadata(path, &written, nullptr) || written.save_id != metadata.save_id)
  {
    Error::SetStringFmt(error,
                        TRANSLATE_FS("System", "'{}' was written but does not read back as this save. The previous "
                                               "save there was replaced."),
                        Path::GetFileName(path));
    return false;
  }

  INFO_LOG("Saved arcade state '{}' ({}, {} NVRAM components, {} bytes) in {:.2f} ms.", Path::GetFileName(path),
           Arcade::SaveState::GetSlotDisplayName(slot), components.size(), buffer.state_size,
           save_timer.GetTimeMilliseconds());
  Host::AddIconOSDMessage("save_state", ICON_EMOJI_FLOPPY_DISK,
                          fmt::format(TRANSLATE_FS("OSDMessage", "State saved to '{}'."), Path::GetFileName(path)),
                          5.0f);
  return true;
}

bool System::SaveNamedState(std::string_view label, Error* error)
{
  if (!IsValid() || !s_arcade_machine_handler)
  {
    Error::SetStringView(error, SAVE_STATE_UNSUPPORTED_MESSAGE);
    return false;
  }

  if (label.empty())
  {
    Error::SetStringView(error, TRANSLATE_SV("System", "A named save needs a name."));
    return false;
  }

  const std::string name =
    Arcade::SaveState::GetDefaultFileName(s_arcade_archive_base, Arcade::SaveState::SLOT_NONE, label);
  std::string path = Path::Combine(EmuFolders::SaveStates, name);
  for (u32 n = 2; FileSystem::FileExists(path.c_str()); n++)
    path = Path::Combine(EmuFolders::SaveStates, fmt::format("{}-{}.sav", Path::GetFileTitle(name), n));

  return SaveArcadeState(path.c_str(), Arcade::SaveState::SLOT_NONE, label, false, error);
}

bool System::QueueArcadeSaveIfPending(const char* path, s32 slot, std::string_view label, bool backup_existing_save,
                                      bool named)
{
  std::string message;
  if (!s_arcade_machine_handler || !s_arcade_machine_handler->IsSaveReadinessPending(&message))
    return false;

  const std::string target = named ? std::string(label) : std::string(Path::GetFileName(path));
  if (s_pending_arcade_save.has_value())
  {
    const PendingArcadeSave& current = *s_pending_arcade_save;
    if (current.named == named && (named ? (current.label == label) : (current.path == path)))
    {
      // Repeated presses for the same target keep the original request and its deadline.
      INFO_LOG("Arcade save to '{}' is already queued.", target);
      Host::AddIconOSDMessage("arcade_pending_save", ICON_EMOJI_FLOPPY_DISK,
                              fmt::format(TRANSLATE_FS("System", "Save already queued: {}"), message),
                              Host::OSD_INFO_DURATION);
      return true;
    }

    INFO_LOG("Queued arcade save to '{}' replaced by '{}'.",
             current.named ? current.label : std::string(Path::GetFileName(current.path)), target);
  }

  PendingArcadeSave request{path,  std::string(label),         slot,  backup_existing_save,
                            named, PENDING_ARCADE_SAVE_FRAMES, false, {}};
  if (!named)
  {
    Arcade::SaveState::Metadata existing;
    request.target_existed = FileSystem::FileExists(path);
    if (request.target_existed && Arcade::SaveState::ReadFileMetadata(path, &existing, nullptr))
      request.target_save_id = existing.save_id;
  }

  const bool replaced = s_pending_arcade_save.has_value();
  s_pending_arcade_save = std::move(request);
  INFO_LOG("Arcade save to '{}' queued; it waits for the board to become ready.", target);
  Host::AddIconOSDMessage("arcade_pending_save", ICON_EMOJI_FLOPPY_DISK,
                          fmt::format(replaced ?
                                        TRANSLATE_FS("System", "Save queued (replaces the previous queued save): {}") :
                                        TRANSLATE_FS("System", "Save queued: {}"),
                                      message),
                          Host::OSD_INFO_DURATION);
  return true;
}

bool System::SaveStateWhenReady(const char* path, Error* error, bool backup_existing_save)
{
  if (!CheckSaveStateSupport(error))
    return false;

  if (s_arcade_machine_handler && !IsGlobalSaveStatePath(path) &&
      QueueArcadeSaveIfPending(path, Arcade::SaveState::GetSlotFromFileName(path), {}, backup_existing_save, false))
  {
    return true;
  }

  return SaveState(path, error, backup_existing_save);
}

bool System::SaveNamedStateWhenReady(std::string_view label, Error* error)
{
  if (IsValid() && s_arcade_machine_handler && !label.empty() &&
      QueueArcadeSaveIfPending("", Arcade::SaveState::SLOT_NONE, label, false, true))
  {
    return true;
  }

  return SaveNamedState(label, error);
}

bool System::HasPendingArcadeSave()
{
  return s_pending_arcade_save.has_value();
}

void System::CancelPendingArcadeSave(std::string_view reason)
{
  if (!s_pending_arcade_save.has_value())
    return;

  s_pending_arcade_save.reset();
  INFO_LOG("Pending arcade save cancelled: {}.", reason);
  Host::AddIconOSDMessage("arcade_pending_save", ICON_FA_EXCLAMATION_TRIANGLE,
                          fmt::format(TRANSLATE_FS("System", "The pending save was cancelled because {}."), reason),
                          Host::OSD_ERROR_DURATION);
}

// Runs at the frame boundary where host work runs, so the state and the NVRAM fingerprints are captured together
// by the ordinary save path. Board activity is never paused or delayed for it.
void System::ProcessPendingArcadeSave()
{
  if (!s_pending_arcade_save.has_value())
    return;

  if (!s_arcade_machine_handler)
  {
    s_pending_arcade_save.reset();
    return;
  }

  Error error;
  if (s_arcade_machine_handler->CanSaveState(&error))
  {
    const PendingArcadeSave request = std::move(*s_pending_arcade_save);
    s_pending_arcade_save.reset();

    if (!request.named)
    {
      // Never write over a file that appeared, disappeared or was replaced while the request waited.
      Arcade::SaveState::Metadata existing;
      const bool exists = FileSystem::FileExists(request.path.c_str());
      const bool same_target =
        (exists == request.target_existed) &&
        (!exists || (Arcade::SaveState::ReadFileMetadata(request.path.c_str(), &existing, nullptr) &&
                     existing.save_id == request.target_save_id));
      if (!same_target)
      {
        INFO_LOG("Queued arcade save to '{}' not written: the target changed while waiting.",
                 Path::GetFileName(request.path));
        Host::AddIconOSDMessage(
          "arcade_pending_save", ICON_FA_EXCLAMATION_TRIANGLE,
          fmt::format(TRANSLATE_FS("System", "The queued save to '{}' was not written because that save file "
                                             "changed while it was waiting."),
                      Path::GetFileName(request.path)),
          Host::OSD_ERROR_DURATION);
        return;
      }
    }

    const bool saved = request.named ? SaveNamedState(request.label, &error) :
                                       SaveArcadeState(request.path.c_str(), request.slot, request.label,
                                                       request.backup_existing_save, &error);
    if (!saved)
    {
      Host::AddIconOSDMessage("arcade_pending_save", ICON_FA_EXCLAMATION_TRIANGLE,
                              fmt::format(TRANSLATE_FS("System", "Failed to save state: {}"), error.GetDescription()),
                              Host::OSD_ERROR_DURATION);
    }
    return;
  }

  if (--s_pending_arcade_save->frames_left == 0)
  {
    s_pending_arcade_save.reset();
    INFO_LOG("Pending arcade save timed out: {}", error.GetDescription());
    Host::AddIconOSDMessage("arcade_pending_save", ICON_FA_EXCLAMATION_TRIANGLE,
                            fmt::format(TRANSLATE_FS("System", "Failed to save state: {}"), error.GetDescription()),
                            Host::OSD_ERROR_DURATION);
  }
}

std::vector<std::string> System::GetArcadeNVRAMFingerprints()
{
  std::vector<std::string> out;
  if (!s_arcade_machine_handler)
    return out;

  std::vector<Arcade::SaveState::NVRAMComponent> components;
  GetArcadeNVRAMComponents(&components);
  for (const Arcade::SaveState::NVRAMFingerprint& fp : Arcade::SaveState::FingerprintNVRAM(components))
    out.push_back(fmt::format("{}={}", fp.id, Arcade::SaveState::FormatHash(fp.hash)));
  return out;
}

bool System::IsArcadeSaveReady(Error* error)
{
  return !s_arcade_machine_handler || s_arcade_machine_handler->CanSaveState(error);
}

bool System::SaveArcadeDiagnosticState(const char* path, Error* error)
{
  if (!s_arcade_machine_handler)
  {
    Error::SetStringView(error, "No arcade machine is running.");
    return false;
  }

  return SaveArcadeState(path, Arcade::SaveState::SLOT_NONE, {}, false, error, false);
}

bool System::DumpArcadeNVRAM(std::string_view directory, std::string_view prefix)
{
  if (!s_arcade_machine_handler)
    return false;

  std::vector<Arcade::SaveState::NVRAMComponent> components;
  GetArcadeNVRAMComponents(&components);
  bool ok = true;
  for (const Arcade::SaveState::NVRAMComponent& component : components)
  {
    const std::string path = Path::Combine(directory, fmt::format("{}.{}.bin", prefix, component.id));
    ok = FileSystem::WriteBinaryFile(path.c_str(), component.contents.data(), component.contents.size()) && ok;
  }
  return ok;
}

void System::RejectArcadeLoad(std::string_view message, Error* error)
{
  Error::SetStringView(error, message);
  s_load_rejection_reported = true;
  Host::ReportErrorAsync(TRANSLATE_SV("System", ARCADE_LOAD_REJECTED_TITLE), message);
}

bool System::PreflightArcadeState(const SaveStateBuffer& buffer, const Arcade::SaveState::Metadata& metadata,
                                  Error* error)
{
  if (buffer.version > SAVE_STATE_VERSION || buffer.version < ARCADE_SAVE_STATE_OLDEST_UPGRADABLE_VERSION)
  {
    Error::SetStringFmt(error, TRANSLATE_FS("System", "This save state uses format version {}; this build uses {}."),
                        buffer.version, SAVE_STATE_VERSION);
    return false;
  }

  if (buffer.version < s_arcade_machine_handler->GetOldestLoadableSaveStateVersion())
  {
    Error::SetStringView(error, TRANSLATE_SV("System", "This save state was made by an older version of ArcadeDuck that "
                                                       "did not save all of this board's memory. Start the game normally "
                                                       "and make a new save."));
    return false;
  }

  if (!StringUtil::EqualNoCase(metadata.game_id, s_running_game_serial))
  {
    Error::SetStringFmt(error, TRANSLATE_FS("System", "This save state belongs to '{}' ({}), not the running game."),
                        metadata.game_title, metadata.game_id);
    return false;
  }

  if (!s_arcade_machine_handler->CanLoadState(error))
    return false;

  if (metadata.handler_id != s_arcade_handler_id ||
      metadata.handler_state_version != s_arcade_machine_handler->GetStateVersion())
  {
    ERROR_LOG("Arcade state handler '{}' v{} does not match '{}' v{}.", metadata.handler_id,
              metadata.handler_state_version, s_arcade_handler_id, s_arcade_machine_handler->GetStateVersion());
    Error::SetStringView(error, TRANSLATE_SV("System", "This save state was created by an incompatible version of "
                                                       "this arcade system's emulation."));
    return false;
  }

  // CPU execution modes do not produce interchangeable machine state, so a save only loads in the mode it was made
  // with. The mode is never switched automatically.
  if (metadata.cpu_execution_mode != static_cast<u8>(g_settings.cpu_execution_mode))
  {
    const char* saved_mode =
      Settings::GetCPUExecutionModeDisplayName(static_cast<CPUExecutionMode>(metadata.cpu_execution_mode));
    const char* current_mode = Settings::GetCPUExecutionModeDisplayName(g_settings.cpu_execution_mode);
    Error::SetStringFmt(error,
                        TRANSLATE_FS("System", "This save state was created using {0}. ArcadeDuck is currently using "
                                               "{1}. Switch to {0} before loading this save."),
                        saved_mode, current_mode);
    return false;
  }

  if (metadata.identity != GetArcadeIdentity(buffer.version))
  {
    ERROR_LOG("Arcade state identity {} does not match the running machine {}.",
              Arcade::SaveState::FormatHash(metadata.identity),
              Arcade::SaveState::FormatHash(GetArcadeIdentity(buffer.version)));
    Error::SetStringView(error, TRANSLATE_SV("System", "This save state was created with a different ROM, BIOS, "
                                                       "media or machine configuration (including the CPU clock)."));
    return false;
  }

  if (metadata.slot != Arcade::SaveState::SLOT_NONE)
  {
    const std::vector<Arcade::SaveState::Entry> entries = Arcade::SaveState::FindSaves(metadata.game_id);
    if (std::count_if(entries.begin(), entries.end(),
                      [&metadata](const Arcade::SaveState::Entry& e) { return e.metadata.slot == metadata.slot; }) > 1)
    {
      Error::SetStringFmt(error,
                          TRANSLATE_FS("System", "More than one save claims {}. Resolve the duplicate from the Load "
                                                 "State menu before loading it."),
                          Arcade::SaveState::GetSlotDisplayName(metadata.slot));
      return false;
    }
  }

  std::vector<Arcade::SaveState::NVRAMComponent> components;
  GetArcadeNVRAMComponents(&components);
  std::vector<Arcade::SaveState::NVRAMMismatch> mismatches =
    Arcade::SaveState::FindNVRAMMismatches(components, metadata.nvram);
  std::vector<std::string_view> changed_files;
  for (const Arcade::SaveState::NVRAMComponent& component : components)
  {
    if (!component.file || !component.file->CheckDiskUnchanged(component.id, nullptr))
      changed_files.push_back(component.id);
  }

  if (mismatches.empty() && changed_files.empty())
    return true;

  // When only removable media (memory cards) differ, they are named; anything else is the cabinet's own NVRAM.
  const auto media_name = [](std::string_view id) { return s_arcade_machine_handler->GetRemovableMediaName(id); };
  if (std::any_of(changed_files.begin(), changed_files.end(),
                  [&](std::string_view id) { return media_name(id).empty(); }) ||
      std::any_of(mismatches.begin(), mismatches.end(), [&](const auto& m) { return media_name(m.id).empty(); }))
  {
    Error::SetStringView(error, TRANSLATE_SV("System", ARCADE_NVRAM_MISMATCH_MESSAGE));
    return false;
  }

  std::string message;
  for (const std::string_view id : changed_files)
  {
    message += fmt::format(TRANSLATE_FS("System", "The {} file was changed outside ArcadeDuck since it was inserted. "),
                           media_name(id));
  }
  for (const Arcade::SaveState::NVRAMMismatch& mismatch : mismatches)
  {
    const std::string name = media_name(mismatch.id);
    switch (mismatch.kind)
    {
      case Arcade::SaveState::NVRAMMismatch::Kind::MissingNow:
        message +=
          fmt::format(TRANSLATE_FS("System", "This save state expects the {}, but no card is inserted. "), name);
        break;
      case Arcade::SaveState::NVRAMMismatch::Kind::AddedNow:
        message +=
          fmt::format(TRANSLATE_FS("System", "This save state was made without the {}; eject it first. "), name);
        break;
      case Arcade::SaveState::NVRAMMismatch::Kind::Contents:
        message += fmt::format(TRANSLATE_FS("System", "The {} is a different card, or the game has written to it since "
                                                      "this save state was made. "),
                               name);
        break;
    }
  }
  message += TRANSLATE_SV("System", "Loading has been blocked to protect the card's data.");
  Error::SetStringView(error, message);
  return false;
}

bool System::LoadArcadeState(const char* path, Error* error)
{
  CancelPendingArcadeSave(TRANSLATE_SV("System", "a state was loaded"));
  Common::Timer load_timer;
  Error local_error;

  SaveStateBuffer buffer;
  Arcade::SaveState::Metadata metadata;
  {
    auto fp = FileSystem::OpenManagedCFile(path, "rb", &local_error);
    if (!fp || !LoadStateBufferFromFile(&buffer, fp.get(), &local_error, true, true, false, true))
    {
      ERROR_LOG("Arcade state '{}' unreadable: {}", Path::GetFileName(path), local_error.GetDescription());
      RejectArcadeLoad(TRANSLATE_SV("System", "The save state file is missing, unreadable or corrupted."), error);
      return false;
    }
  }

  if (!buffer.arcade)
  {
    RejectArcadeLoad(TRANSLATE_SV("System", "This save state was not created for an arcade game."), error);
    return false;
  }

  if (!Arcade::SaveState::ParseMetadata(buffer.arcade_metadata, &metadata, &local_error))
  {
    ERROR_LOG("Arcade state '{}' metadata: {}", Path::GetFileName(path), local_error.GetDescription());
    RejectArcadeLoad(local_error.GetDescription().starts_with("Unsupported arcade save state metadata version") ?
                       TRANSLATE_SV("System", "This save state was created by a different ArcadeDuck build and "
                                              "cannot be loaded by this one.") :
                       TRANSLATE_SV("System", "The save state is missing its identity or NVRAM information."),
                     error);
    return false;
  }

  Common::Timer preflight_timer;
  if (!PreflightArcadeState(buffer, metadata, &local_error))
  {
    RejectArcadeLoad(local_error.GetDescription(), error);
    return false;
  }

  INFO_LOG("Loading arcade state '{}' ({}), preflight {:.2f} ms.", Path::GetFileName(path),
           Arcade::SaveState::GetSlotDisplayName(metadata.slot), preflight_timer.GetTimeMilliseconds());

  // Nothing has changed yet. Restoration and any rollback run with board persistence writes suppressed.
  Arcade::SaveState::RestoreScope restore_scope;

  SaveStateBuffer rollback;
  if (!SaveStateToBuffer(&rollback, &local_error, 0))
  {
    RejectArcadeLoad(TRANSLATE_SV("System", "The current session could not be preserved, so loading was cancelled."),
                     error);
    return false;
  }

  Achievements::DisableHardcoreMode();
  ClearMemorySaveStates();

  StateWrapper sw(buffer.state_data.cspan(0, buffer.state_size), StateWrapper::Mode::Read, buffer.version);
  if (!DoState(sw, nullptr, true, false))
  {
    ERROR_LOG("Arcade state '{}' failed during restoration; rolling back.", Path::GetFileName(path));
    StateWrapper rollback_sw(rollback.state_data.cspan(0, rollback.state_size), StateWrapper::Mode::Read,
                             rollback.version);
    if (!DoState(rollback_sw, nullptr, true, false))
    {
      ERROR_LOG("Rollback failed; resetting the machine.");
      ResetSystem();
      RejectArcadeLoad(TRANSLATE_SV("System", "The save state is damaged and the previous session could not be "
                                              "restored. The machine has been reset; NVRAM was not modified."),
                       error);
    }
    else
    {
      RejectArcadeLoad(TRANSLATE_SV("System", "The save state is damaged. The previous session has been restored."),
                       error);
    }

    InterruptExecution();
    return false;
  }

  InterruptExecution();
  ResetPerformanceCounters();
  ResetThrottler();
  if (IsPaused())
    InvalidateDisplay();

  INFO_LOG("Loaded arcade state '{}' in {:.2f} ms.", Path::GetFileName(path), load_timer.GetTimeMilliseconds());
  Host::AddIconOSDMessage("load_state", ICON_EMOJI_OPEN_THE_FOLDER,
                          fmt::format(TRANSLATE_FS("OSDMessage", "State loaded from '{}'."), Path::GetFileName(path)),
                          Host::OSD_INFO_DURATION);
  return true;
}

static const Arcade::Database::GameDefinition* GetArcadeSaveStateGame(std::string_view serial)
{
  return serial.empty() ? nullptr : Arcade::Database::GetGame(serial);
}

static std::string_view GetArcadeSaveStateBase(const Arcade::Database::GameDefinition& game)
{
  if (s_arcade_machine_handler && StringUtil::EqualNoCase(game.id, s_running_game_serial))
    return s_arcade_archive_base;

  return game.archive_name.empty() ? std::string_view(game.id) : std::string_view(game.archive_name);
}

std::string System::GetGameSaveStateFileName(std::string_view serial, s32 slot)
{
  if (const Arcade::Database::GameDefinition* game = GetArcadeSaveStateGame(serial))
    return Arcade::SaveState::ResolveSlotPath(game->id, GetArcadeSaveStateBase(*game), (slot < 0) ? -1 : slot);

  if (slot < 0)
    return Path::Combine(EmuFolders::SaveStates, fmt::format("{}_resume.sav", serial));
  else
    return Path::Combine(EmuFolders::SaveStates, fmt::format("{}_{}.sav", serial, slot));
}

std::string System::GetGlobalSaveStateFileName(s32 slot)
{
  if (slot < 0)
    return Path::Combine(EmuFolders::SaveStates, "resume.sav");
  else
    return Path::Combine(EmuFolders::SaveStates, fmt::format("savestate_{}.sav", slot));
}

std::vector<SaveStateInfo> System::GetAvailableSaveStates(const char* serial)
{
  std::vector<SaveStateInfo> si;
  std::string path;

  auto add_path = [&si](std::string path, s32 slot, bool global) {
    FILESYSTEM_STAT_DATA sd;
    if (!FileSystem::StatFile(path.c_str(), &sd))
      return;

    si.push_back(SaveStateInfo{std::move(path), sd.ModificationTime, static_cast<s32>(slot), global});
  };

  if (const Arcade::Database::GameDefinition* game = serial ? GetArcadeSaveStateGame(serial) : nullptr)
  {
    // Arcade games have no global slots. Named saves are listed through Arcade::SaveState::FindSaves().
    for (Arcade::SaveState::Entry& entry : Arcade::SaveState::FindSaves(game->id))
    {
      if (entry.metadata.slot != Arcade::SaveState::SLOT_NONE)
      {
        si.push_back(SaveStateInfo{std::move(entry.path), static_cast<std::time_t>(entry.metadata.created_time),
                                   entry.metadata.slot, false});
      }
    }

    return si;
  }

  if (serial && std::strlen(serial) > 0)
  {
    add_path(GetGameSaveStateFileName(serial, -1), -1, false);
    for (s32 i = 1; i <= PER_GAME_SAVE_STATE_SLOTS; i++)
      add_path(GetGameSaveStateFileName(serial, i), i, false);
  }

  for (s32 i = 1; i <= GLOBAL_SAVE_STATE_SLOTS; i++)
    add_path(GetGlobalSaveStateFileName(i), i, true);

  return si;
}

std::optional<SaveStateInfo> System::GetSaveStateInfo(const char* serial, s32 slot)
{
  const bool global = (!serial || serial[0] == 0);
  if (global && s_arcade_machine_handler)
    return std::nullopt;

  std::string path = global ? GetGlobalSaveStateFileName(slot) : GetGameSaveStateFileName(serial, slot);

  FILESYSTEM_STAT_DATA sd;
  if (!FileSystem::StatFile(path.c_str(), &sd))
    return std::nullopt;

  if (!global && GetArcadeSaveStateGame(serial))
  {
    Arcade::SaveState::Metadata metadata;
    if (!Arcade::SaveState::ReadFileMetadata(path.c_str(), &metadata, nullptr))
      return std::nullopt;

    return SaveStateInfo{std::move(path), static_cast<std::time_t>(metadata.created_time), slot, false};
  }

  return SaveStateInfo{std::move(path), sd.ModificationTime, slot, global};
}

std::optional<ExtendedSaveStateInfo> System::GetExtendedSaveStateInfo(const char* path)
{
  if (IsValid() && !SupportsSaveStates())
    return std::nullopt;

  std::optional<ExtendedSaveStateInfo> ssi;

  Error error;
  auto fp = FileSystem::OpenManagedCFile(path, "rb", &error);
  if (fp)
  {
    ssi.emplace();

    SaveStateBuffer buffer;
    if (LoadStateBufferFromFile(&buffer, fp.get(), &error, true, true, true, false)) [[likely]]
    {
      ssi->title = std::move(buffer.title);
      ssi->serial = std::move(buffer.serial);
      ssi->media_path = std::move(buffer.media_path);
      ssi->screenshot = std::move(buffer.screenshot);

      FILESYSTEM_STAT_DATA sd;
      ssi->timestamp = FileSystem::StatFile(fp.get(), &sd) ? sd.ModificationTime : 0;

      Arcade::SaveState::Metadata metadata;
      if (buffer.arcade && Arcade::SaveState::ParseMetadata(buffer.arcade_metadata, &metadata, nullptr))
      {
        ssi->arcade = true;
        ssi->title = std::move(metadata.game_title);
        ssi->serial = std::move(metadata.game_id);
        ssi->label = metadata.label.empty() ? std::string(Path::GetFileTitle(path)) : std::move(metadata.label);
        ssi->slot = metadata.slot;
        ssi->timestamp = static_cast<std::time_t>(metadata.created_time);
      }
    }
    else
    {
      ssi->title = error.GetDescription();
      ssi->timestamp = 0;
    }
  }

  return ssi;
}

void System::DeleteSaveStates(const char* serial, bool resume)
{
  // For arcade games this covers slot and resume saves found by metadata; named saves are kept.
  const std::vector<SaveStateInfo> states(GetAvailableSaveStates(serial));
  for (const SaveStateInfo& si : states)
  {
    if (si.global || (!resume && si.slot < 0))
      continue;

    INFO_LOG("Removing save state '{}'", Path::GetFileName(si.path));

    Error error;
    if (!FileSystem::DeleteFile(si.path.c_str(), &error)) [[unlikely]]
      ERROR_LOG("Failed to delete save state file '{}': {}", Path::GetFileName(si.path), error.GetDescription());
  }
}

std::string System::GetMostRecentResumeSaveStatePath()
{
  std::vector<FILESYSTEM_FIND_DATA> files;
  if (!FileSystem::FindFiles(EmuFolders::SaveStates.c_str(), "*resume.sav", FILESYSTEM_FIND_FILES, &files) ||
      files.empty())
  {
    return {};
  }

  // Arcade resume saves are tied to their game and are only resumed through it.
  FILESYSTEM_FIND_DATA* most_recent = nullptr;
  for (FILESYSTEM_FIND_DATA& file : files)
  {
    const std::string_view name = Path::GetFileName(file.FileName);
    if (!StringUtil::EndsWithNoCase(name, "_resume.sav") && !StringUtil::EqualNoCase(name, "resume.sav"))
      continue;

    if (!most_recent || file.ModificationTime > most_recent->ModificationTime)
      most_recent = &file;
  }

  return most_recent ? std::move(most_recent->FileName) : std::string();
}

void System::ToggleWidescreen()
{
  g_settings.gpu_widescreen_hack = !g_settings.gpu_widescreen_hack;

  const DisplayAspectRatio user_ratio =
    Settings::ParseDisplayAspectRatio(
      Host::GetStringSettingValue("Display", "AspectRatio",
                                  Settings::GetDisplayAspectRatioName(Settings::DEFAULT_DISPLAY_ASPECT_RATIO))
        .c_str())
      .value_or(DisplayAspectRatio::Auto);
  ;

  if (user_ratio == DisplayAspectRatio::Auto || user_ratio == DisplayAspectRatio::PAR1_1 ||
      user_ratio == DisplayAspectRatio::R4_3)
  {
    g_settings.display_aspect_ratio = g_settings.gpu_widescreen_hack ? DisplayAspectRatio::R16_9 : user_ratio;
  }
  else
  {
    g_settings.display_aspect_ratio = g_settings.gpu_widescreen_hack ? user_ratio : DisplayAspectRatio::Auto;
  }

  if (g_settings.gpu_widescreen_hack)
  {
    Host::AddKeyedOSDMessage(
      "WidescreenHack",
      fmt::format(TRANSLATE_FS("OSDMessage", "Widescreen hack is now enabled, and aspect ratio is set to {}."),
                  Settings::GetDisplayAspectRatioDisplayName(g_settings.display_aspect_ratio)),
      5.0f);
  }
  else
  {
    Host::AddKeyedOSDMessage(
      "WidescreenHack",
      fmt::format(TRANSLATE_FS("OSDMessage", "Widescreen hack is now disabled, and aspect ratio is set to {}."),
                  Settings::GetDisplayAspectRatioDisplayName(g_settings.display_aspect_ratio), 5.0f));
  }

  GTE::UpdateAspectRatio();
}

void System::ToggleSoftwareRendering()
{
  if (IsShutdown() || g_settings.gpu_renderer == GPURenderer::Software)
    return;

  const GPURenderer new_renderer = g_gpu->IsHardwareRenderer() ? GPURenderer::Software : g_settings.gpu_renderer;

  Host::AddIconOSDMessage("SoftwareRendering", ICON_FA_PAINT_ROLLER,
                          fmt::format(TRANSLATE_FS("OSDMessage", "Switching to {} renderer..."),
                                      Settings::GetRendererDisplayName(new_renderer)),
                          Host::OSD_QUICK_DURATION);
  RecreateGPU(new_renderer);
  ResetPerformanceCounters();
}

void System::RequestDisplaySize(float scale /*= 0.0f*/)
{
  if (!IsValid())
    return;

  if (scale == 0.0f)
    scale = g_gpu->IsHardwareRenderer() ? static_cast<float>(g_settings.gpu_resolution_scale) : 1.0f;

  const float y_scale =
    (static_cast<float>(g_gpu->GetCRTCDisplayWidth()) / static_cast<float>(g_gpu->GetCRTCDisplayHeight())) /
    g_gpu->ComputeDisplayAspectRatio();

  u32 requested_width =
    std::max<u32>(static_cast<u32>(std::ceil(static_cast<float>(g_gpu->GetCRTCDisplayWidth()) * scale)), 1);
  u32 requested_height =
    std::max<u32>(static_cast<u32>(std::ceil(static_cast<float>(g_gpu->GetCRTCDisplayHeight()) * y_scale * scale)), 1);

  if (g_settings.display_rotation == DisplayRotation::Rotate90 ||
      g_settings.display_rotation == DisplayRotation::Rotate270)
    std::swap(requested_width, requested_height);

  Host::RequestResizeHostDisplay(static_cast<s32>(requested_width), static_cast<s32>(requested_height));
}

void System::HostDisplayResized()
{
  if (!IsValid())
    return;

  if (g_settings.gpu_widescreen_hack && g_settings.display_aspect_ratio == DisplayAspectRatio::MatchWindow)
    GTE::UpdateAspectRatio();

  g_gpu->UpdateResolutionScale();
}

bool System::PresentDisplay(bool skip_present, bool explicit_present)
{
  // acquire for IO.MousePos.
  std::atomic_thread_fence(std::memory_order_acquire);

  if (!skip_present)
  {
    ImGuiManager::RenderCabinetOverlays();
    ImGuiManager::RenderBezelOverlay(g_settings.display_bezel_enabled, g_settings.display_bezel_path);
    ImGuiManager::RenderPunchManiaOverlay();
    FullscreenUI::Render();
    ImGuiManager::RenderTextOverlays();
    ImGuiManager::RenderOSDMessages();

    if (s_state == State::Running)
      ImGuiManager::RenderSoftwareCursors();
  }

  // Debug windows are always rendered, otherwise mouse input breaks on skip.
  ImGuiManager::RenderOverlayWindows();
  ImGuiManager::RenderDebugWindows();

  bool do_present;
  if (g_gpu && !skip_present)
    do_present = g_gpu->PresentDisplay();
  else
    do_present = g_gpu_device->BeginPresent(skip_present);

  if (do_present)
  {
    g_gpu_device->RenderImGui();
    g_gpu_device->EndPresent(explicit_present);

    if (g_gpu_device->IsGPUTimingEnabled())
    {
      s_accumulated_gpu_time += g_gpu_device->GetAndResetAccumulatedGPUTime();
      s_presents_since_last_update++;
    }
  }
  else
  {
    // Still need to kick ImGui or it gets cranky.
    ImGui::Render();
  }

  ImGuiManager::NewFrame();

  return do_present;
}

void System::InvalidateDisplay()
{
  PresentDisplay(false, false);

  if (g_gpu)
    g_gpu->RestoreDeviceContext();
}

void System::SetTimerResolutionIncreased(bool enabled)
{
#if defined(_WIN32)
  static bool current_state = false;
  if (current_state == enabled)
    return;

  current_state = enabled;

  if (enabled)
    timeBeginPeriod(1);
  else
    timeEndPeriod(1);
#endif
}

void System::UpdateSessionTime(const std::string& prev_serial)
{
  const u64 ctime = Common::Timer::GetCurrentValue();
  if (!prev_serial.empty() && GameList::IsGameListLoaded())
  {
    // round up to seconds
    const std::time_t etime =
      static_cast<std::time_t>(std::round(Common::Timer::ConvertValueToSeconds(ctime - s_session_start_time)));
    const std::time_t wtime = std::time(nullptr);
    GameList::AddPlayedTimeForSerial(prev_serial, wtime, etime);
  }

  s_session_start_time = ctime;
}

u64 System::GetSessionPlayedTime()
{
  const u64 ctime = Common::Timer::GetCurrentValue();
  return static_cast<u64>(std::round(Common::Timer::ConvertValueToSeconds(ctime - s_session_start_time)));
}

SocketMultiplexer* System::GetSocketMultiplexer()
{
#ifdef ENABLE_SOCKET_MULTIPLEXER
  if (s_socket_multiplexer)
    return s_socket_multiplexer.get();

  Error error;
  s_socket_multiplexer = SocketMultiplexer::Create(&error);
  if (s_socket_multiplexer)
    INFO_LOG("Created socket multiplexer.");
  else
    ERROR_LOG("Failed to create socket multiplexer: {}", error.GetDescription());

  return s_socket_multiplexer.get();
#else
  ERROR_LOG("This build does not support sockets.");
  return nullptr;
#endif
}

void System::ReleaseSocketMultiplexer()
{
#ifdef ENABLE_SOCKET_MULTIPLEXER
  if (!s_socket_multiplexer || s_socket_multiplexer->HasAnyOpenSockets())
    return;

  INFO_LOG("Destroying socket multiplexer.");
  s_socket_multiplexer.reset();
#endif
}

#if ENABLE_DISCORD_PRESENCE

#include "discord_rpc.h"

#define DISCORD_RPC_FUNCTIONS(X)                                                                                       \
  X(Discord_Initialize)                                                                                                \
  X(Discord_Shutdown)                                                                                                  \
  X(Discord_RunCallbacks)                                                                                              \
  X(Discord_UpdatePresence)                                                                                            \
  X(Discord_ClearPresence)

namespace dyn_libs {
static bool OpenDiscordRPC(Error* error);
static void CloseDiscordRPC();

static DynamicLibrary s_discord_rpc_library;

#define ADD_FUNC(F) static decltype(&::F) F;
DISCORD_RPC_FUNCTIONS(ADD_FUNC)
#undef ADD_FUNC
} // namespace dyn_libs

bool dyn_libs::OpenDiscordRPC(Error* error)
{
  if (s_discord_rpc_library.IsOpen())
    return true;

  const std::string libname = DynamicLibrary::GetVersionedFilename("discord-rpc");
  if (!s_discord_rpc_library.Open(libname.c_str(), error))
  {
    Error::AddPrefix(error, "Failed to load discord-rpc: ");
    return false;
  }

#define LOAD_FUNC(F)                                                                                                   \
  if (!s_discord_rpc_library.GetSymbol(#F, &F))                                                                        \
  {                                                                                                                    \
    Error::SetStringFmt(error, "Failed to find function {}", #F);                                                      \
    CloseDiscordRPC();                                                                                                 \
    return false;                                                                                                      \
  }
  DISCORD_RPC_FUNCTIONS(LOAD_FUNC)
#undef LOAD_FUNC

  return true;
}

void dyn_libs::CloseDiscordRPC()
{
  if (!s_discord_rpc_library.IsOpen())
    return;

#define UNLOAD_FUNC(F) F = nullptr;
  DISCORD_RPC_FUNCTIONS(UNLOAD_FUNC)
#undef UNLOAD_FUNC

  s_discord_rpc_library.Close();
}

void System::InitializeDiscordPresence()
{
  if (s_discord_presence_active)
    return;

  Error error;
  if (!dyn_libs::OpenDiscordRPC(&error))
  {
    ERROR_LOG("Failed to open discord-rpc: {}", error.GetDescription());
    return;
  }

  DiscordEventHandlers handlers = {};
  dyn_libs::Discord_Initialize("1532729313521172600", &handlers, 0, nullptr);
  s_discord_presence_active = true;

  UpdateRichPresence(true);
}

void System::ShutdownDiscordPresence()
{
  if (!s_discord_presence_active)
    return;

  dyn_libs::Discord_ClearPresence();
  dyn_libs::Discord_Shutdown();
  dyn_libs::CloseDiscordRPC();

  s_discord_presence_active = false;
}

void System::UpdateRichPresence(bool update_session_time)
{
  if (!s_discord_presence_active)
    return;

  if (update_session_time)
    s_discord_presence_time_epoch = std::time(nullptr);

  // https://discord.com/developers/docs/rich-presence/how-to#updating-presence-update-presence-payload-fields
  DiscordRichPresence rp = {};
  rp.largeImageKey = "arcadeduck_logo";
  rp.largeImageText = "ArcadeDuck Arcade Emulator";
  rp.startTimestamp = s_discord_presence_time_epoch;
  rp.details = "No Game Running";
  if (IsValidOrInitializing())
  {
    rp.details = s_running_game_title.empty() ? "Unknown Game" : s_running_game_title.c_str();
  }

  std::string state_string;
  if (Achievements::HasRichPresence())
  {
    const auto lock = Achievements::GetLock();
    state_string = StringUtil::Ellipsise(Achievements::GetRichPresenceString(), 128);
    rp.state = state_string.c_str();
  }

  dyn_libs::Discord_UpdatePresence(&rp);
}

void System::PollDiscordPresence()
{
  if (!s_discord_presence_active)
    return;

  dyn_libs::Discord_RunCallbacks();
}

#else

void System::UpdateRichPresence(bool update_session_time)
{
}

#endif
