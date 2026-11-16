// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/serial/uart16550.h"

#include "core/system.h"
#include "core/timing_event.h"

#include "util/state_wrapper.h"

#include <algorithm>
#include <utility>

namespace Uart16550 {
namespace {

enum Register : u32
{
  REG_DATA = 0, // RBR/THR, or divisor low with DLAB set
  REG_IER = 1,  // or divisor high with DLAB set
  REG_IIR_FCR = 2,
  REG_LCR = 3,
  REG_MCR = 4,
  REG_LSR = 5,
  REG_MSR = 6,
  REG_SCRATCH = 7,
};

constexpr u8 LCR_PARITY_ENABLE = 0x08;
constexpr u8 LCR_SECOND_STOP_BIT = 0x04;
constexpr u8 LCR_DLAB = 0x80;

constexpr u8 MCR_DTR = 0x01;
constexpr u8 MCR_RTS = 0x02;
constexpr u8 MCR_OUT1 = 0x04;
constexpr u8 MCR_OUT2 = 0x08;
constexpr u8 MCR_LOOPBACK = 0x10;

constexpr u8 IER_RECEIVE_DATA = 0x01;
constexpr u8 IER_TRANSMIT_EMPTY = 0x02;
constexpr u8 IER_LINE_STATUS = 0x04;
constexpr u8 IER_MODEM_STATUS = 0x08;

constexpr u8 LSR_DATA_READY = 0x01;
constexpr u8 LSR_OVERRUN = 0x02;
constexpr u8 LSR_THRE = 0x20;
constexpr u8 LSR_TEMT = 0x40;

constexpr u8 MSR_CTS = 0x10;
constexpr u8 MSR_DSR = 0x20;
constexpr u8 MSR_RI = 0x40;
constexpr u8 MSR_DCD = 0x80;
constexpr u8 MSR_DELTA_CTS = 0x01;
constexpr u8 MSR_DELTA_DSR = 0x02;
constexpr u8 MSR_TRAILING_RI = 0x04;
constexpr u8 MSR_DELTA_DCD = 0x08;

constexpr u8 IIR_NONE = 0x01;
constexpr u8 IIR_MODEM_STATUS = 0x00;
constexpr u8 IIR_TRANSMIT_EMPTY = 0x02;
constexpr u8 IIR_RECEIVE_DATA = 0x04;
constexpr u8 IIR_LINE_STATUS = 0x06;
constexpr u8 IIR_FIFO_ENABLED = 0xC0;

constexpr std::array<u32, 4> RECEIVE_TRIGGER_LEVELS = {1, 4, 8, 14};

} // namespace

Chip::Chip() = default;

Chip::~Chip() = default;

void Chip::Initialize(u32 clock_hz, TransmitCallback transmit)
{
  Shutdown();

  m_clock_hz = clock_hz;
  m_transmit = std::move(transmit);
  m_transmit_event = std::make_unique<TimingEvent>("UART16550 Transmit", 1, 1, TransmitEvent, this);
  m_transmit_event->Deactivate();
  Reset();
}

void Chip::Shutdown()
{
  if (m_transmit_event)
  {
    m_transmit_event->Deactivate();
    m_transmit_event.reset();
  }
}

void Chip::Reset()
{
  if (m_transmit_event)
    m_transmit_event->Deactivate();

  m_divisor = 0;
  m_ier = 0;
  m_fcr = 0;
  m_lcr = 0;
  m_mcr = 0;
  m_lsr_overrun = 0;
  m_msr_delta = 0;
  m_scratch = 0;
  m_tx_fifo.Clear();
  m_rx_fifo.Clear();
  m_shifting = false;
  m_shift_data = 0;
  m_thre_interrupt = false;
  m_modem_lines = GetModemLines();
}

u8 Chip::GetModemLines() const
{
  if (!(m_mcr & MCR_LOOPBACK))
    return m_modem_inputs;

  // In loopback the modem inputs are fed from the modem outputs.
  u8 lines = 0;
  if (m_mcr & MCR_RTS)
    lines |= MSR_CTS;
  if (m_mcr & MCR_DTR)
    lines |= MSR_DSR;
  if (m_mcr & MCR_OUT1)
    lines |= MSR_RI;
  if (m_mcr & MCR_OUT2)
    lines |= MSR_DCD;
  return lines;
}

void Chip::UpdateModemStatus()
{
  const u8 lines = GetModemLines();
  const u8 changed = lines ^ m_modem_lines;
  if (changed & MSR_CTS)
    m_msr_delta |= MSR_DELTA_CTS;
  if (changed & MSR_DSR)
    m_msr_delta |= MSR_DELTA_DSR;
  if ((changed & MSR_RI) && !(lines & MSR_RI))
    m_msr_delta |= MSR_TRAILING_RI;
  if (changed & MSR_DCD)
    m_msr_delta |= MSR_DELTA_DCD;
  m_modem_lines = lines;
}

void Chip::SetModemInputs(bool cts, bool dsr, bool ri, bool dcd)
{
  m_modem_inputs = (cts ? MSR_CTS : 0) | (dsr ? MSR_DSR : 0) | (ri ? MSR_RI : 0) | (dcd ? MSR_DCD : 0);
  UpdateModemStatus();
}

u8 Chip::ReadRegister(u32 reg)
{
  const bool dlab = (m_lcr & LCR_DLAB) != 0;
  switch (reg)
  {
    case REG_DATA:
    {
      if (dlab)
        return static_cast<u8>(m_divisor);

      if (m_rx_fifo.count == 0)
        return 0;

      const u8 data = m_rx_fifo.data[m_rx_fifo.head];
      m_rx_fifo.head = (m_rx_fifo.head + 1) % FIFO_SIZE;
      m_rx_fifo.count--;
      return data;
    }

    case REG_IER:
      return dlab ? static_cast<u8>(m_divisor >> 8) : m_ier;

    case REG_IIR_FCR:
    {
      const u8 iir = GetInterruptIdentification();
      if ((iir & 0x0F) == IIR_TRANSMIT_EMPTY)
        m_thre_interrupt = false; // Reading IIR acknowledges the transmit empty interrupt
      return iir;
    }

    case REG_LCR:
      return m_lcr;

    case REG_MCR:
      return m_mcr;

    case REG_LSR:
    {
      u8 lsr = m_lsr_overrun;
      if (m_rx_fifo.count != 0)
        lsr |= LSR_DATA_READY;
      if (m_tx_fifo.count == 0)
        lsr |= LSR_THRE;
      if (m_tx_fifo.count == 0 && !m_shifting)
        lsr |= LSR_TEMT;
      m_lsr_overrun = 0;
      return lsr;
    }

    case REG_MSR:
    {
      const u8 msr = GetModemLines() | m_msr_delta;
      m_msr_delta = 0;
      return msr;
    }

    default:
      return m_scratch;
  }
}

void Chip::WriteRegister(u32 reg, u8 value)
{
  const bool dlab = (m_lcr & LCR_DLAB) != 0;
  switch (reg)
  {
    case REG_DATA:
      if (dlab)
        m_divisor = static_cast<u16>((m_divisor & 0xFF00) | value);
      else
        WriteTransmitHolding(value);
      break;

    case REG_IER:
      if (dlab)
      {
        m_divisor = static_cast<u16>((m_divisor & 0x00FF) | (value << 8));
      }
      else
      {
        // Enabling the transmit empty interrupt while the holding register is empty raises it.
        if ((value & IER_TRANSMIT_EMPTY) && !(m_ier & IER_TRANSMIT_EMPTY) && m_tx_fifo.count == 0)
          m_thre_interrupt = true;
        m_ier = value & 0x0F;
      }
      break;

    case REG_IIR_FCR:
      SetFifoControl(value);
      break;

    case REG_LCR:
      m_lcr = value;
      break;

    case REG_MCR:
    {
      const u8 previous = m_mcr;
      m_mcr = value & 0x1F;
      UpdateModemStatus();
      if (m_modem_output && ((previous ^ m_mcr) & (MCR_DTR | MCR_RTS)) != 0)
        m_modem_output((m_mcr & MCR_DTR) != 0, (m_mcr & MCR_RTS) != 0);
      break;
    }

    case REG_SCRATCH:
      m_scratch = value;
      break;

    default:
      break; // LSR and MSR are read only
  }
}

void Chip::SetFifoControl(u8 value)
{
  const bool was_enabled = IsFifoEnabled();
  const bool enable = (value & 0x01) != 0;

  m_fcr = enable ? (value & 0xC1) : 0;

  // Changing the FIFO mode clears both FIFOs. The shift register is not part of the FIFO.
  if (was_enabled != enable || (value & 0x02))
    m_rx_fifo.Clear();
  if (was_enabled != enable || (value & 0x04))
  {
    m_tx_fifo.Clear();
    m_thre_interrupt = (m_ier & IER_TRANSMIT_EMPTY) != 0;
  }
}

void Chip::WriteTransmitHolding(u8 value)
{
  m_thre_interrupt = false;

  if (m_tx_fifo.count >= GetFifoDepth())
  {
    // Without FIFOs a new byte replaces the holding register. With FIFOs the byte is lost.
    if (IsFifoEnabled())
      return;
    m_tx_fifo.Clear();
  }

  m_tx_fifo.data[(m_tx_fifo.head + m_tx_fifo.count) % FIFO_SIZE] = value;
  m_tx_fifo.count++;

  if (!m_shifting)
    StartTransmit();
}

void Chip::StartTransmit()
{
  m_shift_data = m_tx_fifo.data[m_tx_fifo.head];
  m_tx_fifo.head = (m_tx_fifo.head + 1) % FIFO_SIZE;
  m_tx_fifo.count--;
  m_shifting = true;

  if (m_tx_fifo.count == 0 && (m_ier & IER_TRANSMIT_EMPTY))
    m_thre_interrupt = true;

  m_transmit_event->Schedule(GetCharacterTicks());
}

TickCount Chip::GetCharacterTicks() const
{
  // The frame is the start bit, the data bits, an optional parity bit and the stop bit(s). One bit lasts 16 times the
  // divisor input clocks.
  const u32 bits = 1 + GetDataBits() + ((m_lcr & LCR_PARITY_ENABLE) ? 1 : 0) + ((m_lcr & LCR_SECOND_STOP_BIT) ? 2 : 1);
  const u64 clocks = static_cast<u64>(bits) * 16 * std::max<u32>(m_divisor, 1);
  const u64 ticks = (clocks * static_cast<u64>(System::GetTicksPerSecond())) / std::max<u32>(m_clock_hz, 1);
  return static_cast<TickCount>(std::max<u64>(ticks, 1));
}

void Chip::TransmitEvent(void* param, TickCount, TickCount)
{
  static_cast<Chip*>(param)->FinishTransmit();
}

void Chip::FinishTransmit()
{
  m_transmit_event->Deactivate();
  m_shifting = false;

  const u8 data = m_shift_data & static_cast<u8>((1u << GetDataBits()) - 1);
  if (m_mcr & MCR_LOOPBACK)
    ReceiveByte(data);
  else if (m_transmit)
    m_transmit(data);

  if (m_tx_fifo.count != 0)
    StartTransmit();
}

void Chip::ReceiveByte(u8 data)
{
  if (m_rx_fifo.count >= GetFifoDepth())
  {
    // Without FIFOs the new byte replaces the old one. With FIFOs it is lost.
    m_lsr_overrun = LSR_OVERRUN;
    if (IsFifoEnabled())
      return;
    m_rx_fifo.Clear();
  }

  m_rx_fifo.data[(m_rx_fifo.head + m_rx_fifo.count) % FIFO_SIZE] = data & static_cast<u8>((1u << GetDataBits()) - 1);
  m_rx_fifo.count++;
}

u8 Chip::GetInterruptIdentification() const
{
  const u8 fifo_bits = IsFifoEnabled() ? IIR_FIFO_ENABLED : 0;
  const u32 trigger = IsFifoEnabled() ? RECEIVE_TRIGGER_LEVELS[m_fcr >> 6] : 1;

  if ((m_ier & IER_LINE_STATUS) && m_lsr_overrun)
    return fifo_bits | IIR_LINE_STATUS;
  if ((m_ier & IER_RECEIVE_DATA) && m_rx_fifo.count >= trigger)
    return fifo_bits | IIR_RECEIVE_DATA;
  if ((m_ier & IER_TRANSMIT_EMPTY) && m_thre_interrupt)
    return fifo_bits | IIR_TRANSMIT_EMPTY;
  if ((m_ier & IER_MODEM_STATUS) && m_msr_delta)
    return fifo_bits | IIR_MODEM_STATUS;
  return fifo_bits | IIR_NONE;
}

bool Chip::IsInterruptPending() const
{
  return (GetInterruptIdentification() & IIR_NONE) == 0;
}

bool Chip::DoState(StateWrapper& sw)
{
  sw.Do(&m_divisor);
  sw.Do(&m_ier);
  sw.Do(&m_fcr);
  sw.Do(&m_lcr);
  sw.Do(&m_mcr);
  sw.Do(&m_lsr_overrun);
  sw.Do(&m_msr_delta);
  sw.Do(&m_scratch);
  for (Fifo* fifo : {&m_tx_fifo, &m_rx_fifo})
  {
    sw.DoArray(fifo->data.data(), fifo->data.size());
    sw.Do(&fifo->head);
    sw.Do(&fifo->count);
  }
  sw.Do(&m_shifting);
  sw.Do(&m_shift_data);
  sw.Do(&m_thre_interrupt);
  sw.Do(&m_modem_inputs);
  sw.Do(&m_modem_lines);

  bool event_active = m_transmit_event->IsActive();
  sw.Do(&event_active);
  if (sw.IsReading())
  {
    if (sw.HasError() || m_tx_fifo.head >= FIFO_SIZE || m_tx_fifo.count > FIFO_SIZE ||
        m_rx_fifo.head >= FIFO_SIZE || m_rx_fifo.count > FIFO_SIZE || event_active != m_shifting)
    {
      return false;
    }

    if (event_active)
      m_transmit_event->Schedule(GetCharacterTicks());
    else
      m_transmit_event->Deactivate();
  }
  return !sw.HasError();
}

} // namespace Uart16550
