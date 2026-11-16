// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include "InputCommon/ControllerInterface/PhoneRemote/SlotManager.h"

using namespace ciface::PhoneRemote;

namespace
{
ClientId Id(u8 n)
{
  ClientId id{};
  id[0] = n;
  return id;
}

int JoinOrFail(SlotManager* manager, u8 n)
{
  const JoinResult result = manager->Join(Id(n));
  EXPECT_TRUE(result.slot.has_value()) << "client " << int(n);
  return result.slot.value_or(-1);
}
}  // namespace

TEST(PhoneRemoteSlotManager, AssignsInArrivalOrder)
{
  SlotManager manager;
  for (u8 i = 0; i < NUM_SLOTS; ++i)
  {
    EXPECT_EQ(JoinOrFail(&manager, i), i);
    EXPECT_EQ(manager.GetState(i), SlotState::Connected);
  }
}

TEST(PhoneRemoteSlotManager, FifthClientIsFull)
{
  SlotManager manager;
  for (u8 i = 0; i < NUM_SLOTS; ++i)
    JoinOrFail(&manager, i);
  EXPECT_FALSE(manager.Join(Id(9)).slot.has_value());
}

TEST(PhoneRemoteSlotManager, ReconnectKeepsSlot)
{
  SlotManager manager;
  JoinOrFail(&manager, 'a');
  JoinOrFail(&manager, 'b');
  manager.MarkDisconnected(0);
  EXPECT_EQ(manager.GetState(0), SlotState::Reconnecting);

  const JoinResult result = manager.Join(Id('a'));
  EXPECT_EQ(result.slot, 0);
  EXPECT_FALSE(result.was_connected);
  EXPECT_EQ(manager.GetState(0), SlotState::Connected);
}

TEST(PhoneRemoteSlotManager, ReservedSlotIsNotGivenAway)
{
  SlotManager manager;
  JoinOrFail(&manager, 'a');
  manager.MarkDisconnected(0);
  EXPECT_EQ(JoinOrFail(&manager, 'b'), 1);
}

TEST(PhoneRemoteSlotManager, SecondTabTakesOver)
{
  SlotManager manager;
  JoinOrFail(&manager, 'a');
  const JoinResult result = manager.Join(Id('a'));
  EXPECT_EQ(result.slot, 0);
  EXPECT_TRUE(result.was_connected);
}

TEST(PhoneRemoteSlotManager, ReleaseFreesLowestSlotFirst)
{
  SlotManager manager;
  JoinOrFail(&manager, 'a');
  JoinOrFail(&manager, 'b');
  JoinOrFail(&manager, 'c');
  manager.Release(1);
  manager.Release(0);
  EXPECT_EQ(manager.GetState(0), SlotState::Free);
  EXPECT_EQ(JoinOrFail(&manager, 'd'), 0);
  // 'a' was forgotten when its slot was released, so it is a new client now.
  EXPECT_EQ(JoinOrFail(&manager, 'a'), 1);
}

TEST(PhoneRemoteSlotManager, ReleaseAllFreesEverything)
{
  SlotManager manager;
  for (u8 i = 0; i < NUM_SLOTS; ++i)
    JoinOrFail(&manager, i);
  manager.MarkDisconnected(2);
  manager.ReleaseAll();
  for (int i = 0; i < NUM_SLOTS; ++i)
    EXPECT_EQ(manager.GetState(i), SlotState::Free);
  EXPECT_EQ(JoinOrFail(&manager, 'z'), 0);
}

TEST(PhoneRemoteSlotManager, MarkDisconnectedOnFreeSlotIsNoOp)
{
  SlotManager manager;
  manager.MarkDisconnected(0);
  EXPECT_EQ(manager.GetState(0), SlotState::Free);
  EXPECT_EQ(JoinOrFail(&manager, 'a'), 0);
}
