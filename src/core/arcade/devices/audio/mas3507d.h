// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <memory>

class StateWrapper;

namespace Arcade {

// Micronas MAS3507D MPEG audio decoder. The serial input takes the stream byte by byte while DEMAND is high; a frame
// is decoded each time the output has played the previous one, and its samples are played at the frame's own rate.
class MAS3507D
{
public:
  static constexpr u32 OUTPUT_RATE = 44100;

  enum class FrameEvent : u8
  {
    None,    // still playing the current frame
    Decoded, // a new frame was decoded (the decoder's frame sync)
    Starved, // no frame could be decoded from the buffered stream
  };

  MAS3507D();
  ~MAS3507D();

  // Discards buffered stream data and decoded samples.
  void ResetPlayback();

  [[nodiscard]] bool GetDemand() const { return m_buffer_count < BUFFER_SIZE; }
  void WriteData(u8 value);

  // One output frame at OUTPUT_RATE.
  FrameEvent GenerateFrame(s32* left, s32* right);

  // Buffered stream, the frame being played and the decoder's carried-over state (bit reservoir and overlap).
  bool DoState(StateWrapper& sw);

private:
  struct Decoder;

  static constexpr u32 BUFFER_SIZE = 0xe00;
  static constexpr u32 MAX_FRAME_SAMPLES = 1152;

  bool DecodeFrame();

  std::unique_ptr<Decoder> m_decoder;

  std::array<u8, BUFFER_SIZE> m_buffer{};
  u32 m_buffer_count = 0;

  std::array<s16, MAX_FRAME_SAMPLES * 2> m_samples{};
  u32 m_sample_count = 0;
  u32 m_sample_index = 0;
  u32 m_frame_rate = OUTPUT_RATE;
  u32 m_rate_phase = 0;
};

} // namespace Arcade
