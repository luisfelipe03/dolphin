// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "Common/CommonTypes.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Protocol.h"

using namespace ciface::PhoneRemote;

namespace
{
void PutU16(std::vector<u8>* out, u16 value)
{
  out->push_back(static_cast<u8>(value));
  out->push_back(static_cast<u8>(value >> 8));
}

void PutU32(std::vector<u8>* out, u32 value)
{
  for (int i = 0; i < 4; ++i)
    out->push_back(static_cast<u8>(value >> (8 * i)));
}

void PutF32(std::vector<u8>* out, float value)
{
  u32 bits;
  std::memcpy(&bits, &value, sizeof(bits));
  PutU32(out, bits);
}

std::vector<u8> MakeInput(u16 buttons, const std::array<float, 6>& values, float travel = 0,
                          s8 stick_x = 0, s8 stick_y = 0)
{
  std::vector<u8> out{0x02, 0x00};
  PutU16(&out, buttons);
  for (float v : values)
    PutF32(&out, v);
  PutF32(&out, travel);
  out.push_back(static_cast<u8>(stick_x));
  out.push_back(static_cast<u8>(stick_y));
  return out;
}

InputFrame ParseInputOrFail(const std::vector<u8>& payload)
{
  const auto msg = ParseClientMessage(payload);
  EXPECT_TRUE(msg.has_value());
  if (!msg)
    return {};
  EXPECT_TRUE(std::holds_alternative<InputFrame>(*msg));
  return std::holds_alternative<InputFrame>(*msg) ? std::get<InputFrame>(*msg) : InputFrame{};
}
}  // namespace

TEST(PhoneRemoteProtocol, ParsesHello)
{
  std::vector<u8> payload{0x01};
  for (u8 i = 0; i < 16; ++i)
    payload.push_back(i);

  const auto msg = ParseClientMessage(payload);
  ASSERT_TRUE(msg.has_value());
  ASSERT_TRUE(std::holds_alternative<Hello>(*msg));

  ClientId expected;
  for (u8 i = 0; i < 16; ++i)
    expected[i] = i;
  EXPECT_EQ(std::get<Hello>(*msg).id, expected);
}

TEST(PhoneRemoteProtocol, ParsesInput)
{
  const auto payload =
      MakeInput(Button::A | Button::Recenter, {1.5f, -2.0f, 3.0f, 0.25f, -0.5f, 0.75f});
  ASSERT_EQ(payload.size(), 34u);

  const InputFrame frame = ParseInputOrFail(payload);
  EXPECT_EQ(frame.buttons, 0x0801);
  EXPECT_EQ(frame.accel_up, 1.5f);
  EXPECT_EQ(frame.accel_left, -2.0f);
  EXPECT_EQ(frame.accel_forward, 3.0f);
  EXPECT_EQ(frame.gyro_pitch_up, 0.25f);
  EXPECT_EQ(frame.gyro_roll_left, -0.5f);
  EXPECT_EQ(frame.gyro_yaw_left, 0.75f);
}

// The second byte is how long the motion sample lasted, in units of 0.25 ms.
TEST(PhoneRemoteProtocol, InputCarriesSampleDuration)
{
  auto payload = MakeInput(0, {0, 0, 0, 0, 0, 0});
  EXPECT_EQ(ParseInputOrFail(payload).dt, 0.0f);

  payload[1] = 64;
  EXPECT_FLOAT_EQ(ParseInputOrFail(payload).dt, 0.016f);

  payload[1] = 255;
  EXPECT_FLOAT_EQ(ParseInputOrFail(payload).dt, 0.06375f);
}

// After the six motion values comes how far the phone moved forward (+) or back (-), in metres.
TEST(PhoneRemoteProtocol, InputCarriesForwardTravel)
{
  EXPECT_EQ(ParseInputOrFail(MakeInput(0, {0, 0, 0, 0, 0, 0}, -0.125f)).travel_forward, -0.125f);
  EXPECT_EQ(ParseInputOrFail(MakeInput(0, {0, 0, 0, 0, 0, 0}, 50.0f)).travel_forward, MAX_TRAVEL);
  EXPECT_EQ(ParseInputOrFail(MakeInput(0, {0, 0, 0, 0, 0, 0}, -50.0f)).travel_forward, -MAX_TRAVEL);
  EXPECT_FALSE(
      ParseClientMessage(MakeInput(0, {0, 0, 0, 0, 0, 0}, std::numeric_limits<float>::quiet_NaN()))
          .has_value());
  EXPECT_EQ(InputFrame{}.travel_forward, 0.0f);
}

