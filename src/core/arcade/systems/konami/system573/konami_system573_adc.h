// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>

class StateWrapper;

namespace KonamiSystem573 {

// National Semiconductor ADC0834 / ADC0838 8-bit serial A/D converter.
//
// While CS is low the host clocks a start bit and then the SGL/DIF, ODD/SIGN and select bits into DI on rising CLK
// edges. The multiplexer settles on the next falling edge and the result is shifted out on DO, most significant bit
// first, one bit per falling edge; it is then repeated least significant bit first. SARS is high while the most
// significant bit first half is shifted out. Raising CS aborts the conversion.
class SerialADC
{
public:
  enum class Type : u8
  {
    ADC0834, // 4 channels, 3 address bits
    ADC0838, // 8 channels, 4 address bits
  };

  static constexpr u32 MAX_CHANNELS = 8;

  explicit SerialADC(Type type);

  void Reset();

  // Input level of a channel, in 1/255 of VREF.
  void SetChannel(u32 channel, u8 value);

  // The levels of the CS, CLK and DI lines. DI is set up before the clock edge.
  void SetLines(bool cs, bool clk, bool di);

  [[nodiscard]] bool GetData() const { return m_do; }
  [[nodiscard]] bool GetSARS() const { return m_sars; }

  bool DoState(StateWrapper& sw);

private:
  enum class State : u8
  {
    Idle,
    WaitForStart,
    ShiftAddress,
    MuxSettle,
    OutputMSBFirst,
    WaitForSE,
    OutputLSBFirst,
    Finished,
  };

  void ClockRising();
  void ClockFalling();
  [[nodiscard]] u8 Convert() const;

  Type m_type;
  std::array<u8, MAX_CHANNELS> m_channels{};

  bool m_cs = true;
  bool m_clk = false;
  bool m_di = false;
  bool m_do = true;
  bool m_sars = true;

  State m_state = State::Idle;
  u32 m_bit = 0;
  bool m_single_ended = false;
  bool m_odd = false;
  bool m_select1 = false;
  bool m_select0 = false;
  u8 m_result = 0;
};

} // namespace KonamiSystem573
