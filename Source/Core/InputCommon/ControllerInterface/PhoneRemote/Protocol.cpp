// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/ControllerInterface/PhoneRemote/Protocol.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "Common/Assert.h"

namespace ciface::PhoneRemote
{
namespace
{
enum ClientType : u8
{
  HELLO = 0x01,
  INPUT = 0x02,
  PING = 0x03,
  RTT = 0x04,
  SETTINGS = 0x05,
};

enum ServerType : u8
{
  SLOT = 0x81,
  FULL = 0x82,
  RUMBLE = 0x83,
  PONG = 0x84,
  REPLACED = 0x85,
  RELEASED = 0x86,
  SPEAKER = 0x87,
};

constexpr size_t HELLO_SIZE = 17;
constexpr size_t INPUT_SIZE = 34;
constexpr size_t PING_SIZE = 5;
constexpr size_t RTT_SIZE = 3;
constexpr size_t SETTINGS_SIZE = 2;

u16 ReadU16(std::span<const u8> data, size_t offset)
{
  return static_cast<u16>(data[offset] | (data[offset + 1] << 8));
}

u32 ReadU32(std::span<const u8> data, size_t offset)
{
  u32 value = 0;
  for (size_t i = 0; i < 4; ++i)
    value |= static_cast<u32>(data[offset + i]) << (8 * i);
  return value;
}

// Reads a float into *out, clamped to [-limit, limit]. Returns false if it is not finite.
bool ReadClampedFloat(std::span<const u8> data, size_t offset, float limit, float* out)
{
  const float value = std::bit_cast<float>(ReadU32(data, offset));
  if (!std::isfinite(value))
    return false;
  *out = std::clamp(value, -limit, limit);
  return true;
}

std::optional<ClientMessage> ParseInput(std::span<const u8> data)
{
  InputFrame frame;
  frame.dt = data[1] * DT_UNIT_SECONDS;
  frame.buttons = ReadU16(data, 2) & ALL_BUTTONS;

  const bool ok = ReadClampedFloat(data, 4, MAX_ACCEL, &frame.accel_up) &&
                  ReadClampedFloat(data, 8, MAX_ACCEL, &frame.accel_left) &&
                  ReadClampedFloat(data, 12, MAX_ACCEL, &frame.accel_forward) &&
                  ReadClampedFloat(data, 16, MAX_GYRO, &frame.gyro_pitch_up) &&
                  ReadClampedFloat(data, 20, MAX_GYRO, &frame.gyro_roll_left) &&
                  ReadClampedFloat(data, 24, MAX_GYRO, &frame.gyro_yaw_left) &&
                  ReadClampedFloat(data, 28, MAX_TRAVEL, &frame.travel_forward);
  if (!ok)
    return std::nullopt;

  const auto stick = [](u8 byte) { return std::max(static_cast<s8>(byte) / 127.0f, -1.0f); };
  frame.stick_x = stick(data[32]);
  frame.stick_y = stick(data[33]);
  return frame;
}
}  // namespace

std::optional<ClientMessage> ParseClientMessage(std::span<const u8> payload)
{
  if (payload.empty())
    return std::nullopt;

  switch (payload[0])
  {
  case HELLO:
  {
    if (payload.size() != HELLO_SIZE)
      return std::nullopt;
    Hello hello;
    std::copy_n(payload.begin() + 1, hello.id.size(), hello.id.begin());
    return hello;
  }
  case INPUT:
    if (payload.size() != INPUT_SIZE)
      return std::nullopt;
    return ParseInput(payload);
  case PING:
    if (payload.size() != PING_SIZE)
      return std::nullopt;
    return Ping{ReadU32(payload, 1)};
  case RTT:
    if (payload.size() != RTT_SIZE)
      return std::nullopt;
    return Rtt{ReadU16(payload, 1)};
  case SETTINGS:
    if (payload.size() != SETTINGS_SIZE)
      return std::nullopt;
    return Settings{std::clamp(payload[1], MIN_POINTER_SENSITIVITY, MAX_POINTER_SENSITIVITY)};
  default:
    return std::nullopt;
  }
}

std::vector<u8> BuildSlot(u8 slot)
{
  return {SLOT, slot};
}

std::vector<u8> BuildFull()
{
  return {FULL};
}

std::vector<u8> BuildRumble(bool on)
{
  return {RUMBLE, static_cast<u8>(on ? 1 : 0)};
}

std::vector<u8> BuildPong(u32 nonce)
{
  return {PONG, static_cast<u8>(nonce), static_cast<u8>(nonce >> 8), static_cast<u8>(nonce >> 16),
          static_cast<u8>(nonce >> 24)};
}

std::vector<u8> BuildReplaced()
{
  return {REPLACED};
}
std::vector<u8> BuildReleased()
{
  return {RELEASED};
}

std::vector<u8> BuildSpeaker(u16 sample_rate, u8 volume, std::span<const s16> samples)
{
  ASSERT(samples.size() <= MAX_SPEAKER_SAMPLES);

  std::vector<u8> message{SPEAKER, volume, static_cast<u8>(sample_rate),
                          static_cast<u8>(sample_rate >> 8)};
  message.reserve(message.size() + samples.size() * 2);
  for (const s16 sample : samples)
  {
    message.push_back(static_cast<u8>(sample));
    message.push_back(static_cast<u8>(static_cast<u16>(sample) >> 8));
  }
  return message;
}
}  // namespace ciface::PhoneRemote
