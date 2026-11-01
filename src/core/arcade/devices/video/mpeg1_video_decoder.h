// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#define PLM_NO_STDIO
#include "pl_mpeg.h"

#include <functional>
#include <vector>

namespace Mpeg1 {

// Decodes the video of an MPEG-1 program stream with pl_mpeg. Audio packets are skipped.
class VideoDecoder
{
public:
  // Copies up to size bytes of the stream and returns how many, or 0 at its end.
  using ReadCallback = std::function<size_t(u8* buffer, size_t size)>;

  VideoDecoder();
  ~VideoDecoder();

  bool Open(ReadCallback read);
  void Close();

  // Decodes the next picture in display order. Returns false at the end of the stream.
  bool DecodeFrame();

  u32 GetWidth() const;
  u32 GetHeight() const;

  // Converts the last decoded picture to RGBA8, with alpha set to 0xFF. dest holds width * height pixels.
  void ConvertToRGBA(u32* dest) const;

private:
  static void LoadStream(plm_buffer_t* buffer, void* user);
  static void LoadVideoPacket(plm_buffer_t* buffer, void* user);

  ReadCallback m_read;
  std::vector<u8> m_chunk;
  plm_demux_t* m_demux = nullptr;
  plm_video_t* m_video = nullptr;
  plm_frame_t* m_frame = nullptr;
};

} // namespace Mpeg1
