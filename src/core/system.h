// SPDX-FileCopyrightText: 2019-2024 Connor McLaughlin <stenzek@gmail.com>
// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only
//
// Modified for ArcadeDuck by StillJC, 2026.

#pragma once

#include "settings.h"
#include "types.h"

#include "util/image.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

class ByteStream;
class CDImage;
class Error;
class INISettingsInterface;
class SmallStringBase;
class StateWrapper;
class SocketMultiplexer;

enum class GPUVSyncMode : u8;

enum class SystemBootClassification : u8
{
  Standard,
  Arcade,
};

class GPUTexture;
class MediaCapture;

namespace BIOS {
struct ImageInfo;
} // namespace BIOS

namespace GameDatabase {
struct Entry;
}

enum class SystemBootIntent : u8
{
  InternalCompatibility,
  PublicArcade,
};

struct SystemBootParameters
{
  SystemBootParameters();
  SystemBootParameters(const SystemBootParameters&);
  SystemBootParameters(SystemBootParameters&&);
  SystemBootParameters(std::string filename_);
  ~SystemBootParameters();

  std::string filename;
  std::string arcade_game_id;
  std::string save_state;
  std::optional<bool> override_fullscreen;
  std::optional<bool> override_start_paused;
  SystemBootIntent boot_intent = SystemBootIntent::InternalCompatibility;
  SystemBootClassification boot_classification = SystemBootClassification::Standard;
  bool force_software_renderer = false;
  bool disable_achievements_hardcore_mode = false;
  bool start_media_capture = false;
};

struct SaveStateInfo
{
  std::string path;
  std::time_t timestamp;
  s32 slot;
  bool global;
};

struct ExtendedSaveStateInfo
{
  std::string title;
  std::string serial;
  std::string media_path;
  std::time_t timestamp;

  // Arcade saves only: identity comes from metadata, not the filename.
  std::string label;
  s32 slot = 0;
  bool arcade = false;

  RGBA8Image screenshot;
};

