// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/devices/serial/delayed_sender.h"

#include "core/system.h"
#include "core/timing_event.h"

#include <algorithm>
#include <utility>

namespace Serial {

DelayedSender::DelayedSender() = default;

DelayedSender::~DelayedSender() = default;

void DelayedSender::Initialize(DeliverCallback deliver, u32 response_time_divisor)
{
  m_deliver = std::move(deliver);
  m_response_time_divisor = std::max<u32>(response_time_divisor, 1);
  m_event = std::make_unique<TimingEvent>("Serial Device Reply", 1, 1, DeliverEvent, this);
  m_event->Deactivate();
  m_pending.clear();
}

void DelayedSender::Shutdown()
{
  m_event.reset();
  m_deliver = nullptr;
  m_pending.clear();
}

void DelayedSender::Reset()
{
  if (m_event)
    m_event->Deactivate();
  m_pending.clear();
}

void DelayedSender::Send(const u8* data, size_t size)
{
  if (!m_event)
    return;

  m_pending.insert(m_pending.end(), data, data + size);
  if (!m_event->IsActive())
    m_event->Schedule(std::max<TickCount>(System::GetTicksPerSecond() / m_response_time_divisor, 1));
}

void DelayedSender::DeliverEvent(void* param, TickCount, TickCount)
{
  DelayedSender* self = static_cast<DelayedSender*>(param);
  self->m_event->Deactivate();

  // The receiver may answer a byte with a command of its own, so the list is taken before anything is delivered.
  std::vector<u8> bytes;
  bytes.swap(self->m_pending);
  for (const u8 byte : bytes)
    self->m_deliver(byte);
}

} // namespace Serial
