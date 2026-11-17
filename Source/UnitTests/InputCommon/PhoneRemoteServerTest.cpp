// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <fmt/format.h>
#include <gtest/gtest.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>

#include "Common/FileUtil.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Certificate.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Protocol.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Server.h"
#include "InputCommon/ControllerInterface/PhoneRemote/SlotIO.h"

using namespace ciface::PhoneRemote;
using namespace std::chrono_literals;

namespace
{
constexpr std::string_view INDEX_HTML = "<html>phone</html>";
constexpr std::string_view APP_JS = "console.log(1);";
constexpr std::string_view STYLE_CSS = "body{}";
constexpr std::string_view PAIRING_TOKEN = "0123456789abcdef0123456789abcdef";

using Clock = std::chrono::steady_clock;

// Waits up to `timeout` for `condition` to become true.
bool WaitFor(const std::function<bool()>& condition, std::chrono::milliseconds timeout = 10000ms)
{
  const auto deadline = Clock::now() + timeout;
  while (Clock::now() < deadline)
  {
    if (condition())
      return true;
    std::this_thread::sleep_for(5ms);
  }
  return condition();
}

ClientId Id(u8 n)
{
  ClientId id{};
  id[0] = n;
  return id;
}

std::vector<u8> HelloBytes(u8 n)
{
  std::vector<u8> out{0x01};
  const ClientId id = Id(n);
  out.insert(out.end(), id.begin(), id.end());
  return out;
}

std::vector<u8> InputBytes(u16 buttons, float accel_left)
{
  std::vector<u8> out{0x02, 0x00, static_cast<u8>(buttons), static_cast<u8>(buttons >> 8)};
  const std::array<float, 7> values{NEUTRAL_ACCEL_UP, accel_left, 0, 0, 0, 0, 0};
  for (float v : values)
  {
    u32 bits;
    std::memcpy(&bits, &v, sizeof(bits));
    for (int i = 0; i < 4; ++i)
      out.push_back(static_cast<u8>(bits >> (8 * i)));
  }
  // Nunchuk stick at rest.
  out.push_back(0);
  out.push_back(0);
  return out;
}

// A masked client-to-server binary frame, as raw bytes.
std::string MaskedBinaryFrame(const std::vector<u8>& payload)
{
  const std::array<u8, 4> mask{0x12, 0x34, 0x56, 0x78};
  std::string frame;
  frame.push_back(static_cast<char>(0x82));
  frame.push_back(static_cast<char>(0x80 | payload.size()));
  frame.append(reinterpret_cast<const char*>(mask.data()), mask.size());
  for (size_t i = 0; i < payload.size(); ++i)
    frame.push_back(static_cast<char>(payload[i] ^ mask[i % 4]));
  return frame;
}

struct HttpResponse
{
  int status = 0;
  std::string head;
  std::string body;
};

// A TLS client speaking just enough HTTP and WebSocket to exercise the server.
class TestClient
{
public:
  explicit TestClient(u16 port, const char* host = "127.0.0.1") : m_port(port)
  {
    mbedtls_net_init(&m_net);
    mbedtls_ssl_init(&m_ssl);
    mbedtls_ssl_config_init(&m_conf);
    mbedtls_entropy_init(&m_entropy);
    mbedtls_ctr_drbg_init(&m_drbg);

    m_ok =
        mbedtls_ctr_drbg_seed(&m_drbg, mbedtls_entropy_func, &m_entropy, nullptr, 0) == 0 &&
        mbedtls_net_connect(&m_net, host, std::to_string(port).c_str(), MBEDTLS_NET_PROTO_TCP) == 0;
    if (!m_ok)
      return;

    const int on = 1;
    setsockopt(m_net.fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));

