// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/ControllerInterface/PhoneRemote/Server.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>

#include <fmt/format.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/Random.h"
#include "Common/Thread.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Http.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Protocol.h"
#include "InputCommon/ControllerInterface/PhoneRemote/WebSocket.h"

namespace ciface::PhoneRemote
{
namespace
{
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr auto WRITE_TIMEOUT = 1000ms;
// Upper bound on how long a connection thread sleeps before checking its outbox and timers.
constexpr int POLL_INTERVAL_MS = 20;
constexpr int ACCEPT_POLL_MS = 50;
constexpr size_t MAX_CONNECTIONS = 16;
constexpr size_t MAX_UNDECODED_BYTES = 4096;
// About a third of a second of Wii Remote speaker audio.
constexpr size_t MAX_PENDING_AUDIO_MESSAGES = 48;

std::string MbedtlsError(int code)
{
  std::array<char, 128> text{};
  mbedtls_strerror(code, text.data(), text.size());
  return text.data();
}

bool WaitForSocket(int fd, short events, int timeout_ms)
{
  pollfd pfd{fd, events, 0};
  return poll(&pfd, 1, timeout_ms) > 0;
}

// Constant-time comparison, so response timing does not reveal how much of a guess was right.
// An empty expected token never matches.
bool TokensMatch(std::string_view given, std::string_view expected)
{
  if (expected.empty() || given.size() != expected.size())
    return false;
  unsigned char difference = 0;
  for (size_t i = 0; i < expected.size(); ++i)
    difference |= static_cast<unsigned char>(given[i] ^ expected[i]);
  return difference == 0;
}

void ConfigureClientSocket(int fd)
{
  const int on = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
#ifdef SO_NOSIGPIPE
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
}
}  // namespace

struct Server::Tls
{
  Tls()
  {
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&cert);
    mbedtls_pk_init(&key);
    mbedtls_ssl_config_init(&conf);
    mbedtls_net_init(&listen);
  }
  ~Tls()
  {
    mbedtls_net_free(&listen);
    mbedtls_ssl_config_free(&conf);
    mbedtls_pk_free(&key);
    mbedtls_x509_crt_free(&cert);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
  }
  Tls(const Tls&) = delete;
  Tls& operator=(const Tls&) = delete;

  mbedtls_entropy_context entropy;
  // The bundled mbedtls is built without MBEDTLS_THREADING_C, so the DRBG has no lock of its
  // own, yet every connection thread draws from it during its handshake.
  static int LockedRandom(void* self, unsigned char* output, size_t size)
  {
    Tls* tls = static_cast<Tls*>(self);
    std::lock_guard lock(tls->drbg_mutex);
    return mbedtls_ctr_drbg_random(&tls->drbg, output, size);
  }

  std::mutex drbg_mutex;
  mbedtls_ctr_drbg_context drbg;
  mbedtls_x509_crt cert;
  mbedtls_pk_context key;
  mbedtls_ssl_config conf;
  mbedtls_net_context listen;
};

struct Server::Connection
{
  Connection(int id_, mbedtls_net_context net_) : id(id_), net(net_) { mbedtls_ssl_init(&ssl); }
  ~Connection()
  {
    mbedtls_ssl_free(&ssl);
    mbedtls_net_free(&net);
  }
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;

  // Queues a message for this connection's thread to send. With `kick`, the connection closes
  // right after sending whatever is queued.
  void Enqueue(std::vector<u8> message, bool kick_after = false)
  {
    std::lock_guard lock(outbox_mutex);
    if (!message.empty())
      outbox.push_back(std::move(message));
    kick = kick || kick_after;
  }

  // For messages that are worthless late (speaker audio): dropped if the phone is not keeping up.
  void EnqueueDroppable(std::vector<u8> message)
  {
    std::lock_guard lock(outbox_mutex);
    if (outbox.size() < MAX_PENDING_AUDIO_MESSAGES)
      outbox.push_back(std::move(message));
  }

