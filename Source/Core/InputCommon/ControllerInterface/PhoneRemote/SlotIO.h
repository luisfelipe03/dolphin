// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <functional>
#include <mutex>
#include <span>
#include <utility>

#include "Common/CommonTypes.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Protocol.h"

namespace ciface::PhoneRemote
{
// Frames a reader has not seen yet, oldest first.
struct MotionBatch
{
  static constexpr size_t CAPACITY = 32;

  // Changes when the slot went neutral: a reader must drop whatever it was still holding.
  u64 epoch = 0;
  // Pass back to GetFramesSince() next time.
  u64 sequence = 0;
  InputFrame latest;
  std::array<InputFrame, CAPACITY> frames;
  size_t count = 0;
};

// State of one slot shared between the network thread (writer) and the emulated device (reader).
// Buttons and acceleration are "latest value" state, but rotation is not: every sample's
// rotation matters, so a short history is kept and each reader consumes it at its own pace.
class SlotIO
{
public:
  // Network thread.
  void SetFrame(const InputFrame& frame)
  {
    std::lock_guard lock(m_frame_mutex);
    m_frame = frame;
    m_history[m_sequence % MotionBatch::CAPACITY] = frame;
    ++m_sequence;
  }

  // Released controls, at rest. Readers also forget any motion they had not reported yet.
  void SetNeutral()
  {
    std::lock_guard lock(m_frame_mutex);
    m_frame = InputFrame{};
    ++m_epoch;
    m_epoch_start = m_sequence;
  }

  // Latest frame. Never waits on I/O.
  InputFrame GetFrame() const
  {
    std::lock_guard lock(m_frame_mutex);
    return m_frame;
  }

  // Emulation thread. Frames newer than `sequence`, limited to the current epoch and to the
  // history size. Never waits on I/O.
  MotionBatch GetFramesSince(u64 epoch, u64 sequence) const
  {
    std::lock_guard lock(m_frame_mutex);
    MotionBatch batch;
    batch.epoch = m_epoch;
    batch.sequence = m_sequence;
    batch.latest = m_frame;

    u64 first = epoch == m_epoch ? sequence : m_epoch_start;
    first = std::max(first, m_epoch_start);
    if (m_sequence - first > MotionBatch::CAPACITY)
      first = m_sequence - MotionBatch::CAPACITY;
    for (u64 i = first; i < m_sequence; ++i)
      batch.frames[batch.count++] = m_history[i % MotionBatch::CAPACITY];
    return batch;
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

  // Emulation thread: Wii Remote speaker audio, mono, `volume` from 0 to 255. Returns whether a
  // phone took it; when none did, the caller plays it on the computer as usual.
  bool PushSpeaker(u32 sample_rate, u8 volume, std::span<const s16> samples)
  {
    std::lock_guard lock(m_speaker_mutex);
    return m_speaker_sink && m_speaker_sink(sample_rate, volume, samples);
  }

  // Installed and removed by the server. The sink is never called after this returns with nullptr.
  void SetSpeakerSink(std::function<bool(u32, u8, std::span<const s16>)> sink)
  {
    std::lock_guard lock(m_speaker_mutex);
    m_speaker_sink = std::move(sink);
  }

private:
  mutable std::mutex m_frame_mutex;
  InputFrame m_frame;
  std::array<InputFrame, MotionBatch::CAPACITY> m_history;
  u64 m_sequence = 0;
  u64 m_epoch = 0;
  u64 m_epoch_start = 0;

  mutable std::mutex m_rumble_mutex;
  bool m_rumble = false;
  std::function<void(bool)> m_rumble_sink;

  std::mutex m_speaker_mutex;
  std::function<bool(u32, u8, std::span<const s16>)> m_speaker_sink;
};
}  // namespace ciface::PhoneRemote