    mbedtls_ssl_config_defaults(&m_conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_authmode(&m_conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&m_conf, mbedtls_ctr_drbg_random, &m_drbg);
    mbedtls_ssl_conf_read_timeout(&m_conf, 3000);
    mbedtls_ssl_setup(&m_ssl, &m_conf);
    mbedtls_ssl_set_bio(&m_ssl, &m_net, mbedtls_net_send, nullptr, mbedtls_net_recv_timeout);

    int ret;
    while ((ret = mbedtls_ssl_handshake(&m_ssl)) != 0)
    {
      if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE)
      {
        m_ok = false;
        return;
      }
    }
  }

  ~TestClient()
  {
    mbedtls_ssl_free(&m_ssl);
    mbedtls_ssl_config_free(&m_conf);
    mbedtls_net_free(&m_net);
    mbedtls_ctr_drbg_free(&m_drbg);
    mbedtls_entropy_free(&m_entropy);
  }

  bool ok() const { return m_ok; }

  void SetReadTimeout(u32 ms) { mbedtls_ssl_conf_read_timeout(&m_conf, ms); }

  bool SendRaw(std::string_view data)
  {
    while (!data.empty())
    {
      const int ret = mbedtls_ssl_write(&m_ssl, reinterpret_cast<const unsigned char*>(data.data()),
                                        data.size());
      if (ret == MBEDTLS_ERR_SSL_WANT_WRITE || ret == MBEDTLS_ERR_SSL_WANT_READ)
        continue;
      if (ret <= 0)
        return false;
      data.remove_prefix(static_cast<size_t>(ret));
    }
    return true;
  }

  // Reads more bytes into m_buffer. Returns false on close, error or timeout.
  bool ReadMore()
  {
    std::array<unsigned char, 2048> chunk;
    const int ret = mbedtls_ssl_read(&m_ssl, chunk.data(), chunk.size());
    if (ret <= 0)
      return false;
    m_buffer.append(reinterpret_cast<const char*>(chunk.data()), static_cast<size_t>(ret));
    return true;
  }

  HttpResponse Get(std::string_view path)
  {
    SendRaw(fmt::format("GET {} HTTP/1.1\r\nHost: 127.0.0.1:{}\r\n\r\n", path, m_port));
    while (ReadMore())
    {
    }
    return ParseResponse(m_buffer);
  }

  // `extra` is sent in the same write as the request, before the server has answered.
  int Upgrade(std::string_view origin, std::string_view token = PAIRING_TOKEN,
              std::string_view extra = {})
  {
    std::string request =
        fmt::format("GET /ws?t={} HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nOrigin: {}\r\n"
                    "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                    "Sec-WebSocket-Version: 13\r\n\r\n",
                    token, m_port, origin);
    request += extra;
    SendRaw(request);
    size_t end;
    while ((end = m_buffer.find("\r\n\r\n")) == std::string::npos)
    {
      if (!ReadMore())
        return ParseResponse(m_buffer).status;
    }
    const HttpResponse response = ParseResponse(m_buffer.substr(0, end + 4));
    m_buffer.erase(0, end + 4);
    return response.status;
  }

  std::string OwnOrigin() const { return fmt::format("https://127.0.0.1:{}", m_port); }

  bool UpgradeToWebSocket() { return Upgrade(OwnOrigin()) == 101; }

  bool SendFrame(u8 first_byte, const std::vector<u8>& payload, bool masked = true)
  {
    std::string frame;
    frame.push_back(static_cast<char>(first_byte));
    frame.push_back(static_cast<char>((masked ? 0x80 : 0) | payload.size()));
    const std::array<u8, 4> mask{0x12, 0x34, 0x56, 0x78};
    if (masked)
      frame.append(reinterpret_cast<const char*>(mask.data()), mask.size());
    for (size_t i = 0; i < payload.size(); ++i)
      frame.push_back(static_cast<char>(masked ? payload[i] ^ mask[i % 4] : payload[i]));
    return SendRaw(frame);
  }

  bool SendBinary(const std::vector<u8>& payload) { return SendFrame(0x82, payload); }

