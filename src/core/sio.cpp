// SPDX-FileCopyrightText: 2019-2024 Connor McLaughlin <stenzek@gmail.com>
// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only
//
// Modified for ArcadeDuck by StillJC, 2026.

#include "sio.h"
#include "core/arcade/systems/konami/konami.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle.h"
#include "interrupt_controller.h"
#include "system.h"
#include "timing_event.h"

#include "util/state_wrapper.h"

#include "common/bitfield.h"
#include "common/bitutils.h"
#include "common/log.h"

#include <algorithm>
#include <array>
#include <memory>

Log_SetChannel(SIO);

namespace SIO {
namespace {

union SIO_CTRL
{
  u16 bits;

  BitField<u16, bool, 0, 1> TXEN;
  BitField<u16, bool, 1, 1> DTROUTPUT;
  BitField<u16, bool, 2, 1> RXEN;
  BitField<u16, bool, 3, 1> TXOUTPUT;
  BitField<u16, bool, 4, 1> ACK;
  BitField<u16, bool, 5, 1> RTSOUTPUT;
  BitField<u16, bool, 6, 1> RESET;
  BitField<u16, u8, 8, 2> RXIMODE;
  BitField<u16, bool, 10, 1> TXINTEN;
  BitField<u16, bool, 11, 1> RXINTEN;
  BitField<u16, bool, 12, 1> ACKINTEN;
};

union SIO_STAT
{
  u32 bits;

  BitField<u32, bool, 0, 1> TXRDY;
  BitField<u32, bool, 1, 1> RXFIFONEMPTY;
  BitField<u32, bool, 2, 1> TXDONE;
  BitField<u32, bool, 3, 1> RXPARITY;
  BitField<u32, bool, 4, 1> RXFIFOOVERRUN;
  BitField<u32, bool, 5, 1> RXBADSTOPBIT;
  BitField<u32, bool, 6, 1> RXINPUTLEVEL;
  BitField<u32, bool, 7, 1> DSRINPUTLEVEL;
  BitField<u32, bool, 8, 1> CTSINPUTLEVEL;
  BitField<u32, bool, 9, 1> INTR;
  BitField<u32, u32, 11, 15> TMR;
};

union SIO_MODE
{
  u16 bits;

  BitField<u16, u8, 0, 2> reload_factor;
  BitField<u16, u8, 2, 2> character_length;
  BitField<u16, bool, 4, 1> parity_enable;
  BitField<u16, u8, 5, 1> parity_type;
  BitField<u16, u8, 6, 2> stop_bit_length;
};

constexpr u32 RX_FIFO_SIZE = 8;
constexpr std::array<u32, 4> PRESCALER = {1, 1, 16, 64};
constexpr u32 LINE_QUEUE_SIZE = 256;

template<u32 SIZE>
struct ByteQueue
{
  std::array<u8, SIZE> data = {};
  u32 head = 0;
  u32 count = 0;

  void Clear()
  {
    head = 0;
    count = 0;
  }

  bool Push(u8 value)
  {
    if (count == SIZE)
      return false;
    data[(head + count) % SIZE] = value;
    count++;
    return true;
  }

  u8 Pop()
  {
    const u8 value = data[head];
    head = (head + 1) % SIZE;
    count--;
    return value;
  }
};
} // namespace

static void SoftReset();
static void UpdateModemStatus();
static void UpdateReceiveStatus();
static void RaiseInterrupt();
static void AcknowledgeInterrupt();
static void TryStartTransmit();
static void FinishTransmit();
static void ScheduleLineDelivery();
static void DeliverLineByte();
static TickCount GetCharacterTicks();
static void TransmitEvent(void* param, TickCount ticks, TickCount ticks_late);
static void LineEvent(void* param, TickCount ticks, TickCount ticks_late);

static SIO_CTRL s_SIO_CTRL = {};
static SIO_STAT s_SIO_STAT = {};
static SIO_MODE s_SIO_MODE = {};
static u16 s_SIO_BAUD = 0;

// The serial peripheral on the port and the modem levels it drives. Without one, the lines keep the level the machine
// gives an open port.
static SerialDevice* s_device = nullptr;
static bool s_device_cts = false;
static bool s_device_dsr = false;

// Transmit: one byte waiting in the data register, and one in the shifter whose completion is timed.
static bool s_tx_pending = false;
static u8 s_tx_pending_data = 0;
static bool s_tx_shifting = false;
static u8 s_tx_shift_data = 0;
static std::unique_ptr<TimingEvent> s_tx_event;

// Receive: bytes the device has sent are paced onto the line one character time apart before they reach the FIFO.
static ByteQueue<RX_FIFO_SIZE> s_rx_fifo;
static ByteQueue<LINE_QUEUE_SIZE> s_line_queue;
static std::unique_ptr<TimingEvent> s_line_event;

} // namespace SIO

