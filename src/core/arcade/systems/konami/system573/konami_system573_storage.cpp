// SPDX-FileCopyrightText: 2019-2024 Connor McLaughlin <stenzek@gmail.com>
// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only
//
// FormatMemoryCardImage() is adapted from MemoryCardImage::Format() of DuckStation's src/core/memory_card_image.cpp
// at commit 25bc8a64803df7e702db66e0f11d7b7d0fdc99f2, used under GPL-3.0.

#include "core/arcade/systems/konami/system573/konami_system573_storage.h"

#include "util/state_wrapper.h"

#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"
#include "common/path.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <string>

Log_SetChannel(KonamiSystem573Storage);

namespace KonamiSystem573 {
namespace {

constexpr u32 FLASH_UNLOCK_ADDRESS_1 = 0x555;
constexpr u32 FLASH_UNLOCK_ADDRESS_2 = 0x2aa;
constexpr u32 FLASH_COMMAND_ADDRESS_MASK = 0x7ff;
constexpr u32 FLASH_SECTOR_SIZE = 0x10000;
constexpr u8 FLASH_MANUFACTURER_FUJITSU = 0x04;
constexpr u8 FLASH_DEVICE_29F016A = 0xad;

constexpr u8 M48T58_CONTROL_WRITE = 0x80;
constexpr u8 M48T58_CONTROL_READ = 0x40;
constexpr u8 M48T58_SECONDS_STOP = 0x80;

// Days since 1970-01-01 for a proleptic Gregorian date, and the inverse (after H. Hinnant's public domain
// date algorithms).
constexpr s64 DaysFromCivil(s64 year, u32 month, u32 day)
{
  year -= (month <= 2);
  const s64 era = (year >= 0 ? year : year - 399) / 400;
  const u32 year_of_era = static_cast<u32>(year - era * 400);
  const u32 day_of_year = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
  const u32 day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return era * 146097 + static_cast<s64>(day_of_era) - 719468;
}

void CivilFromDays(s64 days, s64* year, u32* month, u32* day)
{
  days += 719468;
  const s64 era = (days >= 0 ? days : days - 146096) / 146097;
  const u32 day_of_era = static_cast<u32>(days - era * 146097);
  const u32 year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
  const u32 day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
  const u32 month_index = (5 * day_of_year + 2) / 153;
  *day = day_of_year - (153 * month_index + 2) / 5 + 1;
  *month = month_index < 10 ? month_index + 3 : month_index - 9;
  *year = static_cast<s64>(year_of_era) + era * 400 + (*month <= 2);
}

constexpr u8 ToBCD(u32 value)
{
  return static_cast<u8>(((value / 10) << 4) | (value % 10));
}

// Returns false for values that are not valid BCD digits.
bool FromBCD(u8 value, u32* result)
{
  if ((value & 0x0f) > 9 || (value >> 4) > 9)
    return false;

  *result = (value >> 4) * 10 + (value & 0x0f);
  return true;
}

s64 GetHostUTCSeconds()
{
  return static_cast<s64>(std::time(nullptr));
}

// The host's local date and time expressed as seconds since an epoch that ignores the time zone, since the
// arcade clock is a plain calendar clock.
s64 GetHostCalendarSeconds()
{
  const std::time_t now = std::time(nullptr);
  std::tm local = {};
#ifdef _MSC_VER
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif

  return DaysFromCivil(local.tm_year + 1900, static_cast<u32>(local.tm_mon + 1), static_cast<u32>(local.tm_mday)) *
           86400 +
         local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec;
}

// The two-digit year register covers 1970-2069.
constexpr s64 YearFromRegister(u32 value)
{
  return (value < 70) ? 2000 + value : 1900 + value;
}

} // namespace

bool LoadPersistentImage(std::string_view path, size_t size, std::span<const u8> seed, std::vector<u8>* data,
                         Error* error)
{
  const bool existed = FileSystem::FileExists(std::string(path).c_str());
  if (!ReadPersistentImage(path, size, seed, data, error))
    return false;

  return existed || SavePersistentImage(path, *data, error);
}

bool ReadPersistentImage(std::string_view path, size_t size, std::span<const u8> seed, std::vector<u8>* data,
                         Error* error)
{
  const std::string path_string(path);
  if (FileSystem::FileExists(path_string.c_str()))
  {
    std::optional<DynamicHeapArray<u8>> contents = FileSystem::ReadBinaryFile(path_string.c_str(), error);
    if (!contents.has_value())
      return false;

    if (contents->size() != size)
    {
      Error::SetStringFmt(error, "System 573 persistent image '{}' has size {}; expected {} bytes.", path_string,
                          contents->size(), size);
      return false;
    }

    data->assign(contents->begin(), contents->end());
    return true;
  }

  if (!seed.empty() && seed.size() != size)
  {
    Error::SetStringFmt(error, "System 573 seed image for '{}' has size {}; expected {} bytes.", path_string,
                        seed.size(), size);
    return false;
  }

  data->assign(size, UINT8_C(0xff));
  if (!seed.empty())
    std::copy(seed.begin(), seed.end(), data->begin());

  return true;
}

bool SavePersistentImage(std::string_view path, std::span<const u8> data, Error* error)
{
  const std::string path_string(path);
  const std::string directory(Path::GetDirectory(path_string));
  if (!directory.empty() && !FileSystem::CreateDirectory(directory.c_str(), true, error))
    return false;

  return FileSystem::WriteAtomicRenamedFile(path_string, data.data(), data.size(), error);
}

void FormatMemoryCardImage(std::span<u8> image)
{
  static constexpr u32 FRAME_SIZE = 128;
  const auto frame = [image](u32 index) { return image.subspan(index * FRAME_SIZE, FRAME_SIZE); };
  const auto set_checksum = [](std::span<u8> f) {
    u8 checksum = 0;
    for (u32 i = 0; i < FRAME_SIZE - 1; i++)
      checksum ^= f[i];
    f[FRAME_SIZE - 1] = checksum;
  };

  // The save blocks stay erased. Block 0 holds the header, the 15 free directory entries (free state 0xA0, no next
  // block), the 20 empty broken-sector entries, zeroed spare frames and the write-test frame, a copy of the header.
  std::fill(image.begin(), image.end(), UINT8_C(0xff));
  std::fill_n(image.begin(), 63 * FRAME_SIZE, UINT8_C(0));
  frame(0)[0] = 'M';
  frame(0)[1] = 'C';
  set_checksum(frame(0));
  for (u32 index = 1; index < 16; index++)
  {
    frame(index)[0] = 0xa0;
    frame(index)[8] = 0xff;
    frame(index)[9] = 0xff;
    set_checksum(frame(index));
  }
  for (u32 index = 16; index < 36; index++)
  {
    std::fill_n(frame(index).begin(), 4, UINT8_C(0xff));
    frame(index)[8] = 0xff;
    frame(index)[9] = 0xff;
    set_checksum(frame(index));
  }
  std::copy_n(frame(0).begin(), FRAME_SIZE, frame(63).begin());
}

void FlashMemory::Assign(std::vector<u8> contents)
{
  m_data = std::move(contents);
  m_states.assign(static_cast<size_t>(GetBankCount()) * 2, State::ReadArray);
  m_dirty = false;
}

void FlashMemory::Replace(std::vector<u8> contents)
{
  Assign(std::move(contents));
  m_dirty = true;
}

void FlashMemory::Reset()
{
  std::fill(m_states.begin(), m_states.end(), State::ReadArray);
}

u8 FlashMemory::ReadChip(u32 bank, u32 lane, u32 address) const
{
  if (m_states[bank * 2 + lane] == State::Autoselect)
  {
    switch (address & 3)
    {
      case 0:
        return FLASH_MANUFACTURER_FUJITSU;
      case 1:
        return FLASH_DEVICE_29F016A;
      default:
        return 0; // sector not protected
    }
  }

  return m_data[static_cast<size_t>(bank) * BANK_SIZE + static_cast<size_t>(address) * 2 + lane];
}

void FlashMemory::EraseRange(u32 bank, u32 lane, u32 first_address, u32 byte_count)
{
  const size_t base = static_cast<size_t>(bank) * BANK_SIZE + lane;
  for (u32 i = 0; i < byte_count; i++)
    m_data[base + (static_cast<size_t>(first_address) + i) * 2] = 0xff;

  m_dirty = true;
}

void FlashMemory::WriteChip(u32 bank, u32 lane, u32 address, u8 value)
{
  State& state = m_states[bank * 2 + lane];
  const u32 command_address = address & FLASH_COMMAND_ADDRESS_MASK;

  if (state == State::Program)
  {
    // Programming can only clear bits; only an erase sets them again.
    u8& cell = m_data[static_cast<size_t>(bank) * BANK_SIZE + static_cast<size_t>(address) * 2 + lane];
    const u8 programmed = cell & value;
    if (programmed != cell)
    {
      cell = programmed;
      m_dirty = true;
    }
    state = State::ReadArray;
    return;
  }

  if (value == 0xf0)
  {
    state = State::ReadArray;
    return;
  }

  switch (state)
  {
    case State::ReadArray:
    case State::Autoselect:
      state = (command_address == FLASH_UNLOCK_ADDRESS_1 && value == 0xaa) ? State::Unlock1 : state;
      break;

    case State::Unlock1:
      state = (command_address == FLASH_UNLOCK_ADDRESS_2 && value == 0x55) ? State::Unlock2 : State::ReadArray;
      break;

    case State::Unlock2:
      state = State::ReadArray;
      if (command_address == FLASH_UNLOCK_ADDRESS_1)
      {
        if (value == 0x90)
          state = State::Autoselect;
        else if (value == 0xa0)
          state = State::Program;
        else if (value == 0x80)
          state = State::EraseSetup;
      }
      break;

    case State::EraseSetup:
      state = (command_address == FLASH_UNLOCK_ADDRESS_1 && value == 0xaa) ? State::EraseUnlock1 : State::ReadArray;
      break;

    case State::EraseUnlock1:
      state =
        (command_address == FLASH_UNLOCK_ADDRESS_2 && value == 0x55) ? State::EraseUnlock2 : State::ReadArray;
      break;

    case State::EraseUnlock2:
      if (command_address == FLASH_UNLOCK_ADDRESS_1 && value == 0x10)
        EraseRange(bank, lane, 0, CHIP_SIZE);
      else if (value == 0x30)
        EraseRange(bank, lane, address & ~(FLASH_SECTOR_SIZE - 1), FLASH_SECTOR_SIZE);
      state = State::ReadArray;
      break;

    default:
      break;
  }
}

u32 FlashMemory::Read(u32 bank, u32 offset, u32 width) const
{
  if (bank >= GetBankCount() || offset >= BANK_SIZE || width > (BANK_SIZE - offset))
    return UINT32_C(0xffffffff);

  if (width == 1)
    return ReadChip(bank, offset & 1, offset >> 1);

  u32 value = 0;
  for (u32 i = 0; i < width; i += 2)
  {
    const u32 address = (offset + i) >> 1;
    value |= static_cast<u32>(ReadChip(bank, 0, address) | (ReadChip(bank, 1, address) << 8)) << (i * 8);
  }
  return value;
}

void FlashMemory::Write(u32 bank, u32 offset, u32 width, u32 value)
{
  if (bank >= GetBankCount() || offset >= BANK_SIZE || width > (BANK_SIZE - offset))
    return;

  if (width == 1)
  {
    WriteChip(bank, offset & 1, offset >> 1, static_cast<u8>(value));
    return;
  }

  for (u32 i = 0; i < width; i += 2)
  {
    const u32 address = (offset + i) >> 1;
    const u32 half = value >> (i * 8);
    WriteChip(bank, 0, address, static_cast<u8>(half));
    WriteChip(bank, 1, address, static_cast<u8>(half >> 8));
  }
}

s64 M48T58::GetClockSeconds() const
{
  return m_stopped ? m_frozen_seconds : GetHostCalendarSeconds() + m_offset;
}

void M48T58::StoreClockRegisters(std::span<u8, REG_COUNT> registers, s64 seconds) const
{
  const s64 days = (seconds >= 0 ? seconds : seconds - 86399) / 86400;
  const u32 second_of_day = static_cast<u32>(seconds - days * 86400);
  s64 year;
  u32 month;
  u32 day;
  CivilFromDays(days, &year, &month, &day);

  // 1970-01-01 was a Thursday; the day register counts Sunday as 1.
  const u32 weekday = static_cast<u32>(((days % 7) + 7 + 4) % 7) + 1;

  registers[1] = static_cast<u8>(ToBCD(second_of_day % 60) | (m_stopped ? M48T58_SECONDS_STOP : 0));
  registers[2] = ToBCD((second_of_day / 60) % 60);
  registers[3] = ToBCD(second_of_day / 3600);
  registers[4] = static_cast<u8>(weekday);
  registers[5] = ToBCD(day);
  registers[6] = ToBCD(month);
  registers[7] = ToBCD(static_cast<u32>(((year % 100) + 100) % 100));
}

void M48T58::LoadClockRegisters(std::span<const u8, REG_COUNT> registers, s64 elapsed_seconds)
{
  u32 second, minute, hour, day, month, year;
  const bool valid = FromBCD(registers[1] & 0x7f, &second) && FromBCD(registers[2] & 0x7f, &minute) &&
                     FromBCD(registers[3] & 0x3f, &hour) && FromBCD(registers[5] & 0x3f, &day) &&
                     FromBCD(registers[6] & 0x1f, &month) && FromBCD(registers[7], &year) && second < 60 &&
                     minute < 60 && hour < 24 && day >= 1 && day <= 31 && month >= 1 && month <= 12;
  if (!valid)
  {
    // Never initialised (or corrupt): start from the host clock.
    m_stopped = false;
    m_offset = 0;
    return;
  }

  const s64 seconds = DaysFromCivil(YearFromRegister(year), month, day) * 86400 + hour * 3600 + minute * 60 + second;
  if ((registers[1] & M48T58_SECONDS_STOP) != 0)
  {
    m_stopped = true;
    m_frozen_seconds = seconds;
    return;
  }

  m_stopped = false;
  m_offset = seconds + elapsed_seconds - GetHostCalendarSeconds();
}

bool M48T58::Initialize(std::span<const u8> persistent, std::span<const u8> seed)
{
  m_data.fill(UINT8_C(0xff));
  m_latched.fill(0);
  m_stopped = false;
  m_offset = 0;
  m_dirty = false;

  if (!persistent.empty())
  {
    if (persistent.size() != PERSISTENT_SIZE)
      return false;

    std::copy_n(persistent.begin(), DATA_SIZE, m_data.begin());

    u64 saved_at = 0;
    std::memcpy(&saved_at, persistent.data() + DATA_SIZE, sizeof(saved_at));
    // A corrupt or future save time counts as no time away; it is compared unsigned so it cannot overflow.
    const u64 now = static_cast<u64>(std::max<s64>(0, GetHostUTCSeconds()));
    const s64 elapsed = (saved_at < now) ? static_cast<s64>(now - saved_at) : 0;
    LoadClockRegisters(std::span<const u8, REG_COUNT>(m_data.data() + REG_CONTROL, REG_COUNT), elapsed);
  }
  else if (seed.size() == DATA_SIZE)
  {
    std::copy_n(seed.begin(), NVRAM_SIZE, m_data.begin());
  }

  // The latches are only ever held for the duration of a software access.
  m_data[REG_CONTROL] = static_cast<u8>(m_data[REG_CONTROL] & ~(M48T58_CONTROL_WRITE | M48T58_CONTROL_READ));
  return true;
}

std::vector<u8> M48T58::Serialize() const
{
  std::vector<u8> image(PERSISTENT_SIZE);
  std::copy(m_data.begin(), m_data.end(), image.begin());

  std::array<u8, REG_COUNT> registers{};
  StoreClockRegisters(registers, GetClockSeconds());
  std::copy(registers.begin() + 1, registers.end(), image.begin() + REG_CONTROL + 1);

  const u64 saved_at = static_cast<u64>(GetHostUTCSeconds());
  std::memcpy(image.data() + DATA_SIZE, &saved_at, sizeof(saved_at));
  return image;
}

void M48T58::Reset()
{
  m_data[REG_CONTROL] = static_cast<u8>(m_data[REG_CONTROL] & ~(M48T58_CONTROL_WRITE | M48T58_CONTROL_READ));
}

u8 M48T58::Read(u32 address) const
{
  address &= (DATA_SIZE - 1);
  if (address < REG_CONTROL)
    return m_data[address];

  const u32 index = address - REG_CONTROL;
  if (index == 0)
    return m_data[REG_CONTROL];

  if ((m_data[REG_CONTROL] & (M48T58_CONTROL_WRITE | M48T58_CONTROL_READ)) != 0)
    return m_latched[index];

  std::array<u8, REG_COUNT> registers{};
  StoreClockRegisters(registers, GetClockSeconds());
  return registers[index];
}

void M48T58::CommitWrite()
{
  LoadClockRegisters(m_latched, 0);
  m_dirty = true;
}

void M48T58::Write(u32 address, u8 value)
{
  address &= (DATA_SIZE - 1);
  if (address < REG_CONTROL)
  {
    if (m_data[address] != value)
    {
      m_data[address] = value;
      m_dirty = true;
    }
    return;
  }

  const u32 index = address - REG_CONTROL;
  if (index == 0)
  {
    const u8 old_control = m_data[REG_CONTROL];
    const bool snapshot = ((value & M48T58_CONTROL_WRITE) != 0 && (old_control & M48T58_CONTROL_WRITE) == 0) ||
                          ((value & M48T58_CONTROL_READ) != 0 && (old_control & M48T58_CONTROL_READ) == 0);
    if (snapshot)
    {
      StoreClockRegisters(m_latched, GetClockSeconds());
    }
    if ((old_control & M48T58_CONTROL_WRITE) != 0 && (value & M48T58_CONTROL_WRITE) == 0)
      CommitWrite();

    // The latches are released when the image is loaded, so taking or releasing one leaves nothing to save. Games
    // take the read latch every time they look at the clock.
    if (((old_control ^ value) & ~(M48T58_CONTROL_WRITE | M48T58_CONTROL_READ)) != 0)
      m_dirty = true;

    m_data[REG_CONTROL] = value;
    return;
  }

  // Clock registers accept writes only while the write latch is held.
  if ((m_data[REG_CONTROL] & M48T58_CONTROL_WRITE) == 0)
    return;

  static constexpr std::array<u8, REG_COUNT> WRITE_MASKS = {0xff, 0xff, 0x7f, 0x3f, 0x87, 0x3f, 0x1f, 0xff};
  m_latched[index] = value & WRITE_MASKS[index];
}

bool FlashMemory::IsIdle() const
{
  return std::all_of(m_states.begin(), m_states.end(), [](State state) { return state == State::ReadArray; });
}

bool FlashMemory::DoState(StateWrapper& sw)
{
  u32 count = static_cast<u32>(m_states.size());
  sw.Do(&count);
  if (sw.HasError() || count != m_states.size())
    return false;

  for (State& state : m_states)
  {
    u8 value = static_cast<u8>(state);
    sw.Do(&value);
    if (sw.IsReading())
    {
      if (value > static_cast<u8>(State::EraseUnlock2))
        return false;
      state = static_cast<State>(value);
    }
  }
  return !sw.HasError();
}

bool M48T58::DoState(StateWrapper& sw)
{
  sw.Do(&m_data[REG_CONTROL]);
  sw.DoArray(m_latched.data(), m_latched.size());
  return !sw.HasError();
}

} // namespace KonamiSystem573
