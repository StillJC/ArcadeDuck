// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <functional>
#include <memory>
#include <vector>

class StateWrapper;
class TimingEvent;

namespace Serial {

// Delivers a serial-device response after an emulated delay; the receiver provides byte timing.
class DelayedSender
{
public:
  using DeliverCallback = std::function<void(u8 data)>;

  DelayedSender();
  ~DelayedSender();

  DelayedSender(const DelayedSender&) = delete;
  DelayedSender& operator=(const DelayedSender&) = delete;

  // The response time is a fraction of a second: 1 / response_time_divisor.
  void Initialize(DeliverCallback deliver, u32 response_time_divisor);
  void Shutdown();

  // Drops whatever has not been delivered yet.
  void Reset();

  void Send(const u8* data, size_t size);

  /// Bytes not delivered yet. The delivery deadline is restored by the shared timing-event state.
  bool DoState(StateWrapper& sw);

private:
  static void DeliverEvent(void* param, TickCount ticks, TickCount ticks_late);

  DeliverCallback m_deliver;
  u32 m_response_time_divisor = 1;
  std::unique_ptr<TimingEvent> m_event;
  std::vector<u8> m_pending;
};

} // namespace Serial