  // Next binary message from the server, skipping other frames.
  std::optional<std::vector<u8>> ReadBinary()
  {
    while (true)
    {
      while (m_buffer.size() >= 2 &&
             m_buffer.size() >= 2 + static_cast<size_t>(static_cast<u8>(m_buffer[1]) & 0x7F))
      {
        const u8 opcode = static_cast<u8>(m_buffer[0]) & 0x0F;
        const size_t size = static_cast<u8>(m_buffer[1]) & 0x7F;
        std::vector<u8> payload(m_buffer.begin() + 2, m_buffer.begin() + 2 + size);
        m_buffer.erase(0, 2 + size);
        if (opcode == 0x2)
          return payload;
      }
      if (!ReadMore())
        return std::nullopt;
    }
  }

  // True when the server closed the connection within the read timeout.
  bool IsClosedByServer()
  {
    std::array<unsigned char, 256> chunk;
    while (true)
    {
      const int ret = mbedtls_ssl_read(&m_ssl, chunk.data(), chunk.size());
      if (ret > 0)
        continue;
      return ret == 0 || ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY ||
             ret == MBEDTLS_ERR_NET_CONN_RESET || ret == MBEDTLS_ERR_NET_RECV_FAILED;
    }
  }

  void Close() { mbedtls_net_free(&m_net); }

private:
  static HttpResponse ParseResponse(const std::string& raw)
  {
    HttpResponse response;
    const size_t end = raw.find("\r\n\r\n");
    response.head = raw.substr(0, end);
    if (end != std::string::npos)
      response.body = raw.substr(end + 4);
    if (raw.starts_with("HTTP/1.1 ") && raw.size() >= 12)
      response.status = std::stoi(raw.substr(9, 3));
    return response;
  }

  u16 m_port;
  bool m_ok = false;
  std::string m_buffer;
  mbedtls_net_context m_net;
  mbedtls_ssl_context m_ssl;
  mbedtls_ssl_config m_conf;
  mbedtls_entropy_context m_entropy;
  mbedtls_ctr_drbg_context m_drbg;
};

class PhoneRemoteServer : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_web_root = File::CreateTempDir() + "/";
    File::WriteStringToFile(m_web_root + "index.html", INDEX_HTML);
    File::WriteStringToFile(m_web_root + "app.js", APP_JS);
    File::WriteStringToFile(m_web_root + "style.css", STYLE_CSS);

    static const std::optional<CertificatePair> certificate = GenerateCertificate();
    ASSERT_TRUE(certificate.has_value());

    for (auto& slot : m_slots)
      slot = std::make_shared<SlotIO>();

    m_server = MakeServer(0);
    std::string error;
    ASSERT_TRUE(m_server->Start(&error)) << error;
    m_port = m_server->GetPort();
    ASSERT_NE(m_port, 0);
  }

  void TearDown() override
  {
    m_server.reset();
    File::DeleteDirRecursively(m_web_root);
  }

  std::unique_ptr<Server> MakeServer(u16 port,
                                     const std::function<void(ServerConfig&)>& adjust = {})
  {
    static const std::optional<CertificatePair> certificate = GenerateCertificate();
    ServerConfig config;
    config.port = port;
    config.bind_address = "127.0.0.1";
    config.web_root = m_web_root;
    config.certificate = *certificate;
    config.pairing_token = PAIRING_TOKEN;
    if (adjust)
      adjust(config);
    return std::make_unique<Server>(config, m_slots, [this](int slot, SlotState state) {
      std::lock_guard lock(m_events_mutex);
      m_events.emplace_back(slot, state);
    });
  }

  // Replaces the fixture's server with one whose configuration was adjusted.
  void Restart(const std::function<void(ServerConfig&)>& adjust)
  {
    m_server.reset();
    m_server = MakeServer(0, adjust);
    std::string error;
    ASSERT_TRUE(m_server->Start(&error)) << error;
    m_port = m_server->GetPort();
  }

  // Connects, upgrades and sends Hello for client `n`. Returns the server's first reply.
  std::unique_ptr<TestClient> Join(u8 n, std::vector<u8>* reply = nullptr)
  {
    auto client = std::make_unique<TestClient>(m_port);
    EXPECT_TRUE(client->ok());
    EXPECT_TRUE(client->UpgradeToWebSocket());
    EXPECT_TRUE(client->SendBinary(HelloBytes(n)));
    const auto message = client->ReadBinary();
    EXPECT_TRUE(message.has_value());
    if (reply && message)
      *reply = *message;
    return client;
  }

  SlotState StateOf(int slot) const { return m_server->GetStatus()[slot].state; }

  bool HasEvent(int slot, SlotState state)
  {
    std::lock_guard lock(m_events_mutex);
    return std::ranges::find(m_events, std::pair{slot, state}) != m_events.end();
  }

  std::string m_web_root;
  std::array<std::shared_ptr<SlotIO>, NUM_SLOTS> m_slots;
  std::unique_ptr<Server> m_server;
  u16 m_port = 0;
  std::mutex m_events_mutex;
  std::vector<std::pair<int, SlotState>> m_events;
};
}  // namespace

