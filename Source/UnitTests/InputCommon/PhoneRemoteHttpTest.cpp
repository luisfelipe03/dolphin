// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <string>

#include <gtest/gtest.h>

#include "InputCommon/ControllerInterface/PhoneRemote/Http.h"

using namespace ciface::PhoneRemote::Http;

namespace
{
Request MakeUpgrade(std::string method, std::string path, bool with_key)
{
  Request request;
  request.method = std::move(method);
  request.path = std::move(path);
  request.headers["upgrade"] = "websocket";
  request.headers["sec-websocket-version"] = "13";
  if (with_key)
    request.headers["sec-websocket-key"] = "dGhlIHNhbXBsZSBub25jZQ==";
  return request;
}
}  // namespace

TEST(PhoneRemoteHttp, ParsesGetWithHeaders)
{
  const std::string head = "GET /app.js?v=2 HTTP/1.1\r\nHost: x\r\nUpGrade: WebSocket\r\n\r\n";
  const ParseResult result = ParseRequestHead(head + "rest");
  ASSERT_EQ(result.status, ParseStatus::Ok);
  EXPECT_EQ(result.request.method, "GET");
  EXPECT_EQ(result.request.path, "/app.js");
  EXPECT_EQ(result.request.headers.at("host"), "x");
  EXPECT_EQ(result.request.headers.at("upgrade"), "WebSocket");
  EXPECT_EQ(result.consumed, head.size());
}

TEST(PhoneRemoteHttp, KeepsQueryString)
{
  const ParseResult with_query = ParseRequestHead("GET /ws?t=abc&x=1 HTTP/1.1\r\n\r\n");
  ASSERT_EQ(with_query.status, ParseStatus::Ok);
  EXPECT_EQ(with_query.request.path, "/ws");
  EXPECT_EQ(with_query.request.query, "t=abc&x=1");

  const ParseResult without_query = ParseRequestHead("GET /ws HTTP/1.1\r\n\r\n");
  ASSERT_EQ(without_query.status, ParseStatus::Ok);
  EXPECT_EQ(without_query.request.query, "");
}

TEST(PhoneRemoteHttp, FindsQueryParameter)
{
  EXPECT_EQ(GetQueryParameter("t=abc&x=1", "t"), "abc");
  EXPECT_EQ(GetQueryParameter("x=1&t=abc", "t"), "abc");
  EXPECT_EQ(GetQueryParameter("t=", "t"), "");
  EXPECT_FALSE(GetQueryParameter("tt=abc", "t").has_value());
  EXPECT_FALSE(GetQueryParameter("x=1", "t").has_value());
  EXPECT_FALSE(GetQueryParameter("", "t").has_value());
  EXPECT_FALSE(GetQueryParameter("t", "t").has_value());
}

TEST(PhoneRemoteHttp, NeedsMoreDataWithoutTerminator)
{
  EXPECT_EQ(ParseRequestHead("GET / HTTP/1.1\r\nHost: x\r\n").status, ParseStatus::NeedMoreData);
  EXPECT_EQ(ParseRequestHead("").status, ParseStatus::NeedMoreData);
}

TEST(PhoneRemoteHttp, OversizedHeadIsBadRequest)
{
  EXPECT_EQ(ParseRequestHead(std::string(9000, 'a')).status, ParseStatus::BadRequest);
}

TEST(PhoneRemoteHttp, GarbageIsBadRequest)
{
  // Start of a TLS ClientHello sent to a plain-text parser.
  EXPECT_EQ(ParseRequestHead(std::string("\x16\x03\x01\x02\x05\r\n\r\n")).status,
            ParseStatus::BadRequest);
  EXPECT_EQ(ParseRequestHead("GET\r\n\r\n").status, ParseStatus::BadRequest);
  EXPECT_EQ(ParseRequestHead("GET / FTP/1.0\r\n\r\n").status, ParseStatus::BadRequest);
  EXPECT_EQ(ParseRequestHead("GET / HTTP/1.1\r\nNoColon\r\n\r\n").status, ParseStatus::BadRequest);
}

TEST(PhoneRemoteHttp, ResolvesKnownFiles)
{
  const auto index = ResolveStaticFile("/");
  ASSERT_TRUE(index.has_value());
  EXPECT_EQ(index->file_name, "index.html");
  EXPECT_EQ(index->content_type, "text/html; charset=utf-8");

  const auto js = ResolveStaticFile("/app.js");
  ASSERT_TRUE(js.has_value());
  EXPECT_EQ(js->file_name, "app.js");
  EXPECT_EQ(js->content_type, "text/javascript; charset=utf-8");

  const auto css = ResolveStaticFile("/style.css");
  ASSERT_TRUE(css.has_value());
  EXPECT_EQ(css->file_name, "style.css");
  EXPECT_EQ(css->content_type, "text/css; charset=utf-8");
}

