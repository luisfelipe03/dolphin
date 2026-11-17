// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/ControllerInterface/PhoneRemote/PhoneRemote.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <string_view>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <unistd.h>

#include <fmt/format.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/MathUtil.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Certificate.h"

namespace ciface::PhoneRemote
{
namespace
{
class ButtonInput final : public Core::Device::Input
{
public:
  ButtonInput(const char* name, const Device& device, u16 mask)
      : m_name(name), m_device(device), m_mask(mask)
  {
  }
  std::string GetName() const override { return m_name; }
  ControlState GetState() const override
  {
    return (m_device.GetState().buttons & m_mask) != 0 ? 1.0 : 0.0;
  }

private:
  const char* const m_name;
  const Device& m_device;
  const u16 m_mask;
};

// One direction of a signed motion axis. Units are m/s^2 or rad/s, like other motion backends.
class MotionInput final : public Core::Device::Input
{
public:
  MotionInput(const char* name, const Device& device, float InputFrame::* value, ControlState sign)
      : m_name(name), m_device(device), m_value(value), m_sign(sign)
  {
  }
  std::string GetName() const override { return m_name; }
  ControlState GetState() const override { return m_sign * (m_device.GetState().*m_value); }
  bool IsDetectable() const override { return false; }

private:
  const char* const m_name;
  const Device& m_device;
  float InputFrame::* const m_value;
  const ControlState m_sign;
};

// Forward (sign +1) or backward (sign -1) travel as a 0..1 input.
class TravelInput final : public Core::Device::Input
{
public:
  TravelInput(const char* name, const Device& device, ControlState sign)
      : m_name(name), m_device(device), m_sign(sign)
  {
  }
  std::string GetName() const override { return m_name; }
  ControlState GetState() const override
  {
    return std::clamp(m_sign * m_device.GetState().travel_forward / TRAVEL_RANGE, 0.0, 1.0);
  }
  bool IsDetectable() const override { return false; }

private:
  const char* const m_name;
  const Device& m_device;
  const ControlState m_sign;
};

// One direction of the Nunchuk stick as a 0..1 input.
class StickInput final : public Core::Device::Input
{
public:
  StickInput(const char* name, const Device& device, float InputFrame::* value, ControlState sign)
      : m_name(name), m_device(device), m_value(value), m_sign(sign)
  {
  }
  std::string GetName() const override { return m_name; }
  ControlState GetState() const override
  {
    return std::clamp(m_sign * (m_device.GetState().*m_value), 0.0, 1.0);
  }

private:
  const char* const m_name;
  const Device& m_device;
  float InputFrame::* const m_value;
  const ControlState m_sign;
};

class MotorOutput final : public Core::Device::Output
{
public:
  explicit MotorOutput(SlotIO& io) : m_io(io) {}
  std::string GetName() const override { return "Motor"; }
  void SetState(ControlState state) override { m_io.SetRumble(state > 0.5); }

private:
  SlotIO& m_io;
};

// Pending rotation spanning more than this is reported at once instead of being played back.
constexpr double MAX_BACKLOG = 0.05;
// Longest interval between two updates that still counts as continuous polling.
constexpr double MAX_POLL_GAP = 0.1;

class InputBackend;

// The live backend, for the free functions used by the UI.
std::mutex s_backend_mutex;
InputBackend* s_backend = nullptr;

class InputBackend final : public ciface::InputBackend
{
public:
  explicit InputBackend(ControllerInterface* controller_interface)
      : ciface::InputBackend(controller_interface)
  {
    for (auto& slot : m_slots)
      slot = std::make_shared<SlotIO>();

    std::lock_guard lock(s_backend_mutex);
    s_backend = this;
  }

  ~InputBackend() override
  {
    {
      std::lock_guard lock(s_backend_mutex);
      s_backend = nullptr;
    }
    StopServer();
  }

  void PopulateDevices() override
  {
    RemoveAllDevices();
    for (int i = 0; i < NUM_SLOTS; ++i)
    {
      if (m_has_device[i])
        GetControllerInterface().AddDevice(std::make_shared<Device>(i, m_slots[i]));
    }
  }

  bool StartServer(u16 port, std::string* error)
  {
    std::lock_guard lock(m_server_mutex);
    if (m_server && m_server->GetPort() == port)
      return true;
    StopServerLocked();
    return StartServerLocked(port, error);
  }

