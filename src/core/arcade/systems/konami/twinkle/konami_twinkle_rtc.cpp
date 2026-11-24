// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/twinkle/konami_twinkle_rtc.h"

#include "core/arcade/arcade_save_state.h"
#include "core/settings.h"
#include "core/system.h"

#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"
#include "common/path.h"

#include "util/state_wrapper.h"

#include <array>
#include <cstring>
#include <ctime>
#include <string>

Log_SetChannel(KonamiTwinkleRTC);

namespace KonamiTwinkleRTC {
namespace {

constexpr u32 XRAM_SIZE = 4096;
constexpr u32 XRAM_PAGE_SIZE = 32;
constexpr u32 XRAM_PAGE_REGISTER = 0x20;
constexpr u32 REGISTER_COUNT = 64;

// The clock registers follow the MC146818 layout the RTC-65271 is compatible with.
enum Register : u32
{
  REG_SECOND = 0x00,
  REG_ALARM_SECOND = 0x01,
  REG_MINUTE = 0x02,
  REG_ALARM_MINUTE = 0x03,
  REG_HOUR = 0x04,
  REG_ALARM_HOUR = 0x05,
  REG_WEEKDAY = 0x06,
  REG_MONTHDAY = 0x07,
  REG_MONTH = 0x08,
  REG_YEAR = 0x09,
  REG_A = 0x0A,
  REG_B = 0x0B,
  REG_C = 0x0C,
  REG_D = 0x0D,
  REG_USER_RAM = 0x0E,
};

constexpr u32 USER_RAM_SIZE = REGISTER_COUNT - REG_USER_RAM;

constexpr u8 A_UIP = 0x80;
constexpr u8 A_DV = 0x70;
constexpr u8 A_DV_RUNNING = 0x20; // 32.768 kHz time base, divider running
constexpr u8 A_RS = 0x0F;

constexpr u8 B_SET = 0x80;
constexpr u8 B_UIE = 0x10;
constexpr u8 B_DM_BINARY = 0x04;
constexpr u8 B_24_HOUR = 0x02;

constexpr u8 C_IRQF = 0x80;
constexpr u8 C_PF = 0x40;
constexpr u8 C_AF = 0x20;
constexpr u8 C_UF = 0x10;

constexpr u8 D_VRT = 0x80;

constexpr u8 HOUR_PM = 0x80;
constexpr u8 ALARM_DONT_CARE = 0xC0;

// The update cycle sets UIP, and 1984 microseconds later advances the time and clears UIP.
constexpr u64 UPDATE_CYCLE_MICROSECONDS = 1984;
constexpr u32 SECONDS_PER_DAY = 24 * 60 * 60;

// Periodic interrupt rates in hertz for the RS field with the 32.768 kHz time base.
constexpr std::array<u32, 16> PERIODIC_RATES = {0,    256,  128,  8192, 4096, 2048, 1024, 512,
                                                256,  128,  64,   32,   16,   8,    4,    2};

// The persisted chip state besides the clock itself: A, B, the three alarm registers and the user RAM.
constexpr u8 STATE_VERSION = 1;
constexpr u32 STATE_SIZE = 1 + 2 + 3 + USER_RAM_SIZE;

std::array<u8, REGISTER_COUNT> s_registers = {};
u32 s_register_index = 0;

// Emulated time of the last update cycle, and of the last read of register C for the periodic flag.
u64 s_last_update_ticks = 0;
u64 s_last_periodic_ticks = 0;

std::array<u8, XRAM_SIZE> s_xram = {};
u32 s_xram_page = 0;
bool s_xram_dirty = false;
std::string s_xram_path;
Arcade::SaveState::PersistentFile s_xram_file;

bool s_state_dirty = false;
std::string s_state_path;
Arcade::SaveState::PersistentFile s_state_file;

// The persisted chip state as it would be written now, for the save-state fingerprint.
std::array<u8, STATE_SIZE> s_state_image = {};

bool IsBinary()
{
  return (s_registers[REG_B] & B_DM_BINARY) != 0;
}

u8 Encode(u32 value)
{
  return IsBinary() ? static_cast<u8>(value) : static_cast<u8>(((value / 10) << 4) | (value % 10));
}

u32 Decode(u8 value)
{
  return IsBinary() ? value : ((value >> 4) * 10 + (value & 0x0F));
}

u64 GetTicks()
{
  return static_cast<u64>(System::GetGlobalTickCounter());
}

u64 GetTicksPerSecond()
{
  return static_cast<u64>(System::GetTicksPerSecond());
}

bool IsClockRunning()
{
  return (s_registers[REG_A] & A_DV) == A_DV_RUNNING && (s_registers[REG_B] & B_SET) == 0;
}

void UpdateInterruptFlag()
{
  if (s_registers[REG_C] & s_registers[REG_B] & (C_PF | C_AF | C_UF))
    s_registers[REG_C] |= C_IRQF;
  else
    s_registers[REG_C] &= ~C_IRQF;
}

u32 GetDaysInMonth(u32 month, u32 year)
{
  static constexpr std::array<u32, 12> DAYS = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month == 2 && (year % 4) == 0)
    return 29;
  return (month >= 1 && month <= 12) ? DAYS[month - 1] : 31;
}

// The date part of the update cycle at midnight: weekday, day of month, month and two-digit year.
void AdvanceOneDay()
{
  const u8 weekday = s_registers[REG_WEEKDAY];
  s_registers[REG_WEEKDAY] = (weekday >= 1 && weekday < 7) ? static_cast<u8>(weekday + 1) : 1;

  const u32 month = Decode(s_registers[REG_MONTH]);
  const u32 year = Decode(s_registers[REG_YEAR]);
  const u32 day = Decode(s_registers[REG_MONTHDAY]) + 1;
  if (day <= GetDaysInMonth(month, year))
  {
    s_registers[REG_MONTHDAY] = Encode(day);
  }
  else
  {
    s_registers[REG_MONTHDAY] = Encode(1);
    if (month < 12)
    {
      s_registers[REG_MONTH] = Encode(month + 1);
    }
    else
    {
      s_registers[REG_MONTH] = Encode(1);
      s_registers[REG_YEAR] = Encode((year + 1) % 100);
    }
  }
}

// One second of the update cycle, worked on the register contents in the current data mode.
void AdvanceOneSecond()
{
  u32 second = Decode(s_registers[REG_SECOND]) + 1;
  if (second < 60)
  {
    s_registers[REG_SECOND] = Encode(second);
  }
  else
  {
    s_registers[REG_SECOND] = Encode(0);
    u32 minute = Decode(s_registers[REG_MINUTE]) + 1;
    if (minute < 60)
    {
      s_registers[REG_MINUTE] = Encode(minute);
    }
    else
    {
      s_registers[REG_MINUTE] = Encode(0);

      bool new_day;
      if (s_registers[REG_B] & B_24_HOUR)
      {
        const u32 hour = Decode(s_registers[REG_HOUR]) + 1;
        new_day = (hour >= 24);
        s_registers[REG_HOUR] = Encode(new_day ? 0 : hour);
      }
      else
      {
        // 12-hour mode counts 12, 1, ... 11, and the PM bit flips going from 11 to 12.
        const bool pm = (s_registers[REG_HOUR] & HOUR_PM) != 0;
        const u32 hour = Decode(s_registers[REG_HOUR] & ~HOUR_PM);
        const u32 next = (hour >= 12) ? 1 : hour + 1;
        const bool next_pm = (next == 12) ? !pm : pm;
        new_day = (next == 12 && pm);
        s_registers[REG_HOUR] = static_cast<u8>(Encode(next) | (next_pm ? HOUR_PM : 0));
      }

      if (new_day)
        AdvanceOneDay();
    }
  }

  s_registers[REG_C] |= C_UF;

  const auto alarm_matches = [](u32 alarm, u32 time) {
    return (s_registers[alarm] & ALARM_DONT_CARE) == ALARM_DONT_CARE || s_registers[alarm] == s_registers[time];
  };
  if (alarm_matches(REG_ALARM_SECOND, REG_SECOND) && alarm_matches(REG_ALARM_MINUTE, REG_MINUTE) &&
      alarm_matches(REG_ALARM_HOUR, REG_HOUR))
  {
    s_registers[REG_C] |= C_AF;
  }
}

void SetTimeFromHost();

// Brings the clock up to the current emulated time. Nothing reads the clock between accesses, so the seconds that
// passed are worked off here instead of on a timer.
void CatchUp()
{
  const u64 now = GetTicks();
  const u64 second_ticks = GetTicksPerSecond();
  if (!IsClockRunning())
  {
    s_last_update_ticks = now;
    return;
  }

  // A state is restored before the event timeline, so its times cannot be checked against the current time when it
  // loads. A time ahead of now is not part of this timeline and restarts the count rather than wrapping.
  if (s_last_update_ticks > now)
    s_last_update_ticks = now;
  if (s_last_periodic_ticks > now)
    s_last_periodic_ticks = now;

  u64 seconds = (now - s_last_update_ticks) / second_ticks;
  s_last_update_ticks += seconds * second_ticks;

  // A clock left unread for days is legitimate, but a restored tick count can put years between accesses. After one
  // full day of seconds every flag a second can raise has been raised (they stay set until read), and with a valid
  // time and date each further whole day only steps the date. So whole days past the first take one date step each.
  // Contents that do not come round to the same time after a day are not a valid time, and the clock is set from
  // the host instead, as at power-on.
  if (seconds > 2 * SECONDS_PER_DAY)
  {
    std::array<u8, REG_A> expected;
    std::memcpy(expected.data(), s_registers.data(), expected.size());
    for (u32 i = 0; i < SECONDS_PER_DAY; i++)
      AdvanceOneSecond();
    seconds -= SECONDS_PER_DAY;

    std::array<u8, REG_A> one_day_by_seconds;
    std::memcpy(one_day_by_seconds.data(), s_registers.data(), one_day_by_seconds.size());
    std::memcpy(s_registers.data(), expected.data(), expected.size());
    AdvanceOneDay();
    std::memcpy(expected.data(), s_registers.data(), expected.size());
    std::memcpy(s_registers.data(), one_day_by_seconds.data(), one_day_by_seconds.size());

    if (one_day_by_seconds != expected)
    {
      WARNING_LOG("[TWINKLE] RTC holds no valid time after {} seconds without an update; set from the host clock",
                  seconds + SECONDS_PER_DAY);
      SetTimeFromHost();
      seconds = 0;
    }
    else
    {
      for (; seconds >= SECONDS_PER_DAY; seconds -= SECONDS_PER_DAY)
        AdvanceOneDay();
    }
  }

  for (; seconds > 0; seconds--)
    AdvanceOneSecond();

  // x * rate >= second_ticks, kept within 64 bits for any gap.
  const u32 rate = PERIODIC_RATES[s_registers[REG_A] & A_RS];
  if (rate != 0 && (now - s_last_periodic_ticks) >= (second_ticks + rate - 1) / rate)
    s_registers[REG_C] |= C_PF;

  UpdateInterruptFlag();
}

bool IsUpdateInProgress()
{
  // UIP rises one update cycle before the second advances.
  if (!IsClockRunning())
    return false;

  const u64 cycle_ticks = (GetTicksPerSecond() * UPDATE_CYCLE_MICROSECONDS) / 1000000;
  const u64 into_second = GetTicks() - s_last_update_ticks;
  return into_second + cycle_ticks >= GetTicksPerSecond();
}

// The clock kept running on its battery while the cabinet was off, which the host's clock stands in for.
void SetTimeFromHost()
{
  const std::time_t now = std::time(nullptr);
  std::tm local = {};
#ifdef _WIN32
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif

  s_registers[REG_SECOND] = Encode(static_cast<u32>(local.tm_sec % 60));
  s_registers[REG_MINUTE] = Encode(static_cast<u32>(local.tm_min));
  if (s_registers[REG_B] & B_24_HOUR)
  {
    s_registers[REG_HOUR] = Encode(static_cast<u32>(local.tm_hour));
  }
  else
  {
    const u32 hour = static_cast<u32>(local.tm_hour % 12);
    s_registers[REG_HOUR] = static_cast<u8>(Encode(hour == 0 ? 12 : hour) | (local.tm_hour >= 12 ? HOUR_PM : 0));
  }
  s_registers[REG_WEEKDAY] = static_cast<u8>(local.tm_wday + 1);
  s_registers[REG_MONTHDAY] = Encode(static_cast<u32>(local.tm_mday));
  s_registers[REG_MONTH] = Encode(static_cast<u32>(local.tm_mon + 1));
  s_registers[REG_YEAR] = Encode(static_cast<u32>(local.tm_year % 100));
}

void LoadState()
{
  // A chip that has never been set up runs its 32.768 kHz divider in 24-hour BCD mode.
  s_registers.fill(0);
  s_registers[REG_A] = A_DV_RUNNING;
  s_registers[REG_B] = B_24_HOUR;

  s_state_file.SetPath(s_state_path);
  s_state_file.RecordDiskAbsent();
  if (FileSystem::FileExists(s_state_path.c_str()))
  {
    const auto data = FileSystem::ReadBinaryFile(s_state_path.c_str());
    if (data)
      s_state_file.RecordDiskContents(data->cspan());
    if (data && data->size() == STATE_SIZE && (*data)[0] == STATE_VERSION)
    {
      const u8* p = data->data() + 1;
      s_registers[REG_A] = *p++ & static_cast<u8>(A_DV | A_RS);
      s_registers[REG_B] = *p++;
      s_registers[REG_ALARM_SECOND] = *p++;
      s_registers[REG_ALARM_MINUTE] = *p++;
      s_registers[REG_ALARM_HOUR] = *p++;
      std::memcpy(&s_registers[REG_USER_RAM], p, USER_RAM_SIZE);
    }
    else
    {
      WARNING_LOG("[TWINKLE] ignoring unreadable RTC state '{}'", s_state_path);
    }
  }

  s_registers[REG_D] = D_VRT;
  SetTimeFromHost();
}

void BuildStateImage()
{
  u8* p = s_state_image.data();
  *p++ = STATE_VERSION;
  *p++ = s_registers[REG_A] & static_cast<u8>(A_DV | A_RS);
  *p++ = s_registers[REG_B];
  *p++ = s_registers[REG_ALARM_SECOND];
  *p++ = s_registers[REG_ALARM_MINUTE];
  *p++ = s_registers[REG_ALARM_HOUR];
  std::memcpy(p, &s_registers[REG_USER_RAM], USER_RAM_SIZE);
}

// The file is replaced atomically, so a failed write leaves the previous contents.
bool SaveFile(const std::string& path, const void* data, size_t size)
{
  const std::string nvram_root(Path::Combine(EmuFolders::DataRoot, "nvram"));
  Error error;
  if (!FileSystem::CreateDirectory(nvram_root.c_str(), false, &error) ||
      !FileSystem::CreateDirectory(std::string(Path::GetDirectory(path)).c_str(), false, &error) ||
      !FileSystem::WriteAtomicRenamedFile(path, data, size, &error))
  {
    ERROR_LOG("[TWINKLE] {}", error.GetDescription());
    return false;
  }
  return true;
}

} // namespace