void SIO::Initialize()
{
  s_tx_event = std::make_unique<TimingEvent>("SIO Transmit", 1, 1, TransmitEvent, nullptr);
  s_tx_event->Deactivate();
  s_line_event = std::make_unique<TimingEvent>("SIO Receive", 1, 1, LineEvent, nullptr);
  s_line_event->Deactivate();
  Reset();
}

void SIO::Shutdown()
{
  // A byte still on the line leaves its event scheduled; it must leave the event list before it is destroyed.
  if (s_tx_event)
    s_tx_event->Deactivate();
  if (s_line_event)
    s_line_event->Deactivate();
  s_tx_event.reset();
  s_line_event.reset();
  s_device = nullptr;
  s_device_cts = false;
  s_device_dsr = false;
}

void SIO::Reset()
{
  s_line_queue.Clear();
  SoftReset();
}

bool SIO::DoState(StateWrapper& sw)
{
  sw.Do(&s_SIO_CTRL.bits);
  sw.Do(&s_SIO_STAT.bits);
  sw.Do(&s_SIO_MODE.bits);
  sw.Do(&s_SIO_BAUD);

  return !sw.HasError();
}

bool SIO::DoLineState(StateWrapper& sw)
{
  sw.Do(&s_device_cts);
  sw.Do(&s_device_dsr);
  sw.Do(&s_tx_pending);
  sw.Do(&s_tx_pending_data);
  sw.Do(&s_tx_shifting);
  sw.Do(&s_tx_shift_data);
  sw.DoArray(s_rx_fifo.data.data(), s_rx_fifo.data.size());
  sw.Do(&s_rx_fifo.head);
  sw.Do(&s_rx_fifo.count);
  sw.DoArray(s_line_queue.data.data(), s_line_queue.data.size());
  sw.Do(&s_line_queue.head);
  sw.Do(&s_line_queue.count);

  bool tx_active = s_tx_event->IsActive();
  bool line_active = s_line_event->IsActive();
  sw.Do(&tx_active);
  sw.Do(&line_active);
  if (sw.IsReading())
  {
    // Bytes on the line always have a delivery scheduled; an event left over an emptied queue does nothing.
    if (sw.HasError() || s_rx_fifo.head >= RX_FIFO_SIZE || s_rx_fifo.count > RX_FIFO_SIZE ||
        s_line_queue.head >= LINE_QUEUE_SIZE || s_line_queue.count > LINE_QUEUE_SIZE || tx_active != s_tx_shifting ||
        (s_line_queue.count != 0 && !line_active))
    {
      return false;
    }

    if (tx_active)
      s_tx_event->Schedule(GetCharacterTicks());
    else
      s_tx_event->Deactivate();
    if (line_active)
      s_line_event->Schedule(GetCharacterTicks());
    else
      s_line_event->Deactivate();

    // The modem status bits follow the restored device levels; the registers came from DoState().
    UpdateModemStatus();
  }
  return !sw.HasError();
}

void SIO::AttachDevice(SerialDevice* device)
{
  s_device = device;
  s_device_cts = false;
  s_device_dsr = false;
  UpdateModemStatus();
}

void SIO::SetModemInputs(bool cts, bool dsr)
{
  s_device_cts = cts;
  s_device_dsr = dsr;
  UpdateModemStatus();
}

void SIO::QueueReceiveByte(u8 data)
{
  if (!s_line_queue.Push(data))
  {
    WARNING_LOG("Device receive queue is full, byte 0x{:02X} lost", data);
    return;
  }

  ScheduleLineDelivery();
}

u32 SIO::GetReceiveQueueSpace()
{
  return LINE_QUEUE_SIZE - s_line_queue.count;
}

u32 SIO::ReadRegister(u32 offset)
{
  switch (offset)
  {
    case 0x00: // SIO_DATA
    {
      const u8 value = (s_rx_fifo.count != 0) ? s_rx_fifo.Pop() : 0xFF;
      UpdateReceiveStatus();
      return (ZeroExtend32(value) | (ZeroExtend32(value) << 8) | (ZeroExtend32(value) << 16) |
              (ZeroExtend32(value) << 24));
    }

    case 0x04: // SIO_STAT
    {
      return s_SIO_STAT.bits;
    }

    case 0x08: // SIO_MODE
      return ZeroExtend32(s_SIO_MODE.bits);

    case 0x0A: // SIO_CTRL
      return ZeroExtend32(s_SIO_CTRL.bits);

    case 0x0E: // SIO_BAUD
      return ZeroExtend32(s_SIO_BAUD);

    [[unlikely]] default:
      ERROR_LOG("Unknown register read: 0x{:X}", offset);
      return UINT32_C(0xFFFFFFFF);
  }
}