  // Sends all of `data`, waiting for the socket as needed. Connection thread only.
  bool WriteAll(std::span<const u8> data)
  {
    const auto deadline = Clock::now() + WRITE_TIMEOUT;
    while (!data.empty())
    {
      const int ret = mbedtls_ssl_write(&ssl, data.data(), data.size());
      if (ret > 0)
      {
        data = data.subspan(static_cast<size_t>(ret));
        continue;
      }
      if (Clock::now() > deadline)
        return false;
      if (ret == MBEDTLS_ERR_SSL_WANT_WRITE)
        WaitForSocket(net.fd, POLLOUT, POLL_INTERVAL_MS);
      else if (ret == MBEDTLS_ERR_SSL_WANT_READ)
        WaitForSocket(net.fd, POLLIN, POLL_INTERVAL_MS);
      else
        return false;
    }
    return true;
  }

  bool WriteAll(std::string_view data)
  {
    return WriteAll(std::span(reinterpret_cast<const u8*>(data.data()), data.size()));
  }

  bool SendMessage(std::span<const u8> payload)
  {
    return WriteAll(WebSocket::EncodeServerFrame(WebSocket::Opcode::Binary, payload));
  }

  const int id;
  mbedtls_net_context net;
  mbedtls_ssl_context ssl;
  std::thread thread;
  std::atomic<bool> done = false;
  // Set by the accept thread when this connection must give way; honoured until it joins.
  std::atomic<bool> evicted = false;
  // Slot owned after a successful Hello. Written by the connection thread under Server::m_mutex.
  int slot = -1;

  std::mutex outbox_mutex;
  std::vector<std::vector<u8>> outbox;
  bool kick = false;
};

std::string GeneratePairingToken()
{
  std::array<u8, 16> bytes;
  Common::Random::Generate(bytes.data(), bytes.size());
  std::string token;
  for (u8 b : bytes)
    token += fmt::format("{:02x}", b);
  return token;
}

std::vector<LocalNetwork> GetLocalNetworks()
{
  std::vector<LocalNetwork> networks;
  ifaddrs* interfaces = nullptr;
  if (getifaddrs(&interfaces) != 0)
    return networks;

  for (const ifaddrs* it = interfaces; it; it = it->ifa_next)
  {
    if (!it->ifa_addr || !it->ifa_netmask || (it->ifa_flags & IFF_UP) == 0)
      continue;
    LocalNetwork network;
    network.family = it->ifa_addr->sa_family;
    if (network.family == AF_INET)
    {
      std::memcpy(network.address.data(),
                  &reinterpret_cast<const sockaddr_in*>(it->ifa_addr)->sin_addr, 4);
      std::memcpy(network.mask.data(),
                  &reinterpret_cast<const sockaddr_in*>(it->ifa_netmask)->sin_addr, 4);
    }
    else if (network.family == AF_INET6)
    {
      std::memcpy(network.address.data(),
                  &reinterpret_cast<const sockaddr_in6*>(it->ifa_addr)->sin6_addr, 16);
      std::memcpy(network.mask.data(),
                  &reinterpret_cast<const sockaddr_in6*>(it->ifa_netmask)->sin6_addr, 16);
    }
    else
    {
      continue;
    }
    networks.push_back(network);
  }
  freeifaddrs(interfaces);
  return networks;
}