TEST(PhoneRemoteProtocol, ParsesPingAndRtt)
{
  std::vector<u8> ping{0x03};
  PutU32(&ping, 0xAABBCCDD);
  const auto ping_msg = ParseClientMessage(ping);
  ASSERT_TRUE(ping_msg.has_value());
  ASSERT_TRUE(std::holds_alternative<Ping>(*ping_msg));
  EXPECT_EQ(std::get<Ping>(*ping_msg).nonce, 0xAABBCCDDu);

  std::vector<u8> rtt{0x04};
  PutU16(&rtt, 37);
  const auto rtt_msg = ParseClientMessage(rtt);
  ASSERT_TRUE(rtt_msg.has_value());
  ASSERT_TRUE(std::holds_alternative<Rtt>(*rtt_msg));
  EXPECT_EQ(std::get<Rtt>(*rtt_msg).ms, 37);
}

// Settings chosen on the phone: pointer sensitivity in percent, kept within sane bounds.
TEST(PhoneRemoteProtocol, ParsesSettings)
{
  const auto msg = ParseClientMessage(std::vector<u8>{0x05, 60});
  ASSERT_TRUE(msg.has_value());
  ASSERT_TRUE(std::holds_alternative<Settings>(*msg));
  EXPECT_EQ(std::get<Settings>(*msg).pointer_sensitivity, 60);

  EXPECT_EQ(std::get<Settings>(*ParseClientMessage(std::vector<u8>{0x05, 0})).pointer_sensitivity,
            MIN_POINTER_SENSITIVITY);
  EXPECT_EQ(std::get<Settings>(*ParseClientMessage(std::vector<u8>{0x05, 255})).pointer_sensitivity,
            MAX_POINTER_SENSITIVITY);
  EXPECT_FALSE(ParseClientMessage(std::vector<u8>{0x05}).has_value());
  EXPECT_FALSE(ParseClientMessage(std::vector<u8>{0x05, 60, 0}).has_value());
}

TEST(PhoneRemoteProtocol, RejectsWrongSize)
{
  auto input = MakeInput(0, {0, 0, 0, 0, 0, 0});
  auto too_short = input;
  too_short.pop_back();
  auto too_long = input;
  too_long.push_back(0);

  EXPECT_FALSE(ParseClientMessage(too_short).has_value());
  EXPECT_FALSE(ParseClientMessage(too_long).has_value());
  EXPECT_FALSE(ParseClientMessage(std::vector<u8>{}).has_value());
  EXPECT_FALSE(ParseClientMessage(std::vector<u8>{0x01, 0x00}).has_value());
  EXPECT_FALSE(ParseClientMessage(std::vector<u8>{0x03, 0x00}).has_value());
  EXPECT_FALSE(ParseClientMessage(std::vector<u8>{0x04, 0x00}).has_value());
}

TEST(PhoneRemoteProtocol, RejectsUnknownType)
{
  EXPECT_FALSE(ParseClientMessage(std::vector<u8>{0x7F}).has_value());
}

TEST(PhoneRemoteProtocol, InputRejectsNonFinite)
{
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  for (size_t i = 0; i < 6; ++i)
  {
    std::array<float, 6> values{};
    values[i] = nan;
    EXPECT_FALSE(ParseClientMessage(MakeInput(0, values)).has_value()) << "NaN at " << i;
    values[i] = inf;
    EXPECT_FALSE(ParseClientMessage(MakeInput(0, values)).has_value()) << "inf at " << i;
  }
}

