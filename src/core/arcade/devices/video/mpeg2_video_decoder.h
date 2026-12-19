// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <functional>
#include <vector>

struct mpeg2dec_s;
struct mpeg2_info_s;

namespace Mpeg2 {

// Decodes an MPEG-2 video elementary stream with libmpeg2, in display order.
class VideoDecoder
{
public:
  // Copies up to size bytes of the stream and returns how many, or 0 at its end.
  using ReadCallback = std::function<size_t(u8* buffer, size_t size)>;

  VideoDecoder();
  ~VideoDecoder();

  VideoDecoder(const VideoDecoder&) = delete;
  VideoDecoder& operator=(const VideoDecoder&) = delete;

  bool Open(ReadCallback read);
  void Close();

  // Decodes the next picture in display order. Returns false at the end of the stream.
  bool DecodeFrame();

  u32 GetWidth() const { return m_width; }
  u32 GetHeight() const { return m_height; }

  // The duration of a picture in ticks of a 27 MHz clock. Zero until the first sequence header has been decoded.
  u32 GetFramePeriod() const { return m_frame_period; }

  // Converts the last decoded picture to RGBA8, with alpha set to 0xFF. dest holds width * height pixels.
  void ConvertToRGBA(u32* dest) const;

private:
  static constexpr size_t STREAM_CHUNK_SIZE = 32768;

  void UpdateSequence();

  // Hands the decoder more of the stream, and at its end the sequence end code. Returns false once both are used up.
  bool Feed();

  ReadCallback m_read;
  std::vector<u8> m_chunk;
  mpeg2dec_s* m_decoder = nullptr;
  const mpeg2_info_s* m_info = nullptr;
  bool m_end_signalled = false;
  bool m_intra_seen = false; // An I picture has been displayed since the stream was opened
  u8 m_end_code[4] = {};

  u32 m_width = 0;
  u32 m_height = 0;
  u32 m_chroma_width = 0;
  u32 m_frame_period = 0;
  const u8* m_planes[3] = {};
};

} // namespace Mpeg2