bool IsLocalPeer(const sockaddr* peer, std::span<const LocalNetwork> networks)
{
  int family;
  std::array<u8, 16> address{};
  size_t size;
  if (peer->sa_family == AF_INET)
  {
    family = AF_INET;
    size = 4;
    std::memcpy(address.data(), &reinterpret_cast<const sockaddr_in*>(peer)->sin_addr, 4);
  }
  else if (peer->sa_family == AF_INET6)
  {
    const in6_addr& v6 = reinterpret_cast<const sockaddr_in6*>(peer)->sin6_addr;
    if (IN6_IS_ADDR_LOOPBACK(&v6))
      return true;
    if (IN6_IS_ADDR_V4MAPPED(&v6))
    {
      // IPv4 client on a dual-stack socket.
      family = AF_INET;
      size = 4;
      std::memcpy(address.data(), &v6.s6_addr[12], 4);
    }
    else
    {
      family = AF_INET6;
      size = 16;
      std::memcpy(address.data(), &v6, 16);
    }
  }
  else
  {
    return false;
  }

  if (family == AF_INET && address[0] == 127)
    return true;

  for (const LocalNetwork& network : networks)
  {
    if (network.family != family)
      continue;
    bool match = true;
    for (size_t i = 0; i < size && match; ++i)
      match = ((address[i] ^ network.address[i]) & network.mask[i]) == 0;
    if (match)
      return true;
  }
  return false;
}

Server::Server(ServerConfig config, std::array<std::shared_ptr<SlotIO>, NUM_SLOTS> slots,
               std::function<void(int, SlotState)> on_slot_change)
    : m_config(std::move(config)), m_slots(std::move(slots)),
      m_on_slot_change(std::move(on_slot_change))
{
  m_pointer_sensitivity.fill(DEFAULT_POINTER_SENSITIVITY);
}

Server::~Server()
{
  Stop();
}

