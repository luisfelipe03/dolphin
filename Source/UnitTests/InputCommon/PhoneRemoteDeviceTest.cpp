// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Common/MathUtil.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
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
    "Push",
    "Pull",
    "Attached Extension",
    "Nunchuk C",
    "Nunchuk Z",
    "Nunchuk Shake",
    "Nunchuk X+",
    "Nunchuk X-",
    "Nunchuk Y+",
    "Nunchuk Y-",
};

constexpr double SAMPLE_DT = 0.016;

// A motion sample lasting SAMPLE_DT.
InputFrame Motion(float gyro_yaw_left, float accel_forward = 0)
{
  InputFrame frame;
  frame.gyro_yaw_left = gyro_yaw_left;
  frame.accel_forward = accel_forward;
  frame.dt = static_cast<float>(SAMPLE_DT);
  return frame;
}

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

// How far the phone moved forward or back becomes two 0..1 inputs, full at TRAVEL_RANGE.
TEST(PhoneRemoteDevice, TravelBecomesPushAndPull)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  InputFrame frame;
  frame.travel_forward = -TRAVEL_RANGE / 2;
  io->SetFrame(frame);
  device.UpdateInput();
  EXPECT_NEAR(State(device, "Pull"), 0.5, 1e-6);
  EXPECT_EQ(State(device, "Push"), 0.0);

  frame.travel_forward = TRAVEL_RANGE * 3;
  io->SetFrame(frame);
  device.UpdateInput();
  EXPECT_EQ(State(device, "Push"), 1.0);
  EXPECT_EQ(State(device, "Pull"), 0.0);

  // A phone that left: no travel.
  io->SetNeutral();
  device.UpdateInput();
  EXPECT_EQ(State(device, "Push"), 0.0);
  EXPECT_EQ(State(device, "Pull"), 0.0);
}

// Pointer sensitivity changes how much the pointer moves per degree of rotation: the camera's
// field of view widens (in tangent, so it is exact at the centre of the screen) and the yaw
// range grows so the screen edges stay reachable.
TEST(PhoneRemotePointer, SensitivityScalesTheCameraAndTheYawRange)
{
  const auto half_tan = [](double degrees) {
    return std::tan(MathUtil::DegreesToRadians(degrees / 2));
  };

  const PointerTuning same = GetPointerTuning(100, 42, 31.5, 25);
  EXPECT_NEAR(same.fov_x, 42, 1e-9);
  EXPECT_NEAR(same.fov_y, 31.5, 1e-9);
  EXPECT_NEAR(same.total_yaw, 25, 1e-9);

  // Half the sensitivity: twice the rotation for the same pointer movement.
  const PointerTuning fine = GetPointerTuning(50, 42, 31.5, 25);
  EXPECT_NEAR(half_tan(fine.fov_x), 2 * half_tan(42), 1e-9);
  EXPECT_NEAR(half_tan(fine.fov_y), 2 * half_tan(31.5), 1e-9);
  EXPECT_NEAR(fine.total_yaw, 50, 1e-9);

  // Double: half the rotation. The yaw range is not narrowed.
  const PointerTuning fast = GetPointerTuning(200, 42, 31.5, 25);
  EXPECT_NEAR(half_tan(fast.fov_x), half_tan(42) / 2, 1e-9);
  EXPECT_NEAR(fast.total_yaw, 25, 1e-9);

  // Out-of-range values are brought back into range rather than trusted.
  EXPECT_NEAR(GetPointerTuning(0, 42, 31.5, 25).fov_x,
              GetPointerTuning(MIN_POINTER_SENSITIVITY, 42, 31.5, 25).fov_x, 1e-9);
  EXPECT_LT(GetPointerTuning(MIN_POINTER_SENSITIVITY, 42, 31.5, 25).fov_x, 180);
}

// In the page's Nunchuk layout the phone reports a Nunchuk as plugged in (extension number 1, the
// value the emulated Wii Remote's extension setting takes), its buttons and its stick.
TEST(PhoneRemoteDevice, NunchukLayoutAttachesANunchuk)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  InputFrame frame;
  io->SetFrame(frame);
  device.UpdateInput();
  EXPECT_EQ(State(device, "Attached Extension"), 0.0);

  frame.buttons = Button::NunchukAttached | Button::NunchukZ;
  frame.stick_x = -0.5f;
  frame.stick_y = 1.0f;
  io->SetFrame(frame);
  device.UpdateInput();
  EXPECT_EQ(State(device, "Attached Extension"), 1.0);
  EXPECT_EQ(State(device, "Nunchuk Z"), 1.0);
  EXPECT_EQ(State(device, "Nunchuk C"), 0.0);
  EXPECT_EQ(State(device, "Nunchuk Shake"), 0.0);
  EXPECT_EQ(State(device, "Nunchuk X-"), 0.5);
  EXPECT_EQ(State(device, "Nunchuk X+"), 0.0);
  EXPECT_EQ(State(device, "Nunchuk Y+"), 1.0);
  EXPECT_EQ(State(device, "Nunchuk Y-"), 0.0);

  // A phone that left unplugs it.
  io->SetNeutral();
  device.UpdateInput();
  EXPECT_EQ(State(device, "Attached Extension"), 0.0);
  EXPECT_EQ(State(device, "Nunchuk Y+"), 0.0);
}