TEST_F(PhoneRemoteServer, ServesIndexOverTls)
{
  TestClient client(m_port);
  ASSERT_TRUE(client.ok());
  const HttpResponse response = client.Get("/");
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.body, INDEX_HTML);
  EXPECT_NE(response.head.find("Content-Type: text/html; charset=utf-8"), std::string::npos);
}

// Browsers open several connections at once, and several phones may scan together; every
// handshake draws from the server's RNG at the same time.
TEST_F(PhoneRemoteServer, ConcurrentHandshakesAllSucceed)
{
  constexpr int CLIENTS = 8;
  std::array<int, CLIENTS> statuses{};
  std::vector<std::thread> threads;
  for (int i = 0; i < CLIENTS; ++i)
  {
    threads.emplace_back([this, i, &statuses] {
      TestClient client(m_port);
      statuses[i] = client.ok() ? client.Get("/").status : -1;
    });
  }
  for (auto& thread : threads)
    thread.join();
  for (int i = 0; i < CLIENTS; ++i)
    EXPECT_EQ(statuses[i], 200) << "client " << i;
}

TEST_F(PhoneRemoteServer, UnknownPathIs404)
{
  TestClient traversal(m_port);
  EXPECT_EQ(traversal.Get("/../x").status, 404);
  TestClient unknown(m_port);
  EXPECT_EQ(unknown.Get("/nada").status, 404);
}

TEST_F(PhoneRemoteServer, UpgradeFromOtherOriginIsRejected)
{
  TestClient client(m_port);
  ASSERT_TRUE(client.ok());
  EXPECT_EQ(client.Upgrade("https://evil.example"), 403);
  EXPECT_EQ(StateOf(0), SlotState::Free);
}

namespace
{
sockaddr_storage Peer(const char* ip)
{
  sockaddr_storage storage{};
  auto* v4 = reinterpret_cast<sockaddr_in*>(&storage);
  auto* v6 = reinterpret_cast<sockaddr_in6*>(&storage);
  if (inet_pton(AF_INET, ip, &v4->sin_addr) == 1)
    v4->sin_family = AF_INET;
  else if (inet_pton(AF_INET6, ip, &v6->sin6_addr) == 1)
    v6->sin6_family = AF_INET6;
  return storage;
}

LocalNetwork Network(const char* ip, int prefix)
{
  LocalNetwork network;
  const sockaddr_storage peer = Peer(ip);
  if (peer.ss_family == AF_INET)
  {
    network.family = AF_INET;
    std::memcpy(network.address.data(), &reinterpret_cast<const sockaddr_in*>(&peer)->sin_addr, 4);
  }
  else
  {
    network.family = AF_INET6;
    std::memcpy(network.address.data(), &reinterpret_cast<const sockaddr_in6*>(&peer)->sin6_addr,
                16);
  }
  for (int bit = 0; bit < prefix; ++bit)
    network.mask[bit / 8] |= static_cast<u8>(0x80 >> (bit % 8));
  return network;
}

bool Allowed(const char* ip, const std::vector<LocalNetwork>& networks)
{
  const sockaddr_storage peer = Peer(ip);
  return IsLocalPeer(reinterpret_cast<const sockaddr*>(&peer), networks);
}
}  // namespace

