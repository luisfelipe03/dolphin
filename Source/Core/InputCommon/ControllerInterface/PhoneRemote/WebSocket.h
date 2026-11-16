// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Minimal RFC 6455 support: handshake accept key and single-frame messages of at most
// 125 bytes, which is all the phone remote protocol needs.

#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Common/CommonTypes.h"

namespace ciface::PhoneRemote::WebSocket
{
enum class Opcode : u8
{
  Text = 0x1,
  Binary = 0x2,
  Close = 0x8,
  Ping = 0x9,
  Pong = 0xA,
};

constexpr size_t MAX_PAYLOAD = 125;

// base64(SHA1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
std::string ComputeAcceptKey(std::string_view sec_websocket_key);

struct Frame
{
  Opcode opcode = Opcode::Binary;
  std::vector<u8> payload;
};

enum class DecodeStatus
{
  NeedMoreData,
  Ok,
  ProtocolError,
};

struct DecodeResult
{
  DecodeStatus status = DecodeStatus::NeedMoreData;
  Frame frame;
  size_t consumed = 0;
};

// Decodes one client-to-server frame from the start of `buffer`.
// Unmasked, fragmented, reserved-bit, unknown-opcode and extended-length frames are errors.
DecodeResult DecodeClientFrame(std::span<const u8> buffer);

// Server-to-client frame: FIN set, unmasked. payload.size() must be <= MAX_PAYLOAD.
std::vector<u8> EncodeServerFrame(Opcode opcode, std::span<const u8> payload);
}  // namespace ciface::PhoneRemote::WebSocket