bool Server::Start(std::string* error)
{
  if (m_running)
    return true;

  auto tls = std::make_unique<Tls>();
  const CertificatePair& certificate = m_config.certificate;

  int ret = mbedtls_ctr_drbg_seed(&tls->drbg, mbedtls_entropy_func, &tls->entropy, nullptr, 0);
  if (ret == 0)
  {
    ret = mbedtls_x509_crt_parse(
        &tls->cert, reinterpret_cast<const unsigned char*>(certificate.cert_pem.c_str()),
        certificate.cert_pem.size() + 1);
  }
  if (ret == 0)
  {
    ret = mbedtls_pk_parse_key(&tls->key,
                               reinterpret_cast<const unsigned char*>(certificate.key_pem.c_str()),
                               certificate.key_pem.size() + 1, nullptr, 0);
  }
  if (ret == 0)
  {
    ret = mbedtls_ssl_config_defaults(&tls->conf, MBEDTLS_SSL_IS_SERVER,
                                      MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
  }
  if (ret == 0)
  {
    mbedtls_ssl_conf_rng(&tls->conf, &Tls::LockedRandom, tls.get());
    mbedtls_ssl_conf_min_version(&tls->conf, MBEDTLS_SSL_MAJOR_VERSION_3,
                                 MBEDTLS_SSL_MINOR_VERSION_3);
    ret = mbedtls_ssl_conf_own_cert(&tls->conf, &tls->cert, &tls->key);
  }
  if (ret != 0)
  {
    *error = fmt::format("Could not set up TLS: {}", MbedtlsError(ret));
    return false;
  }

  ret = mbedtls_net_bind(&tls->listen, m_config.bind_address.c_str(),
                         std::to_string(m_config.port).c_str(), MBEDTLS_NET_PROTO_TCP);
  if (ret != 0)
  {
    *error = fmt::format("Could not listen on port {}: {}", m_config.port, MbedtlsError(ret));
    return false;
  }
  mbedtls_net_set_nonblock(&tls->listen);

  sockaddr_storage address{};
  socklen_t address_size = sizeof(address);
  getsockname(tls->listen.fd, reinterpret_cast<sockaddr*>(&address), &address_size);
  if (address.ss_family == AF_INET6)
    m_port = ntohs(reinterpret_cast<sockaddr_in6*>(&address)->sin6_port);
  else
    m_port = ntohs(reinterpret_cast<sockaddr_in*>(&address)->sin_port);

  m_tls = std::move(tls);

  for (int i = 0; i < NUM_SLOTS; ++i)
  {
    m_slots[i]->SetRumbleSink([this, i](bool on) {
      std::lock_guard lock(m_mutex);
      if (Connection* owner = m_slot_owner[i])
        owner->Enqueue(BuildRumble(on));
    });
    m_slots[i]->SetSpeakerSink([this, i](u32 sample_rate, u8 volume, std::span<const s16> samples) {
      std::lock_guard lock(m_mutex);
      Connection* owner = m_slot_owner[i];
      if (!owner)
        return false;
      const u16 rate = static_cast<u16>(std::min<u32>(sample_rate, 0xFFFF));
      while (!samples.empty())
      {
        const size_t count = std::min(samples.size(), MAX_SPEAKER_SAMPLES);
        owner->EnqueueDroppable(BuildSpeaker(rate, volume, samples.first(count)));
        samples = samples.subspan(count);
      }
      return true;
    });
  }

  m_running = true;
  m_accept_thread = std::thread(&Server::AcceptLoop, this);
  INFO_LOG_FMT(CONTROLLERINTERFACE, "PhoneRemote: listening on {}:{}", m_config.bind_address,
               m_port);
  return true;
}

void Server::Stop()
{
  if (!m_accept_thread.joinable())
    return;

  m_running = false;
  m_accept_thread.join();

  std::list<std::unique_ptr<Connection>> connections;
  {
    std::lock_guard lock(m_mutex);
    connections = std::move(m_connections);
    m_connections.clear();
  }
  for (auto& connection : connections)
    connection->thread.join();
  connections.clear();

  for (auto& slot : m_slots)
  {
    slot->SetRumbleSink(nullptr);
    slot->SetSpeakerSink(nullptr);
  }

  {
    std::lock_guard lock(m_mutex);
    m_manager.ReleaseAll();
    m_slot_owner = {};
    m_rtt = {};
    m_pointer_sensitivity.fill(DEFAULT_POINTER_SENSITIVITY);
  }
  for (auto& slot : m_slots)
    slot->SetNeutral();

  m_tls.reset();
}

u16 Server::GetPort() const
{
  return m_port;
}

std::array<SlotStatus, NUM_SLOTS> Server::GetStatus() const
{
  std::lock_guard lock(m_mutex);
  std::array<SlotStatus, NUM_SLOTS> status;
  for (int i = 0; i < NUM_SLOTS; ++i)
    status[i] = {m_manager.GetState(i), m_rtt[i], m_pointer_sensitivity[i]};
  return status;
}

void Server::ReleaseSlot(int slot)
{
  std::lock_guard callback_lock(m_callback_mutex);
  SlotState previous;
  {
    std::lock_guard lock(m_mutex);
    if (Connection* owner = m_slot_owner[slot])
      owner->Enqueue(BuildReleased(), true);
    m_slot_owner[slot] = nullptr;
    previous = m_manager.GetState(slot);
    m_manager.Release(slot);
    m_rtt[slot] = 0;
    m_pointer_sensitivity[slot] = DEFAULT_POINTER_SENSITIVITY;
  }
  m_slots[slot]->SetNeutral();
  if (previous != SlotState::Free)
    m_on_slot_change(slot, SlotState::Free);
}

void Server::AcceptLoop()
{
  Common::SetCurrentThreadName("PhoneRemote accept");

  while (m_running)
  {
    ReapFinishedConnections();
    if (!WaitForSocket(m_tls->listen.fd, POLLIN, ACCEPT_POLL_MS))
      continue;

    mbedtls_net_context client;
    mbedtls_net_init(&client);
    if (mbedtls_net_accept(&m_tls->listen, &client, nullptr, 0, nullptr) != 0)
    {
      // A persistent failure (e.g. out of file descriptors) leaves the socket readable; do not
      // spin on it.
      std::this_thread::sleep_for(std::chrono::milliseconds(ACCEPT_POLL_MS));
      continue;
    }

    sockaddr_storage peer{};
    socklen_t peer_size = sizeof(peer);
    if (getpeername(client.fd, reinterpret_cast<sockaddr*>(&peer), &peer_size) != 0 ||
        !IsLocalPeer(reinterpret_cast<const sockaddr*>(&peer), GetLocalNetworks()))
    {
      WARN_LOG_FMT(CONTROLLERINTERFACE,
                   "PhoneRemote: dropped a connection from outside the local network");
      mbedtls_net_free(&client);
      continue;
    }

    std::lock_guard lock(m_mutex);
    if (m_connections.size() >= MAX_CONNECTIONS)
    {
      // Full. The oldest connection that has not joined a slot gives way, so connections that
      // never speak cannot keep phones out. It winds down within one poll interval and is
      // reaped on the next pass; the hard limit covers that brief overlap.
      const auto idle = std::ranges::find_if(m_connections, [](const auto& connection) {
        return connection->slot < 0 && !connection->done && !connection->evicted;
      });
      if (idle == m_connections.end() || m_connections.size() >= 2 * MAX_CONNECTIONS)
      {
        mbedtls_net_free(&client);
        continue;
      }
      (*idle)->evicted = true;
    }

    mbedtls_net_set_nonblock(&client);
    ConfigureClientSocket(client.fd);

    auto connection = std::make_unique<Connection>(m_next_connection_id++, client);
    if (mbedtls_ssl_setup(&connection->ssl, &m_tls->conf) != 0)
      continue;
    mbedtls_ssl_set_bio(&connection->ssl, &connection->net, mbedtls_net_send, mbedtls_net_recv,
                        nullptr);

    Connection* raw = connection.get();
    raw->thread = std::thread(&Server::RunConnection, this, raw);
    m_connections.push_back(std::move(connection));
  }
}

void Server::ReapFinishedConnections()
{
  std::list<std::unique_ptr<Connection>> finished;
  {
    std::lock_guard lock(m_mutex);
    for (auto it = m_connections.begin(); it != m_connections.end();)
    {
      auto next = std::next(it);
      if ((*it)->done)
        finished.splice(finished.end(), m_connections, it);
      it = next;
    }
  }
  for (auto& connection : finished)
    connection->thread.join();
}

void Server::RunConnection(Connection* connection)
{
  Common::SetCurrentThreadName("PhoneRemote connection");
  const auto deadline = Clock::now() + m_config.handshake_timeout;
  const int fd = connection->net.fd;

  const auto finish = [connection] {
    mbedtls_ssl_close_notify(&connection->ssl);
    connection->done = true;
  };

  // TLS handshake.
  while (true)
  {
    const int ret = mbedtls_ssl_handshake(&connection->ssl);
    if (ret == 0)
      break;
    if (!m_running || connection->evicted || Clock::now() > deadline)
      return finish();
    if (ret == MBEDTLS_ERR_SSL_WANT_READ)
      WaitForSocket(fd, POLLIN, POLL_INTERVAL_MS);
    else if (ret == MBEDTLS_ERR_SSL_WANT_WRITE)
      WaitForSocket(fd, POLLOUT, POLL_INTERVAL_MS);
    else
      return finish();
  }

  // HTTP request head.
  std::string buffer;
  Http::ParseResult request;
  while (true)
  {
    request = Http::ParseRequestHead(buffer);
    if (request.status == Http::ParseStatus::Ok)
      break;
    if (request.status == Http::ParseStatus::BadRequest)
    {
      connection->WriteAll(Http::BuildResponseHead(400, "text/plain", 0));
      return finish();
    }
    if (!m_running || connection->evicted || Clock::now() > deadline)
      return finish();

    std::array<unsigned char, 1024> chunk;
    const int ret = mbedtls_ssl_read(&connection->ssl, chunk.data(), chunk.size());
    if (ret > 0)
      buffer.append(reinterpret_cast<const char*>(chunk.data()), static_cast<size_t>(ret));
    else if (ret == MBEDTLS_ERR_SSL_WANT_READ)
      WaitForSocket(fd, POLLIN, POLL_INTERVAL_MS);
    else
      return finish();
  }

  const Http::Request& http = request.request;
  if (http.path == "/ws")
  {
    if (!Http::IsWebSocketUpgrade(http))
    {
      connection->WriteAll(Http::BuildResponseHead(400, "text/plain", 0));
      return finish();
    }
    if (!Http::IsSameOrigin(http))
    {
      WARN_LOG_FMT(CONTROLLERINTERFACE, "PhoneRemote: rejected WebSocket from another origin");
      connection->WriteAll(Http::BuildResponseHead(403, "text/plain", 0));
      return finish();
    }
    const auto token = Http::GetQueryParameter(http.query, "t");
    if (!token || !TokensMatch(*token, m_config.pairing_token))
    {
      WARN_LOG_FMT(CONTROLLERINTERFACE,
                   "PhoneRemote: rejected WebSocket with a wrong pairing code");
      connection->WriteAll(Http::BuildResponseHead(403, "text/plain", 0));
      return finish();
    }
    const std::string accept = WebSocket::ComputeAcceptKey(http.headers.at("sec-websocket-key"));
    if (connection->WriteAll(Http::BuildUpgradeResponse(accept)))
    {
      // Bytes that arrived right behind the request already belong to the WebSocket stream.
      const std::string_view rest = std::string_view(buffer).substr(request.consumed);
      RunWebSocket(connection, deadline, std::vector<u8>(rest.begin(), rest.end()));
    }
    LeaveSlot(connection);
    return finish();
  }

  const auto file = Http::ResolveStaticFile(http.path);
  std::string body;
  if (http.method != "GET" || !file ||
      !File::ReadFileToString(m_config.web_root + std::string(file->file_name), body))
  {
    connection->WriteAll(Http::BuildResponseHead(404, "text/plain", 0));
    return finish();
  }
  if (connection->WriteAll(Http::BuildResponseHead(200, file->content_type, body.size())))
    connection->WriteAll(body);
  finish();
}

void Server::RunWebSocket(Connection* connection, Clock::time_point hello_deadline,
                          std::vector<u8> buffer)
{
  const int fd = connection->net.fd;
  auto last_received = Clock::now();
  bool joined = false;

  while (m_running)
  {
    // Outgoing messages queued by other threads.
    std::vector<std::vector<u8>> outbox;
    bool kick;
    {
      std::lock_guard lock(connection->outbox_mutex);
      outbox = std::move(connection->outbox);
      connection->outbox.clear();
      kick = connection->kick;
    }
    for (const auto& message : outbox)
    {
      if (!connection->SendMessage(message))
        return;
    }
    if (kick)
      return;

    // Read everything available.
    bool closed = false;
    while (true)
    {
      std::array<unsigned char, 512> chunk;
      const int ret = mbedtls_ssl_read(&connection->ssl, chunk.data(), chunk.size());
      if (ret > 0)
      {
        buffer.insert(buffer.end(), chunk.begin(), chunk.begin() + ret);
        last_received = Clock::now();
        // Decode what we have before reading more, so a flood cannot grow the buffer forever.
        if (buffer.size() >= MAX_UNDECODED_BYTES)
          break;
        continue;
      }
      closed = ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE;
      break;
    }

    // Handle complete frames.
    while (true)
    {
      const WebSocket::DecodeResult decoded = WebSocket::DecodeClientFrame(buffer);
      if (decoded.status == WebSocket::DecodeStatus::NeedMoreData)
        break;
      if (decoded.status == WebSocket::DecodeStatus::ProtocolError)
        return;
      buffer.erase(buffer.begin(), buffer.begin() + decoded.consumed);

      const WebSocket::Frame& frame = decoded.frame;
      if (frame.opcode == WebSocket::Opcode::Close)
        return;
      if (frame.opcode == WebSocket::Opcode::Ping)
      {
        if (!connection->WriteAll(
                WebSocket::EncodeServerFrame(WebSocket::Opcode::Pong, frame.payload)))
        {
          return;
        }
        continue;
      }
      if (frame.opcode != WebSocket::Opcode::Binary)
        continue;

      const auto message = ParseClientMessage(frame.payload);
      if (!message)
        return;

      bool keep_going = true;
      std::visit(
          [&](const auto& m) {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, Hello>)
            {
              if (joined)
                return;
              if (!JoinSlot(connection, m.id))
              {
                connection->SendMessage(BuildFull());
                keep_going = false;
                return;
              }
              joined = true;
              keep_going = connection->SendMessage(BuildSlot(static_cast<u8>(connection->slot)));
              // The game may already be rumbling this slot (e.g. the phone dropped mid-rumble).
              if (keep_going && m_slots[connection->slot]->GetRumble())
                keep_going = connection->SendMessage(BuildRumble(true));
            }
            else if constexpr (std::is_same_v<T, InputFrame>)
            {
              if (!joined)
                return;
              // The slot may have been released or taken over by another tab since the last
              // outbox check; never write into a slot this connection no longer owns.
              std::lock_guard lock(m_mutex);
              if (m_slot_owner[connection->slot] == connection)
                m_slots[connection->slot]->SetFrame(m);
            }
            else if constexpr (std::is_same_v<T, Ping>)
            {
              keep_going = connection->SendMessage(BuildPong(m.nonce));
            }
            else if constexpr (std::is_same_v<T, Rtt>)
            {
              if (!joined)
                return;
              std::lock_guard lock(m_mutex);
              if (m_slot_owner[connection->slot] == connection)
                m_rtt[connection->slot] = m.ms;
            }
            else if constexpr (std::is_same_v<T, Settings>)
            {
              if (!joined)
                return;
              std::lock_guard lock(m_mutex);
              if (m_slot_owner[connection->slot] == connection)
                m_pointer_sensitivity[connection->slot] = m.pointer_sensitivity;
            }
          },
          *message);
      if (!keep_going)
        return;
    }

    if (closed)
      return;

    const auto now = Clock::now();
    if (!joined && (now > hello_deadline || connection->evicted))
      return;
    if (joined && now - last_received > m_config.idle_timeout)
      return;

    WaitForSocket(fd, POLLIN, POLL_INTERVAL_MS);
  }
}