bool Initialize(std::string_view persistence_directory, Error* error)
{
  Shutdown();

  s_register_index = 0;
  s_xram.fill(0);
  s_xram_page = 0;
  s_xram_dirty = false;
  s_state_dirty = false;
  s_xram_path = Path::Combine(persistence_directory, "xram");
  s_state_path = Path::Combine(persistence_directory, "rtc");

  LoadState();
  s_last_update_ticks = GetTicks();
  s_last_periodic_ticks = s_last_update_ticks;

  s_xram_file.SetPath(s_xram_path);
  s_xram_file.RecordDiskAbsent();
  if (!FileSystem::FileExists(s_xram_path.c_str()))
    return true;

  const auto persisted = FileSystem::ReadBinaryFile(s_xram_path.c_str(), error);
  if (persisted)
    s_xram_file.RecordDiskContents(persisted->cspan());
  if (!persisted || persisted->size() != s_xram.size())
  {
    Error::SetStringFmt(error, "Konami Twinkle backup RAM '{}' is not {} bytes.", s_xram_path, XRAM_SIZE);
    return false;
  }

  std::memcpy(s_xram.data(), persisted->data(), s_xram.size());
  return true;
}

void Reset()
{
  // The update and periodic times belong to the epoch before the reset. Left alone, the first access afterwards
  // would see a time far in the future and work off billions of seconds. The seconds the clock counted on its own
  // since the last access are taken from the host's clock, as at power-on.
  if (IsClockRunning())
    SetTimeFromHost();
  s_last_update_ticks = GetTicks();
  s_last_periodic_ticks = s_last_update_ticks;
}