TEST(PhoneRemotePeers, OnlyLocalNetworksAreAccepted)
{
  const std::vector<LocalNetwork> networks{Network("192.168.1.101", 24),
                                           Network("2804:18:6076:4e19::1", 64)};

  EXPECT_TRUE(Allowed("192.168.1.50", networks));
  EXPECT_TRUE(Allowed("2804:18:6076:4e19:aaaa:bbbb:cccc:dddd", networks));
  // A dual-stack socket reports IPv4 peers as IPv4-mapped IPv6.
  EXPECT_TRUE(Allowed("::ffff:192.168.1.50", networks));
  // Loopback is always local.
  EXPECT_TRUE(Allowed("127.0.0.1", networks));
  EXPECT_TRUE(Allowed("::1", networks));

  // The rest of the internet.
  EXPECT_FALSE(Allowed("8.8.8.8", networks));
  EXPECT_FALSE(Allowed("::ffff:8.8.8.8", networks));
  EXPECT_FALSE(Allowed("192.168.2.50", networks));
  EXPECT_FALSE(Allowed("2804:18:6076:4e20::1", networks));
  EXPECT_FALSE(Allowed("2001:db8::1", networks));
  EXPECT_FALSE(Allowed("192.168.1.50", {}));
}

TEST(PhoneRemotePairing, TokenIsRandomHex)
{
  const std::string a = GeneratePairingToken();
  const std::string b = GeneratePairingToken();
  EXPECT_EQ(a.size(), 32u);
  EXPECT_EQ(a.find_first_not_of("0123456789abcdef"), std::string::npos);
  EXPECT_NE(a, b);
}

TEST_F(PhoneRemoteServer, UpgradeWithoutPairingTokenIsRejected)
{
  TestClient wrong(m_port);
  ASSERT_TRUE(wrong.ok());
  EXPECT_EQ(wrong.Upgrade(wrong.OwnOrigin(), "ffffffffffffffffffffffffffffffff"), 403);

  TestClient prefix(m_port);
  ASSERT_TRUE(prefix.ok());
  EXPECT_EQ(prefix.Upgrade(prefix.OwnOrigin(), PAIRING_TOKEN.substr(0, 8)), 403);

  TestClient empty(m_port);
  ASSERT_TRUE(empty.ok());
  EXPECT_EQ(empty.Upgrade(empty.OwnOrigin(), ""), 403);

  EXPECT_EQ(StateOf(0), SlotState::Free);
}

TEST_F(PhoneRemoteServer, HelloAssignsSlotZero)
{
  std::vector<u8> reply;
  auto client = Join('a', &reply);
  EXPECT_EQ(reply, BuildSlot(0));
  EXPECT_EQ(StateOf(0), SlotState::Connected);
  EXPECT_TRUE(HasEvent(0, SlotState::Connected));
}

// A client may send its first frame without waiting for the 101 response.
TEST_F(PhoneRemoteServer, FrameSentWithTheUpgradeRequestIsProcessed)
{
  TestClient client(m_port);
  ASSERT_TRUE(client.ok());
  ASSERT_EQ(client.Upgrade(client.OwnOrigin(), PAIRING_TOKEN, MaskedBinaryFrame(HelloBytes('a'))),
            101);
  EXPECT_EQ(client.ReadBinary(), BuildSlot(0));
}

