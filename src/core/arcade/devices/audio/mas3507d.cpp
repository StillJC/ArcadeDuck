// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-FileCopyrightText: Olivier Galibert
// SPDX-License-Identifier: GPL-3.0-only
//
// Input buffer size and frame handling follow MAME's BSD-3-Clause mas3507d.cpp. See THIRD-PARTY-LICENSES.txt.

#include "core/arcade/devices/audio/mas3507d.h"

#include "core/arcade/third_party/minimp3/minimp3.h"

#include "util/state_wrapper.h"

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace Arcade {

struct MAS3507D::Decoder
{
  mp3dec_t state;
};

MAS3507D::MAS3507D() : m_decoder(std::make_unique<Decoder>())
{
  ResetPlayback();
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

  *left = m_samples[m_sample_index * 2];
  *right = m_samples[m_sample_index * 2 + 1];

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
  if (sw.IsReading() && (m_buffer_count > BUFFER_SIZE || m_sample_count > MAX_FRAME_SAMPLES ||
                         m_frame_rate == 0 || m_frame_rate > OUTPUT_RATE * 2 || m_rate_phase >= OUTPUT_RATE))
  {
    return false;
  }
  return !sw.HasError();
}

} // namespace Arcade
