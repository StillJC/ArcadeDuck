// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-FileCopyrightText: Olivier Galibert
// SPDX-License-Identifier: GPL-3.0-only
//
// Input buffer size, frame handling, the volume matrix addresses and the mute register follow MAME's BSD-3-Clause
// mas3507d.cpp. See THIRD-PARTY-LICENSES.txt.

#include "core/arcade/devices/audio/mas3507d.h"

#include "core/arcade/third_party/minimp3/minimp3.h"

#include "util/state_wrapper.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <type_traits>

namespace Arcade {

namespace {

// The matrix output is played at twice the coefficient's level, as MAME plays it (mas3507d.cpp gain_to_percentage
// adds 6 dB). It sets the decoder's level against the SPU; no board measurement is available to confirm it.
constexpr u32 VOLUME_OUTPUT_SHIFT = 18;

[[nodiscard]] s32 SignExtend20(u32 value)
{
  return static_cast<s32>((value & 0xfffffu) ^ 0x80000u) - 0x80000;
}

} // namespace

struct MAS3507D::Decoder
{
  mp3dec_t state;
};

MAS3507D::MAS3507D() : m_decoder(std::make_unique<Decoder>())
{
  ResetPlayback();
  ResetControl();
}

MAS3507D::~MAS3507D() = default;

void MAS3507D::ResetPlayback()
{
  mp3dec_init(&m_decoder->state);
  m_buffer.fill(0);
  m_buffer_count = 0;
  m_samples.fill(0);
  m_sample_count = 0;
  m_sample_index = 0;
  m_frame_rate = OUTPUT_RATE;
  m_rate_phase = 0;
}

void MAS3507D::ResetControl()
{
  m_volume = {{VOLUME_FULL, 0, 0, VOLUME_FULL}};
  m_muted = false;
}

void MAS3507D::WriteRegister(u32 address, u32 value)
{
  // MAME mutes for the value 1 only.
  if (address == MUTE_REGISTER)
    m_muted = (value == 1);
}

void MAS3507D::WriteMemory(u32 bank, u32 address, u32 value)
{
  if (bank == 1 && address >= VOLUME_LL_ADDRESS && address <= VOLUME_RR_ADDRESS)
    m_volume[address - VOLUME_LL_ADDRESS] = SignExtend20(value);
}

void MAS3507D::WriteData(u8 value)
{
  if (m_buffer_count == BUFFER_SIZE)
  {
    // A full buffer drops its oldest byte.
    std::memmove(m_buffer.data(), m_buffer.data() + 1, BUFFER_SIZE - 1);
    m_buffer_count--;
  }
  m_buffer[m_buffer_count++] = value;
}

bool MAS3507D::DecodeFrame()
{
  m_sample_count = 0;
  m_sample_index = 0;
  if (m_buffer_count == 0)
    return false;

  mp3dec_frame_info_t info = {};
  const int samples =
    mp3dec_decode_frame(&m_decoder->state, m_buffer.data(), static_cast<int>(m_buffer_count), m_samples.data(), &info);
  const u32 consumed = std::min<u32>(static_cast<u32>(info.frame_bytes), m_buffer_count);
  if (consumed == 0 && m_buffer_count == BUFFER_SIZE)
  {
    // A full buffer that holds no frame is skipped one byte at a time.
    std::memmove(m_buffer.data(), m_buffer.data() + 1, BUFFER_SIZE - 1);
    m_buffer_count--;
    return false;
  }

  std::memmove(m_buffer.data(), m_buffer.data() + consumed, m_buffer_count - consumed);
  m_buffer_count -= consumed;
  if (samples <= 0)
    return false;

  if (info.channels == 1)
  {
    for (int i = samples - 1; i >= 0; i--)
      m_samples[i * 2] = m_samples[i * 2 + 1] = m_samples[i];
  }
  m_sample_count = static_cast<u32>(samples);
  m_frame_rate = (info.hz > 0) ? static_cast<u32>(info.hz) : OUTPUT_RATE;
  return true;
}

MAS3507D::FrameEvent MAS3507D::GenerateFrame(s32* left, s32* right)
{
  FrameEvent event = FrameEvent::None;
  if (m_sample_index >= m_sample_count)
  {
    event = DecodeFrame() ? FrameEvent::Decoded : FrameEvent::Starved;
    if (event == FrameEvent::Starved)
    {
      *left = 0;
      *right = 0;
      return event;
    }
  }

  // Left out = LL * left + RL * right, right out = LR * left + RR * right. Full level is -1.0, so the sum is negated.
  const s64 in_left = m_samples[m_sample_index * 2];
  const s64 in_right = m_samples[m_sample_index * 2 + 1];
  if (m_muted)
  {
    *left = 0;
    *right = 0;
  }
  else
  {
    *left = static_cast<s32>(-(m_volume[LL] * in_left + m_volume[RL] * in_right) >> VOLUME_OUTPUT_SHIFT);
    *right = static_cast<s32>(-(m_volume[LR] * in_left + m_volume[RR] * in_right) >> VOLUME_OUTPUT_SHIFT);
  }

  // Step through the frame at its own sample rate.
  m_rate_phase += m_frame_rate;
  while (m_rate_phase >= OUTPUT_RATE)
  {
    m_rate_phase -= OUTPUT_RATE;
    m_sample_index++;
  }
  return event;
}

bool MAS3507D::DoState(StateWrapper& sw)
{
  static_assert(std::is_trivially_copyable_v<mp3dec_t>);
  sw.DoBytes(&m_decoder->state, sizeof(m_decoder->state));
  sw.DoArray(m_buffer.data(), m_buffer.size());
  sw.Do(&m_buffer_count);
  sw.DoArray(m_samples.data(), m_samples.size());
  sw.Do(&m_sample_count);
  sw.Do(&m_sample_index);
  sw.Do(&m_frame_rate);
  sw.Do(&m_rate_phase);
  if (sw.GetVersion() >= 75)
  {
    sw.DoArray(m_volume.data(), m_volume.size());
    sw.Do(&m_muted);
  }
  else if (sw.IsReading())
  {
    // Older states played the decoded samples unscaled (-0.5 at the doubled output level); they keep that level until
    // the game writes its volume.
    ResetControl();
    m_volume[LL] = m_volume[RR] = VOLUME_FULL / 2;
  }
  if (sw.IsReading() && (m_buffer_count > BUFFER_SIZE || m_sample_count > MAX_FRAME_SAMPLES ||
                         m_frame_rate == 0 || m_frame_rate > OUTPUT_RATE * 2 || m_rate_phase >= OUTPUT_RATE))
  {
    return false;
  }

  // The decoder copies from its bit reservoir by the saved fill level and carries its filter history into the next
  // frame, so both have to be what the decoder itself can produce: a fill within the reservoir, a free-format frame
  // size within minimp3's 2304-byte limit, and finite history.
  if (sw.IsReading())
  {
    const mp3dec_t& state = m_decoder->state;
    const auto finite = [](const auto& values) {
      return std::all_of(std::begin(values), std::end(values), [](float value) { return std::isfinite(value); });
    };
    if (state.reserv < 0 || static_cast<size_t>(state.reserv) > sizeof(state.reserv_buf) ||
        state.free_format_bytes < 0 || state.free_format_bytes > 2304 ||
        !std::all_of(std::begin(state.mdct_overlap), std::end(state.mdct_overlap), finite) || !finite(state.qmf_state))
    {
      return false;
    }
  }
  return !sw.HasError();
}

} // namespace Arcade
