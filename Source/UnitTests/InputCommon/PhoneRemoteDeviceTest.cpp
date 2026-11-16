// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "InputCommon/ControllerInterface/PhoneRemote/PhoneRemote.h"
#include "InputCommon/ControllerInterface/PhoneRemote/SlotIO.h"

using namespace ciface::PhoneRemote;

namespace
{
const std::vector<std::string> INPUT_NAMES{
    "A",
    "B",
    "1",
    "2",
    "-",
    "+",
    "Home",
    "Up",
    "Down",
    "Left",
    "Right",
    "Recenter",
    "Accel Up",
    "Accel Down",
    "Accel Left",
    "Accel Right",
    "Accel Forward",
    "Accel Backward",
    "Gyro Pitch Up",
    "Gyro Pitch Down",
    "Gyro Roll Left",
    "Gyro Roll Right",
    "Gyro Yaw Left",
    "Gyro Yaw Right",
};

double State(const Device& device, std::string_view name)
{
  const auto* input = device.FindInput(name);
  EXPECT_NE(input, nullptr) << name;
  return input ? input->GetState() : -999;
}
}  // namespace

TEST(PhoneRemoteDevice, NameAndSource)
{
  Device device(2, std::make_shared<SlotIO>());
  EXPECT_EQ(device.GetName(), "Phone 3");
  EXPECT_EQ(device.GetSource(), "PhoneRemote");
  EXPECT_EQ(device.GetPreferredId(), 0);
}

TEST(PhoneRemoteDevice, ExposesAllControls)
{
  Device device(0, std::make_shared<SlotIO>());
  for (const auto& name : INPUT_NAMES)
    EXPECT_NE(device.FindInput(name), nullptr) << name;
  EXPECT_NE(device.FindOutput("Motor"), nullptr);
}

TEST(PhoneRemoteDevice, MotionInputsAreNotDetectable)
{
  Device device(0, std::make_shared<SlotIO>());
  EXPECT_TRUE(device.FindInput("A")->IsDetectable());
  EXPECT_FALSE(device.FindInput("Accel Up")->IsDetectable());
  EXPECT_FALSE(device.FindInput("Gyro Yaw Left")->IsDetectable());
}

TEST(PhoneRemoteDevice, ButtonsFollowFrameAfterUpdateInput)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  InputFrame frame;
  frame.buttons = Button::A | Button::Right;
  io->SetFrame(frame);
  EXPECT_EQ(State(device, "A"), 0.0);

  device.UpdateInput();
  EXPECT_EQ(State(device, "A"), 1.0);
  EXPECT_EQ(State(device, "Right"), 1.0);
  EXPECT_EQ(State(device, "B"), 0.0);
}

TEST(PhoneRemoteDevice, MotionPairsAreSigned)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  InputFrame frame;
  frame.accel_up = 3;
  frame.gyro_yaw_left = -2;
  io->SetFrame(frame);
  device.UpdateInput();

  EXPECT_DOUBLE_EQ(State(device, "Accel Up"), 3);
  EXPECT_DOUBLE_EQ(State(device, "Accel Down"), -3);
  EXPECT_DOUBLE_EQ(State(device, "Gyro Yaw Left"), -2);
  EXPECT_DOUBLE_EQ(State(device, "Gyro Yaw Right"), 2);
}

TEST(PhoneRemoteDevice, NeutralFrameReportsGravityOnly)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  InputFrame busy;
  busy.buttons = Button::B;
  busy.gyro_pitch_up = 1;
  io->SetFrame(busy);
  device.UpdateInput();

  io->SetNeutral();
  device.UpdateInput();
  EXPECT_FLOAT_EQ(State(device, "Accel Up"), NEUTRAL_ACCEL_UP);
  EXPECT_EQ(State(device, "Accel Left"), 0.0);
  EXPECT_EQ(State(device, "Gyro Pitch Up"), 0.0);
  for (const char* button :
       {"A", "B", "1", "2", "-", "+", "Home", "Up", "Down", "Left", "Right", "Recenter"})
  {
    EXPECT_EQ(State(device, button), 0.0) << button;
  }
}

TEST(PhoneRemoteDevice, MotorDrivesRumbleSink)
{
  auto io = std::make_shared<SlotIO>();
  std::vector<bool> calls;
  io->SetRumbleSink([&](bool on) { calls.push_back(on); });

  Device device(0, io);
  auto* motor = device.FindOutput("Motor");
  ASSERT_NE(motor, nullptr);

  motor->SetState(1.0);
  EXPECT_EQ(calls, (std::vector<bool>{true}));
  motor->SetState(1.0);
  EXPECT_EQ(calls, (std::vector<bool>{true}));
  motor->SetState(0.0);
  EXPECT_EQ(calls, (std::vector<bool>{true, false}));
}

TEST(PhoneRemoteApi, PairingUrlCarriesTokenInFragment)
{
  EXPECT_EQ(BuildPairingUrl("192.168.1.101", 8443, "abc123"),
            "https://192.168.1.101:8443/#t=abc123");
}

TEST(PhoneRemoteApi, PairingUrlBracketsIpv6)
{
  EXPECT_EQ(BuildPairingUrl("2804:18:6076:4e19::1", 8443, "abc"),
            "https://[2804:18:6076:4e19::1]:8443/#t=abc");
}

TEST(PhoneRemoteApi, OnlyReachableAddressesAreOffered)
{
  // Addresses a phone on the same network can reach.
  EXPECT_TRUE(IsReachableAddress("192.168.1.101"));
  EXPECT_TRUE(IsReachableAddress("172.20.10.2"));
  EXPECT_TRUE(IsReachableAddress("2804:18:6076:4e19:14e8:ed57:95aa:2da1"));
  EXPECT_TRUE(IsReachableAddress("fd12:3456::1"));

  // Loopback, link-local (needs a zone id browsers do not accept) and the 464XLAT address
  // macOS creates on IPv6-only networks such as an iPhone hotspot.
  EXPECT_FALSE(IsReachableAddress("127.0.0.1"));
  EXPECT_FALSE(IsReachableAddress("169.254.10.20"));
  EXPECT_FALSE(IsReachableAddress("192.0.0.2"));
  EXPECT_FALSE(IsReachableAddress("192.0.0.7"));
  EXPECT_FALSE(IsReachableAddress("::1"));
  EXPECT_FALSE(IsReachableAddress("fe80::8db:524:553f:207e"));
  EXPECT_FALSE(IsReachableAddress(""));

  // 192.0.0.8 and up are outside the 192.0.0.0/29 translation range.
  EXPECT_TRUE(IsReachableAddress("192.0.0.8"));
}

TEST(PhoneRemoteApi, DeviceNameMatchesProfileDevice)
{
  EXPECT_EQ(GetDeviceQualifiedName(0), "PhoneRemote/0/Phone 1");
  EXPECT_EQ(GetDeviceQualifiedName(3), "PhoneRemote/0/Phone 4");
}

TEST(PhoneRemoteApi, StartWithoutBackendFails)
{
  std::string error;
  EXPECT_FALSE(Start(8443, &error));
  EXPECT_FALSE(error.empty());
  EXPECT_FALSE(GetStatus().running);
}