namespace System {

enum : s32
{
  PER_GAME_SAVE_STATE_SLOTS = 10,
  GLOBAL_SAVE_STATE_SLOTS = 10
};

enum : TickCount
{
  MASTER_CLOCK = 44100 * 0x300 // 33868800Hz or 33.8688MHz, also used as CPU clock
};

enum class State
{
  Shutdown,
  Starting,
  Running,
  Paused,
  Stopping,
};

enum class BootMode
{
  None,
  FullBoot,
  FastBoot,
};

enum class MAMECheatType : u8
{
  TextOnly,
  OneShot,
  OnOff,
  ValueParameter,
  ItemListParameter,
  OneShotParameter,
};

struct MAMECheatInfo
{
  u32 index = 0;
  MAMECheatType type = MAMECheatType::TextOnly;
  std::string description;
  std::string comment;
  std::string value;
  std::string error;
  bool valid = false;
  bool active = false;
  bool can_activate = false;
  bool can_previous = false;
  bool can_next = false;
};

enum class MAMECheatOutputAlignment : u8
{
  Left,
  Center,
  Right,
};

struct MAMECheatOutputInfo
{
  std::string text;
  s32 line = 0;
  MAMECheatOutputAlignment alignment = MAMECheatOutputAlignment::Left;
};

using GameHash = u64;

extern TickCount g_ticks_per_second;
extern u32 g_cpu_clock_numerator;
extern u32 g_cpu_clock_denominator;

/// Returns true if the filename is a save state.
bool IsSaveStateFilename(std::string_view path);

/// Returns the preferred console type for a disc.
ConsoleRegion GetConsoleRegionForDiscRegion(DiscRegion region);

std::string GetExecutableNameForImage(CDImage* cdi, bool strip_subdirectories);
bool ReadExecutableFromImage(CDImage* cdi, std::string* out_executable_name, std::vector<u8>* out_executable_data);

std::string GetGameHashId(GameHash hash);
bool GetGameDetailsFromImage(CDImage* cdi, std::string* out_id, GameHash* out_hash);
DiscRegion GetRegionForSerial(const std::string_view serial);
DiscRegion GetRegionFromSystemArea(CDImage* cdi);
DiscRegion GetRegionForImage(CDImage* cdi);

/// Returns the path for the game settings ini file for the specified serial.
std::string GetGameSettingsPath(std::string_view game_serial);
std::unique_ptr<INISettingsInterface> LoadGameSettings(std::string_view game_serial, Error* error = nullptr);

/// Returns the path for the input profile ini file with the specified name (may not exist).
std::string GetInputProfilePath(std::string_view name);

State GetState();
void SetState(State new_state);
bool IsRunning();
bool IsPaused();
bool IsShutdown();
bool IsValid();
bool IsValidOrInitializing();
bool IsExecuting();

bool IsStartupCancelled();
void CancelPendingStartup();
void InterruptExecution();

ConsoleRegion GetRegion();
bool IsPALVideoTiming();
bool IsArcadeVideoTiming();

ALWAYS_INLINE TickCount GetTicksPerSecond()
{
  return g_ticks_per_second;
}

ALWAYS_INLINE bool IsCPUClockScaled()
{
  return g_cpu_clock_numerator != g_cpu_clock_denominator;
}

ALWAYS_INLINE u32 GetCPUClockNumerator()
{
  return g_cpu_clock_numerator;
}

ALWAYS_INLINE u32 GetCPUClockDenominator()
{
  return g_cpu_clock_denominator;
}

// The effective CPU clock is the machine-native ratio multiplied by the
// user's optional CPU clock control. The historical function names remain to
// avoid a broad unrelated churn in timing clients.
ALWAYS_INLINE_RELEASE TickCount ScaleTicksToOverclock(TickCount ticks)
{
  if (!IsCPUClockScaled())
    return ticks;

  return static_cast<TickCount>(((static_cast<u64>(static_cast<u32>(ticks)) * g_cpu_clock_numerator) +
                                 (g_cpu_clock_denominator - 1)) /
                                g_cpu_clock_denominator);
}

ALWAYS_INLINE_RELEASE TickCount UnscaleTicksToOverclock(TickCount ticks, TickCount* remainder)
{
  if (!IsCPUClockScaled())
    return ticks;

  const u64 num =
    (static_cast<u32>(ticks) * static_cast<u64>(g_cpu_clock_denominator)) + static_cast<u32>(*remainder);
  const TickCount t = static_cast<u32>(num / g_cpu_clock_numerator);
  *remainder = static_cast<u32>(num % g_cpu_clock_numerator);
  return t;
}

void SetMachineCPUClockRatio(u32 numerator, u32 denominator);
TickCount GetMaxSliceTicks();
void UpdateOverclock();

GlobalTicks GetGlobalTickCounter();
u32 GetFrameNumber();
u32 GetInternalFrameNumber();
void IncrementInternalFrameNumber();
/// Called at most once per refresh, when the scanned-out frame is one the game presented.
void IncrementGuestFrameNumber();
void FrameDone();

/// End-of-frame host work: message pump, input poll and execution exit. Runs at a resumable CPU boundary.
void RunFrameHostWork();

/// True while an interactive arcade save is waiting for the board to become ready.
bool HasPendingArcadeSave();

const std::string& GetDiscPath();
const std::string& GetGameSerial();
const std::string& GetGameTitle();
const GameDatabase::Entry* GetGameDatabaseEntry();
GameHash GetGameHash();
bool IsRunningUnknownGame();

/// Returns whether the active machine handler has certified complete-system save-state support.
bool SupportsSaveStates();

/// User-facing explanation returned when complete-system save states are unavailable.
const char* GetSaveStateUnsupportedMessage();

/// Returns true when the most recent LoadState() refusal has already been shown to the user in a popup.
bool WasLoadRejectionReported();

/// Returns true while an arcade game with save-state support is running.
bool IsArcadeSaveStateSession();

/// Writes an independent named save for the running arcade game. It never owns a slot.
bool SaveNamedState(std::string_view label, Error* error);

/// Interactive arcade saves: when the board is only briefly busy (IsSaveReadinessPending), the request waits for
/// the next frame boundary at which it can be saved, up to a bounded number of frames, instead of being refused.
/// It is cancelled by a load, reset, game change or shutdown. Otherwise identical to SaveState / SaveNamedState.
bool SaveStateWhenReady(const char* path, Error* error, bool backup_existing_save);
bool SaveNamedStateWhenReady(std::string_view label, Error* error);

/// Returns "id=hash" for each live NVRAM component of the running arcade game, for diagnostics and tests.
std::vector<std::string> GetArcadeNVRAMFingerprints();

/// Whether the running arcade machine can be saved now (see MachineHandler::CanSaveState).
bool IsArcadeSaveReady(Error* error);

/// Writes the arcade machine state without the save-readiness check, for tests and diagnostics that inspect the
/// machine at arbitrary points. Never offered as a user save.
bool SaveArcadeDiagnosticState(const char* path, Error* error);

/// Writes each live NVRAM component of the running arcade game to <directory>/<prefix>.<id>.bin, for tests.
bool DumpArcadeNVRAM(std::string_view directory, std::string_view prefix);

/// Returns the time elapsed in the current play session.
u64 GetSessionPlayedTime();

const BIOS::ImageInfo* GetBIOSImageInfo();

static constexpr u32 NUM_FRAME_TIME_SAMPLES = 150;
using FrameTimeHistory = std::array<float, NUM_FRAME_TIME_SAMPLES>;

float GetFPS();
float GetVPS();
float GetEmulationSpeed();
float GetAverageFrameTime();
float GetMinimumFrameTime();
float GetMaximumFrameTime();
float GetThrottleFrequency();
float GetCPUThreadUsage();
float GetCPUThreadAverageTime();
float GetSWThreadUsage();
float GetSWThreadAverageTime();
float GetGPUUsage();
float GetGPUAverageTime();
const FrameTimeHistory& GetFrameTimeHistory();
u32 GetFrameTimeHistoryPos();
void FormatLatencyStats(SmallStringBase& str);

/// Loads global settings (i.e. EmuConfig).
void LoadSettings(bool display_osd_messages);
void SetDefaultSettings(SettingsInterface& si);

/// Reloads settings, and applies any changes present.
void ApplySettings(bool display_osd_messages);

/// Reloads game specific settings, and applys any changes present.
bool ReloadGameSettings(bool display_osd_messages);

/// Reloads input sources.
void ReloadInputSources();

/// Reloads input bindings.
void ReloadInputBindings();

bool BootSystem(SystemBootParameters parameters, Error* error);
void PauseSystem(bool paused);
void ResetSystem();

/// Loads state from the specified path.
bool LoadState(const char* path, Error* error, bool save_undo_state);
bool SaveState(const char* path, Error* error, bool backup_existing_save);
bool SaveResumeState(Error* error);

/// Runs the VM until the CPU execution is canceled.
void Execute();

void SingleStepCPU();

/// Sets target emulation speed.
float GetTargetSpeed();
float GetAudioNominalRate();

/// Adjusts the throttle frequency, i.e. how many times we should sleep per second.
void SetThrottleFrequency(float frequency);

/// Dumps RAM to a file.
bool DumpRAM(const char* filename);

/// Dumps video RAM to a file.
bool DumpVRAM(const char* filename);

/// Dumps sound RAM to a file.
bool DumpSPURAM(const char* filename);

/// Returns the currently loaded MAME cheat entries.
std::vector<MAMECheatInfo> GetMAMECheatInfo();

/// Returns output text generated by active MAME cheats for the current frame.
std::vector<MAMECheatOutputInfo> GetMAMECheatOutputs();

/// Applies a one-shot MAME cheat entry.
bool ActivateMAMECheat(u32 index);

/// Selects the previous or next state for a MAME cheat entry.
bool SelectPreviousMAMECheatState(u32 index);
bool SelectNextMAMECheatState(u32 index);

/// Updates throttler.
void UpdateSpeedLimiterState();

/// Toggles fast forward state.
bool IsFastForwardEnabled();
void SetFastForwardEnabled(bool enabled);

/// Toggles turbo state.
bool IsTurboEnabled();
void SetTurboEnabled(bool enabled);

/// Toggles rewind state.
bool IsRewinding();
void SetRewindState(bool enabled);

void DoFrameStep();
void DoToggleCheats();

/// Returns the path to a save state file. Specifying an index of -1 is the "resume" save state.
std::string GetGameSaveStateFileName(std::string_view serial, s32 slot);

/// Returns the path to a save state file. Specifying an index of -1 is the "resume" save state.
std::string GetGlobalSaveStateFileName(s32 slot);

/// Returns the most recent resume save state.
std::string GetMostRecentResumeSaveStatePath();

/// Powers off the system, optionally saving the resume state.
void ShutdownSystem(bool save_resume_state);

/// Returns true if an undo load state exists.
bool CanUndoLoadState();

/// Returns save state info for the undo slot, if present.
std::optional<ExtendedSaveStateInfo> GetUndoSaveStateInfo();

/// Undoes a load state, i.e. restores the state prior to the load.
bool UndoLoadState();

/// Returns a list of save states for the specified game code.
std::vector<SaveStateInfo> GetAvailableSaveStates(const char* serial);

/// Returns save state info if present. If serial is null or empty, assumes global state.
std::optional<SaveStateInfo> GetSaveStateInfo(const char* serial, s32 slot);

/// Returns save state info from opened save state stream.
std::optional<ExtendedSaveStateInfo> GetExtendedSaveStateInfo(const char* path);

/// Deletes save states for the specified game code. If resume is set, the resume state is deleted too.
void DeleteSaveStates(const char* serial, bool resume);

/// Returns intended output volume considering fast forwarding.
s32 GetAudioOutputVolume();

/// Returns the arcade cabinet output gain. Non-arcade execution always returns 0 dB.
s32 GetAudioOutputGainDB();

void UpdateVolume();

/// Saves a screenshot to the specified file. If no file name is provided, one will be generated automatically.
bool SaveScreenshot(const char* filename = nullptr, DisplayScreenshotMode mode = g_settings.display_screenshot_mode,
                    DisplayScreenshotFormat format = g_settings.display_screenshot_format,
                    u8 quality = g_settings.display_screenshot_quality, bool compress_on_thread = true);


/// Returns the path that a new media capture would be saved to by default. Safe to call from any thread.
std::string GetNewMediaCapturePath(const std::string_view title, const std::string_view container);

/// Current media capture (if active).
MediaCapture* GetMediaCapture();

/// Media capture (video and/or audio). If no path is provided, one will be generated automatically.
bool StartMediaCapture(std::string path = {});
bool StartMediaCapture(std::string path, bool capture_video, bool capture_audio);
void StopMediaCapture();


/// Toggle Widescreen Hack and Aspect Ratio
void ToggleWidescreen();

/// Returns true if fast forwarding or slow motion is currently active.
bool IsRunningAtNonStandardSpeed();

/// Returns true if vsync should be used.
GPUVSyncMode GetEffectiveVSyncMode();
bool ShouldAllowPresentThrottle();

/// Quick switch between software and hardware rendering.
void ToggleSoftwareRendering();

/// Resizes the render window to the display size, with an optional scale.
/// If the scale is set to 0, the internal resolution will be used, otherwise it is treated as a multiplier to 1x.
void RequestDisplaySize(float scale = 0.0f);

/// Call when host display size changes, use with "match display" aspect ratio setting.
void HostDisplayResized();

/// Renders the display.
bool PresentDisplay(bool skip_present, bool explicit_present);
void InvalidateDisplay();

//////////////////////////////////////////////////////////////////////////
// Memory Save States (Rewind and Runahead)
//////////////////////////////////////////////////////////////////////////
void CalculateRewindMemoryUsage(u32 num_saves, u32 resolution_scale, u64* ram_usage, u64* vram_usage);
void ClearMemorySaveStates();
void SetRunaheadReplayFlag();

/// Shared socket multiplexer used by GDB and arcade networking transports.
SocketMultiplexer* GetSocketMultiplexer();
void ReleaseSocketMultiplexer();

/// Called when rich presence changes.
void UpdateRichPresence(bool update_session_time);

namespace Internal {
/// Performs mandatory hardware checks.
bool PerformEarlyHardwareChecks(Error* error);

/// Called on process startup, as early as possible.
bool ProcessStartup(Error* error);

/// Called on process shutdown.
void ProcessShutdown();

/// Called on CPU thread initialization.
bool CPUThreadInitialize(Error* error);

/// Called on CPU thread shutdown.
void CPUThreadShutdown();

/// Polls input, updates subsystems which are present while paused/inactive.
void IdlePollUpdate();
} // namespace Internal

} // namespace System

