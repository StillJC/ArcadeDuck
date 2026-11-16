// SPDX-FileCopyrightText: 2019-2022 Connor McLaughlin <stenzek@gmail.com>
// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only
//
// Modified for ArcadeDuck by StillJC, 2026.

#pragma once

#include "common/types.h"

class StateWrapper;

namespace SIO {

/// A device on the far end of the serial port. Everything it sends back goes through QueueReceiveByte().
class SerialDevice
{
public:
  virtual ~SerialDevice() = default;

  /// A byte has finished leaving the transmitter.
  virtual void OnByteTransmitted(u8 data) = 0;

  /// The data terminal ready or request to send output changed.
  virtual void OnModemOutputsChanged(bool dtr, bool rts) {}
};

void Initialize();
void Shutdown();
void Reset();
bool DoState(StateWrapper& sw);

/// The transmit shifter, receive FIFO, the bytes still on the line from the attached device and its modem levels.
/// Kept out of DoState() so the console state layout is unchanged; boards with a serial device save it in their own
/// section. Event deadlines are restored by the shared timing-event state; only their activation is set here.
bool DoLineState(StateWrapper& sw);

u32 ReadRegister(u32 offset);
void WriteRegister(u32 offset, u32 value);

/// Connects a device, or none with nullptr. Its modem lines start out unasserted until it calls SetModemInputs().
void AttachDevice(SerialDevice* device);

/// The clear to send and data set ready levels the attached device drives.
void SetModemInputs(bool cts, bool dsr);

/// A byte the attached device sends. It reaches the receive FIFO one character time per byte after it is queued.
void QueueReceiveByte(u8 data);

/// The number of bytes that can still be queued before QueueReceiveByte() drops them.
u32 GetReceiveQueueSpace();

/// The line rate the port is programmed for, in bit/s, from the system clock, the MODE prescaler and the BAUD
/// divisor. The transmitter does not wait for CTS; the guest reads CTS from the status register.
u32 GetBitRate();

} // namespace SIO
