// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/ControllerInterface/PhoneRemote/PhoneRemote.h"

#include <atomic>
#include <mutex>
#include <string_view>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>

#include <fmt/format.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Certificate.h"

namespace ciface::PhoneRemote
{
namespace
{
class ButtonInput final : public Core::Device::Input
{
public:
  ButtonInput(const char* name, const u16& buttons, u16 mask)
      : m_name(name), m_buttons(buttons), m_mask(mask)
  {
  }
  std::string GetName() const override { return m_name; }
  ControlState GetState() const override { return (m_buttons & m_mask) != 0 ? 1.0 : 0.0; }

private:
  const char* const m_name;
  const u16& m_buttons;
  const u16 m_mask;
};

// One direction of a signed motion axis. Units are m/s^2 or rad/s, like other motion backends.
class MotionInput final : public Core::Device::Input
{
public:
  MotionInput(const char* name, const float& value, ControlState sign)
      : m_name(name), m_value(value), m_sign(sign)
  {
  }
  std::string GetName() const override { return m_name; }
  ControlState GetState() const override { return m_sign * m_value; }
  bool IsDetectable() const override { return false; }

private:
  const char* const m_name;
  const float& m_value;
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
    config.pairing_token = GeneratePairingToken();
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
};
}  // namespace

Device::Device(int slot, std::shared_ptr<SlotIO> io) : m_slot(slot), m_io(std::move(io))
{
  using enum Button;
  AddInput(new ButtonInput("A", m_state.buttons, A));
  AddInput(new ButtonInput("B", m_state.buttons, B));
  AddInput(new ButtonInput("1", m_state.buttons, One));
  AddInput(new ButtonInput("2", m_state.buttons, Two));
  AddInput(new ButtonInput("-", m_state.buttons, Minus));
  AddInput(new ButtonInput("+", m_state.buttons, Plus));
  AddInput(new ButtonInput("Home", m_state.buttons, Home));
  AddInput(new ButtonInput("Up", m_state.buttons, Up));
  AddInput(new ButtonInput("Down", m_state.buttons, Down));
  AddInput(new ButtonInput("Left", m_state.buttons, Left));
  AddInput(new ButtonInput("Right", m_state.buttons, Right));
  AddInput(new ButtonInput("Recenter", m_state.buttons, Recenter));

  AddInput(new MotionInput("Accel Up", m_state.accel_up, 1));
  AddInput(new MotionInput("Accel Down", m_state.accel_up, -1));
  AddInput(new MotionInput("Accel Left", m_state.accel_left, 1));
  AddInput(new MotionInput("Accel Right", m_state.accel_left, -1));
  AddInput(new MotionInput("Accel Forward", m_state.accel_forward, 1));
  AddInput(new MotionInput("Accel Backward", m_state.accel_forward, -1));

  AddInput(new MotionInput("Gyro Pitch Up", m_state.gyro_pitch_up, 1));
  AddInput(new MotionInput("Gyro Pitch Down", m_state.gyro_pitch_up, -1));
  AddInput(new MotionInput("Gyro Roll Left", m_state.gyro_roll_left, 1));
  AddInput(new MotionInput("Gyro Roll Right", m_state.gyro_roll_left, -1));
  AddInput(new MotionInput("Gyro Yaw Left", m_state.gyro_yaw_left, 1));
  AddInput(new MotionInput("Gyro Yaw Right", m_state.gyro_yaw_left, -1));

  AddOutput(new MotorOutput(*m_io));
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
  m_state = m_io->GetFrame();
  return Core::DeviceRemoval::Keep;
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

void ReleaseSlot(int slot)
{
  std::lock_guard lock(s_backend_mutex);
  if (s_backend)
    s_backend->ReleaseServerSlot(slot);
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
