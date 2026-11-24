// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only
//
// Gain and release approximations follow MAME's BSD-3-Clause RF5C400 device, copyright-holder Ville Linde.
// See THIRD-PARTY-LICENSES.txt.

#include "core/arcade/devices/audio/rf5c400.h"

#include "util/state_wrapper.h"

#include <cmath>
#include <utility>

namespace RF5C400 {
namespace {

constexpr u32 GLOBAL_REGISTER_COUNT = 0x400;
constexpr u32 REG_CHANNEL_CONTROL = 0x01;
constexpr u32 REG_EXTERNAL_ADDRESS_LOW = 0x11;
constexpr u32 REG_EXTERNAL_ADDRESS_HIGH = 0x12;
constexpr u32 REG_EXTERNAL_DATA = 0x13;
constexpr u32 REG_EXTERNAL_COMMAND = 0x14;
constexpr u16 EXTERNAL_COMMAND_WRITE = 3;
constexpr u16 EXTERNAL_COMMAND_READ = 4;

constexpr u32 CHANNEL_CONTROL_KEY_ON = 0x60;
constexpr u32 CHANNEL_CONTROL_RELEASE = 0x40;

// Each voice has a block of 0x20 registers after the global ones.
constexpr u32 VOICE_REGISTER_BITS = 5;
constexpr u32 VOICE_START_HIGH = 0;
constexpr u32 VOICE_START_LOW = 1;
constexpr u32 VOICE_FREQUENCY = 2;
constexpr u32 VOICE_END_LOW = 3;
constexpr u32 VOICE_END_HIGH_LOOP_HIGH = 4;
constexpr u32 VOICE_LOOP_LOW = 5;
constexpr u32 VOICE_PAN = 6;
constexpr u32 VOICE_VOLUME = 8;

constexpr u32 FULL_LEVEL = 0x10000;

// The envelope registers are not decoded. Every voice 2nd Style programs has the fastest attack, no decay and the
// same release rate, so a voice starts at full level and a key-off ramps it down. The length is the one MAME's
// approximation gives for that release value.
constexpr u32 RELEASE_SAMPLES = 6174;
constexpr u32 RELEASE_STEP = FULL_LEVEL / RELEASE_SAMPLES;

constexpr u32 PAN_MUTE = 0x47;

} // namespace

void Chip::Initialize(ReadCallback read_word, WriteCallback write_word)
{
  m_read_word = std::move(read_word);
  m_write_word = std::move(write_word);

  // Volume attenuates by 4.5 dB per 16 steps. Pan goes from full level at 0 to silent at 0x47 on a square root curve.
  for (u32 i = 0; i < m_volume_gain.size(); i++)
    m_volume_gain[i] = static_cast<u16>(255.0 * std::pow(10.0, -(4.5 / 16.0) / 20.0 * static_cast<double>(i)));
  for (u32 i = 0; i < PAN_MUTE; i++)
    m_pan_gain[i] = static_cast<u32>(std::sqrt(static_cast<double>(PAN_MUTE - i) / PAN_MUTE) * FULL_LEVEL);

  Reset();
}

void Chip::Reset()
{
  m_global_registers.fill(0);
  m_voices.fill(Voice());
  m_external_address = 0;
  m_external_data = 0;
}

u16 Chip::ReadRegister(u32 reg)
{
  if (reg >= GLOBAL_REGISTER_COUNT)
  {
    const Voice& voice = m_voices[(reg >> VOICE_REGISTER_BITS) % NUM_VOICES];
    return voice.registers[reg % voice.registers.size()];
  }

  return (reg == REG_EXTERNAL_DATA) ? m_external_data : m_global_registers[reg];
}

void Chip::WriteRegister(u32 reg, u16 value)
{
  if (reg >= GLOBAL_REGISTER_COUNT)
  {
    Voice& voice = m_voices[(reg >> VOICE_REGISTER_BITS) % NUM_VOICES];
    WriteVoiceRegister(voice, reg % voice.registers.size(), value);
    return;
  }

  m_global_registers[reg] = value;
  switch (reg)
  {
    case REG_CHANNEL_CONTROL:
      WriteChannelControl(value);
      break;

    case REG_EXTERNAL_ADDRESS_LOW:
      m_external_address = (m_external_address & 0xFF0000) | value;
      break;

    case REG_EXTERNAL_ADDRESS_HIGH:
      m_external_address = (m_external_address & 0x00FFFF) | ((value & 0xFFu) << 16);
      break;

    case REG_EXTERNAL_DATA:
      m_external_data = value;
      break;

    case REG_EXTERNAL_COMMAND:
      WriteExternalMemoryCommand(value);
      break;

    default:
      break;
  }
}

void Chip::WriteChannelControl(u16 value)
{
  Voice& voice = m_voices[value % NUM_VOICES];
  switch (value & 0x60)
  {
    case CHANNEL_CONTROL_KEY_ON:
      voice.position = static_cast<u64>(((voice.registers[VOICE_START_HIGH] & 0xFF00u) << 8) |
                                        voice.registers[VOICE_START_LOW])
                       << 16;
      voice.phase = Phase::Playing;
      voice.level = FULL_LEVEL;
      break;

    case CHANNEL_CONTROL_RELEASE:
      if (voice.phase != Phase::Off)
        voice.phase = Phase::Release;
      break;

    default:
      voice.phase = Phase::Off;
      voice.level = 0;
      break;
  }
}

void Chip::WriteVoiceRegister(Voice& voice, u32 reg, u16 value)
{
  voice.registers[reg] = value;

  // The frequency is a 13-bit mantissa shifted left by the top three bits. A step of 0x10000 plays one sample word
  // per output sample. It is applied on every write so a playing voice can change pitch.
  if (reg == VOICE_FREQUENCY)
    voice.step = (static_cast<u64>(value & 0x1FFF) << (value >> 13)) * 4;
}

void Chip::WriteExternalMemoryCommand(u16 command)
{
  if (command == EXTERNAL_COMMAND_WRITE)
    m_write_word(m_external_address, m_external_data);
  else if (command == EXTERNAL_COMMAND_READ)
    m_external_data = m_read_word(m_external_address);
}

void Chip::GenerateFrame(s32* left, s32* right)
{
  *left = 0;
  *right = 0;

  for (Voice& voice : m_voices)
  {
    if (voice.phase == Phase::Off)
      continue;

    const u32 start = ((voice.registers[VOICE_START_HIGH] & 0xFF00u) << 8) | voice.registers[VOICE_START_LOW];
    const u32 end = ((voice.registers[VOICE_END_HIGH_LOOP_HIGH] & 0xFFu) << 16) | voice.registers[VOICE_END_LOW];
    const u32 loop = ((voice.registers[VOICE_END_HIGH_LOOP_HIGH] & 0xFF00u) << 8) | voice.registers[VOICE_LOOP_LOW];

    // Samples are 16-bit sign and magnitude.
    const u16 raw = m_read_word(static_cast<u32>(voice.position >> 16));
    s32 sample = raw & 0x7FFF;
    if (raw & 0x8000)
      sample = -sample;

    const u16 volume = voice.registers[VOICE_VOLUME];
    const u16 pan = voice.registers[VOICE_PAN];
    sample = (sample * m_volume_gain[volume & 0xFF]) >> 9;
    sample = static_cast<s32>((static_cast<s64>(sample) * voice.level) >> 16);
    *left += static_cast<s32>((static_cast<s64>(sample) * m_pan_gain[pan & 0xFF]) >> 16);
    *right += static_cast<s32>((static_cast<s64>(sample) * m_pan_gain[pan >> 8]) >> 16);

    // Past the end address the position moves back by the loop offset. 2nd Style's samples all end in a few words of
    // silence with a loop offset of 7, so a voice plays until the firmware releases it.
    voice.position += voice.step;
    if ((voice.position >> 16) > end)
    {
      voice.position -= static_cast<u64>(loop) << 16;
      voice.position &= 0xFFFFFF0000ULL;
      if (voice.position < (static_cast<u64>(start) << 16))
        voice.position = static_cast<u64>(start) << 16;
    }

    if (voice.phase == Phase::Release)
    {
      voice.level = (voice.level > RELEASE_STEP) ? (voice.level - RELEASE_STEP) : 0;
      if (voice.level == 0)
        voice.phase = Phase::Off;
    }
  }
}

bool Chip::DoState(StateWrapper& sw)
{
  sw.DoArray(m_global_registers.data(), m_global_registers.size());
  for (Voice& voice : m_voices)
  {
    sw.DoArray(voice.registers.data(), voice.registers.size());
    sw.Do(&voice.position);
    sw.Do(&voice.step);
    u8 phase = static_cast<u8>(voice.phase);
    sw.Do(&phase);
    sw.Do(&voice.level);
    if (sw.IsReading())
    {
      // The envelope starts at full level and only falls from there.
      if (phase > static_cast<u8>(Phase::Release) || voice.level > FULL_LEVEL)
        return false;
      voice.phase = static_cast<Phase>(phase);
    }
  }
  sw.Do(&m_external_address);
  sw.Do(&m_external_data);
  return !sw.HasError();
}

} // namespace RF5C400
