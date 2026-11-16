// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/ControllerInterface/PhoneRemote/WebSocket.h"

#include <array>

#include <mbedtls/base64.h>

#include "Common/Assert.h"
#include "Common/Crypto/SHA1.h"

namespace ciface::PhoneRemote::WebSocket
{
namespace
{
constexpr std::string_view HANDSHAKE_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

constexpr u8 FIN_BIT = 0x80;
constexpr u8 RSV_BITS = 0x70;
constexpr u8 OPCODE_BITS = 0x0F;
constexpr u8 MASK_BIT = 0x80;
constexpr u8 LENGTH_BITS = 0x7F;
constexpr size_t HEADER_SIZE = 2;
constexpr size_t MASK_SIZE = 4;

bool IsKnownOpcode(u8 opcode)
{
  switch (static_cast<Opcode>(opcode))
  {
  case Opcode::Text:
  case Opcode::Binary:
  case Opcode::Close:
  case Opcode::Ping:
  case Opcode::Pong:
    return true;
  default:
    return false;
  }
}

DecodeResult Error()
{
  return {DecodeStatus::ProtocolError, {}, 0};
}
}  // namespace

std::string ComputeAcceptKey(std::string_view sec_websocket_key)
{
  std::string input(sec_websocket_key);
  input += HANDSHAKE_GUID;
  const Common::SHA1::Digest digest = Common::SHA1::CalculateDigest(input);

  // 20 bytes encode to 28 base64 characters, plus the terminating NUL mbedtls writes.
  std::array<unsigned char, 29> encoded{};
  size_t encoded_size = 0;
  mbedtls_base64_encode(encoded.data(), encoded.size(), &encoded_size, digest.data(),
                        digest.size());
  return std::string(reinterpret_cast<const char*>(encoded.data()), encoded_size);
}

DecodeResult DecodeClientFrame(std::span<const u8> buffer)
{
  if (buffer.empty())
    return {};

  const u8 first = buffer[0];
  if ((first & FIN_BIT) == 0 || (first & RSV_BITS) != 0 || !IsKnownOpcode(first & OPCODE_BITS))
    return Error();

  if (buffer.size() < HEADER_SIZE)
    return {};

  const u8 second = buffer[1];
  if ((second & MASK_BIT) == 0)
    return Error();

  const size_t payload_size = second & LENGTH_BITS;
  if (payload_size > MAX_PAYLOAD)
    return Error();

  const size_t total_size = HEADER_SIZE + MASK_SIZE + payload_size;
  if (buffer.size() < total_size)
    return {};

  const auto mask = buffer.subspan(HEADER_SIZE, MASK_SIZE);
  const auto masked = buffer.subspan(HEADER_SIZE + MASK_SIZE, payload_size);

  DecodeResult result;
  result.status = DecodeStatus::Ok;
  result.frame.opcode = static_cast<Opcode>(first & OPCODE_BITS);
  result.frame.payload.resize(payload_size);
  for (size_t i = 0; i < payload_size; ++i)
    result.frame.payload[i] = masked[i] ^ mask[i % MASK_SIZE];
  result.consumed = total_size;
  return result;
}

std::vector<u8> EncodeServerFrame(Opcode opcode, std::span<const u8> payload)
{
  ASSERT(payload.size() <= MAX_PAYLOAD);

  std::vector<u8> frame;
  frame.reserve(HEADER_SIZE + payload.size());
  frame.push_back(FIN_BIT | static_cast<u8>(opcode));
  frame.push_back(static_cast<u8>(payload.size()));
  frame.insert(frame.end(), payload.begin(), payload.end());
  return frame;
}
}  // namespace ciface::PhoneRemote::WebSocket