// The computer's Bonjour name is offered next to its addresses: unlike them it does not change
// when the router hands out a new address, which matters for a controller saved to a phone.
TEST(PhoneRemoteAddresses, BonjourNameFromHostName)
{
  EXPECT_EQ(ToBonjourName("MacBook-de-Ana.local"), "MacBook-de-Ana.local");
  EXPECT_EQ(ToBonjourName("macbook"), "macbook.local");
  // Names from other domains do not resolve by Bonjour, and odd characters have no place in a
  // URL: offer nothing.
  EXPECT_EQ(ToBonjourName("server.example.com"), "");
  EXPECT_EQ(ToBonjourName("bad name.local"), "");
  EXPECT_EQ(ToBonjourName("a/b"), "");
  EXPECT_EQ(ToBonjourName(""), "");
  EXPECT_EQ(ToBonjourName(".local"), "");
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

  io->SetFrame(Motion(-2, 3));
  device.UpdateInput(SAMPLE_DT);

  EXPECT_DOUBLE_EQ(State(device, "Accel Forward"), 3);
  EXPECT_DOUBLE_EQ(State(device, "Accel Backward"), -3);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), -2, 1e-6);
  EXPECT_NEAR(State(device, "Gyro Yaw Right"), 2, 1e-6);
}

// Two samples arriving between two polls: the rotation of both must be reported, not just the
// last one, or gyro pointing drifts.
TEST(PhoneRemoteDevice, RotationOfEverySampleIsKept)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  io->SetFrame(Motion(3));
  io->SetFrame(Motion(1));
  device.UpdateInput(2 * SAMPLE_DT);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), 2, 1e-6);  // (3 + 1) * SAMPLE_DT over 2 * SAMPLE_DT

  // Nothing new arrived: no rotation is reported twice.
  device.UpdateInput(SAMPLE_DT);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), 0, 1e-6);
}

// Polls faster than the phone samples: each sample is spread over its own duration.
TEST(PhoneRemoteDevice, SampleIsSpreadOverItsDuration)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  io->SetFrame(Motion(2));
  for (int i = 0; i < 4; ++i)
  {
    device.UpdateInput(SAMPLE_DT / 4);
    EXPECT_NEAR(State(device, "Gyro Yaw Left"), 2, 1e-4) << "poll " << i;
  }
  device.UpdateInput(SAMPLE_DT / 4);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), 0, 1e-4);
}

// A burst after a network stall must not turn into lasting lag: the backlog is flushed.
TEST(PhoneRemoteDevice, LargeBacklogIsFlushed)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  for (int i = 0; i < 10; ++i)
    io->SetFrame(Motion(1));
  device.UpdateInput(SAMPLE_DT);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), 10,
              1e-4);  // all 10 * SAMPLE_DT of rotation, in one SAMPLE_DT
  device.UpdateInput(SAMPLE_DT);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), 0, 1e-4);
}

// A channel that was not polled for a while (emulation paused) must not replay what the phone
// did meanwhile: the pointer would jump when the game resumes.
TEST(PhoneRemoteDevice, RotationFromBeforeALongPauseIsDropped)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  io->SetFrame(Motion(2));
  device.UpdateInput(SAMPLE_DT);

  for (int i = 0; i < 5; ++i)
    io->SetFrame(Motion(3));
  device.UpdateInput(1.0);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), 0, 1e-6);

  // Back to normal afterwards.
  io->SetFrame(Motion(2));
  device.UpdateInput(SAMPLE_DT);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), 2, 1e-6);
}

// The swing peak may sit in a sample that a newer one replaced before the poll.
TEST(PhoneRemoteDevice, AccelerationPeakIsNotLost)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  io->SetFrame(Motion(0, 30));
  io->SetFrame(Motion(0, 0));
  device.UpdateInput(2 * SAMPLE_DT);
  EXPECT_DOUBLE_EQ(State(device, "Accel Forward"), 30);

  // With nothing new, the latest sample stands.
  device.UpdateInput(SAMPLE_DT);
  EXPECT_DOUBLE_EQ(State(device, "Accel Forward"), 0);
}

// Buttons-only frames carry no duration and must not add rotation.
TEST(PhoneRemoteDevice, ButtonFramesAddNoRotation)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  InputFrame frame = Motion(5);
  frame.dt = 0;
  frame.buttons = Button::A;
  io->SetFrame(frame);
  device.UpdateInput(SAMPLE_DT);
  EXPECT_EQ(State(device, "A"), 1.0);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), 0, 1e-6);
}

// Each input channel (hotkeys, emulated Bluetooth, ...) polls at its own rate and must see all
// of the rotation.
TEST(PhoneRemoteDevice, ChannelsAreIndependent)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);
  io->SetFrame(Motion(2));

  ControllerInterface::SetCurrentInputChannel(ciface::InputChannel::Host);
  device.UpdateInput(SAMPLE_DT);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), 2, 1e-6);

  ControllerInterface::SetCurrentInputChannel(ciface::InputChannel::Bluetooth);
  device.UpdateInput(SAMPLE_DT);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), 2, 1e-6);

  ControllerInterface::SetCurrentInputChannel(ciface::InputChannel::Host);
  EXPECT_NEAR(State(device, "Gyro Yaw Left"), 2, 1e-6);
}

TEST(PhoneRemoteDevice, NeutralFrameReportsGravityOnly)
{
  auto io = std::make_shared<SlotIO>();
  Device device(0, io);

  InputFrame busy = Motion(5);
  busy.buttons = Button::B;
  io->SetFrame(busy);
  device.UpdateInput(SAMPLE_DT / 4);

  // Rotation still waiting to be reported is dropped too.
  io->SetNeutral();
  device.UpdateInput(SAMPLE_DT);
  EXPECT_EQ(State(device, "Gyro Yaw Left"), 0.0);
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