TEST(PhoneRemoteProtocol, InputClampsRange)
{
  const InputFrame high = ParseInputOrFail(MakeInput(0, {1000, 0, 0, 100, 0, 0}));
  EXPECT_EQ(high.accel_up, MAX_ACCEL);
  EXPECT_EQ(high.gyro_pitch_up, MAX_GYRO);

  const InputFrame low = ParseInputOrFail(MakeInput(0, {0, -1000, 0, 0, -100, 0}));
  EXPECT_EQ(low.accel_left, -MAX_ACCEL);
  EXPECT_EQ(low.gyro_roll_left, -MAX_GYRO);
}

// The last two bytes are the Nunchuk's stick, signed: right and up are positive.
TEST(PhoneRemoteProtocol, InputCarriesNunchukStick)
{
  const InputFrame frame = ParseInputOrFail(MakeInput(0, {0, 0, 0, 0, 0, 0}, 0, 127, -127));
  EXPECT_EQ(frame.stick_x, 1.0f);
  EXPECT_EQ(frame.stick_y, -1.0f);

  const InputFrame half = ParseInputOrFail(MakeInput(0, {0, 0, 0, 0, 0, 0}, 0, 64, 0));
  EXPECT_NEAR(half.stick_x, 0.504f, 0.001f);
  EXPECT_EQ(half.stick_y, 0.0f);

  // -128 has no positive counterpart: it is full deflection, not more.
  EXPECT_EQ(ParseInputOrFail(MakeInput(0, {0, 0, 0, 0, 0, 0}, 0, -128, 0)).stick_x, -1.0f);
  EXPECT_EQ(InputFrame{}.stick_x, 0.0f);
}

// All sixteen bits are buttons now: the Wii Remote's, Recenter and the Nunchuk's.
TEST(PhoneRemoteProtocol, InputKeepsNunchukButtonBits)
{
  const InputFrame frame = ParseInputOrFail(MakeInput(
      Button::NunchukC | Button::NunchukZ | Button::NunchukShake | Button::NunchukAttached,
      {0, 0, 0, 0, 0, 0}));
  EXPECT_EQ(frame.buttons, 0xF000);
}

TEST(PhoneRemoteProtocol, BuildsServerMessages)
{
  EXPECT_EQ(BuildSlot(2), (std::vector<u8>{0x81, 2}));
  EXPECT_EQ(BuildFull(), (std::vector<u8>{0x82}));
  EXPECT_EQ(BuildRumble(true), (std::vector<u8>{0x83, 1}));
  EXPECT_EQ(BuildRumble(false), (std::vector<u8>{0x83, 0}));
  EXPECT_EQ(BuildPong(0xAABBCCDD), (std::vector<u8>{0x84, 0xDD, 0xCC, 0xBB, 0xAA}));
  EXPECT_EQ(BuildReplaced(), (std::vector<u8>{0x85}));
  EXPECT_EQ(BuildReleased(), (std::vector<u8>{0x86}));
}

// Speaker: type, volume, sample rate (u16 LE), then the samples (s16 LE).
TEST(PhoneRemoteProtocol, BuildsSpeaker)
{
  const std::array<s16, 3> samples{1, -2, 0x1234};
  EXPECT_EQ(BuildSpeaker(6000, 200, samples),
            (std::vector<u8>{0x87, 200, 0x70, 0x17, 0x01, 0x00, 0xFE, 0xFF, 0x34, 0x12}));

  // The largest message still fits in one unfragmented WebSocket frame.
  const std::array<s16, MAX_SPEAKER_SAMPLES> full{};
  EXPECT_LE(BuildSpeaker(3000, 255, full).size(), 125u);
}

TEST(PhoneRemoteProtocol, DefaultFrameIsNeutral)
{
  const InputFrame frame{};
  EXPECT_EQ(frame.buttons, 0);
  EXPECT_EQ(frame.accel_up, NEUTRAL_ACCEL_UP);
  EXPECT_EQ(frame.accel_left, 0.0f);
  EXPECT_EQ(frame.accel_forward, 0.0f);
  EXPECT_EQ(frame.gyro_pitch_up, 0.0f);
  EXPECT_EQ(frame.gyro_roll_left, 0.0f);
  EXPECT_EQ(frame.gyro_yaw_left, 0.0f);
}
