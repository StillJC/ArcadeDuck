// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>

class StateWrapper;

namespace M65851 {

// The Mitsubishi M65851 karaoke processor: key control (pitch shift), a digital delay for echo or surround, and a bass
// and treble equalizer. Its four mode registers are loaded through a 3-wire serial port. The audio processing follows
// the datasheet's block diagram and tables; filter shapes that depend on the board's external parts are estimates.
class Chip
{
public:
  static constexpr u32 NUM_GROUPS = 4;
  static constexpr u32 SAMPLE_RATE = 44100;

  void Reset();

  // The serial port shares a control register with other board bits. Bit 0 latches, bit 1 is the clock and bit 2 is
  // the data. A word is 16 bits, most significant first, shifted in on the falling clock edge and committed when the
  // latch rises. Clock edges outside a transfer only disturb the shift register, never a committed group.
  void WriteControl(u16 value);

  // The last word latched for a group. Bits 15-14 of a word select its group.
  u16 GetGroup(u32 group) const { return m_groups[group]; }

  // Processes one stereo sample at SAMPLE_RATE in place.
  void Process(s32* left, s32* right);

  bool DoState(StateWrapper& sw);

private:
  struct OnePole
  {
    float coefficient = 1.0f;
    float state = 0.0f;
    float Run(float input) { return state += coefficient * (input - state); }
  };

  struct Biquad
  {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
    float z1 = 0.0f, z2 = 0.0f;
    float Run(float input);
  };

  // A delay-line pitch shifter: two read taps half a window apart sweep through the window at the pitch ratio and are
  // crossfaded so each tap is silent while it wraps.
  struct PitchShifter
  {
    static constexpr u32 BUFFER_SIZE = 4096;
    std::array<float, BUFFER_SIZE> buffer = {};
    u32 write = 0;
    float delay = 0.0f;
    float Run(float input, float rate);
  };

  void UpdateSettings();
  void ClearAudio();
  void SnapRamps();
  void SetEqualizerCurve(float bass_db, float treble_db);

  std::array<u16, NUM_GROUPS> m_groups = {};
  u16 m_shift = 0;
  u32 m_shifted_bits = 0;
  bool m_clock = true;
  bool m_latch = false;

  // Settings decoded from the groups.
  bool m_key_path = false;
  float m_key_rate = 0.0f;
  float m_key_gain = 1.0f;
  u32 m_delay_samples = 1;
  bool m_delay_mid_input = false;
  float m_delay_gain = 0.0f;
  float m_feedback_gain = 0.0f;
  s32 m_delay_mix = 0;
  bool m_equalizer = false;

  // Switching a path in or out ramps over a few milliseconds instead of jumping between signals, which would click.
  // The ramps end exactly at zero, so a path that is switched off adds nothing.
  float m_key_mix = 0.0f;
  std::array<float, 2> m_effect_gain = {};
  float m_equalizer_mix = 0.0f;
  float m_bass_db = 0.0f;
  float m_treble_db = 0.0f;
  float m_bass_db_target = 0.0f;
  float m_treble_db_target = 0.0f;
  u32 m_previous_delay_samples = 1; // A new delay time crossfades from the old read position
  float m_delay_tap_mix = 1.0f;

  // Audio state. It is not saved: a state restores the settings and the delay and filters start empty.
  std::array<PitchShifter, 2> m_pitch = {};
  std::array<float, 16384> m_delay_buffer = {};
  u32 m_delay_write = 0;
  std::array<OnePole, 2> m_delay_input_filter = {};
  std::array<OnePole, 2> m_delay_output_filter = {};
  std::array<Biquad, 2> m_bass = {};
  std::array<Biquad, 2> m_treble = {};
};

} // namespace M65851