void SIO::WriteRegister(u32 offset, u32 value)
{
  switch (offset)
  {
    case 0x00: // SIO_DATA
    {
      DEBUG_LOG("SIO_DATA (W) <- 0x{:02X}", value);

      // With nothing on the port the byte goes nowhere, and the transmitter keeps reporting ready.
      if (!s_device)
        return;

      if (s_tx_pending)
      {
        WARNING_LOG("SIO_DATA written while the data register is full, 0x{:02X} lost", value & 0xFF);
        return;
      }

      s_tx_pending = true;
      s_tx_pending_data = Truncate8(value);
      s_SIO_STAT.TXRDY = false;
      s_SIO_STAT.TXDONE = false;
      TryStartTransmit();
      return;
    }

    case 0x0A: // SIO_CTRL
    {
      DEBUG_LOG("SIO_CTRL <- 0x{:04X}", value);

      const SIO_CTRL previous = s_SIO_CTRL;
      s_SIO_CTRL.bits = Truncate16(value);
      if (s_SIO_CTRL.RESET)
      {
        SoftReset();
        return;
      }

      if (s_SIO_CTRL.ACK)
      {
        s_SIO_CTRL.ACK = false;
        AcknowledgeInterrupt();
      }

      if (s_device && (previous.DTROUTPUT != s_SIO_CTRL.DTROUTPUT || previous.RTSOUTPUT != s_SIO_CTRL.RTSOUTPUT))
        s_device->OnModemOutputsChanged(s_SIO_CTRL.DTROUTPUT, s_SIO_CTRL.RTSOUTPUT);

      if (s_SIO_CTRL.TXEN)
        TryStartTransmit();

      if (s_device)
      {
        if (!previous.TXINTEN && s_SIO_CTRL.TXINTEN && !s_tx_pending)
          RaiseInterrupt();
        if (!previous.RXINTEN && s_SIO_CTRL.RXINTEN && s_rx_fifo.count >= (1u << s_SIO_CTRL.RXIMODE))
          RaiseInterrupt();
      }

      return;
    }

    case 0x08: // SIO_MODE
    {
      DEBUG_LOG("SIO_MODE <- 0x{:08X}", value);
      s_SIO_MODE.bits = Truncate16(value);
      return;
    }

    case 0x0E:
    {
      DEBUG_LOG("SIO_BAUD <- 0x{:08X}", value);
      s_SIO_BAUD = Truncate16(value);
      return;
    }

    default:
      ERROR_LOG("Unknown register write: 0x{:X} <- 0x{:08X}", offset, value);
      return;
  }
}

void SIO::SoftReset()
{
  const bool outputs_were_asserted = s_SIO_CTRL.DTROUTPUT || s_SIO_CTRL.RTSOUTPUT;

  s_SIO_CTRL.bits = 0;
  s_SIO_STAT.bits = 0;
  s_SIO_MODE.bits = 0;
  s_SIO_BAUD = 0xDC;

  s_tx_pending = false;
  s_tx_shifting = false;
  if (s_tx_event)
    s_tx_event->Deactivate();
  s_rx_fifo.Clear();
  InterruptController::SetLineState(InterruptController::IRQ::SIO, false);

  UpdateModemStatus();
  s_SIO_STAT.TXDONE = true;
  s_SIO_STAT.TXRDY = true;
  if (Konami::IsGVActive())
    INFO_LOG("KonamiGV.SIO source_compatible_reset_status=0x{:08X}", s_SIO_STAT.bits);

  // The reset drops the modem outputs the device was seeing, and leaves the bytes still on the line to arrive.
  if (s_device && outputs_were_asserted)
    s_device->OnModemOutputsChanged(false, false);
  if (s_line_queue.count != 0)
    ScheduleLineDelivery();
}

void SIO::UpdateModemStatus()
{
  if (s_device)
  {
    s_SIO_STAT.DSRINPUTLEVEL = s_device_dsr;
    s_SIO_STAT.CTSINPUTLEVEL = s_device_cts;
  }
  else
  {
    // Arcade boards other than the open-port PlayStation leave the lines unasserted.
    const bool open_port_level = !Konami::IsGVActive() && !KonamiTwinkle::IsActive();
    s_SIO_STAT.DSRINPUTLEVEL = open_port_level;
    s_SIO_STAT.CTSINPUTLEVEL = open_port_level;
  }
}