void Shutdown()
{
  if (s_xram_dirty)
  {
    if (SaveFile(s_xram_path, s_xram.data(), s_xram.size()))
    {
      s_xram_dirty = false;
      s_xram_file.RecordDiskContents(s_xram);
    }
    else
      ERROR_LOG("[TWINKLE] failed to save backup RAM to '{}'", s_xram_path);
  }

  if (s_state_dirty)
  {
    BuildStateImage();
    if (SaveFile(s_state_path, s_state_image.data(), s_state_image.size()))
    {
      s_state_dirty = false;
      s_state_file.RecordDiskContents(s_state_image);
    }
    else
      ERROR_LOG("[TWINKLE] failed to save RTC state to '{}'", s_state_path);
  }
}

u32 ReadClock(u32 address)
{
  if ((address & 1) == 0)
    return s_register_index;

  CatchUp();
  switch (s_register_index)
  {
    case REG_A:
      return (s_registers[REG_A] & ~A_UIP) | (IsUpdateInProgress() ? A_UIP : 0);

    case REG_C:
    {
      // Reading C acknowledges every flag in it.
      const u8 value = s_registers[REG_C];
      s_registers[REG_C] = 0;
      s_last_periodic_ticks = GetTicks();
      return value;
    }

    default:
      return s_registers[s_register_index];
  }
}

