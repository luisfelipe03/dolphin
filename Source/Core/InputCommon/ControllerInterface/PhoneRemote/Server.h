// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <sys/socket.h>

#include "Common/CommonTypes.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Certificate.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Protocol.h"
#include "InputCommon/ControllerInterface/PhoneRemote/SlotIO.h"
#include "InputCommon/ControllerInterface/PhoneRemote/SlotManager.h"

namespace ciface::PhoneRemote
{
struct SlotStatus
{
  SlotState state = SlotState::Free;
  u16 rtt_ms = 0;
  // Percent, as chosen on the phone.
  u8 pointer_sensitivity = DEFAULT_POINTER_SENSITIVITY;
};

struct ServerConfig
{
  // 0 picks an ephemeral port (tests).
  u16 port = 8443;
  // "::" listens on every IPv6 and IPv4 address (dual stack).
  std::string bind_address = "::";
  // Directory with index.html, app.js and style.css.
  std::string web_root;
  CertificatePair certificate;
  // Secret carried by the QR code. /ws requests must include it as "?t=<token>".
  std::string pairing_token;
  // TLS handshake + HTTP request + Hello must all arrive within this time.
  std::chrono::milliseconds handshake_timeout{5000};
  // A joined phone that sends nothing for this long is treated as gone.
  std::chrono::milliseconds idle_timeout{2000};
};

// 32 random lowercase hex characters.
std::string GeneratePairingToken();

// One subnet the computer is on: address and netmask (only the first 4 bytes for IPv4).
struct LocalNetwork
{
  int family = 0;
  std::array<u8, 16> address{};
  std::array<u8, 16> mask{};
};

// Subnets of the interfaces that are up.
std::vector<LocalNetwork> GetLocalNetworks();
// True when `peer` is loopback or inside one of `networks`. The server listens on every address,
// including global IPv6 ones, so anything from outside the local networks is dropped on accept.
bool IsLocalPeer(const sockaddr* peer, std::span<const LocalNetwork> networks);

// HTTPS + WebSocket server for the phone page. One thread accepts connections and each
// connection runs on its own thread; every TLS operation on a connection happens on its thread.
class Server
{
public:
  // on_slot_change(slot, new_state) runs on a server thread, never while the locks GetStatus()
  // needs are held. Stop() itself reports nothing, but connections winding down during Stop()
  // may still report Reconnecting; the caller removes its devices after Stop() returns.
  Server(ServerConfig config, std::array<std::shared_ptr<SlotIO>, NUM_SLOTS> slots,
         std::function<void(int, SlotState)> on_slot_change);
  ~Server();

  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  // Returns false and fills `error` if the server cannot listen.
  bool Start(std::string* error);
  // Closes every connection, joins all threads and frees every slot.
  void Stop();

  u16 GetPort() const;
  std::array<SlotStatus, NUM_SLOTS> GetStatus() const;
  // Drops the slot's connection, if any, and frees the slot.
  void ReleaseSlot(int slot);

private:
  struct Connection;
  struct Tls;

  void AcceptLoop();
  void ReapFinishedConnections();
  void RunConnection(Connection* connection);
  void RunWebSocket(Connection* connection, std::chrono::steady_clock::time_point deadline,
                    std::vector<u8> buffer);
  bool JoinSlot(Connection* connection, const ClientId& id);
  void LeaveSlot(Connection* connection);

  ServerConfig m_config;
  std::array<std::shared_ptr<SlotIO>, NUM_SLOTS> m_slots;
  std::function<void(int, SlotState)> m_on_slot_change;

  std::unique_ptr<Tls> m_tls;
  std::atomic<bool> m_running = false;
  std::thread m_accept_thread;
  u16 m_port = 0;

  // Serializes slot transitions with their callbacks so events arrive in order.
  // Always taken before m_mutex.
  std::mutex m_callback_mutex;

  mutable std::mutex m_mutex;
  SlotManager m_manager;
  std::array<Connection*, NUM_SLOTS> m_slot_owner{};
  std::array<u16, NUM_SLOTS> m_rtt{};
  std::array<u8, NUM_SLOTS> m_pointer_sensitivity;
  std::list<std::unique_ptr<Connection>> m_connections;
  int m_next_connection_id = 0;
};
}  // namespace ciface::PhoneRemote