// An upgraded socket that never says Hello is closed at the handshake deadline.
TEST_F(PhoneRemoteServer, SilentAfterUpgradeIsDroppedAtDeadline)
{
  // A short deadline keeps the test fast; only the lower bound is asserted, so a busy machine
  // cannot make it fail.
  Restart([](ServerConfig& config) { config.handshake_timeout = 400ms; });
  const auto start = Clock::now();
  TestClient client(m_port);
  ASSERT_TRUE(client.ok());
  ASSERT_TRUE(client.UpgradeToWebSocket());
  client.SetReadTimeout(30000);

  EXPECT_TRUE(client.IsClosedByServer());
  EXPECT_GE(Clock::now() - start, 400ms);
  EXPECT_EQ(StateOf(0), SlotState::Free);
}

// A phone that joins while the game is rumbling is told so.
TEST_F(PhoneRemoteServer, RumbleStateIsSentOnJoin)
{
  m_slots[0]->SetRumble(true);
  std::vector<u8> reply;
  auto client = Join('a', &reply);
  EXPECT_EQ(reply, BuildSlot(0));
  EXPECT_EQ(client->ReadBinary(), BuildRumble(true));
}

TEST_F(PhoneRemoteServer, InputReachesSlotIO)
{
  auto client = Join('a');
  ASSERT_TRUE(client->SendBinary(InputBytes(Button::A, 2.5f)));
  EXPECT_TRUE(WaitFor([&] {
    const InputFrame frame = m_slots[0]->GetFrame();
    return frame.buttons == Button::A && frame.accel_left == 2.5f;
  }));
}

TEST_F(PhoneRemoteServer, PingIsAnsweredWithSameNonce)
{
  auto client = Join('a');
  ASSERT_TRUE(client->SendBinary({0x03, 0x04, 0x03, 0x02, 0x01}));
  EXPECT_EQ(client->ReadBinary(), BuildPong(0x01020304));
}

TEST_F(PhoneRemoteServer, RttIsReportedInStatus)
{
  auto client = Join('a');
  ASSERT_TRUE(client->SendBinary({0x04, 37, 0}));
  EXPECT_TRUE(WaitFor([&] { return m_server->GetStatus()[0].rtt_ms == 37; }));
}

// The pointer sensitivity a phone chose shows up in its slot's status, and a slot that is freed
// goes back to the default.
TEST_F(PhoneRemoteServer, PointerSensitivityIsReportedInStatus)
{
  EXPECT_EQ(m_server->GetStatus()[0].pointer_sensitivity, DEFAULT_POINTER_SENSITIVITY);

  auto client = Join('a');
  ASSERT_TRUE(client->SendBinary(std::vector<u8>{0x05, 60}));
  EXPECT_TRUE(WaitFor([&] { return m_server->GetStatus()[0].pointer_sensitivity == 60; }));

  m_server->ReleaseSlot(0);
  EXPECT_EQ(m_server->GetStatus()[0].pointer_sensitivity, DEFAULT_POINTER_SENSITIVITY);
}

TEST_F(PhoneRemoteServer, FifthClientGetsFull)
{
  std::vector<std::unique_ptr<TestClient>> clients;
  for (u8 i = 0; i < NUM_SLOTS; ++i)
  {
    std::vector<u8> reply;
    clients.push_back(Join(i, &reply));
    EXPECT_EQ(reply, BuildSlot(i));
  }

  std::vector<u8> reply;
  auto fifth = Join(9, &reply);
  EXPECT_EQ(reply, BuildFull());
  EXPECT_TRUE(fifth->IsClosedByServer());
}

TEST_F(PhoneRemoteServer, DisconnectReservesSlotAndGoesNeutral)
{
  auto client = Join('a');
  ASSERT_TRUE(client->SendBinary(InputBytes(Button::B, 0)));
  ASSERT_TRUE(WaitFor([&] { return m_slots[0]->GetFrame().buttons == Button::B; }));
  client.reset();

  EXPECT_TRUE(WaitFor([&] { return StateOf(0) == SlotState::Reconnecting; }));
  EXPECT_EQ(m_slots[0]->GetFrame().buttons, 0);
  EXPECT_TRUE(HasEvent(0, SlotState::Reconnecting));

  std::vector<u8> reply;
  auto again = Join('a', &reply);
  EXPECT_EQ(reply, BuildSlot(0));
  EXPECT_EQ(StateOf(0), SlotState::Connected);
}