void WriteClock(u32 address, u32 value)
{
  if ((address & 1) == 0)
  {
    s_register_index = value & (REGISTER_COUNT - 1);
    return;
  }

  CatchUp();
  const u8 data = static_cast<u8>(value);
  switch (s_register_index)
  {
    case REG_SECOND:
      // Bit 7 of the seconds register is read-only.
      s_registers[REG_SECOND] = data & 0x7F;
      break;

    case REG_A:
    {
      // UIP is read-only. Starting the divider begins a new second.
      const bool was_running = IsClockRunning();
      s_registers[REG_A] = data & ~A_UIP;
      if (!was_running && IsClockRunning())
        s_last_update_ticks = GetTicks();
      s_state_dirty = true;
      break;
    }

    case REG_B:
    {
      // Setting SET stops the updates and with them the update-ended interrupt; clearing it starts a new second.
      const bool was_running = IsClockRunning();
      s_registers[REG_B] = (data & B_SET) ? static_cast<u8>(data & ~B_UIE) : data;
      if (!was_running && IsClockRunning())
        s_last_update_ticks = GetTicks();
      UpdateInterruptFlag();
      s_state_dirty = true;
      break;
    }

    case REG_C:
    case REG_D:
      // Status registers are read-only.
      break;

    default:
      s_registers[s_register_index] = data;
      if (s_register_index >= REG_USER_RAM || s_register_index == REG_ALARM_SECOND ||
          s_register_index == REG_ALARM_MINUTE || s_register_index == REG_ALARM_HOUR)
      {
        s_state_dirty = true;
      }
      break;
  }
}

