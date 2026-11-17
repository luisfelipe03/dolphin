// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/ControllerInterface/PhoneRemote/Http.h"

#include <array>

#include <fmt/format.h>

#include "Common/StringUtil.h"

namespace ciface::PhoneRemote::Http
{
namespace
{
constexpr std::string_view HEAD_END = "\r\n\r\n";
constexpr std::string_view LINE_END = "\r\n";

constexpr std::array<std::pair<std::string_view, StaticFile>, 4> STATIC_FILES{{
    {"/", {"index.html", "text/html; charset=utf-8"}},
    {"/app.js", {"app.js", "text/javascript; charset=utf-8"}},
    {"/style.css", {"style.css", "text/css; charset=utf-8"}},
    {"/icon.png", {"icon.png", "image/png"}},
}};

ParseResult BadRequest()
{
  return {ParseStatus::BadRequest, {}, 0};
}

bool ParseRequestLine(std::string_view line, Request* request)
{
  const size_t first_space = line.find(' ');
  if (first_space == std::string_view::npos || first_space == 0)
    return false;
  const size_t second_space = line.find(' ', first_space + 1);
  if (second_space == std::string_view::npos)
    return false;

  const std::string_view method = line.substr(0, first_space);
  const std::string_view target = line.substr(first_space + 1, second_space - first_space - 1);
  const std::string_view version = line.substr(second_space + 1);

  if (!version.starts_with("HTTP/1.") || !target.starts_with('/'))
    return false;
  for (char c : method)
  {
    if (c < 'A' || c > 'Z')
      return false;
  }

  request->method = method;
  const size_t question_mark = target.find('?');
  request->path = target.substr(0, question_mark);
  if (question_mark != std::string_view::npos)
    request->query = target.substr(question_mark + 1);
  return true;
}

std::string_view StatusText(int status)
{
  switch (status)
  {
  case 200:
    return "OK";
  case 400:
    return "Bad Request";
  case 403:
    return "Forbidden";
  case 404:
    return "Not Found";
  default:
    return "Error";
  }
}
}  // namespace

ParseResult ParseRequestHead(std::string_view buffer)
{
  const size_t head_end = buffer.find(HEAD_END);
  if (head_end == std::string_view::npos)
  {
    if (buffer.size() > MAX_HEAD_SIZE)
      return BadRequest();
    return {};
  }
  if (head_end + HEAD_END.size() > MAX_HEAD_SIZE)
    return BadRequest();

  // Each line, including the last one, ends with "\r\n".
  std::string_view rest = buffer.substr(0, head_end + LINE_END.size());

  ParseResult result;
  bool first_line = true;
  while (!rest.empty())
  {
    const size_t line_end = rest.find(LINE_END);
    const std::string_view line = rest.substr(0, line_end);
    rest.remove_prefix(line_end + LINE_END.size());

    if (first_line)
    {
      if (!ParseRequestLine(line, &result.request))
        return BadRequest();
      first_line = false;
      continue;
    }

    const size_t colon = line.find(':');
    if (colon == std::string_view::npos || colon == 0)
      return BadRequest();

    std::string name(line.substr(0, colon));
    Common::ToLower(&name);
    result.request.headers[std::move(name)] = StripWhitespace(line.substr(colon + 1));
  }

  result.status = ParseStatus::Ok;
  result.consumed = head_end + HEAD_END.size();
  return result;
}

std::optional<StaticFile> ResolveStaticFile(std::string_view path)
{
  for (const auto& [route, file] : STATIC_FILES)
  {
    if (route == path)
      return file;
  }
  return std::nullopt;
}

std::optional<std::string> GetQueryParameter(std::string_view query, std::string_view name)
{
  while (!query.empty())
  {
    const size_t amp = query.find('&');
    const std::string_view pair = query.substr(0, amp);
    const size_t equals = pair.find('=');
    if (equals != std::string_view::npos && pair.substr(0, equals) == name)
      return std::string(pair.substr(equals + 1));
    if (amp == std::string_view::npos)
      break;
    query.remove_prefix(amp + 1);
  }
  return std::nullopt;
}

bool IsWebSocketUpgrade(const Request& request)
{
  if (request.method != "GET" || request.path != "/ws")
    return false;

  const auto upgrade = request.headers.find("upgrade");
  if (upgrade == request.headers.end() ||
      !Common::CaseInsensitiveEquals(upgrade->second, "websocket"))
    return false;

  const auto version = request.headers.find("sec-websocket-version");
  if (version == request.headers.end() || version->second != "13")
    return false;

  const auto key = request.headers.find("sec-websocket-key");
  return key != request.headers.end() && !key->second.empty();
}

bool IsSameOrigin(const Request& request)
{
  const auto origin = request.headers.find("origin");
  const auto host = request.headers.find("host");
  if (origin == request.headers.end() || host == request.headers.end() || host->second.empty())
    return false;
  return origin->second == "https://" + host->second;
}

std::string BuildResponseHead(int status, std::string_view content_type, size_t content_length)
{
  return fmt::format("HTTP/1.1 {} {}\r\n"
                     "Content-Type: {}\r\n"
                     "Content-Length: {}\r\n"
                     "Cache-Control: no-store\r\n"
                     "Connection: close\r\n"
                     "\r\n",
                     status, StatusText(status), content_type, content_length);
}

std::string BuildUpgradeResponse(std::string_view accept_key)
{
  return fmt::format("HTTP/1.1 101 Switching Protocols\r\n"
                     "Upgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Accept: {}\r\n"
                     "\r\n",
                     accept_key);
}
}  // namespace ciface::PhoneRemote::Http
