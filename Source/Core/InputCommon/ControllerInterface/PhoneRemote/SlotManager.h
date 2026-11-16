// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <optional>

#include "InputCommon/ControllerInterface/PhoneRemote/Protocol.h"

namespace ciface::PhoneRemote
{
constexpr int NUM_SLOTS = 4;

enum class SlotState
{
  Free,
  Connected,
  Reconnecting,
};

struct JoinResult
{
  // nullopt means every slot is taken or reserved.
  std::optional<int> slot;
  // True when the same client already had a live connection (e.g. a second tab).
  bool was_connected = false;
};

// Decides which phone owns which Wii Remote slot. Not thread-safe; the server guards it.
class SlotManager
{
public:
  // A known client gets its old slot back; a new one gets the lowest free slot.
  JoinResult Join(const ClientId& id);
  // Connected -> Reconnecting. The slot stays reserved for the same client.
  void MarkDisconnected(int slot);
  // Frees the slot and forgets its client.
  void Release(int slot);
  void ReleaseAll();
  SlotState GetState(int slot) const;

private:
  struct Slot
  {
    SlotState state = SlotState::Free;
    ClientId owner{};
  };

  std::array<Slot, NUM_SLOTS> m_slots;
};
}  // namespace ciface::PhoneRemote
