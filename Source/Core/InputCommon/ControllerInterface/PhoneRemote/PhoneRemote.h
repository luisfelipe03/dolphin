// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Phones on the local network as Wii Remotes: each phone opens a web page served by Dolphin and
// streams buttons, accelerometer and gyroscope over a WebSocket.

#pragma once

#include <array>
#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Common/CommonTypes.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/ControllerInterface/CoreDevice.h"
#include "InputCommon/ControllerInterface/InputBackend.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Protocol.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Server.h"
#include "InputCommon/ControllerInterface/PhoneRemote/SlotIO.h"

namespace ciface::PhoneRemote
{
constexpr char SOURCE_NAME[] = "PhoneRemote";
constexpr u16 DEFAULT_PORT = 8443;

// One phone slot, exposed as "PhoneRemote/0/Phone <slot + 1>".
class Device final : public Core::Device
{
public:
  Device(int slot, std::shared_ptr<SlotIO> io);

  std::string GetName() const override;
  std::string GetSource() const override;
  std::optional<int> GetPreferredId() const override;
  int GetSortPriority() const override;
  Core::DeviceRemoval UpdateInput() override;
  // Same, with the time since this input channel's previous update given explicitly.
  void UpdateInput(double elapsed_seconds);

  // What the inputs report on the calling thread's input channel.
  const InputFrame& GetState() const;

private:
  // Dolphin polls devices from several "input channels" (hotkeys, emulated Bluetooth, ...) at
  // different rates. Each one keeps its own account of the rotation it still has to report, the
  // same way relative mouse input does.
  struct ChannelState
  {
    InputFrame state;
    u64 epoch = 0;
    u64 sequence = 0;
    // Rotation (rad) received but not reported yet, and the time (s) it spans.
    std::array<double, 3> pending_rotation{};
    double pending_time = 0;
    std::chrono::steady_clock::time_point last_update{};
    bool updated = false;
  };

  const int m_slot;
  const std::shared_ptr<SlotIO> m_io;
  std::array<ChannelState, static_cast<size_t>(ciface::InputChannel::Count)> m_channels;
};

std::unique_ptr<ciface::InputBackend> CreateInputBackend(ControllerInterface* controller_interface);

// API for the UI. Safe to call from any thread. Without a live backend, Start() fails.
struct Status
{
  bool running = false;
  u16 port = 0;
  // Goes in the QR code URL as "#t=<pairing_token>". New on every Start().
  std::string pairing_token;
  std::array<SlotStatus, NUM_SLOTS> slot_status{};
};

bool Start(u16 port, std::string* error);
void Stop();
Status GetStatus();
void ReleaseSlot(int slot);
enum class RenewResult
{
  // The new code is stored and will be used from now on.
  Stored,
  // The new code could not be stored. The old one is gone; the new one is used until Dolphin
  // closes, and another is made next time.
  MemoryOnly,
  // The new code could not be stored and the old one could not be removed either. The new one
  // is used until Dolphin closes, but the old one comes back after that.
  OldCodeRemains,
};
// Throws the pairing code away and makes a new one. A running server restarts with it, which
// disconnects every phone: they have to scan the new QR code.
RenewResult RenewPairingCode();
// The Bonjour (mDNS) name for a host name: "name.local", or empty if it has none. Unlike an
// address it stays the same when the network hands the computer a new one.
std::string ToBonjourName(std::string_view host_name);
// This computer's Bonjour name, or empty.
std::string GetBonjourName();

// Settings of the emulated Wii Remote's gyro pointer, in degrees.
struct PointerTuning
{
  double fov_x;
  double fov_y;
  double total_yaw;
};
// The tuning for a pointer sensitivity in percent, given the defaults (what 100% means). Lower
// sensitivity = the pointer moves less for the same rotation, for finer aim.
PointerTuning GetPointerTuning(u8 sensitivity_percent, double default_fov_x, double default_fov_y,
                               double default_total_yaw);

// Travel that makes the "Push" / "Pull" inputs read 1: a short, comfortable arm movement.
constexpr float TRAVEL_RANGE = 0.15f;

// Sends Wii Remote speaker audio (mono, `volume` from 0 to 255) to the phone in `slot`. Returns
// false when there is no phone there, so the caller can play the audio on the computer instead.
bool PushSpeakerSamples(int slot, std::span<const s16> samples, u32 sample_rate, u8 volume);
// Addresses of the interfaces that are up that a phone on the same network can reach: IPv4
// first, then IPv6 (see IsReachableAddress).
std::vector<std::string> GetLocalAddresses();
// False for loopback, link-local (IPv6 link-local needs a zone id that browsers reject) and the
// 192.0.0.0/29 range macOS uses for 464XLAT on IPv6-only networks such as some iPhone hotspots.
bool IsReachableAddress(std::string_view ip);

// What the QR code encodes: "https://<ip>:<port>/#t=<token>". The token stays in the fragment,
// which the browser never sends when loading the page.
std::string BuildPairingUrl(std::string_view ip, u16 port, std::string_view token);
// "PhoneRemote/0/Phone <slot + 1>", as used for the Device key of a mapping profile.
std::string GetDeviceQualifiedName(int slot);
}  // namespace ciface::PhoneRemote
