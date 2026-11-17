// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <string>

#include <QDialog>

#include "Common/CommonTypes.h"
#include "InputCommon/ControllerInterface/PhoneRemote/SlotManager.h"

class QComboBox;
class QShowEvent;
class QLabel;
class QPushButton;
class QSpinBox;
class QTimer;

// Shows the QR code phones scan to become Wii Remotes, and the state of the four slots.
// Created once and only hidden when closed: it keeps polling so a phone taking a slot gets the
// "Phone Remote" mapping even while the window is not visible.
class PhoneRemoteWindow final : public QDialog
{
  Q_OBJECT
public:
  explicit PhoneRemoteWindow(QWidget* parent);
  ~PhoneRemoteWindow() override;

  // The one window, created by the main window at startup so the server can come up on its
  // own and phones keep being served while no settings window is open. Null before that.
  static PhoneRemoteWindow* Instance();
  void ShowAndRaise();

private:
  struct SlotRow
  {
    QLabel* state;
    QLabel* rtt;
    QPushButton* release;
    bool slow = false;
  };

  void showEvent(QShowEvent* event) override;
  void CreateWidgets();
  void RefreshAddresses();
  void ConnectWidgets();
  void OnTogglePressed();
  // Starts the server on the configured port. Returns whether it is running.
  bool StartServer();
  void Refresh();
  void UpdateQrCode(const std::string& url);
  // Maps the emulated Wii Remote for `slot` to that slot's phone using the bundled profile.
  void ApplyProfile(int slot);
  // Sets the gyro pointer of the Wii Remote for `slot` to the sensitivity its phone chose.
  void ApplyPointerSensitivity(int slot, u8 percent);
  void ShowError(const QString& text);

  QComboBox* m_address;
  QSpinBox* m_port;
  QPushButton* m_toggle;
  QPushButton* m_renew;
  QLabel* m_qr;
  QLabel* m_url;
  QLabel* m_error;
  std::array<SlotRow, ciface::PhoneRemote::NUM_SLOTS> m_rows{};
  QTimer* m_timer;

  std::string m_shown_url;
  bool m_was_running = false;
  std::array<ciface::PhoneRemote::SlotState, ciface::PhoneRemote::NUM_SLOTS> m_last_states{};
  // Pointer sensitivity last applied per slot, in percent. 0 = none yet.
  std::array<u8, ciface::PhoneRemote::NUM_SLOTS> m_applied_sensitivity{};
};