  bool StartServerLocked(u16 port, std::string* error)
  {
    const auto certificate =
        LoadOrCreateCertificate(File::GetUserPath(D_CONFIG_IDX) + "PhoneRemote" DIR_SEP);
    if (!certificate)
    {
      *error = "Could not create the TLS certificate.";
      return false;
    }

    ServerConfig config;
    config.port = port;
    config.web_root = File::GetSysDirectory() + "PhoneRemote" DIR_SEP;
    config.certificate = *certificate;
    // Kept across restarts when possible; a fresh one otherwise. After a renewal that could not
    // be stored, the code in memory is the only valid one.
    config.pairing_token =
        !m_unsaved_token.empty() ?
            m_unsaved_token :
            LoadOrCreatePairingToken(File::GetUserPath(D_CONFIG_IDX) + "PhoneRemote" DIR_SEP)
                .value_or(GeneratePairingToken());
    const std::string pairing_token = config.pairing_token;

    auto server =
        std::make_unique<Server>(std::move(config), m_slots,
                                 [this](int slot, SlotState state) { OnSlotChange(slot, state); });
    if (!server->Start(error))
      return false;

    m_server = std::move(server);
    m_pairing_token = pairing_token;
    return true;
  }

  RenewResult RenewPairingCode()
  {
    std::lock_guard lock(m_server_mutex);
    const u16 port = m_server ? m_server->GetPort() : 0;
    StopServerLocked();

    const std::string dir = File::GetUserPath(D_CONFIG_IDX) + "PhoneRemote" DIR_SEP;
    RenewResult result = RenewResult::Stored;
    if (const std::optional<std::string> token = RenewPairingToken(dir))
    {
      m_unsaved_token.clear();
    }
    else
    {
      // Could not write the new code. From here on this session uses a code kept in memory
      // and never reads the stored one again, whether or not the old file could be removed.
      m_unsaved_token = GeneratePairingToken();
      const std::string path = dir + "pairing_token";
      File::Delete(path);
      result = File::Exists(path) ? RenewResult::OldCodeRemains : RenewResult::MemoryOnly;
    }

    std::string error;
    if (port != 0)
      StartServerLocked(port, &error);
    return result;
  }

  void StopServer()
  {
    std::lock_guard lock(m_server_mutex);
    StopServerLocked();
  }

  Status GetServerStatus() const
  {
    std::lock_guard lock(m_server_mutex);
    Status status;
    if (!m_server)
      return status;
    status.running = true;
    status.port = m_server->GetPort();
    status.pairing_token = m_pairing_token;
    status.slot_status = m_server->GetStatus();
    return status;
  }

  bool PushSpeaker(int slot, std::span<const s16> samples, u32 sample_rate, u8 volume)
  {
    return m_slots[slot]->PushSpeaker(sample_rate, volume, samples);
  }

  void ReleaseServerSlot(int slot)
  {
    std::lock_guard lock(m_server_mutex);
    if (m_server)
      m_server->ReleaseSlot(slot);
  }

private:
  void StopServerLocked()
  {
    if (!m_server)
      return;
    // Server::Stop() does not report slot changes, so the devices are removed here.
    m_server->Stop();
    m_server.reset();
    for (auto& has_device : m_has_device)
      has_device = false;
    RemoveAllDevices();
  }

  // Runs on a server thread. Must not take m_server_mutex: StopServer() holds it while joining
  // the server threads.
  void OnSlotChange(int slot, SlotState state)
  {
    // The check and the change happen under ControllerInterface's device population lock, the
    // one PopulateDevices() runs under, so a refresh cannot slip in between and leave a second
    // device for the same phone.
    GetControllerInterface().PlatformPopulateDevices([this, slot, state] {
      if (state == SlotState::Connected && !m_has_device[slot].exchange(true))
      {
        GetControllerInterface().AddDevice(std::make_shared<Device>(slot, m_slots[slot]));
      }
      else if (state == SlotState::Free && m_has_device[slot].exchange(false))
      {
        const std::string name = fmt::format("Phone {}", slot + 1);
        GetControllerInterface().RemoveDevice([&name](const auto* device) {
          return device->GetSource() == SOURCE_NAME && device->GetName() == name;
        });
      }
    });
  }

  void RemoveAllDevices()
  {
    GetControllerInterface().RemoveDevice(
        [](const auto* device) { return device->GetSource() == SOURCE_NAME; });
  }

  std::array<std::shared_ptr<SlotIO>, NUM_SLOTS> m_slots;
  // Whether a slot currently has a device registered. Reconnecting slots keep theirs.
  std::array<std::atomic<bool>, NUM_SLOTS> m_has_device{};

