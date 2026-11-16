// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <span>
#include <vector>

#include <gtest/gtest.h>

#include "Common/CommonTypes.h"
#include "InputCommon/ControllerInterface/PhoneRemote/WebSocket.h"

using namespace ciface::PhoneRemote::WebSocket;

namespace
{
// Masked client frame: Binary, payload {0x11, 0x22, 0x33}, mask {1, 2, 3, 4}.
const std::vector<u8> MASKED_BINARY{0x82, 0x83,        0x01,        0x02,       0x03,
                                    0x04, 0x11 ^ 0x01, 0x22 ^ 0x02, 0x33 ^ 0x03};

// Same layout as MASKED_BINARY but with a custom first byte.
std::vector<u8> WithFirstByte(u8 first)
{
  std::vector<u8> frame = MASKED_BINARY;
  frame[0] = first;
  return frame;
}
}  // namespace

TEST(PhoneRemoteWebSocket, AcceptKeyMatchesRfcExample)
{
  EXPECT_EQ(ComputeAcceptKey("dGhlIHNhbXBsZSBub25jZQ=="), "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

TEST(PhoneRemoteWebSocket, DecodesMaskedBinaryFrame)
{
  const DecodeResult result = DecodeClientFrame(MASKED_BINARY);
  ASSERT_EQ(result.status, DecodeStatus::Ok);
  EXPECT_EQ(result.frame.opcode, Opcode::Binary);
  EXPECT_EQ(result.frame.payload, (std::vector<u8>{0x11, 0x22, 0x33}));
  EXPECT_EQ(result.consumed, 9u);
}

TEST(PhoneRemoteWebSocket, NeedsMoreDataOnTruncation)
{
  for (size_t size = 0; size < MASKED_BINARY.size(); ++size)
  {
    const DecodeResult result = DecodeClientFrame(std::span<const u8>(MASKED_BINARY.data(), size));
    EXPECT_EQ(result.status, DecodeStatus::NeedMoreData) << "prefix of " << size;
    EXPECT_EQ(result.consumed, 0u) << "prefix of " << size;
  }
}

TEST(PhoneRemoteWebSocket, DecodesTwoFramesBackToBack)
{
  // Second frame: Text, empty payload, masked.
  std::vector<u8> buffer = MASKED_BINARY;
  const std::vector<u8> second{0x81, 0x80, 0xAA, 0xBB, 0xCC, 0xDD};
  buffer.insert(buffer.end(), second.begin(), second.end());

  const DecodeResult first = DecodeClientFrame(buffer);
  ASSERT_EQ(first.status, DecodeStatus::Ok);
  EXPECT_EQ(first.consumed, MASKED_BINARY.size());

  const DecodeResult next = DecodeClientFrame(std::span<const u8>(buffer).subspan(first.consumed));
  ASSERT_EQ(next.status, DecodeStatus::Ok);
  EXPECT_EQ(next.frame.opcode, Opcode::Text);
  EXPECT_TRUE(next.frame.payload.empty());
  EXPECT_EQ(next.consumed, second.size());
}

TEST(PhoneRemoteWebSocket, RejectsUnmaskedFrame)
{
  EXPECT_EQ(DecodeClientFrame(std::vector<u8>{0x82, 0x01, 0xAA}).status,
            DecodeStatus::ProtocolError);
}

TEST(PhoneRemoteWebSocket, RejectsExtendedLength)
{
  EXPECT_EQ(DecodeClientFrame(std::vector<u8>{0x82, 0xFE, 0x00, 0x80}).status,
            DecodeStatus::ProtocolError);
  EXPECT_EQ(DecodeClientFrame(std::vector<u8>{0x82, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0x80}).status,
            DecodeStatus::ProtocolError);
}

TEST(PhoneRemoteWebSocket, RejectsFragmentedFrame)
{
  EXPECT_EQ(DecodeClientFrame(WithFirstByte(0x02)).status, DecodeStatus::ProtocolError);
}

TEST(PhoneRemoteWebSocket, RejectsReservedBitsAndUnknownOpcode)
{
  EXPECT_EQ(DecodeClientFrame(WithFirstByte(0xC2)).status, DecodeStatus::ProtocolError);
  EXPECT_EQ(DecodeClientFrame(WithFirstByte(0x83)).status, DecodeStatus::ProtocolError);
}

TEST(PhoneRemoteWebSocket, EncodesServerFrame)
{
  const std::vector<u8> payload{0x81, 0x02};
  EXPECT_EQ(EncodeServerFrame(Opcode::Binary, payload), (std::vector<u8>{0x82, 0x02, 0x81, 0x02}));
  EXPECT_EQ(EncodeServerFrame(Opcode::Pong, std::span<const u8>{}), (std::vector<u8>{0x8A, 0x00}));
}
