// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/ControllerInterface/PhoneRemote/SlotManager.h"

namespace ciface::PhoneRemote
{
JoinResult SlotManager::Join(const ClientId& id)
{
  for (int i = 0; i < NUM_SLOTS; ++i)
  {
    Slot& slot = m_slots[i];
    if (slot.state != SlotState::Free && slot.owner == id)
    {
      const bool was_connected = slot.state == SlotState::Connected;
      slot.state = SlotState::Connected;
      return {i, was_connected};
    }
  }

  for (int i = 0; i < NUM_SLOTS; ++i)
  {
    Slot& slot = m_slots[i];
    if (slot.state == SlotState::Free)
    {
      slot.state = SlotState::Connected;
      slot.owner = id;
      return {i, false};
    }
  }

  return {};
}

void SlotManager::MarkDisconnected(int slot)
{
  if (m_slots[slot].state == SlotState::Connected)
    m_slots[slot].state = SlotState::Reconnecting;
}

void SlotManager::Release(int slot)
{
  m_slots[slot] = {};
}

void SlotManager::ReleaseAll()
{
  m_slots = {};
}

SlotState SlotManager::GetState(int slot) const
{
  return m_slots[slot].state;
}
}  // namespace ciface::PhoneRemote
