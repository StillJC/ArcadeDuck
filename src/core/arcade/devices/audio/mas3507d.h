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
// The decoded samples pass through the volume matrix and the mute bit, both set through the control interface.
class MAS3507D
{
public:
  static constexpr u32 OUTPUT_RATE = 44100;

  // Volume matrix coefficients in D1 memory: 20-bit two's complement fractions, -1.0 (0x80000) is full level.
  static constexpr u32 VOLUME_LL_ADDRESS = 0x7f8;
  static constexpr u32 VOLUME_LR_ADDRESS = 0x7f9;
  static constexpr u32 VOLUME_RL_ADDRESS = 0x7fa;
  static constexpr u32 VOLUME_RR_ADDRESS = 0x7fb;
  static constexpr u32 MUTE_REGISTER = 0xaa;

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

  // Restores the power-on volume matrix and clears the mute bit (the decoder's reset).
  void ResetControl();

  // Register and memory writes of the control interface. Only the volume matrix and the mute bit change the output.
  void WriteRegister(u32 address, u32 value);
  void WriteMemory(u32 bank, u32 address, u32 value);

  // One output frame at OUTPUT_RATE.
  FrameEvent GenerateFrame(s32* left, s32* right);

  // Buffered stream, the frame being played, the decoder's carried-over state (bit reservoir and overlap), the volume
  // matrix and the mute bit.
  bool DoState(StateWrapper& sw);

private:
  struct Decoder;

  static constexpr u32 BUFFER_SIZE = 0xe00;
  static constexpr u32 MAX_FRAME_SAMPLES = 1152;
  static constexpr s32 VOLUME_FULL = -0x80000;

  enum : u32
  {
    LL,
    LR,
    RL,
    RR,
    VOLUME_COUNT
  };

  bool DecodeFrame();

  std::unique_ptr<Decoder> m_decoder;

  std::array<u8, BUFFER_SIZE> m_buffer{};
  u32 m_buffer_count = 0;

  std::array<s16, MAX_FRAME_SAMPLES * 2> m_samples{};
  u32 m_sample_count = 0;
  u32 m_sample_index = 0;
  u32 m_frame_rate = OUTPUT_RATE;
  u32 m_rate_phase = 0;

  std::array<s32, VOLUME_COUNT> m_volume{};
  bool m_muted = false;
};

} // namespace Arcade