namespace Host {
/// Called with the settings lock held, when system settings are being loaded (should load input sources, etc).
void LoadSettings(SettingsInterface& si, std::unique_lock<std::mutex>& lock);

/// Called after settings are updated.
void CheckForSettingsChanges(const Settings& old_settings);

/// Called when the VM is starting initialization, but has not been completed yet.
void OnSystemStarting();

/// Called when the VM is created.
void OnSystemStarted();

/// Called when the VM is shut down or destroyed.
void OnSystemDestroyed();

/// Called when the VM is paused.
void OnSystemPaused();

/// Called when the VM is resumed after being paused.
void OnSystemResumed();

/// Called when the pause state changes, or fullscreen UI opens.
void OnIdleStateChanged();

/// Called when performance metrics are updated, approximately once a second.
void OnPerformanceCountersUpdated();

/// Provided by the host; called when the running executable changes.
void OnGameChanged(const std::string& disc_path, const std::string& game_serial, const std::string& game_name);

/// Called when media capture starts/stops.
void OnMediaCaptureStarted();
void OnMediaCaptureStopped();

/// Provided by the host; called once per frame at guest vsync.
void PumpMessagesOnCPUThread();

/// Requests a specific display window size.
void RequestResizeHostDisplay(s32 width, s32 height);

/// Requests shut down of the current virtual machine.
void RequestSystemShutdown(bool allow_confirm, bool save_state);
} // namespace Host