u32 ReadXRAM(u32 address)
{
  if (address & XRAM_PAGE_REGISTER)
    return s_xram_page;

  return s_xram[(s_xram_page * XRAM_PAGE_SIZE) + (address % XRAM_PAGE_SIZE)];
}

void WriteXRAM(u32 address, u32 value)
{
  if (address & XRAM_PAGE_REGISTER)
  {
    s_xram_page = value & ((XRAM_SIZE / XRAM_PAGE_SIZE) - 1);
    return;
  }

  s_xram[(s_xram_page * XRAM_PAGE_SIZE) + (address % XRAM_PAGE_SIZE)] = static_cast<u8>(value);
  s_xram_dirty = true;
}

void GetNVRAMComponents(std::vector<Arcade::SaveState::NVRAMComponent>* components)
{
  BuildStateImage();
  components->push_back({"xram", s_xram, &s_xram_file});
  components->push_back({"rtc", s_state_image, &s_state_file});
}

bool DoState(StateWrapper& sw)
{
  sw.DoArray(s_registers.data(), s_registers.size());
  sw.Do(&s_register_index);
  sw.Do(&s_last_update_ticks);
  sw.Do(&s_last_periodic_ticks);
  sw.Do(&s_xram_page);
  if (sw.IsReading() &&
      (s_register_index >= REGISTER_COUNT || s_xram_page >= (XRAM_SIZE / XRAM_PAGE_SIZE)))
  {
    return false;
  }
  return !sw.HasError();
}

} // namespace KonamiTwinkleRTC
