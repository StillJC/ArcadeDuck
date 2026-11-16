// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <functional>
#include <memory>

class StateWrapper;
class TimingEvent;

namespace Uart16550 {

// A polled 16550-style UART. Transmission takes the time the programmed divisor and line format imply. There is no
// parity, framing or break error modelling, and an interrupt is only reported through IIR and IsInterruptPending().
class Chip
{
public:
  using TransmitCallback = std::function<void(u8 data)>;
  using ModemOutputCallback = std::function<void(bool dtr, bool rts)>;

  Chip();
  ~Chip();

  // clock_hz is the baud rate generator input, which is 16 times the fastest baud rate (divisor 1).
  void Initialize(u32 clock_hz, TransmitCallback transmit);
  void Shutdown();
  void Reset();

  u8 ReadRegister(u32 reg);
  void WriteRegister(u32 reg, u8 value);

  // The modem lines the connected device drives. They survive Reset() because they are not chip state.
  void SetModemInputs(bool cts, bool dsr, bool ri, bool dcd);

  // A byte arriving on the receive line.
  void ReceiveByte(u8 data);

  // Called when the guest changes the data terminal ready or request to send output.
  void SetModemOutputCallback(ModemOutputCallback callback) { m_modem_output = std::move(callback); }

  // How long one character takes on the line with the programmed divisor and format.
  TickCount GetCharacterTicks() const;

  // The line rate the divisor selects, in bit/s; 0 while the divisor is 0.
  u32 GetBitRate() const { return (m_divisor != 0) ? (m_clock_hz / (16 * static_cast<u32>(m_divisor))) : 0; }

  bool IsInterruptPending() const;

  /// Registers, FIFOs and the character being shifted out. The transmit event's deadline is restored by the
  /// shared timing-event state; only its activation is set here.
  bool DoState(StateWrapper& sw);

private:
  static constexpr u32 FIFO_SIZE = 16;

  struct Fifo
  {
    std::array<u8, FIFO_SIZE> data = {};
    u32 head = 0;
    u32 count = 0;

    void Clear()
    {
      head = 0;
      count = 0;
    }
  };

  bool IsFifoEnabled() const { return (m_fcr & 0x01) != 0; }
  u32 GetFifoDepth() const { return IsFifoEnabled() ? FIFO_SIZE : 1; }
  u32 GetDataBits() const { return 5 + (m_lcr & 0x03); }
  u8 GetModemLines() const;

  void SetFifoControl(u8 value);
  void WriteTransmitHolding(u8 value);
  void StartTransmit();
  void FinishTransmit();
  void UpdateModemStatus();
  u8 GetInterruptIdentification() const;
  static void TransmitEvent(void* param, TickCount ticks, TickCount ticks_late);

  u32 m_clock_hz = 0;
  TransmitCallback m_transmit;
  ModemOutputCallback m_modem_output;
  std::unique_ptr<TimingEvent> m_transmit_event;

  u16 m_divisor = 0;
  u8 m_ier = 0;
  u8 m_fcr = 0;
  u8 m_lcr = 0;
  u8 m_mcr = 0;
  u8 m_lsr_overrun = 0;
  u8 m_msr_delta = 0;
  u8 m_scratch = 0;

  Fifo m_tx_fifo;
  Fifo m_rx_fifo;
  bool m_shifting = false;
  u8 m_shift_data = 0;
  bool m_thre_interrupt = false;

  u8 m_modem_inputs = 0; // MSR bit layout: CTS 4, DSR 5, RI 6, DCD 7
  u8 m_modem_lines = 0;  // The lines last seen by the status deltas
};

} // namespace Uart16550
