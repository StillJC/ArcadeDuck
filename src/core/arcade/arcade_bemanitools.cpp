// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/arcade_bemanitools.h"
#include "core/arcade/arcade_database.h"

#include "core/host.h"
#include "core/settings.h"

#include "common/error.h"
#include "common/log.h"
#include "common/settings_interface.h"

#include <algorithm>

#ifdef _WIN32
#include "common/assert.h"
#include "common/file_system.h"
#include "common/path.h"
#include "common/threading.h"
#include "common/timer.h"
#include "common/windows_headers.h"

#include "util/imgui_manager.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>
#endif

Log_SetChannel(Bemanitools);

namespace Arcade::Bemanitools {

Interface GetInterface(const Database::GameDefinition& game)
{
#ifdef _WIN32
  if (game.system_id == "konami_twinkle")
    return Interface::IIDX;

  // System 573 sets with the two-player Dance Dance Revolution stage. Solo and karaoke cabinets have other controls.
  if (game.system_id == "konami_system573")
  {
    for (const Database::Property& property : game.properties)
    {
      if (property.name == "inputProfile")
        return (property.value == "ddr") ? Interface::DDR : Interface::None;
    }
  }
#endif
  return Interface::None;
}

GameSettings GetGameSettings()
{
  GameSettings settings;
  const auto lock = Host::GetSettingsLock();
  const SettingsInterface* const si = Host::Internal::GetGameSettingsLayer();
  if (!si)
    return settings;

  settings.enabled = si->GetBoolValue("Bemanitools", "Enabled", false);
  settings.library = si->GetStringValue("Bemanitools", "Library", "");
  settings.poll_interval_ms = static_cast<u32>(std::clamp(si->GetIntValue("Bemanitools", "PollInterval", 1), 1, 16));
  settings.lights = si->GetBoolValue("Bemanitools", "Lights", true);
  settings.display = si->GetBoolValue("Bemanitools", "Display", true);
  settings.standard_inputs = si->GetBoolValue("Bemanitools", "StandardInputs", true);

#ifndef _WIN32
  // A game settings file copied from Windows starts the game without the cabinet instead of refusing to.
  if (settings.enabled)
  {
    WARNING_LOG("Bemanitools 5 I/O is enabled for this game, but BT5 libraries are Windows DLLs. It is ignored.");
    settings.enabled = false;
  }
#endif
  return settings;
}

#ifdef _WIN32

namespace {

// Types from bemanitools/glue.h.
using LogFormatter = void (*)(const char* module, const char* fmt, ...);
using ThreadProc = int (*)(void* ctx);
using ThreadCreate = int (*)(ThreadProc proc, void* ctx, uint32_t stack_size, unsigned int priority);
using ThreadJoin = void (*)(int thread_id, int* result);
using ThreadDestroy = void (*)(int thread_id);

// Exports from bemanitools/iidxio.h.
struct IIDXFunctions
{
  void (*set_loggers)(LogFormatter misc, LogFormatter info, LogFormatter warning, LogFormatter fatal);
  bool (*init)(ThreadCreate thread_create, ThreadJoin thread_join, ThreadDestroy thread_destroy);
  void (*fini)();
  void (*ep1_set_deck_lights)(uint16_t deck_lights);
  void (*ep1_set_panel_lights)(uint8_t panel_lights);
  void (*ep1_set_top_lamps)(uint8_t top_lamps);
  void (*ep1_set_top_neons)(bool top_neons);
  bool (*ep1_send)();
  bool (*ep2_recv)();
  uint8_t (*ep2_get_turntable)(uint8_t player_no);
  uint8_t (*ep2_get_slider)(uint8_t slider_no);
  uint8_t (*ep2_get_sys)();
  uint8_t (*ep2_get_panel)();
  uint16_t (*ep2_get_keys)();
  bool (*ep3_write_16seg)(const char* text);
};

// Exports from bemanitools/ddrio.h. The light functions are optional.
struct DDRFunctions
{
  void (*set_loggers)(LogFormatter misc, LogFormatter info, LogFormatter warning, LogFormatter fatal);
  bool (*init)(ThreadCreate thread_create, ThreadJoin thread_join, ThreadDestroy thread_destroy);
  uint32_t (*read_pad)();
  void (*set_lights_extio)(uint32_t extio_lights);
  void (*set_lights_p3io)(uint32_t p3io_lights);
  void (*set_lights_hdxs_panel)(uint32_t hdxs_lights);
  void (*set_lights_hdxs_rgb)(uint8_t idx, uint8_t r, uint8_t g, uint8_t b);
  void (*fini)();
};

struct Outputs
{
  IIDXOutputs iidx;
  DDROutputs ddr;
};

// A thread the DLL created through the glue API. Its handle stays open until the DLL is unloaded, so a thread the DLL
// destroyed without joining is still seen if it has not exited.
struct DLLThread
{
  int id = 0;
  ThreadProc proc = nullptr;
  void* ctx = nullptr;
  HANDLE handle = nullptr;
  bool destroyed = false;
};

struct Statistics
{
  u64 exchanges = 0;
  u64 receive_failures = 0;
  u64 send_failures = 0;
  u64 sends = 0;
  Common::Timer::Value receive_total = 0;
  Common::Timer::Value receive_max = 0;
  Common::Timer::Value send_total = 0;
  Common::Timer::Value send_max = 0;
  Common::Timer::Value start = 0;
};

// Inputs are published as one word so a guest read always sees a single exchange: keys in bits 0-13, panel 14-17,
// sys 18-20, turntables 21-28 and 29-36, sliders 37-56.
constexpr u32 PANEL_SHIFT = 14;
constexpr u32 SYS_SHIFT = 18;
constexpr u32 TURNTABLE_SHIFT = 21;
constexpr u32 SLIDER_SHIFT = 37;
constexpr u64 DIGITAL_MASK = (UINT64_C(1) << TURNTABLE_SHIFT) - 1;

// ddrio.h's hdxs_rgb_light_idx: front and woofer speakers of both players, one index per colour channel.
constexpr u8 DDR_HDXS_RGB_LIGHTS = 12;

constexpr const char* OSD_KEY = "BemanitoolsIIDX";
constexpr DWORD STOP_WARNING_MS = 2000;

HMODULE s_module = nullptr;
std::string s_library_name;
Interface s_interface = Interface::None;
IIDXFunctions s_iidx = {};
DDRFunctions s_ddr = {};
bool s_open = false;

std::mutex s_thread_mutex;
std::vector<std::unique_ptr<DLLThread>> s_dll_threads;
// Threads of a library that had to stay loaded because they were still running. They are never released, and their
// ids are not reused, so a later library starts with its own threads and can be unloaded.
std::vector<std::unique_ptr<DLLThread>> s_stranded_threads;
int s_last_thread_id = 0;

std::thread s_io_thread;
std::atomic_bool s_io_thread_stop{false};
Common::Timer::Value s_poll_interval = 0;
Statistics s_statistics;

std::atomic<u64> s_inputs{0};

std::mutex s_output_mutex;
Outputs s_pending_outputs;
u32 s_pending_serial = 0;

const char* GetAPIName()
{
  return (s_interface == Interface::DDR) ? "ddrio" : "iidxio";
}

void WriteDLLLog(LOGLEVEL level, const char* module, const char* fmt, va_list ap)
{
  char buffer[1024];
  const int length = std::vsnprintf(buffer, sizeof(buffer), fmt ? fmt : "", ap);
  std::string_view message(buffer,
                           std::clamp<size_t>((length < 0) ? 0 : static_cast<size_t>(length), 0, sizeof(buffer) - 1));
  while (!message.empty() && (message.back() == '\n' || message.back() == '\r'))
    message.remove_suffix(1);

  Log::FastWrite(___LogChannel___, level, "[{}] {}", module ? module : GetAPIName(), message);
}

void LogMisc(const char* module, const char* fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  WriteDLLLog(LOGLEVEL_DEV, module, fmt, ap);
  va_end(ap);
}

void LogInfo(const char* module, const char* fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  WriteDLLLog(LOGLEVEL_INFO, module, fmt, ap);
  va_end(ap);
}

void LogWarning(const char* module, const char* fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  WriteDLLLog(LOGLEVEL_WARNING, module, fmt, ap);
  va_end(ap);
}

// glue.h: fatal loggers do not return.
[[noreturn]] void LogFatal(const char* module, const char* fmt, ...)
{
  char buffer[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buffer, sizeof(buffer), fmt ? fmt : "", ap);
  va_end(ap);

  const std::string message =
    fmt::format("The Bemanitools I/O library reported a fatal error [{}]: {}", module ? module : GetAPIName(), buffer);
  ERROR_LOG(message);
  Y_OnPanicReached(message.c_str(), __FUNCTION__, __FILE__, __LINE__);
}

DWORD WINAPI DLLThreadMain(LPVOID param)
{
  const DLLThread* const thread = static_cast<const DLLThread*>(param);
  return static_cast<DWORD>(thread->proc(thread->ctx));
}

// AVS thread priorities have no Win32 equivalent; Bemanitools' own CRT implementation of this API ignores them too.
// Ids start at 1: Bemanitools libraries treat 0 as a failure (ddrio-async and iidxio-async test the id with !).
int CreateDLLThread(ThreadProc proc, void* ctx, uint32_t stack_size, unsigned int priority)
{
  std::lock_guard<std::mutex> lock(s_thread_mutex);
  auto thread = std::make_unique<DLLThread>();
  thread->id = s_last_thread_id + 1;
  thread->proc = proc;
  thread->ctx = ctx;
  thread->handle = CreateThread(nullptr, stack_size, DLLThreadMain, thread.get(), 0, nullptr);
  if (!thread->handle)
  {
    ERROR_LOG("Creating a thread for the I/O library failed: {}", GetLastError());
    return 0;
  }

  s_last_thread_id = thread->id;
  s_dll_threads.push_back(std::move(thread));
  DEV_LOG("I/O library created thread {} (stack {}, priority {}).", s_last_thread_id, stack_size, priority);
  return s_last_thread_id;
}

DLLThread* FindDLLThread(int thread_id)
{
  for (const std::unique_ptr<DLLThread>& thread : s_dll_threads)
  {
    if (thread->id == thread_id)
      return thread.get();
  }
  return nullptr;
}

void JoinDLLThread(int thread_id, int* result)
{
  HANDLE handle;
  {
    std::lock_guard<std::mutex> lock(s_thread_mutex);
    const DLLThread* const thread = FindDLLThread(thread_id);
    if (!thread || thread->destroyed)
    {
      WARNING_LOG("I/O library joined unknown thread {}.", thread_id);
      if (result)
        *result = -1;
      return;
    }
    handle = thread->handle;
  }

  WaitForSingleObject(handle, INFINITE);
  if (result)
  {
    DWORD code = 0;
    GetExitCodeThread(handle, &code);
    *result = static_cast<int>(code);
  }
}

void DestroyDLLThread(int thread_id)
{
  std::lock_guard<std::mutex> lock(s_thread_mutex);
  DLLThread* const thread = FindDLLThread(thread_id);
  if (!thread || thread->destroyed)
  {
    WARNING_LOG("I/O library destroyed unknown thread {}.", thread_id);
    return;
  }

  thread->destroyed = true;
}

// Returns false while any thread the DLL created is still running. Its threads are then set aside, not released.
bool ReleaseDLLThreads()
{
  std::lock_guard<std::mutex> lock(s_thread_mutex);
  for (const std::unique_ptr<DLLThread>& thread : s_dll_threads)
  {
    if (WaitForSingleObject(thread->handle, 0) == WAIT_TIMEOUT)
    {
      std::move(s_dll_threads.begin(), s_dll_threads.end(), std::back_inserter(s_stranded_threads));
      s_dll_threads.clear();
      return false;
    }
  }

  for (const std::unique_ptr<DLLThread>& thread : s_dll_threads)
    CloseHandle(thread->handle);
  s_dll_threads.clear();
  return true;
}

void UnloadLibrary()
{
  if (!s_module)
    return;

  // A thread still running code from the DLL would crash once it is unmapped.
  if (!ReleaseDLLThreads())
  {
    WARNING_LOG("A thread created by '{}' is still running; the library stays loaded.", s_library_name);
  }
  else
  {
    FreeLibrary(s_module);
  }

  s_module = nullptr;
  s_iidx = {};
  s_ddr = {};
}

bool ResolveExports(Error* error)
{
  std::string missing;
  std::string missing_optional;
  const auto get = [&missing, &missing_optional](const char* name, auto* function, bool required = true) {
    *function = reinterpret_cast<std::remove_pointer_t<decltype(function)>>(GetProcAddress(s_module, name));
    if (*function)
      return;
    std::string& list = required ? missing : missing_optional;
    if (!list.empty())
      list += ", ";
    list += name;
  };

  if (s_interface == Interface::DDR)
  {
    get("ddr_io_set_loggers", &s_ddr.set_loggers);
    get("ddr_io_init", &s_ddr.init);
    get("ddr_io_read_pad", &s_ddr.read_pad);
    get("ddr_io_fini", &s_ddr.fini);
    get("ddr_io_set_lights_extio", &s_ddr.set_lights_extio, false);
    get("ddr_io_set_lights_p3io", &s_ddr.set_lights_p3io, false);
    get("ddr_io_set_lights_hdxs_panel", &s_ddr.set_lights_hdxs_panel, false);
    get("ddr_io_set_lights_hdxs_rgb", &s_ddr.set_lights_hdxs_rgb, false);
    if (!missing.empty())
    {
      Error::SetStringFmt(error, TRANSLATE_FS("Bemanitools", "'{}' is not a BT5 ddrio library. Missing exports: {}."),
                          s_library_name, missing);
      return false;
    }

    if (!missing_optional.empty())
      INFO_LOG("'{}' does not export {}; those lights are not sent.", s_library_name, missing_optional);
    return true;
  }

  get("iidx_io_set_loggers", &s_iidx.set_loggers);
  get("iidx_io_init", &s_iidx.init);
  get("iidx_io_fini", &s_iidx.fini);
  get("iidx_io_ep1_set_deck_lights", &s_iidx.ep1_set_deck_lights);
  get("iidx_io_ep1_set_panel_lights", &s_iidx.ep1_set_panel_lights);
  get("iidx_io_ep1_set_top_lamps", &s_iidx.ep1_set_top_lamps);
  get("iidx_io_ep1_set_top_neons", &s_iidx.ep1_set_top_neons);
  get("iidx_io_ep1_send", &s_iidx.ep1_send);
  get("iidx_io_ep2_recv", &s_iidx.ep2_recv);
  get("iidx_io_ep2_get_turntable", &s_iidx.ep2_get_turntable);
  get("iidx_io_ep2_get_slider", &s_iidx.ep2_get_slider);
  get("iidx_io_ep2_get_sys", &s_iidx.ep2_get_sys);
  get("iidx_io_ep2_get_panel", &s_iidx.ep2_get_panel);
  get("iidx_io_ep2_get_keys", &s_iidx.ep2_get_keys);
  get("iidx_io_ep3_write_16seg", &s_iidx.ep3_write_16seg);

  if (missing.empty())
    return true;

  Error::SetStringFmt(error, TRANSLATE_FS("Bemanitools", "'{}' is not a BT5 iidxio library. Missing exports: {}."),
                      s_library_name, missing);
  return false;
}

bool OpenLibrary(const std::string& path, Error* error)
{
  // The DLL's own directory is searched for its dependencies (geninput.dll and vefxio.dll for the generic iidxio),
  // then the system directories. The current directory and PATH are not.
  s_module = LoadLibraryExW(FileSystem::GetWin32Path(path).c_str(), nullptr,
                            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (s_module)
    return true;

  const DWORD code = GetLastError();
  if (code == ERROR_BAD_EXE_FORMAT)
  {
    Error::SetStringFmt(error,
                        TRANSLATE_FS("Bemanitools", "'{}' is not a 64-bit Windows DLL. ArcadeDuck needs the x64 build "
                                                    "of the I/O library."),
                        s_library_name);
  }
  else if (code == ERROR_MOD_NOT_FOUND && s_interface == Interface::DDR)
  {
    Error::SetStringFmt(error,
                        TRANSLATE_FS("Bemanitools", "A library that '{}' depends on was not found. Its dependencies "
                                                    "must be in the same folder (the generic ddrio.dll needs "
                                                    "geninput.dll, and ddrio-smx.dll also needs SMX.dll)."),
                        s_library_name);
  }
  else if (code == ERROR_MOD_NOT_FOUND)
  {
    Error::SetStringFmt(error,
                        TRANSLATE_FS("Bemanitools", "A library that '{}' depends on was not found. Its dependencies "
                                                    "must be in the same folder (the generic iidxio.dll needs "
                                                    "geninput.dll and vefxio.dll)."),
                        s_library_name);
  }
  else
  {
    Error::SetWin32(error, fmt::format(TRANSLATE_FS("Bemanitools", "Loading '{}' failed: "), s_library_name), code);
  }
  return false;
}

// True when the initialized data of the module image at base contains the string, including its terminator.
bool ModuleContainsString(const void* image, std::string_view str)
{
  const u8* const base = static_cast<const u8*>(image);
  const IMAGE_DOS_HEADER* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const IMAGE_NT_HEADERS* const nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
  const std::string_view needle(str.data(), str.size() + 1);
  for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, section++)
  {
    if (!(section->Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA))
      continue;

    const std::string_view data(reinterpret_cast<const char*>(base + section->VirtualAddress),
                                std::min(section->Misc.VirtualSize, section->SizeOfRawData));
    if (data.find(needle) != std::string_view::npos)
      return true;
  }
  return false;
}

// Bemanitools' iidxio-bio2 and ddrio-p3io read their configuration file from the working directory inside init, with
// cconfig. It ends the process when the file is missing (after writing a default one), cannot be read or is empty, or
// has a line other than a comment or "key" / "key=value", so those are reported here instead. A library is checked
// for the file names its code contains, so a renamed DLL is checked too and other libraries are not.
constexpr std::string_view BIO2_CONFIG_NAME = "iidxio-bio2.conf";
constexpr std::string_view P3IO_CONFIG_NAME = "ddrio-p3io.conf";

// ddrio-async runs the ddrio library it loads under this name.
constexpr std::string_view ASYNC_CHILD_NAME = "ddrio-async-child.dll";

bool CheckConfig(std::string_view config_name, std::string_view library_name, Error* error)
{
  const std::string path = Path::Combine(FileSystem::GetWorkingDirectory(), config_name);
  const std::string_view remedy =
    (config_name == BIO2_CONFIG_NAME) ?
      TRANSLATE_SV("Bemanitools", "Copy the iidxio-bio2.conf you use with MAME there, or start ArcadeDuck from the "
                                  "folder that holds it.") :
      TRANSLATE_SV("Bemanitools", "Copy the ddrio-p3io.conf you use with your other games there, or start ArcadeDuck "
                                  "from the folder that holds it.");
  if (!FileSystem::FileExists(path.c_str()))
  {
    Error::SetStringFmt(error,
                        TRANSLATE_FS("Bemanitools", "'{}' reads its configuration from '{}', which does not exist. {} "
                                                    "Without it the library writes a default file and closes "
                                                    "ArcadeDuck."),
                        library_name, path, remedy);
    return false;
  }

  Error read_error;
  const std::optional<std::string> data = FileSystem::ReadFileToString(path.c_str(), &read_error);
  if (!data.has_value() || data->empty())
  {
    Error::SetStringFmt(error, TRANSLATE_FS("Bemanitools", "'{}' cannot use its configuration file '{}': {} {}"),
                        library_name, path,
                        data.has_value() ? TRANSLATE_SV("Bemanitools", "the file is empty.") :
                                           std::string_view(read_error.GetDescription()),
                        remedy);
    return false;
  }

  // Bemanitools splits the file at any '\r' or '\n' when it contains "\r\n", otherwise at '\n', and each line at
  // '=', skipping empty pieces.
  const std::string_view line_separators = (data->find("\r\n") != std::string::npos) ? "\r\n" : "\n";
  std::string_view remaining = data.value();
  while (!remaining.empty())
  {
    const size_t line_end = remaining.find_first_of(line_separators);
    const std::string_view line = remaining.substr(0, line_end);
    remaining = (line_end == std::string_view::npos) ? std::string_view() : remaining.substr(line_end + 1);
    if (line.empty() || line.front() == '#')
      continue;

    u32 pieces = 0;
    for (size_t pos = 0; pos < line.size();)
    {
      const size_t piece_end = std::min(line.find('=', pos), line.size());
      if (piece_end > pos)
        pieces++;
      pos = piece_end + 1;
    }

    if (pieces != 1 && pieces != 2)
    {
      Error::SetStringFmt(error,
                          TRANSLATE_FS("Bemanitools", "'{}' cannot read the line \"{}\" in '{}'. Each line must be a "
                                                      "comment or key=value. {}"),
                          library_name, line, path, remedy);
      return false;
    }
  }

  INFO_LOG("Using '{}'.", path);
  return true;
}

bool CheckConfigs(const void* image, std::string_view library_name, Error* error)
{
  for (const std::string_view config_name : {BIO2_CONFIG_NAME, P3IO_CONFIG_NAME})
  {
    if (ModuleContainsString(image, config_name) && !CheckConfig(config_name, library_name, error))
      return false;
  }
  return true;
}

// ddrio-async loads its child in ddr_io_init with LoadLibraryA, which looks in ArcadeDuck's folder before the working
// directory, so the child found there is checked like the library itself. When it is in neither, its init reports it.
bool CheckAsyncChild(Error* error)
{
  if (!ModuleContainsString(s_module, ASYNC_CHILD_NAME))
    return true;

  const std::string program_path = FileSystem::GetProgramPath();
  const std::string working_directory = FileSystem::GetWorkingDirectory();
  for (const std::string_view directory : {Path::GetDirectory(program_path), std::string_view(working_directory)})
  {
    const std::string path = Path::Combine(directory, ASYNC_CHILD_NAME);
    if (!FileSystem::FileExists(path.c_str()))
      continue;

    // Mapped as an image without running it. The low bits of the handle mark such a mapping.
    const HMODULE child =
      LoadLibraryExW(FileSystem::GetWin32Path(path).c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!child)
      return true;

    INFO_LOG("'{}' runs '{}'.", s_library_name, path);
    const bool result =
      CheckConfigs(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(child) & ~static_cast<uintptr_t>(3)),
                   ASYNC_CHILD_NAME, error);
    FreeLibrary(child);
    return result;
  }
  return true;
}

u64 PackInputs(const IIDXInputs& inputs)
{
  u64 value = (inputs.keys & UINT64_C(0x3FFF)) | (static_cast<u64>(inputs.panel & 0x0F) << PANEL_SHIFT) |
              (static_cast<u64>(inputs.sys & 0x07) << SYS_SHIFT) |
              (static_cast<u64>(inputs.turntables[0]) << TURNTABLE_SHIFT) |
              (static_cast<u64>(inputs.turntables[1]) << (TURNTABLE_SHIFT + 8));
  for (u32 i = 0; i < inputs.sliders.size(); i++)
    value |= static_cast<u64>(inputs.sliders[i] & 0x0F) << (SLIDER_SHIFT + (i * 4));
  return value;
}

IIDXInputs UnpackInputs(u64 value)
{
  IIDXInputs inputs;
  inputs.keys = static_cast<u16>(value & 0x3FFF);
  inputs.panel = static_cast<u8>((value >> PANEL_SHIFT) & 0x0F);
  inputs.sys = static_cast<u8>((value >> SYS_SHIFT) & 0x07);
  inputs.turntables[0] = static_cast<u8>(value >> TURNTABLE_SHIFT);
  inputs.turntables[1] = static_cast<u8>(value >> (TURNTABLE_SHIFT + 8));
  for (u32 i = 0; i < inputs.sliders.size(); i++)
    inputs.sliders[i] = static_cast<u8>((value >> (SLIDER_SHIFT + (i * 4))) & 0x0F);
  return inputs;
}

// sent is what the library last accepted, or null when everything must be sent. The IIDX display is written only when
// its text changes: ep3 runs on its own schedule in the original games, and some implementations start a transfer on
// every call. The DDR EXTIO and P3IO lights are separate transfers on the original boards, so each is sent only when it
// changes.
bool SendOutputs(const Outputs& outputs, const Outputs* sent)
{
  if (s_interface == Interface::DDR)
  {
    if (s_ddr.set_lights_extio && (!sent || outputs.ddr.extio_lights != sent->ddr.extio_lights))
      s_ddr.set_lights_extio(outputs.ddr.extio_lights);
    if (s_ddr.set_lights_p3io && (!sent || outputs.ddr.p3io_lights != sent->ddr.p3io_lights))
      s_ddr.set_lights_p3io(outputs.ddr.p3io_lights);
    return true;
  }

  s_iidx.ep1_set_deck_lights(outputs.iidx.deck_lights & 0x3FFF);
  s_iidx.ep1_set_panel_lights(outputs.iidx.panel_lights & 0x0F);
  s_iidx.ep1_set_top_lamps(outputs.iidx.top_lamps);
  s_iidx.ep1_set_top_neons(outputs.iidx.top_neons);

  if (!sent || outputs.iidx.text != sent->iidx.text)
  {
    // The display takes a nine-character string. Blank digits arrive as zero and are sent as spaces.
    char text[10];
    std::replace_copy(outputs.iidx.text.begin(), outputs.iidx.text.end(), text, '\0', ' ');
    text[9] = '\0';
    if (!s_iidx.ep3_write_16seg(text))
      return false;
  }

  return s_iidx.ep1_send();
}

// Every output off, including the HD cabinet lights of ddrio that ArcadeDuck does not drive otherwise. Boards that
// carry the outputs with each poll (BIO2, Minimaid, the generic mapper) receive them with the next ReceiveInputs.
bool SendOutputsOff()
{
  if (s_interface == Interface::DDR)
  {
    if (s_ddr.set_lights_hdxs_panel)
      s_ddr.set_lights_hdxs_panel(0);
    if (s_ddr.set_lights_hdxs_rgb)
    {
      for (u8 i = 0; i < DDR_HDXS_RGB_LIGHTS; i++)
        s_ddr.set_lights_hdxs_rgb(i, 0, 0, 0);
    }
  }
  return SendOutputs(Outputs(), nullptr);
}

bool ReceiveInputs()
{
  // ddrio has no way to report a failed read; ddrio-p3io returns no buttons pressed.
  if (s_interface == Interface::DDR)
  {
    s_inputs.store(s_ddr.read_pad(), std::memory_order_release);
    return true;
  }

  if (!s_iidx.ep2_recv())
    return false;

  IIDXInputs inputs;
  inputs.keys = s_iidx.ep2_get_keys();
  inputs.panel = s_iidx.ep2_get_panel();
  inputs.sys = s_iidx.ep2_get_sys();
  for (u32 i = 0; i < inputs.turntables.size(); i++)
    inputs.turntables[i] = s_iidx.ep2_get_turntable(static_cast<u8>(i));
  for (u32 i = 0; i < inputs.sliders.size(); i++)
    inputs.sliders[i] = s_iidx.ep2_get_slider(static_cast<u8>(i));

  s_inputs.store(PackInputs(inputs), std::memory_order_release);
  return true;
}

// While this thread runs it makes every library call, so the DLL need not be thread safe. Opening and closing call
// the library only when the thread is not running.
void IOThread()
{
  Threading::SetNameOfCurrentThread("Bemanitools I/O");

  Statistics& stats = s_statistics;
  stats = {};
  stats.start = Common::Timer::GetCurrentValue();

  Outputs sent;
  u32 sent_serial = 0;
  bool outputs_sent = false;
  u64 consecutive_failures = 0;

  while (!s_io_thread_stop.load(std::memory_order_acquire))
  {
    const Common::Timer::Value start = Common::Timer::GetCurrentValue();

    Outputs outputs;
    u32 serial;
    {
      std::lock_guard<std::mutex> lock(s_output_mutex);
      outputs = s_pending_outputs;
      serial = s_pending_serial;
    }

    if (!outputs_sent || serial != sent_serial)
    {
      const bool sent_ok = SendOutputs(outputs, outputs_sent ? &sent : nullptr);
      const Common::Timer::Value send_time = Common::Timer::GetCurrentValue() - start;
      stats.sends++;
      stats.send_total += send_time;
      stats.send_max = std::max(stats.send_max, send_time);
      if (sent_ok)
      {
        sent = outputs;
        sent_serial = serial;
        outputs_sent = true;
      }
      else if (stats.send_failures++ == 0)
      {
        // Outputs are retried on every exchange until one is accepted.
        WARNING_LOG("'{}' reported an I/O error while sending outputs.", s_library_name);
      }
    }

    const Common::Timer::Value receive_start = Common::Timer::GetCurrentValue();
    const bool received = ReceiveInputs();
    const Common::Timer::Value receive_time = Common::Timer::GetCurrentValue() - receive_start;
    stats.exchanges++;
    stats.receive_total += receive_time;
    stats.receive_max = std::max(stats.receive_max, receive_time);

    if (received)
    {
      if (consecutive_failures > 0)
      {
        INFO_LOG("Cabinet I/O recovered after {} failed exchanges.", consecutive_failures);

        // A board that was reconnected may have lost its outputs, so all of them are sent again.
        outputs_sent = false;
        Host::AddKeyedOSDMessage(OSD_KEY, TRANSLATE_STR("Bemanitools", "Cabinet I/O communication restored."),
                                 Host::OSD_INFO_DURATION);
        consecutive_failures = 0;
      }
    }
    else
    {
      stats.receive_failures++;
      if (consecutive_failures++ == 0)
      {
        // Buttons are released so a lost board cannot hold one down. The turntables and sliders keep their last
        // position, which the game reads as no movement.
        s_inputs.fetch_and(~DIGITAL_MASK, std::memory_order_acq_rel);
        WARNING_LOG("'{}' reported an I/O error while receiving inputs.", s_library_name);
        Host::AddKeyedOSDMessage(
          OSD_KEY, TRANSLATE_STR("Bemanitools", "Cabinet I/O communication failed. Check the I/O board and the log."),
          Host::OSD_ERROR_DURATION);
      }
    }

    Common::Timer::SleepUntil(start + s_poll_interval, false);
  }

  // Leave the cabinet dark.
  if (!SendOutputsOff() || !ReceiveInputs())
    WARNING_LOG("Turning the cabinet outputs off failed.");
}

void LogStatistics()
{
  const Statistics& stats = s_statistics;
  const double seconds = Common::Timer::ConvertValueToSeconds(Common::Timer::GetCurrentValue() - stats.start);
  const auto average_ms = [](Common::Timer::Value total, u64 count) {
    return (count > 0) ? (Common::Timer::ConvertValueToMilliseconds(total) / static_cast<double>(count)) : 0.0;
  };

  INFO_LOG("Cabinet I/O: {} exchanges in {:.1f} s ({:.0f} Hz). Receive avg {:.3f} ms, max {:.3f} ms. "
           "{} sends, avg {:.3f} ms, max {:.3f} ms. {} receive and {} send failures.",
           stats.exchanges, seconds, (seconds > 0.0) ? (static_cast<double>(stats.exchanges) / seconds) : 0.0,
           average_ms(stats.receive_total, stats.exchanges),
           Common::Timer::ConvertValueToMilliseconds(stats.receive_max), stats.sends,
           average_ms(stats.send_total, stats.sends), Common::Timer::ConvertValueToMilliseconds(stats.send_max),
           stats.receive_failures, stats.send_failures);
}

bool InitLibrary()
{
  if (s_interface == Interface::DDR)
  {
    s_ddr.set_loggers(LogMisc, LogInfo, LogWarning, LogFatal);
    return s_ddr.init(CreateDLLThread, JoinDLLThread, DestroyDLLThread);
  }

  s_iidx.set_loggers(LogMisc, LogInfo, LogWarning, LogFatal);
  return s_iidx.init(CreateDLLThread, JoinDLLThread, DestroyDLLThread);
}

void FiniLibrary()
{
  if (s_interface == Interface::DDR)
    s_ddr.fini();
  else
    s_iidx.fini();
}

void Close();

bool Open(Interface io_interface, std::string_view path, u32 poll_interval_ms, Error* error)
{
  Close();
  s_interface = io_interface;

  if (path.empty())
  {
    Error::SetStringView(error, TRANSLATE_SV("Bemanitools", "No I/O library is selected."));
    return false;
  }

  std::string library_path(path);
  if (!Path::IsAbsolute(library_path))
    library_path = Path::Combine(EmuFolders::AppRoot, library_path);
  library_path = Path::Canonicalize(library_path);
  s_library_name = Path::GetFileName(library_path);

  if (!FileSystem::FileExists(library_path.c_str()))
  {
    Error::SetStringFmt(error, TRANSLATE_FS("Bemanitools", "The I/O library '{}' was not found."), library_path);
    return false;
  }

  if (!OpenLibrary(library_path, error))
    return false;

  if (!ResolveExports(error) || !CheckConfigs(s_module, s_library_name, error) ||
      (s_interface == Interface::DDR && !CheckAsyncChild(error)))
  {
    UnloadLibrary();
    return false;
  }

  // Configuration files are opened relative to the working directory, which is not changed here.
  INFO_LOG("Initializing '{}'. Working directory: '{}'.", library_path, FileSystem::GetWorkingDirectory());
  if (!InitLibrary())
  {
    // A failed init can leave the library half open; fini is only valid after a successful init.
    Error::SetStringFmt(
      error,
      TRANSLATE_FS("Bemanitools", "'{}' could not initialize the cabinet I/O. The library's messages are in the log."),
      s_library_name);
    UnloadLibrary();
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(s_output_mutex);
    s_pending_outputs = {};
    s_pending_serial = 0;
  }

  // Start dark, and take one reading so the first guest read sees the real turntable and slider positions.
  s_inputs.store(0, std::memory_order_relaxed);
  if (!SendOutputsOff() || !ReceiveInputs())
  {
    Error::SetStringFmt(
      error, TRANSLATE_FS("Bemanitools", "'{}' initialized, but the first exchange with the I/O board failed."),
      s_library_name);
    FiniLibrary();
    UnloadLibrary();
    return false;
  }

  s_poll_interval = Common::Timer::ConvertMillisecondsToValue(static_cast<double>(std::max<u32>(poll_interval_ms, 1)));
  s_io_thread_stop.store(false, std::memory_order_relaxed);
  s_io_thread = std::thread(IOThread);
  s_open = true;

  INFO_LOG("Cabinet I/O started with '{}', poll interval {} ms.", s_library_name, std::max<u32>(poll_interval_ms, 1));
  Host::AddKeyedOSDMessage(OSD_KEY,
                           fmt::format(TRANSLATE_FS("Bemanitools", "Cabinet I/O: {} initialized."), s_library_name),
                           Host::OSD_INFO_DURATION);
  return true;
}

void Close()
{
  if (!s_open)
    return;

  // The thread stops after its current exchange. A library call that does not return cannot be interrupted safely, so
  // this keeps waiting, but says why.
  s_io_thread_stop.store(true, std::memory_order_release);
  if (WaitForSingleObject(s_io_thread.native_handle(), STOP_WARNING_MS) == WAIT_TIMEOUT)
  {
    WARNING_LOG("'{}' has not returned from an I/O call for {} ms. Waiting for it before shutting down.",
                s_library_name, STOP_WARNING_MS);
  }
  s_io_thread.join();
  LogStatistics();

  INFO_LOG("Shutting down '{}'.", s_library_name);
  FiniLibrary();
  UnloadLibrary();

  s_open = false;
  s_interface = Interface::None;
  s_inputs.store(0, std::memory_order_relaxed);
}

} // namespace