bool Server::JoinSlot(Connection* connection, const ClientId& id)
{
  std::lock_guard callback_lock(m_callback_mutex);
  int slot;
  bool notify;
  {
    std::lock_guard lock(m_mutex);
    const JoinResult result = m_manager.Join(id);
    if (!result.slot)
      return false;

    slot = *result.slot;
    Connection* previous = m_slot_owner[slot];
    if (previous && previous != connection)
      previous->Enqueue(BuildReplaced(), true);
    m_slot_owner[slot] = connection;
    connection->slot = slot;
    m_rtt[slot] = 0;
    notify = !result.was_connected;
  }
  if (notify)
    m_on_slot_change(slot, SlotState::Connected);
  return true;
}

void Server::LeaveSlot(Connection* connection)
{
  std::lock_guard callback_lock(m_callback_mutex);
  int slot;
  {
    std::lock_guard lock(m_mutex);
    slot = connection->slot;
    if (slot < 0 || m_slot_owner[slot] != connection)
      return;
    m_slot_owner[slot] = nullptr;
    m_manager.MarkDisconnected(slot);
    m_rtt[slot] = 0;
  }
  m_slots[slot]->SetNeutral();
  m_on_slot_change(slot, SlotState::Reconnecting);
}
}  // namespace ciface::PhoneRemote