TEST_F(PhoneRemoteServer, SecondTabReplacesFirst)
{
  auto first = Join('a');
  std::vector<u8> reply;
  auto second = Join('a', &reply);
  EXPECT_EQ(reply, BuildSlot(0));
  EXPECT_EQ(first->ReadBinary(), BuildReplaced());
  EXPECT_TRUE(first->IsClosedByServer());

  // The slot stays with the second tab.
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(StateOf(0), SlotState::Connected);
  EXPECT_EQ(StateOf(1), SlotState::Free);
}

TEST_F(PhoneRemoteServer, SilentClientBecomesReconnecting)
{
  Restart([](ServerConfig& config) { config.idle_timeout = 400ms; });
  // Measured from before the phone's last message, so only a lower bound is certain.
  const auto start = Clock::now();
  auto client = Join('a');
  ASSERT_TRUE(WaitFor([&] { return StateOf(0) == SlotState::Reconnecting; }, 30000ms));
  EXPECT_GE(Clock::now() - start, 400ms);
}

// Connections that never speak must not keep phones out: when the server is at its connection
// limit, the oldest connection that has not joined a slot gives way.
TEST_F(PhoneRemoteServer, SilentConnectionsDoNotKeepPhonesOut)
{
  auto first = Join('a');
  ASSERT_EQ(StateOf(0), SlotState::Connected);

  std::array<mbedtls_net_context, 16> silent;
  for (auto& raw : silent)
  {
    mbedtls_net_init(&raw);
    ASSERT_EQ(mbedtls_net_connect(&raw, "127.0.0.1", std::to_string(m_port).c_str(),
                                  MBEDTLS_NET_PROTO_TCP),
              0);
  }

  std::vector<u8> reply;
  auto second = Join('b', &reply);
  EXPECT_EQ(reply, BuildSlot(1));
  // The phone that was already playing is not the one that gave way.
  EXPECT_EQ(StateOf(0), SlotState::Connected);

  for (auto& raw : silent)
    mbedtls_net_free(&raw);
}

TEST_F(PhoneRemoteServer, StalledHandshakeDoesNotBlockOthers)
{
  Restart([](ServerConfig& config) { config.handshake_timeout = 60000ms; });
  mbedtls_net_context raw;
  mbedtls_net_init(&raw);
  ASSERT_EQ(
      mbedtls_net_connect(&raw, "127.0.0.1", std::to_string(m_port).c_str(), MBEDTLS_NET_PROTO_TCP),
      0);

  // Joining must not wait for the stalled connection's deadline.
  const auto start = Clock::now();
  std::vector<u8> reply;
  auto client = Join('a', &reply);
  EXPECT_EQ(reply, BuildSlot(0));
  EXPECT_LT(Clock::now() - start, 30000ms);
  EXPECT_EQ(StateOf(1), SlotState::Free);

  mbedtls_net_free(&raw);
}

TEST_F(PhoneRemoteServer, MalformedFrameDropsConnection)
{
  auto client = Join('a');
  ASSERT_TRUE(client->SendFrame(0x82, {0x03, 0, 0, 0, 0}, false));
  EXPECT_TRUE(client->IsClosedByServer());
  EXPECT_TRUE(WaitFor([&] { return StateOf(0) == SlotState::Reconnecting; }));
}

TEST_F(PhoneRemoteServer, RumbleIsPushedToClient)
{
  auto client = Join('a');
  m_slots[0]->SetRumble(true);
  EXPECT_EQ(client->ReadBinary(), BuildRumble(true));
}

