// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/audio/m65851.h"

#include "util/state_wrapper.h"

#include "common/log.h"

#include <algorithm>
#include <cmath>
#include <numbers>

Log_SetChannel(M65851);

namespace M65851 {
namespace {

constexpr u16 SERIAL_LATCH = 0x0001;
constexpr u16 SERIAL_CLOCK = 0x0002;
constexpr u16 SERIAL_DATA = 0x0004;
constexpr u32 WORD_BITS = 16;

// Groups, from the block select bits D0 and D1.
constexpr u32 GROUP_DELAY = 0;
constexpr u32 GROUP_KEY = 1;
constexpr u32 GROUP_EQUALIZER = 2;
constexpr u32 GROUP_MIXING = 3;

// The datasheet numbers a word's bits D0 to D15 in the order they are sent, so D0 is the most significant bit here.
constexpr u32 Bit(u16 word, u32 d)
{
  return (word >> (15 - d)) & 1;
}

// Bits D[first] to D[last], D[first] most significant.
constexpr u32 Bits(u16 word, u32 first, u32 last)
{
  u32 value = 0;
  for (u32 d = first; d <= last; d++)
    value = (value << 1) | Bit(word, d);
  return value;
}

// Three-bit volume codes. The lowest code is the mute level.
constexpr std::array<float, 8> DELAY_VOLUME_DB = {-1000.0f, -12.0f, -9.0f, -6.0f, -3.0f, 0.0f, 3.0f, 6.0f};
constexpr std::array<float, 8> FEEDBACK_VOLUME_DB = {-1000.0f, -10.0f, -8.0f, -6.0f, -5.0f, -4.0f, -3.0f, -2.0f};
constexpr std::array<float, 8> KEY_VOLUME_DB = {-1000.0f, -10.0f, -6.0f, -4.0f, -2.0f, 0.0f, 2.0f, 4.0f};

// Echo delay in ms from D3 D4, and surround delay from D5 D6 D7. The surround codes the datasheet leaves out are
// treated as the shortest delay.
constexpr std::array<u32, 4> ECHO_DELAY_MS = {100, 150, 130, 200};
constexpr std::array<u32, 8> SURROUND_DELAY_MS = {10, 30, 15, 10, 10, 50, 20, 10};

// The delay block's input and output filters cut off at 3 kHz for echo and 7 kHz for surround.
constexpr float ECHO_FILTER_HZ = 3000.0f;
constexpr float SURROUND_FILTER_HZ = 7000.0f;

// The bass control is a resonance at fo = 1 / (2 pi sqrt(C1 C2 R1 R2)) with the datasheet's application parts
// (0.022 uF, 0.47 uF, 1.8 k, 136 k), about 100 Hz, and Q = sqrt(C1 R2 / (C2 R1)). The treble control is a shelving
// filter whose corner depends on an external capacitor and an internal resistor the datasheet does not give, so its
// corner is an estimate.
constexpr float BASS_HZ = 100.0f;
constexpr float BASS_Q = 1.88f;
constexpr float TREBLE_HZ = 3000.0f;

float DecibelsToGain(float db)
{
  return (db <= -1000.0f) ? 0.0f : std::pow(10.0f, db / 20.0f);
}

// Sign and magnitude: D[sign] set means up, the magnitude follows.
s32 SignMagnitude(u32 value, u32 magnitude_bits)
{
  const s32 magnitude = static_cast<s32>(value & ((1u << magnitude_bits) - 1));
  return (value >> magnitude_bits) ? magnitude : -magnitude;
}

float OnePoleCoefficient(float cutoff_hz)
{
  return 1.0f - std::exp(-2.0f * std::numbers::pi_v<float> * cutoff_hz / static_cast<float>(Chip::SAMPLE_RATE));
}

// A path switched in or out moves by this much of its full level per sample, so it takes 5 ms.
constexpr float RAMP_STEP = 1.0f / 220.0f;

// The equalizer curve moves by this many dB per sample toward a new setting, so a 4 dB change takes 2 ms.
constexpr float EQUALIZER_GLIDE_DB = 0.05f;

// Moves value linearly toward target, landing on it exactly.
float Ramp(float value, float target)
{
  return (value < target) ? std::min(value + RAMP_STEP, target) : std::max(value - RAMP_STEP, target);
}

} // namespace

float Chip::Biquad::Run(float input)
{
  const float output = b0 * input + z1;
  z1 = b1 * input - a1 * output + z2;
  z2 = b2 * input - a2 * output;
  return output;
}

float Chip::PitchShifter::Run(float input, float rate)
{
  constexpr float WINDOW = 2048.0f;
  constexpr u32 MASK = BUFFER_SIZE - 1;

  buffer[write] = input;

  const auto tap = [this](float tap_delay) {
    const float position = static_cast<float>(write) - tap_delay;
    const float floor_position = std::floor(position);
    const u32 index = static_cast<u32>(static_cast<s32>(floor_position)) & MASK;
    const float fraction = position - floor_position;
    const float a = buffer[index];
    const float b = buffer[(index + 1) & MASK];
    const float sample = a + (b - a) * fraction;
    const float gain = 1.0f - std::abs(2.0f * tap_delay / WINDOW - 1.0f);
    return sample * gain;
  };

  float second = delay + WINDOW / 2.0f;
  if (second >= WINDOW)
    second -= WINDOW;
  const float output = tap(delay) + tap(second);

  // Reading at the pitch rate makes the delay change by 1 - rate per sample.
  delay += 1.0f - rate;
  if (delay < 0.0f)
    delay += WINDOW;
  else if (delay >= WINDOW)
    delay -= WINDOW;

  write = (write + 1) & MASK;
  return output;
}

void Chip::Reset()
{
  m_groups.fill(0);
  m_shift = 0;
  m_shifted_bits = 0;
  m_clock = true;
  m_latch = false;
  UpdateSettings();
  ClearAudio();
  SnapRamps();
}

void Chip::WriteControl(u16 value)
{
  const bool clock = (value & SERIAL_CLOCK) != 0;
  const bool latch = (value & SERIAL_LATCH) != 0;

  if (m_clock && !clock)
  {
    m_shift = static_cast<u16>((m_shift << 1) | ((value & SERIAL_DATA) ? 1 : 0));
    m_shifted_bits++;
  }

  if (!m_latch && latch)
  {
    if (m_shifted_bits >= WORD_BITS)
    {
      const u32 group = m_shift >> 14;
      m_groups[group] = m_shift;
      DEV_LOG("[M65851] group {} = 0x{:04X}", group, m_shift);
      UpdateSettings();
    }

    m_shifted_bits = 0;
  }

  m_clock = clock;
  m_latch = latch;
}

void Chip::UpdateSettings()
{
  const u16 delay = m_groups[GROUP_DELAY];
  const u16 key = m_groups[GROUP_KEY];
  const u16 equalizer = m_groups[GROUP_EQUALIZER];
  const u16 mixing = m_groups[GROUP_MIXING];

  // Key control. D5 of the mixing group set bypasses it. The datasheet makes the key-controlled signal mono ((L+R)/2)
  // but the games keep it in the path with no key change while effects are off, and how the board wires the output
  // is unknown, so the shift is applied to each channel and an unchanged key leaves the signal untouched.
  const s32 key_level = SignMagnitude(Bits(key, 4, 8), 4);
  m_key_path = !Bit(mixing, 5) && key_level != 0;
  m_key_rate = std::pow(2.0f, static_cast<float>(key_level) / 12.0f);
  m_key_gain = DecibelsToGain(KEY_VOLUME_DB[Bits(key, 9, 11)]);

  // Delay block. D2 selects surround, which has its own delay times and a wider filter.
  const bool surround = Bit(delay, 2) != 0;
  const u32 delay_ms = surround ? SURROUND_DELAY_MS[Bits(delay, 5, 7)] : ECHO_DELAY_MS[Bits(delay, 3, 4)];
  const u32 delay_samples =
    std::min<u32>(delay_ms * SAMPLE_RATE / 1000, static_cast<u32>(m_delay_buffer.size()) - 1);
  if (delay_samples != m_delay_samples)
  {
    m_previous_delay_samples = m_delay_samples;
    m_delay_samples = delay_samples;
    m_delay_tap_mix = 0.0f;
  }
  m_delay_gain = Bit(key, 13) ? 0.0f : DecibelsToGain(DELAY_VOLUME_DB[Bits(delay, 8, 10)]);
  m_feedback_gain = DecibelsToGain(FEEDBACK_VOLUME_DB[Bits(delay, 11, 13)]);
  const float filter = OnePoleCoefficient(surround ? SURROUND_FILTER_HZ : ECHO_FILTER_HZ);
  for (u32 i = 0; i < 2; i++)
  {
    m_delay_input_filter[i].coefficient = filter;
    m_delay_output_filter[i].coefficient = filter;
  }

  // The delay block takes L-R, or (L+R)/2 with D4 set, and its output is added to both channels in phase, or to R
  // inverted.
  m_delay_mid_input = Bit(mixing, 4) != 0;
  m_delay_mix = !Bit(mixing, 7) ? 0 : (Bit(mixing, 8) ? -1 : 1);

  // Equalizer: treble D6-D9 and bass D10-D13, each a sign and a magnitude in 2 dB steps.
  const s32 treble_db = SignMagnitude(Bits(equalizer, 6, 9), 3) * 2;
  const s32 bass_db = SignMagnitude(Bits(equalizer, 10, 13), 3) * 2;
  m_equalizer = (treble_db != 0 || bass_db != 0);

  // A flat setting keeps the last curve while the equalizer ramps out. Coming back in from silence, the filters
  // start empty at the new curve; otherwise the curve glides to it.
  if (!m_equalizer)
    return;
  m_bass_db_target = static_cast<float>(bass_db);
  m_treble_db_target = static_cast<float>(treble_db);
  if (m_equalizer_mix == 0.0f)
  {
    for (u32 i = 0; i < 2; i++)
    {
      m_bass[i].z1 = m_bass[i].z2 = 0.0f;
      m_treble[i].z1 = m_treble[i].z2 = 0.0f;
    }
    SetEqualizerCurve(m_bass_db_target, m_treble_db_target);
  }
}

void Chip::SetEqualizerCurve(float bass_db, float treble_db)
{
  m_bass_db = bass_db;
  m_treble_db = treble_db;

  // Robert Bristow-Johnson's peaking and shelving filters.
  constexpr float PI = std::numbers::pi_v<float>;
  {
    const float a = std::pow(10.0f, bass_db / 40.0f);
    const float w0 = 2.0f * PI * BASS_HZ / static_cast<float>(SAMPLE_RATE);
    const float alpha = std::sin(w0) / (2.0f * BASS_Q);
    const float a0 = 1.0f + alpha / a;
    for (Biquad& filter_state : m_bass)
    {
      filter_state.b0 = (1.0f + alpha * a) / a0;
      filter_state.b1 = (-2.0f * std::cos(w0)) / a0;
      filter_state.b2 = (1.0f - alpha * a) / a0;
      filter_state.a1 = (-2.0f * std::cos(w0)) / a0;
      filter_state.a2 = (1.0f - alpha / a) / a0;
    }
  }
  {
    const float a = std::pow(10.0f, treble_db / 40.0f);
    const float w0 = 2.0f * PI * TREBLE_HZ / static_cast<float>(SAMPLE_RATE);
    const float cos_w0 = std::cos(w0);
    const float alpha = std::sin(w0) / 2.0f * std::sqrt(2.0f);
    const float root = 2.0f * std::sqrt(a) * alpha;
    const float a0 = (a + 1.0f) - (a - 1.0f) * cos_w0 + root;
    for (Biquad& filter_state : m_treble)
    {
      filter_state.b0 = a * ((a + 1.0f) + (a - 1.0f) * cos_w0 + root) / a0;
      filter_state.b1 = -2.0f * a * ((a - 1.0f) + (a + 1.0f) * cos_w0) / a0;
      filter_state.b2 = a * ((a + 1.0f) + (a - 1.0f) * cos_w0 - root) / a0;
      filter_state.a1 = 2.0f * ((a - 1.0f) - (a + 1.0f) * cos_w0) / a0;
      filter_state.a2 = ((a + 1.0f) - (a - 1.0f) * cos_w0 - root) / a0;
    }
  }
}

void Chip::ClearAudio()
{
  m_pitch.fill(PitchShifter());
  m_delay_buffer.fill(0.0f);
  m_delay_write = 0;
  for (OnePole& filter : m_delay_input_filter)
    filter.state = 0.0f;
  for (OnePole& filter : m_delay_output_filter)
    filter.state = 0.0f;
  for (u32 i = 0; i < 2; i++)
  {
    m_bass[i].z1 = m_bass[i].z2 = 0.0f;
    m_treble[i].z1 = m_treble[i].z2 = 0.0f;
  }
}

void Chip::SnapRamps()
{
  m_key_mix = m_key_path ? 1.0f : 0.0f;
  m_effect_gain[0] = (m_delay_mix != 0) ? m_delay_gain : 0.0f;
  m_effect_gain[1] = m_delay_gain * static_cast<float>(m_delay_mix);
  m_equalizer_mix = m_equalizer ? 1.0f : 0.0f;
  SetEqualizerCurve(m_bass_db_target, m_treble_db_target);
  m_previous_delay_samples = m_delay_samples;
  m_delay_tap_mix = 1.0f;
}

void Chip::Process(s32* left, s32* right)
{
  const float in_left = static_cast<float>(*left);
  const float in_right = static_cast<float>(*right);
  float out_left = in_left;
  float out_right = in_right;

  // The pitch shifter and the delay run all the time so their contents are current when their output is used again.
  const float shifted_left = m_pitch[0].Run(in_left, m_key_rate);
  const float shifted_right = m_pitch[1].Run(in_right, m_key_rate);
  m_key_mix = Ramp(m_key_mix, m_key_path ? 1.0f : 0.0f);
  if (m_key_mix > 0.0f)
  {
    out_left += (shifted_left * m_key_gain - in_left) * m_key_mix;
    out_right += (shifted_right * m_key_gain - in_right) * m_key_mix;
  }

  // The feedback is taken after the output filter, as in the datasheet's block diagram.
  const u32 mask = static_cast<u32>(m_delay_buffer.size()) - 1;
  float delayed = m_delay_buffer[(m_delay_write - m_delay_samples) & mask];
  if (m_delay_tap_mix < 1.0f)
  {
    const float previous = m_delay_buffer[(m_delay_write - m_previous_delay_samples) & mask];
    delayed = previous + (delayed - previous) * m_delay_tap_mix;
    m_delay_tap_mix = Ramp(m_delay_tap_mix, 1.0f);
  }
  const float filtered = m_delay_output_filter[1].Run(m_delay_output_filter[0].Run(delayed));
  const float delay_input = m_delay_mid_input ? (in_left + in_right) * 0.5f : (in_left - in_right);
  m_delay_buffer[m_delay_write] =
    m_delay_input_filter[1].Run(m_delay_input_filter[0].Run(delay_input + filtered * m_feedback_gain));
  m_delay_write = (m_delay_write + 1) & mask;

  // The delayed signal goes to L, and to R in phase or inverted. Each channel's gain ramps on its own, so flipping
  // R between the two phases passes through silence instead of jumping.
  m_effect_gain[0] = Ramp(m_effect_gain[0], (m_delay_mix != 0) ? m_delay_gain : 0.0f);
  m_effect_gain[1] = Ramp(m_effect_gain[1], m_delay_gain * static_cast<float>(m_delay_mix));
  if (m_effect_gain[0] != 0.0f || m_effect_gain[1] != 0.0f)
  {
    out_left += filtered * m_effect_gain[0];
    out_right += filtered * m_effect_gain[1];
  }

  m_equalizer_mix = Ramp(m_equalizer_mix, m_equalizer ? 1.0f : 0.0f);
  if (m_equalizer_mix > 0.0f)
  {
    // A new curve is reached in small steps; changing the filters in one jump would click.
    if (m_bass_db != m_bass_db_target || m_treble_db != m_treble_db_target)
    {
      const auto glide = [](float value, float target) {
        return (value < target) ? std::min(value + EQUALIZER_GLIDE_DB, target) :
                                  std::max(value - EQUALIZER_GLIDE_DB, target);
      };
      SetEqualizerCurve(glide(m_bass_db, m_bass_db_target), glide(m_treble_db, m_treble_db_target));
    }
    out_left += (m_treble[0].Run(m_bass[0].Run(out_left)) - out_left) * m_equalizer_mix;
    out_right += (m_treble[1].Run(m_bass[1].Run(out_right)) - out_right) * m_equalizer_mix;
  }

  constexpr float LIMIT = 2147483520.0f;
  *left = static_cast<s32>(std::lround(std::clamp(out_left, -LIMIT, LIMIT)));
  *right = static_cast<s32>(std::lround(std::clamp(out_right, -LIMIT, LIMIT)));
}

bool Chip::DoState(StateWrapper& sw)
{
  sw.DoArray(m_groups.data(), m_groups.size());
  sw.Do(&m_shift);
  sw.Do(&m_shifted_bits);
  sw.Do(&m_clock);
  sw.Do(&m_latch);
  if (sw.IsReading())
  {
    UpdateSettings();
    ClearAudio();
    SnapRamps();
  }
  return !sw.HasError();
}

} // namespace M65851