void SIO::UpdateReceiveStatus()
{
  s_SIO_STAT.RXFIFONEMPTY = s_rx_fifo.count != 0;
}

void SIO::RaiseInterrupt()
{
  s_SIO_STAT.INTR = true;
  InterruptController::SetLineState(InterruptController::IRQ::SIO, true);
}

void SIO::AcknowledgeInterrupt()
{
  s_SIO_STAT.INTR = false;
  s_SIO_STAT.RXPARITY = false;
  s_SIO_STAT.RXFIFOOVERRUN = false;
  s_SIO_STAT.RXBADSTOPBIT = false;
  InterruptController::SetLineState(InterruptController::IRQ::SIO, false);
}

TickCount SIO::GetCharacterTicks()
{
  // One bit lasts the reload value times the prescaler in system clocks. The frame is the start bit, the data bits, the
  // parity bit if enabled, and the stop bit(s).
  static constexpr std::array<u32, 4> STOP_HALF_BITS = {2, 2, 3, 4};

  const u32 half_bits = 2 * (1 + 5 + s_SIO_MODE.character_length + (s_SIO_MODE.parity_enable ? 1 : 0)) +
                        STOP_HALF_BITS[s_SIO_MODE.stop_bit_length];
  const u64 bit_ticks = static_cast<u64>(std::max<u16>(s_SIO_BAUD, 1)) * PRESCALER[s_SIO_MODE.reload_factor];
  return static_cast<TickCount>(std::max<u64>(bit_ticks * half_bits / 2, 1));
}

u32 SIO::GetBitRate()
{
  if (s_SIO_BAUD == 0)
    return 0;

  return static_cast<u32>(static_cast<u64>(System::MASTER_CLOCK) /
                          (static_cast<u64>(s_SIO_BAUD) * PRESCALER[s_SIO_MODE.reload_factor]));
}

// The transmit interrupt follows the data register: it is raised each time the register has been emptied into the
// shifter, and once more when the shifter has gone idle.
void SIO::TryStartTransmit()
{
  // A byte written while the transmitter is disabled waits in the data register until it is enabled.
  if (!s_tx_pending || s_tx_shifting || !s_SIO_CTRL.TXEN)
    return;

  s_tx_shift_data = s_tx_pending_data;
  s_tx_pending = false;
  s_tx_shifting = true;
  s_SIO_STAT.TXRDY = true;
  s_tx_event->Schedule(GetCharacterTicks());

  if (s_SIO_CTRL.TXINTEN)
    RaiseInterrupt();
}

void SIO::TransmitEvent(void* param, TickCount ticks, TickCount ticks_late)
{
  FinishTransmit();
}

void SIO::FinishTransmit()
{
  s_tx_event->Deactivate();
  s_tx_shifting = false;

  const u8 mask = static_cast<u8>((1u << (5 + s_SIO_MODE.character_length)) - 1);
  const u8 data = s_tx_shift_data & mask;
  DEBUG_LOG("SIO transmitted 0x{:02X}", data);

  if (s_tx_pending)
    TryStartTransmit();
  else
    s_SIO_STAT.TXDONE = true;

  if (!s_tx_shifting && s_SIO_CTRL.TXINTEN)
    RaiseInterrupt();

  if (s_device)
    s_device->OnByteTransmitted(data);
}

void SIO::ScheduleLineDelivery()
{
  if (!s_line_event->IsActive())
    s_line_event->Schedule(GetCharacterTicks());
}

void SIO::LineEvent(void* param, TickCount ticks, TickCount ticks_late)
{
  DeliverLineByte();
}

void SIO::DeliverLineByte()
{
  s_line_event->Deactivate();
  if (s_line_queue.count == 0)
    return;

  const u8 data = s_line_queue.Pop();
  if (s_SIO_CTRL.RXEN)
  {
    if (!s_rx_fifo.Push(data))
    {
      s_SIO_STAT.RXFIFOOVERRUN = true;
    }
    else
    {
      UpdateReceiveStatus();

      // The interrupt fires once the FIFO holds 1, 2, 4 or 8 bytes.
      const u32 threshold = 1u << s_SIO_CTRL.RXIMODE;
      if (s_SIO_CTRL.RXINTEN && s_rx_fifo.count >= threshold)
        RaiseInterrupt();
    }
  }

  if (s_line_queue.count != 0)
    ScheduleLineDelivery();
}