// The icon a phone shows when the controller is added to its home screen.
TEST(PhoneRemoteHttp, ResolvesTheHomeScreenIcon)
{
  const auto icon = ResolveStaticFile("/icon.png");
  ASSERT_TRUE(icon.has_value());
  EXPECT_EQ(icon->file_name, "icon.png");
  EXPECT_EQ(icon->content_type, "image/png");
}

TEST(PhoneRemoteHttp, UnknownPathsAre404)
{
  for (const char* path : {"/../../etc/passwd", "/app.js/..", "/index.html", "//", "/%2e%2e/x", ""})
    EXPECT_FALSE(ResolveStaticFile(path).has_value()) << path;
}

TEST(PhoneRemoteHttp, DetectsWebSocketUpgrade)
{
  EXPECT_TRUE(IsWebSocketUpgrade(MakeUpgrade("GET", "/ws", true)));
  EXPECT_FALSE(IsWebSocketUpgrade(MakeUpgrade("GET", "/ws", false)));
  EXPECT_FALSE(IsWebSocketUpgrade(MakeUpgrade("GET", "/", true)));
  EXPECT_FALSE(IsWebSocketUpgrade(MakeUpgrade("POST", "/ws", true)));

  Request no_upgrade = MakeUpgrade("GET", "/ws", true);
  no_upgrade.headers.erase("upgrade");
  EXPECT_FALSE(IsWebSocketUpgrade(no_upgrade));

  // Only the protocol version this server speaks.
  Request old_version = MakeUpgrade("GET", "/ws", true);
  old_version.headers["sec-websocket-version"] = "8";
  EXPECT_FALSE(IsWebSocketUpgrade(old_version));
  Request no_version = MakeUpgrade("GET", "/ws", true);
  no_version.headers.erase("sec-websocket-version");
  EXPECT_FALSE(IsWebSocketUpgrade(no_version));

  // Header values are case-insensitive for the upgrade token.
  Request mixed_case = MakeUpgrade("GET", "/ws", true);
  mixed_case.headers["upgrade"] = "WebSocket";
  EXPECT_TRUE(IsWebSocketUpgrade(mixed_case));
}

TEST(PhoneRemoteHttp, AcceptsOnlyOwnOrigin)
{
  Request request;
  request.headers["host"] = "192.168.0.10:8443";

  request.headers["origin"] = "https://192.168.0.10:8443";
  EXPECT_TRUE(IsSameOrigin(request));

  // Another site the phone has open must not be able to drive a Wii Remote.
  request.headers["origin"] = "https://evil.example";
  EXPECT_FALSE(IsSameOrigin(request));
  request.headers["origin"] = "http://192.168.0.10:8443";
  EXPECT_FALSE(IsSameOrigin(request));
  request.headers["origin"] = "https://192.168.0.10:8443.evil.example";
  EXPECT_FALSE(IsSameOrigin(request));

  request.headers.erase("origin");
  EXPECT_FALSE(IsSameOrigin(request));

  request.headers["origin"] = "https://";
  request.headers["host"] = "";
  EXPECT_FALSE(IsSameOrigin(request));
}

TEST(PhoneRemoteHttp, ResponseHeadHasRequiredHeaders)
{
  const std::string head = BuildResponseHead(200, "text/css; charset=utf-8", 42);
  EXPECT_EQ(head.rfind("HTTP/1.1 200 OK\r\n", 0), 0u);
  EXPECT_NE(head.find("Content-Type: text/css; charset=utf-8\r\n"), std::string::npos);
  EXPECT_NE(head.find("Content-Length: 42\r\n"), std::string::npos);
  EXPECT_NE(head.find("Cache-Control: no-store\r\n"), std::string::npos);
  EXPECT_NE(head.find("Connection: close\r\n"), std::string::npos);
  EXPECT_EQ(head.substr(head.size() - 4), "\r\n\r\n");

  EXPECT_EQ(BuildResponseHead(404, "text/plain", 0).rfind("HTTP/1.1 404 Not Found\r\n", 0), 0u);
}

TEST(PhoneRemoteHttp, UpgradeResponseContainsAcceptKey)
{
  const std::string response = BuildUpgradeResponse("abc");
  EXPECT_EQ(response.rfind("HTTP/1.1 101 Switching Protocols\r\n", 0), 0u);
  EXPECT_NE(response.find("Upgrade: websocket\r\n"), std::string::npos);
  EXPECT_NE(response.find("Connection: Upgrade\r\n"), std::string::npos);
  EXPECT_NE(response.find("Sec-WebSocket-Accept: abc\r\n"), std::string::npos);
  EXPECT_EQ(response.substr(response.size() - 4), "\r\n\r\n");
}