  mutable std::mutex m_server_mutex;
  std::unique_ptr<Server> m_server;
  std::string m_pairing_token;
  // Set when a renewed pairing code could not be stored: used instead of the stored one.
  std::string m_unsaved_token;
};
}  // namespace

Device::Device(int slot, std::shared_ptr<SlotIO> io) : m_slot(slot), m_io(std::move(io))
{
  using enum Button;
  AddInput(new ButtonInput("A", *this, A));
  AddInput(new ButtonInput("B", *this, B));
  AddInput(new ButtonInput("1", *this, One));
  AddInput(new ButtonInput("2", *this, Two));
  AddInput(new ButtonInput("-", *this, Minus));
  AddInput(new ButtonInput("+", *this, Plus));
  AddInput(new ButtonInput("Home", *this, Home));
  AddInput(new ButtonInput("Up", *this, Up));
  AddInput(new ButtonInput("Down", *this, Down));
  AddInput(new ButtonInput("Left", *this, Left));
  AddInput(new ButtonInput("Right", *this, Right));
  AddInput(new ButtonInput("Recenter", *this, Recenter));

  AddInput(new MotionInput("Accel Up", *this, &InputFrame::accel_up, 1));
  AddInput(new MotionInput("Accel Down", *this, &InputFrame::accel_up, -1));
  AddInput(new MotionInput("Accel Left", *this, &InputFrame::accel_left, 1));
  AddInput(new MotionInput("Accel Right", *this, &InputFrame::accel_left, -1));
  AddInput(new MotionInput("Accel Forward", *this, &InputFrame::accel_forward, 1));
  AddInput(new MotionInput("Accel Backward", *this, &InputFrame::accel_forward, -1));

  AddInput(new MotionInput("Gyro Pitch Up", *this, &InputFrame::gyro_pitch_up, 1));
  AddInput(new MotionInput("Gyro Pitch Down", *this, &InputFrame::gyro_pitch_up, -1));
  AddInput(new MotionInput("Gyro Roll Left", *this, &InputFrame::gyro_roll_left, 1));
  AddInput(new MotionInput("Gyro Roll Right", *this, &InputFrame::gyro_roll_left, -1));
  AddInput(new MotionInput("Gyro Yaw Left", *this, &InputFrame::gyro_yaw_left, 1));
  AddInput(new MotionInput("Gyro Yaw Right", *this, &InputFrame::gyro_yaw_left, -1));

  AddInput(new TravelInput("Push", *this, 1));
  AddInput(new TravelInput("Pull", *this, -1));

  // Reads 1 with the Nunchuk layout on screen: the number of the Nunchuk among the emulated
  // Wii Remote's extensions, so a profile can map its extension setting straight to this.
  AddInput(new ButtonInput("Attached Extension", *this, NunchukAttached));
  AddInput(new ButtonInput("Nunchuk C", *this, NunchukC));
  AddInput(new ButtonInput("Nunchuk Z", *this, NunchukZ));
  AddInput(new ButtonInput("Nunchuk Shake", *this, NunchukShake));
  AddInput(new StickInput("Nunchuk X+", *this, &InputFrame::stick_x, 1));
  AddInput(new StickInput("Nunchuk X-", *this, &InputFrame::stick_x, -1));
  AddInput(new StickInput("Nunchuk Y+", *this, &InputFrame::stick_y, 1));
  AddInput(new StickInput("Nunchuk Y-", *this, &InputFrame::stick_y, -1));

  AddOutput(new MotorOutput(*m_io));
}

const InputFrame& Device::GetState() const
{
  return m_channels[static_cast<size_t>(ControllerInterface::GetCurrentInputChannel())].state;
}

std::string Device::GetName() const
{
  return fmt::format("Phone {}", m_slot + 1);
}

std::string Device::GetSource() const
{
  return SOURCE_NAME;
}

std::optional<int> Device::GetPreferredId() const
{
  return 0;
}

int Device::GetSortPriority() const
{
  return -5;
}

Core::DeviceRemoval Device::UpdateInput()
{
  ChannelState& channel =
      m_channels[static_cast<size_t>(ControllerInterface::GetCurrentInputChannel())];
  const auto now = std::chrono::steady_clock::now();
  // Unknown on the first update; UpdateInput() then plays samples back at their own pace.
  double elapsed = 0;
  if (channel.updated)
    elapsed = std::chrono::duration<double>(now - channel.last_update).count();
  channel.last_update = now;
  channel.updated = true;

  UpdateInput(elapsed);
  return Core::DeviceRemoval::Keep;
}

void Device::UpdateInput(double elapsed_seconds)
{
  ChannelState& channel =
      m_channels[static_cast<size_t>(ControllerInterface::GetCurrentInputChannel())];

  const MotionBatch batch = m_io->GetFramesSince(channel.epoch, channel.sequence);
  if (batch.epoch != channel.epoch)
  {
    channel.pending_rotation = {};
    channel.pending_time = 0;
    channel.epoch = batch.epoch;
  }
  channel.sequence = batch.sequence;

  // Buttons and acceleration: the latest values...
  InputFrame state = batch.latest;

  // This channel was not being polled (emulation paused, window in the background): whatever
  // the phone did meanwhile is history, not motion to replay now.
  if (elapsed_seconds > MAX_POLL_GAP)
  {
    channel.pending_rotation = {};
    channel.pending_time = 0;
    state.gyro_pitch_up = 0;
    state.gyro_roll_left = 0;
    state.gyro_yaw_left = 0;
    channel.state = state;
    return;
  }

  // ...except that, among the samples that arrived since the last update, the one with the
  // strongest acceleration wins, so the peak of a swing is not replaced by a calmer sample.
  double strongest = -1;
  for (size_t i = 0; i < batch.count; ++i)
  {
    const InputFrame& frame = batch.frames[i];
    if (frame.dt <= 0)
      continue;

    channel.pending_rotation[0] += static_cast<double>(frame.gyro_pitch_up) * frame.dt;
    channel.pending_rotation[1] += static_cast<double>(frame.gyro_roll_left) * frame.dt;
    channel.pending_rotation[2] += static_cast<double>(frame.gyro_yaw_left) * frame.dt;
    channel.pending_time += frame.dt;

    const double magnitude = std::hypot(frame.accel_up, frame.accel_left, frame.accel_forward);
    const double deviation = std::abs(magnitude - NEUTRAL_ACCEL_UP);
    if (deviation > strongest)
    {
      strongest = deviation;
      state.accel_up = frame.accel_up;
      state.accel_left = frame.accel_left;
      state.accel_forward = frame.accel_forward;
    }
  }

  // Rotation: report the pending rotation as an angular velocity over this update's interval,
  // so that the total rotation the game integrates equals what the phone measured, however
  // unevenly the samples arrived.
  std::array<double, 3> rate{};
  if (channel.pending_time > 0)
  {
    const double elapsed = elapsed_seconds > 0 ? elapsed_seconds : channel.pending_time;
    // Normally play samples back over their own duration. If too much piled up (a network
    // stall), report it all now rather than lag behind.
    double fraction = std::min(1.0, elapsed / channel.pending_time);
    if (channel.pending_time - elapsed > MAX_BACKLOG)
      fraction = 1.0;

    for (size_t i = 0; i < rate.size(); ++i)
    {
      const double rotation = channel.pending_rotation[i] * fraction;
      rate[i] = std::clamp(rotation / elapsed, -static_cast<double>(MAX_GYRO),
                           static_cast<double>(MAX_GYRO));
      channel.pending_rotation[i] -= rotation;
    }
    channel.pending_time -= channel.pending_time * fraction;
    if (channel.pending_time < 1e-9)
    {
      channel.pending_rotation = {};
      channel.pending_time = 0;
    }
  }
  state.gyro_pitch_up = static_cast<float>(rate[0]);
  state.gyro_roll_left = static_cast<float>(rate[1]);
  state.gyro_yaw_left = static_cast<float>(rate[2]);

  channel.state = state;
}

std::unique_ptr<ciface::InputBackend> CreateInputBackend(ControllerInterface* controller_interface)
{
  return std::make_unique<InputBackend>(controller_interface);
}

bool Start(u16 port, std::string* error)
{
  std::lock_guard lock(s_backend_mutex);
  if (!s_backend)
  {
    *error = "The phone remote input backend is not running.";
    return false;
  }
  return s_backend->StartServer(port, error);
}

void Stop()
{
  std::lock_guard lock(s_backend_mutex);
  if (s_backend)
    s_backend->StopServer();
}

Status GetStatus()
{
  std::lock_guard lock(s_backend_mutex);
  return s_backend ? s_backend->GetServerStatus() : Status{};
}

RenewResult RenewPairingCode()
{
  std::lock_guard lock(s_backend_mutex);
  return s_backend ? s_backend->RenewPairingCode() : RenewResult::OldCodeRemains;
}

void ReleaseSlot(int slot)
{
  std::lock_guard lock(s_backend_mutex);
  if (s_backend)
    s_backend->ReleaseServerSlot(slot);
}

std::string ToBonjourName(std::string_view host_name)
{
  constexpr std::string_view suffix = ".local";
  std::string_view label = host_name;
  if (label.ends_with(suffix))
    label.remove_suffix(suffix.size());

  // What is left must be a single plain label: letters, digits and hyphens.
  const bool plain = !label.empty() && std::ranges::all_of(label, [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
  });
  return plain ? std::string(label) + std::string(suffix) : std::string();
}

std::string GetBonjourName()
{
  char name[256] = {};
  if (gethostname(name, sizeof(name) - 1) != 0)
    return {};
  return ToBonjourName(name);
}

PointerTuning GetPointerTuning(u8 sensitivity_percent, double default_fov_x, double default_fov_y,
                               double default_total_yaw)
{
  const double scale =
      100.0 / std::clamp(sensitivity_percent, MIN_POINTER_SENSITIVITY, MAX_POINTER_SENSITIVITY);
  // The pointer's position on screen goes with the tangent of the angle over the tangent of
  // half the field of view, so that is what has to scale.
  const auto widen = [scale](double fov) {
    const double half = MathUtil::DegreesToRadians(fov / 2);
    return MathUtil::RadiansToDegrees(2 * std::atan(std::tan(half) * scale));
  };
  return {widen(default_fov_x), widen(default_fov_y), default_total_yaw * std::max(scale, 1.0)};
}

bool PushSpeakerSamples(int slot, std::span<const s16> samples, u32 sample_rate, u8 volume)
{
  if (slot < 0 || slot >= NUM_SLOTS)
    return false;
  std::lock_guard lock(s_backend_mutex);
  return s_backend && s_backend->PushSpeaker(slot, samples, sample_rate, volume);
}

bool IsReachableAddress(std::string_view ip)
{
  in_addr v4;
  in6_addr v6;
  const std::string text(ip);
  if (inet_pton(AF_INET, text.c_str(), &v4) == 1)
  {
    const u32 host = ntohl(v4.s_addr);
    const bool loopback = (host >> 24) == 127;
    const bool link_local = (host >> 16) == 0xA9FE;         // 169.254.0.0/16
    const bool translation = (host & ~0x7u) == 0xC0000000;  // 192.0.0.0/29
    return !loopback && !link_local && !translation && host != 0;
  }
  if (inet_pton(AF_INET6, text.c_str(), &v6) == 1)
  {
    return !IN6_IS_ADDR_LOOPBACK(&v6) && !IN6_IS_ADDR_LINKLOCAL(&v6) &&
           !IN6_IS_ADDR_UNSPECIFIED(&v6) && !IN6_IS_ADDR_MULTICAST(&v6) &&
           !IN6_IS_ADDR_V4MAPPED(&v6);
  }
  return false;
}

std::vector<std::string> GetLocalAddresses()
{
  std::vector<std::string> v4_addresses;
  std::vector<std::string> v6_addresses;
  ifaddrs* interfaces = nullptr;
  if (getifaddrs(&interfaces) != 0)
    return v4_addresses;

  for (const ifaddrs* it = interfaces; it; it = it->ifa_next)
  {
    if (!it->ifa_addr || (it->ifa_flags & IFF_UP) == 0 || (it->ifa_flags & IFF_LOOPBACK) != 0)
      continue;

    char text[INET6_ADDRSTRLEN];
    if (it->ifa_addr->sa_family == AF_INET)
    {
      const auto* address = reinterpret_cast<const sockaddr_in*>(it->ifa_addr);
      if (inet_ntop(AF_INET, &address->sin_addr, text, sizeof(text)) && IsReachableAddress(text))
        v4_addresses.emplace_back(text);
    }
    else if (it->ifa_addr->sa_family == AF_INET6)
    {
      const auto* address = reinterpret_cast<const sockaddr_in6*>(it->ifa_addr);
      if (inet_ntop(AF_INET6, &address->sin6_addr, text, sizeof(text)) && IsReachableAddress(text))
        v6_addresses.emplace_back(text);
    }
  }
  freeifaddrs(interfaces);

  v4_addresses.insert(v4_addresses.end(), v6_addresses.begin(), v6_addresses.end());
  return v4_addresses;
}
}  // namespace ciface::PhoneRemote

namespace ciface::PhoneRemote
{
std::string BuildPairingUrl(std::string_view ip, u16 port, std::string_view token)
{
  // IPv6 literals go in brackets in a URL.
  if (ip.find(':') != std::string_view::npos)
    return fmt::format("https://[{}]:{}/#t={}", ip, port, token);
  return fmt::format("https://{}:{}/#t={}", ip, port, token);
}

std::string GetDeviceQualifiedName(int slot)
{
  return fmt::format("{}/0/Phone {}", SOURCE_NAME, slot + 1);
}
}  // namespace ciface::PhoneRemote