bool OpenIIDX(std::string_view path, u32 poll_interval_ms, Error* error)
{
  return Open(Interface::IIDX, path, poll_interval_ms, error);
}

void CloseIIDX()
{
  if (s_interface == Interface::IIDX)
    Close();
}

bool IsIIDXOpen()
{
  return s_open && s_interface == Interface::IIDX;
}

IIDXInputs GetIIDXInputs()
{
  return UnpackInputs(s_inputs.load(std::memory_order_acquire));
}

void SetIIDXOutputs(const IIDXOutputs& outputs)
{
  std::lock_guard<std::mutex> lock(s_output_mutex);
  s_pending_outputs.iidx = outputs;
  s_pending_serial++;
}

bool OpenDDR(std::string_view path, u32 poll_interval_ms, Error* error)
{
  return Open(Interface::DDR, path, poll_interval_ms, error);
}

void CloseDDR()
{
  if (s_interface == Interface::DDR)
    Close();
}

bool IsDDROpen()
{
  return s_open && s_interface == Interface::DDR;
}

u32 GetDDRPad()
{
  return static_cast<u32>(s_inputs.load(std::memory_order_acquire));
}

void SetDDROutputs(const DDROutputs& outputs)
{
  std::lock_guard<std::mutex> lock(s_output_mutex);
  s_pending_outputs.ddr = outputs;
  s_pending_serial++;
}

#else

bool OpenIIDX(std::string_view path, u32 poll_interval_ms, Error* error)
{
  Error::SetStringView(
    error, TRANSLATE_SV("Bemanitools", "BT5 I/O libraries are Windows DLLs and are only supported on Windows."));
  return false;
}

void CloseIIDX()
{
}

bool IsIIDXOpen()
{
  return false;
}

IIDXInputs GetIIDXInputs()
{
  return {};
}

void SetIIDXOutputs(const IIDXOutputs& outputs)
{
}

bool OpenDDR(std::string_view path, u32 poll_interval_ms, Error* error)
{
  Error::SetStringView(
    error, TRANSLATE_SV("Bemanitools", "BT5 I/O libraries are Windows DLLs and are only supported on Windows."));
  return false;
}

void CloseDDR()
{
}

bool IsDDROpen()
{
  return false;
}

u32 GetDDRPad()
{
  return 0;
}

void SetDDROutputs(const DDROutputs& outputs)
{
}

#endif

} // namespace Arcade::Bemanitools