// Wii Remote speaker audio goes to the phone that owns the slot, split into messages that fit
// one WebSocket frame, and is reported as taken so the computer does not play it too.
TEST_F(PhoneRemoteServer, SpeakerSamplesArePushedToClient)
{
  auto client = Join('a');

  std::vector<s16> samples(MAX_SPEAKER_SAMPLES + 4);
  for (size_t i = 0; i < samples.size(); ++i)
    samples[i] = static_cast<s16>(i * 100);

  EXPECT_TRUE(m_slots[0]->PushSpeaker(6000, 127, samples));
  const std::span<const s16> all(samples);
  EXPECT_EQ(client->ReadBinary(), BuildSpeaker(6000, 127, all.first(MAX_SPEAKER_SAMPLES)));
  EXPECT_EQ(client->ReadBinary(), BuildSpeaker(6000, 127, all.subspan(MAX_SPEAKER_SAMPLES)));
}

// With no phone in the slot nobody takes the audio, so the computer plays it as usual.
TEST_F(PhoneRemoteServer, SpeakerSamplesAreNotTakenWithoutAPhone)
{
  const std::array<s16, 4> samples{1, 2, 3, 4};
  EXPECT_FALSE(m_slots[0]->PushSpeaker(6000, 127, samples));

  auto client = Join('a');
  client.reset();
  ASSERT_TRUE(WaitFor([&] { return StateOf(0) == SlotState::Reconnecting; }));
  EXPECT_FALSE(m_slots[0]->PushSpeaker(6000, 127, samples));
}

TEST_F(PhoneRemoteServer, ReleaseSlotFreesIt)
{
  auto client = Join('a');
  m_server->ReleaseSlot(0);
  // The page must be told, or it would treat the close as a network drop and rejoin.
  EXPECT_EQ(client->ReadBinary(), BuildReleased());
  EXPECT_TRUE(client->IsClosedByServer());
  EXPECT_EQ(StateOf(0), SlotState::Free);
  EXPECT_TRUE(HasEvent(0, SlotState::Free));

  std::vector<u8> reply;
  auto other = Join('b', &reply);
  EXPECT_EQ(reply, BuildSlot(0));
}

// Bound to every address, the server must answer over IPv6 too (IPv6-only networks such as some
// iPhone hotspots) without losing IPv4.
TEST_F(PhoneRemoteServer, AnyAddressServesIpv4AndIpv6)
{
  static const std::optional<CertificatePair> certificate = GenerateCertificate();
  ServerConfig config;
  config.port = 0;
  config.web_root = m_web_root;
  config.certificate = *certificate;
  config.pairing_token = PAIRING_TOKEN;
  Server server(config, m_slots, [](int, SlotState) {});
  std::string error;
  ASSERT_TRUE(server.Start(&error)) << error;

  TestClient v4(server.GetPort());
  ASSERT_TRUE(v4.ok());
  EXPECT_EQ(v4.Get("/").status, 200);

  TestClient v6(server.GetPort(), "::1");
  ASSERT_TRUE(v6.ok());
  EXPECT_EQ(v6.Get("/").status, 200);
}

TEST_F(PhoneRemoteServer, StartFailsOnBusyPort)
{
  auto second = MakeServer(m_port);
  std::string error;
  EXPECT_FALSE(second->Start(&error));
  EXPECT_FALSE(error.empty());
}

TEST_F(PhoneRemoteServer, StopIsCleanWithClientsConnected)
{
  // Stopping must not wait for any connection's timeout.
  Restart([](ServerConfig& config) {
    config.handshake_timeout = 60000ms;
    config.idle_timeout = 60000ms;
  });
  auto a = Join('a');
  auto b = Join('b');
  const auto start = Clock::now();
  m_server->Stop();
  EXPECT_LT(Clock::now() - start, 30000ms);
  EXPECT_EQ(StateOf(0), SlotState::Free);
  EXPECT_EQ(m_slots[0]->GetFrame().buttons, 0);
}
