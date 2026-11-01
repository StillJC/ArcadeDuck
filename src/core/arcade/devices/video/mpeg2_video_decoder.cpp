// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/video/mpeg2_video_decoder.h"

#include "common/log.h"

#include <algorithm>
#include <utility>

// libmpeg2 is GPL-2.0-or-later, see dep/libmpeg2. Its header has no C++ guards.
extern "C" {
#include "mpeg2.h"
}

Log_SetChannel(Mpeg2VideoDecoder);

namespace Mpeg2 {
namespace {

// A sequence end code makes the decoder output the last picture it is holding back for display order.
constexpr u8 SEQUENCE_END_CODE[] = {0x00, 0x00, 0x01, 0xB7};

// Limits a fixed-point colour component to a byte.
u32 ClampByte(s32 value)
{
  return static_cast<u32>(std::clamp(value, 0, 255));
}

} // namespace

VideoDecoder::VideoDecoder() = default;

VideoDecoder::~VideoDecoder()
{
  Close();
}

bool VideoDecoder::Open(ReadCallback read)
{
  Close();

  m_decoder = mpeg2_init();
  if (!m_decoder)
    return false;

  m_info = mpeg2_info(m_decoder);
  m_read = std::move(read);
  m_chunk.resize(STREAM_CHUNK_SIZE);
  m_end_signalled = false;
  m_intra_seen = false;
  std::fill(std::begin(m_planes), std::end(m_planes), nullptr);

  // The picture size and rate are known once the first sequence header is decoded.
  for (;;)
  {
    const mpeg2_state_t state = mpeg2_parse(m_decoder);
    if (state == STATE_SEQUENCE)
    {
      UpdateSequence();
      return true;
    }

    if (state == STATE_BUFFER && !Feed())
    {
      Close();
      return false;
    }
  }
}

bool VideoDecoder::Feed()
{
  const size_t size = m_end_signalled ? 0 : m_read(m_chunk.data(), m_chunk.size());
  if (size > 0)
  {
    mpeg2_buffer(m_decoder, m_chunk.data(), m_chunk.data() + size);
    return true;
  }

  if (m_end_signalled)
    return false;

  m_end_signalled = true;
  std::copy(std::begin(SEQUENCE_END_CODE), std::end(SEQUENCE_END_CODE), m_end_code);
  mpeg2_buffer(m_decoder, m_end_code, m_end_code + sizeof(m_end_code));
  return true;
}

void VideoDecoder::Close()
{
  if (m_decoder)
    mpeg2_close(m_decoder);

  m_decoder = nullptr;
  m_info = nullptr;
  m_read = nullptr;
  m_width = 0;
  m_height = 0;
  m_chroma_width = 0;
  m_frame_period = 0;
  std::fill(std::begin(m_planes), std::end(m_planes), nullptr);
}

void VideoDecoder::UpdateSequence()
{
  const mpeg2_sequence_t* sequence = m_info->sequence;
  m_width = sequence->width;
  m_height = sequence->height;
  m_chroma_width = sequence->chroma_width;
  m_frame_period = sequence->frame_period;
}

bool VideoDecoder::DecodeFrame()
{
  if (!m_decoder)
    return false;

  for (;;)
  {
    switch (mpeg2_parse(m_decoder))
    {
      case STATE_BUFFER:
        if (!Feed())
          return false;
        break;

      case STATE_SEQUENCE:
        UpdateSequence();
        break;

      case STATE_SLICE:
      case STATE_END:
      case STATE_INVALID_END:
        if (m_info->display_fbuf)
        {
          // Entering a stream part-way, the B pictures before its first I picture refer to pictures that were never
          // decoded. They still take up their display time, but the picture is not shown until an I picture is.
          if (m_info->display_picture &&
              (m_info->display_picture->flags & PIC_MASK_CODING_TYPE) == PIC_FLAG_CODING_TYPE_I)
          {
            m_intra_seen = true;
          }
          if (m_intra_seen)
          {
            for (u32 i = 0; i < 3; i++)
              m_planes[i] = m_info->display_fbuf->buf[i];
          }
          return true;
        }
        break;

      default:
        break;
    }
  }
}

void VideoDecoder::ConvertToRGBA(u32* dest) const
{
  if (!m_planes[0] || m_width == 0)
    return;

  // BT.601 limited-range YCbCr, with the 4:2:0 chroma planes repeated over each 2x2 block of pictures.
  for (u32 y = 0; y < m_height; y++)
  {
    const u8* luma = m_planes[0] + static_cast<size_t>(y) * m_width;
    const u8* cb = m_planes[1] + static_cast<size_t>(y / 2) * m_chroma_width;
    const u8* cr = m_planes[2] + static_cast<size_t>(y / 2) * m_chroma_width;
    u32* row = dest + static_cast<size_t>(y) * m_width;

    for (u32 x = 0; x < m_width; x++)
    {
      const s32 c = (static_cast<s32>(luma[x]) - 16) * 298;
      const s32 d = static_cast<s32>(cb[x / 2]) - 128;
      const s32 e = static_cast<s32>(cr[x / 2]) - 128;

      const u32 r = ClampByte((c + 409 * e + 128) >> 8);
      const u32 g = ClampByte((c - 100 * d - 208 * e + 128) >> 8);
      const u32 b = ClampByte((c + 516 * d + 128) >> 8);
      row[x] = r | (g << 8) | (b << 16) | 0xFF000000u;
    }
  }
}

} // namespace Mpeg2
