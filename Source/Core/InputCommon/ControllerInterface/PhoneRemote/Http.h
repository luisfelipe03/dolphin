// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Just enough HTTP/1.1 to serve the phone page and upgrade to a WebSocket.

#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace ciface::PhoneRemote::Http
{
constexpr size_t MAX_HEAD_SIZE = 8192;

struct Request
{
  std::string method;
  // Without the query string.
  std::string path;
  // Raw text after '?', or empty.
  std::string query;
  // Header names are lowercase.
  std::map<std::string, std::string> headers;
};

enum class ParseStatus
{
  NeedMoreData,
  Ok,
  BadRequest,
};

struct ParseResult
{
  ParseStatus status = ParseStatus::NeedMoreData;
  Request request;
  size_t consumed = 0;
};

// Looks for the end of the request head ("\r\n\r\n"). Anything larger than MAX_HEAD_SIZE
// without a terminator is a bad request.
ParseResult ParseRequestHead(std::string_view buffer);

struct StaticFile
{
  std::string_view file_name;
  std::string_view content_type;
};

// Fixed allow-list. Any other path returns nullopt.
std::optional<StaticFile> ResolveStaticFile(std::string_view path);

// Value of `name` in "a=1&b=2" style query text, without URL decoding.
std::optional<std::string> GetQueryParameter(std::string_view query, std::string_view name);

// GET /ws with "Upgrade: websocket", Sec-WebSocket-Version 13 and a Sec-WebSocket-Key.
bool IsWebSocketUpgrade(const Request& request);

// True when the Origin header is exactly "https://" + the Host header, i.e. the request comes
// from the page this server serves. Blocks other sites open on a phone from opening a socket.
bool IsSameOrigin(const Request& request);

// Always includes Cache-Control: no-store and Connection: close.
std::string BuildResponseHead(int status, std::string_view content_type, size_t content_length);
// 101 Switching Protocols.
std::string BuildUpgradeResponse(std::string_view accept_key);
}  // namespace ciface::PhoneRemote::Http
