// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Binary messages exchanged between the phone web page and Dolphin over WebSocket.
// All multi-byte values are little-endian. The first byte is the message type.

#pragma once

#include <array>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "Common/CommonTypes.h"

namespace ciface::PhoneRemote
{
using ClientId = std::array<u8, 16>;

enum Button : u16
{
  A = 1 << 0,
  B = 1 << 1,
  One = 1 << 2,
  Two = 1 << 3,
  Minus = 1 << 4,
  Plus = 1 << 5,
  Home = 1 << 6,
  Up = 1 << 7,
  Down = 1 << 8,
  Left = 1 << 9,
  Right = 1 << 10,
  Recenter = 1 << 11,
  // The page's Nunchuk layout.
  NunchukC = 1 << 12,
  NunchukZ = 1 << 13,
  NunchukShake = 1 << 14,
  // Set for as long as the Nunchuk layout is on screen: the Nunchuk is plugged in.
  NunchukAttached = 1 << 15,
};
constexpr u16 ALL_BUTTONS = 0xFFFF;

// Phone lying still, screen up.
constexpr float NEUTRAL_ACCEL_UP = 9.80665f;
// ~16 g
constexpr float MAX_ACCEL = 160.0f;
// ~2000 degrees per second
constexpr float MAX_GYRO = 35.0f;
// Metres. Far more than an arm moves.
constexpr float MAX_TRAVEL = 1.0f;

struct InputFrame
{
  u16 buttons = 0;
  // m/s^2, already in Wii Remote axes. Positive = Up / Left / Forward.
  float accel_up = NEUTRAL_ACCEL_UP;
  float accel_left = 0;
  float accel_forward = 0;
  // rad/s. Positive = Pitch Up / Roll Left / Yaw Left.
  float gyro_pitch_up = 0;
  float gyro_roll_left = 0;
  float gyro_yaw_left = 0;
  // Metres the phone moved along its length since it was last at rest, estimated by the page
  // from the accelerometer. Positive = forward (towards the screen), negative = pulled back.
  float travel_forward = 0;
  // Nunchuk stick, -1 to 1. Positive = right / up.
  float stick_x = 0;
  float stick_y = 0;
  // Seconds this motion sample covers. 0 for frames that only report a button change, which
  // repeat the previous motion values and must not be counted as new motion.
  float dt = 0;
};
// The wire carries the duration in one byte, in these units (0.25 ms, up to 63.75 ms).
constexpr float DT_UNIT_SECONDS = 0.00025f;

struct Hello
{
  ClientId id;
};

struct Ping
{
  u32 nonce;
};

struct Rtt
{
  u16 ms;
};

// Pointer sensitivity in percent: 100 is the Wii's own, lower needs more movement (finer aim).
constexpr u8 MIN_POINTER_SENSITIVITY = 30;
constexpr u8 DEFAULT_POINTER_SENSITIVITY = 100;
constexpr u8 MAX_POINTER_SENSITIVITY = 200;

// What the player chose in the page's settings panel that Dolphin has to apply.
struct Settings
{
  u8 pointer_sensitivity = DEFAULT_POINTER_SENSITIVITY;
};

using ClientMessage = std::variant<Hello, InputFrame, Ping, Rtt, Settings>;

// Returns nullopt for an unknown type, a wrong size or a non-finite value.
std::optional<ClientMessage> ParseClientMessage(std::span<const u8> payload);

std::vector<u8> BuildSlot(u8 slot);
std::vector<u8> BuildFull();
std::vector<u8> BuildRumble(bool on);
std::vector<u8> BuildPong(u32 nonce);
std::vector<u8> BuildReplaced();
// The user freed this slot in Dolphin. The page must not rejoin on its own.
std::vector<u8> BuildReleased();

// Most samples one Speaker message carries: with its 4-byte header it still fits in one
// unfragmented WebSocket frame.
constexpr std::size_t MAX_SPEAKER_SAMPLES = 56;
// Wii Remote speaker audio: mono samples at `sample_rate` Hz, `volume` from 0 to 255.
std::vector<u8> BuildSpeaker(u16 sample_rate, u8 volume, std::span<const s16> samples);
}  // namespace ciface::PhoneRemote
