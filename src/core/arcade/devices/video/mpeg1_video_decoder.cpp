// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

// The implementation of the header-only decoder is compiled here, so this must come before pl_mpeg.h is included.
#define PL_MPEG_IMPLEMENTATION

#include "core/arcade/devices/video/mpeg1_video_decoder.h"

#include <utility>

namespace Mpeg1 {
namespace {

constexpr size_t STREAM_CHUNK_SIZE = 4096;

} // namespace

VideoDecoder::VideoDecoder() = default;

VideoDecoder::~VideoDecoder()
{
  Close();
}

bool VideoDecoder::Open(ReadCallback read)
{
  Close();

  m_read = std::move(read);
  m_chunk.resize(STREAM_CHUNK_SIZE);

  // The demuxer reads the stream through a buffer that loads on demand. The video decoder has its own buffer, which
  // the demuxer fills with the video packets.
  plm_buffer_t* stream = plm_buffer_create_with_capacity(PLM_BUFFER_DEFAULT_SIZE);
  plm_buffer_set_load_callback(stream, LoadStream, this);
  m_demux = plm_demux_create(stream, TRUE);

  plm_buffer_t* video_buffer = plm_buffer_create_with_capacity(PLM_BUFFER_DEFAULT_SIZE);
  plm_buffer_set_load_callback(video_buffer, LoadVideoPacket, this);
  m_video = plm_video_create_with_buffer(video_buffer, TRUE);

  if (!plm_demux_has_headers(m_demux) || plm_demux_get_num_video_streams(m_demux) == 0 ||
      !plm_video_has_header(m_video))
  {
    Close();
    return false;
  }

  return true;
}

void VideoDecoder::Close()
{
  if (m_video)
    plm_video_destroy(m_video);
  if (m_demux)
    plm_demux_destroy(m_demux);

  m_video = nullptr;
  m_demux = nullptr;
  m_frame = nullptr;
  m_read = nullptr;
}

bool VideoDecoder::DecodeFrame()
{
  if (!m_video)
    return false;

  plm_frame_t* frame = plm_video_decode(m_video);
  if (frame)
    m_frame = frame;
  return frame != nullptr;
}

u32 VideoDecoder::GetWidth() const
{
  return m_video ? static_cast<u32>(plm_video_get_width(m_video)) : 0;
}

u32 VideoDecoder::GetHeight() const
{
  return m_video ? static_cast<u32>(plm_video_get_height(m_video)) : 0;
}

void VideoDecoder::ConvertToRGBA(u32* dest) const
{
  if (m_frame)
    plm_frame_to_rgba(m_frame, reinterpret_cast<uint8_t*>(dest), static_cast<int>(m_frame->width * sizeof(u32)));
}

void VideoDecoder::LoadStream(plm_buffer_t* buffer, void* user)
{
  VideoDecoder* self = static_cast<VideoDecoder*>(user);
  const size_t size = self->m_read(self->m_chunk.data(), self->m_chunk.size());
  if (size > 0)
    plm_buffer_write(buffer, self->m_chunk.data(), size);
  else
    plm_buffer_signal_end(buffer);
}

void VideoDecoder::LoadVideoPacket(plm_buffer_t* buffer, void* user)
{
  VideoDecoder* self = static_cast<VideoDecoder*>(user);
  while (plm_packet_t* packet = plm_demux_decode(self->m_demux))
  {
    if (packet->type == PLM_DEMUX_PACKET_VIDEO_1)
    {
      plm_buffer_write(buffer, packet->data, packet->length);
      return;
    }
  }

  if (plm_demux_has_ended(self->m_demux))
    plm_buffer_signal_end(buffer);
}

} // namespace Mpeg1
