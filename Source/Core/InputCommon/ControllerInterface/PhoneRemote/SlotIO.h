// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <functional>
#include <mutex>
#include <utility>

#include "InputCommon/ControllerInterface/PhoneRemote/Protocol.h"

namespace ciface::PhoneRemote
{
// State of one slot shared between the network thread (writer) and the emulated device (reader).
// Only the latest frame matters; there is no queue.
class SlotIO
{
public:
  // Network thread.
  void SetFrame(const InputFrame& frame)
  {
    std::lock_guard lock(m_frame_mutex);
    m_frame = frame;
  }

  void SetNeutral() { SetFrame(InputFrame{}); }

  // Emulation thread. Never waits on I/O.
  InputFrame GetFrame() const
  {
    std::lock_guard lock(m_frame_mutex);
    return m_frame;
  }

  // Emulation thread. Calls the sink only when the value changes.
  void SetRumble(bool on)
  {
    std::lock_guard lock(m_rumble_mutex);
    if (on == m_rumble)
      return;
    m_rumble = on;
    if (m_rumble_sink)
      m_rumble_sink(on);
  }

  bool GetRumble() const
  {
    std::lock_guard lock(m_rumble_mutex);
    return m_rumble;
  }

  // Installed and removed by the server. The sink is never called after this returns with nullptr.
  void SetRumbleSink(std::function<void(bool)> sink)
  {
    std::lock_guard lock(m_rumble_mutex);
    m_rumble_sink = std::move(sink);
  }

private:
  mutable std::mutex m_frame_mutex;
  InputFrame m_frame;

  mutable std::mutex m_rumble_mutex;
  bool m_rumble = false;
  std::function<void(bool)> m_rumble_sink;
};
}  // namespace ciface::PhoneRemote
