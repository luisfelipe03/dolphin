// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DolphinQt/Config/PhoneRemoteWindow.h"

#include <algorithm>
#include <string_view>

#include <QComboBox>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <qrcodegen.hpp>

#include "AudioCommon/Mixer.h"
#include "Common/CommonPaths.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/IniFile.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/WiimoteSettings.h"
#include "Core/ConfigManager.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"
#include "Core/NetPlayProto.h"
#include "DolphinQt/QtUtils/ModalMessageBox.h"
#include "DolphinQt/Settings.h"
#include "InputCommon/ControllerEmu/ControlGroup/ControlGroup.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerEmu/Setting/NumericSetting.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/ControllerInterface/PhoneRemote/PhoneRemote.h"
#include "InputCommon/InputConfig.h"

namespace PR = ciface::PhoneRemote;

namespace
{
constexpr const char* PORT_SETTING = "phoneremote/port";
// Whether the server was on when it was last used: if so it comes up again with Dolphin.
constexpr const char* AUTOSTART_SETTING = "phoneremote/autostart";

PhoneRemoteWindow* s_instance = nullptr;
constexpr int REFRESH_INTERVAL_MS = 250;
constexpr int SLOW_RTT_MS = 50;
constexpr int QR_BORDER_MODULES = 4;
constexpr int QR_MIN_SIZE_PX = 280;
constexpr const char* PROFILE_FILE = "Phone Remote.ini";
// Bump when the bundled profile changes, so Wii Remotes mapped with an older one get the new one.
constexpr int PROFILE_VERSION = 4;

QImage RenderQrCode(const std::string& text)
{
  const auto qr = qrcodegen::QrCode::encodeText(text.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
  const int modules = qr.getSize() + 2 * QR_BORDER_MODULES;
  const int scale = std::max(1, (QR_MIN_SIZE_PX + modules - 1) / modules);

  QImage image(modules * scale, modules * scale, QImage::Format_RGB32);
  image.fill(Qt::white);
  for (int y = 0; y < qr.getSize(); ++y)
  {
    for (int x = 0; x < qr.getSize(); ++x)
    {
      if (!qr.getModule(x, y))
        continue;
      for (int dy = 0; dy < scale; ++dy)
      {
        for (int dx = 0; dx < scale; ++dx)
        {
          image.setPixel((x + QR_BORDER_MODULES) * scale + dx, (y + QR_BORDER_MODULES) * scale + dy,
                         qRgb(0, 0, 0));
        }
      }
    }
  }
  return image;
}

QString StateText(PR::SlotState state)
{
  switch (state)
  {
  case PR::SlotState::Connected:
    return QObject::tr("Conectado");
  case PR::SlotState::Reconnecting:
    return QObject::tr("Reconectando…");
  case PR::SlotState::Free:
  default:
    return QObject::tr("Livre");
  }
}
}  // namespace

PhoneRemoteWindow::PhoneRemoteWindow(QWidget* parent) : QDialog(parent)
{
  setWindowTitle(tr("Controles por celular"));

  // Phones already in a slot when the window is created keep their current mapping.
  const PR::Status status = PR::GetStatus();
  for (int i = 0; i < PR::NUM_SLOTS; ++i)
    m_last_states[i] = status.slot_status[i].state;

  // Wii Remote N's speaker plays on the phone in slot N (the mapping ApplyProfile() sets up);
  // with no phone there the sink declines and the audio stays on the computer.
  Mixer::SetWiimoteSpeakerSink([](std::size_t wiimote_index, std::span<const s16> samples,
                                  u32 sample_rate, u8 volume) {
    return PR::PushSpeakerSamples(static_cast<int>(wiimote_index), samples, sample_rate, volume);
  });

  CreateWidgets();
  ConnectWidgets();
  Refresh();

  s_instance = this;

  // Left on last time: turn it on again, once the main window has finished starting up. The
  // question about replacing the mapping was answered when it was first turned on.
  if (Settings::GetQSettings().value(QLatin1String(AUTOSTART_SETTING), false).toBool())
    QTimer::singleShot(0, this, [this] { StartServer(); });
}

PhoneRemoteWindow::~PhoneRemoteWindow()
{
  Mixer::SetWiimoteSpeakerSink(nullptr);
  if (s_instance == this)
    s_instance = nullptr;
}

PhoneRemoteWindow* PhoneRemoteWindow::Instance()
{
  return s_instance;
}

void PhoneRemoteWindow::ShowAndRaise()
{
  show();
  raise();
  activateWindow();
}

void PhoneRemoteWindow::CreateWidgets()
{
  m_address = new QComboBox;
  m_address->setSizeAdjustPolicy(QComboBox::AdjustToContents);
  RefreshAddresses();

  m_port = new QSpinBox;
  m_port->setRange(1024, 65535);
  m_port->setValue(Settings::GetQSettings()
                       .value(QLatin1String(PORT_SETTING), static_cast<int>(PR::DEFAULT_PORT))
                       .toInt());

  m_toggle = new QPushButton;

  auto* server_row = new QHBoxLayout;
  server_row->addWidget(new QLabel(tr("Endereço:")));
  server_row->addWidget(m_address, 1);
  server_row->addWidget(new QLabel(tr("Porta:")));
  server_row->addWidget(m_port);
  server_row->addWidget(m_toggle);
  m_renew = new QPushButton(tr("Novo código"));
  m_renew->setToolTip(tr("Troca o código de pareamento. Todos os celulares, inclusive os que "
                         "salvaram o controle na tela de início, precisam escanear o QR code "
                         "de novo."));
  server_row->addWidget(m_renew);

  m_qr = new QLabel;
  m_qr->setAlignment(Qt::AlignCenter);
  m_qr->setMinimumSize(QR_MIN_SIZE_PX, QR_MIN_SIZE_PX);

  m_url = new QLabel;
  m_url->setAlignment(Qt::AlignCenter);
  m_url->setTextInteractionFlags(Qt::TextSelectableByMouse);

  m_error = new QLabel;
  m_error->setWordWrap(true);
  m_error->setStyleSheet(QStringLiteral("color: #d9534f;"));
  m_error->hide();

  auto* help = new QLabel(tr("Escaneie com a câmera do celular, abra no Safari ou Chrome, aceite o "
                             "aviso de certificado e toque em Entrar."));
  help->setWordWrap(true);
  help->setAlignment(Qt::AlignCenter);

  auto* slots_box = new QGroupBox(tr("Jogadores"));
  auto* slots_layout = new QGridLayout(slots_box);
  for (int i = 0; i < PR::NUM_SLOTS; ++i)
  {
    SlotRow& row = m_rows[i];
    row.state = new QLabel;
    row.rtt = new QLabel;
    row.rtt->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    row.release = new QPushButton(tr("Liberar"));
    slots_layout->addWidget(new QLabel(tr("Jogador %1").arg(i + 1)), i, 0);
    slots_layout->addWidget(row.state, i, 1);
    slots_layout->addWidget(row.rtt, i, 2);
    slots_layout->addWidget(row.release, i, 3);
  }
  slots_layout->setColumnStretch(1, 1);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

  auto* layout = new QVBoxLayout(this);
  layout->addLayout(server_row);
  layout->addWidget(m_error);
  layout->addWidget(m_qr);
  layout->addWidget(m_url);
  layout->addWidget(help);
  layout->addWidget(slots_box);
  layout->addWidget(buttons);

  m_timer = new QTimer(this);
  m_timer->setInterval(REFRESH_INTERVAL_MS);
}

void PhoneRemoteWindow::ConnectWidgets()
{
  connect(m_toggle, &QPushButton::clicked, this, &PhoneRemoteWindow::OnTogglePressed);
  connect(m_renew, &QPushButton::clicked, this, [this] {
    const int answer = ModalMessageBox::question(
        this, tr("Controles por celular"),
        tr("Trocar o código de pareamento? Os celulares conectados caem e todos precisam "
           "escanear o novo QR code."));
    if (answer != QMessageBox::Yes)
      return;
    const PR::RenewResult result = PR::RenewPairingCode();
    m_shown_url.clear();
    Refresh();
    if (result == PR::RenewResult::Stored)
    {
      m_error->hide();
    }
    else if (result == PR::RenewResult::MemoryOnly)
    {
      ShowError(tr("O código antigo foi cancelado, mas não foi possível gravar o novo: ele vale "
                   "só até o Dolphin fechar."));
    }
    else
    {
      ShowError(tr("Não foi possível gravar o código novo nem apagar o antigo. O novo vale até "
                   "o Dolphin fechar; depois disso o código antigo volta a valer. Verifique as "
                   "permissões da pasta de configuração do Dolphin."));
    }
  });
  connect(m_address, &QComboBox::currentIndexChanged, this, [this] {
    m_shown_url.clear();
    Refresh();
  });
  connect(m_timer, &QTimer::timeout, this, &PhoneRemoteWindow::Refresh);
  for (int i = 0; i < PR::NUM_SLOTS; ++i)
    connect(m_rows[i].release, &QPushButton::clicked, this, [i] { PR::ReleaseSlot(i); });
  m_timer->start();
}

void PhoneRemoteWindow::OnTogglePressed()
{
  if (PR::GetStatus().running)
  {
    PR::Stop();
    Settings::GetQSettings().setValue(QLatin1String(AUTOSTART_SETTING), false);
    Refresh();
    return;
  }

  const int answer = ModalMessageBox::question(
      this, tr("Controles por celular"),
      tr("Quando um celular entrar numa vaga, o mapeamento do Wii Remote daquela vaga será "
         "substituído pelo perfil \"Phone Remote\". Continuar?\n\nO servidor passa a ligar "
         "sozinho quando o Dolphin abrir, até você desligá-lo aqui."));
  if (answer != QMessageBox::Yes)
    return;

  if (StartServer())
    Settings::GetQSettings().setValue(QLatin1String(AUTOSTART_SETTING), true);
}

bool PhoneRemoteWindow::StartServer()
{
  RefreshAddresses();
  const u16 port = static_cast<u16>(m_port->value());
  Settings::GetQSettings().setValue(QLatin1String(PORT_SETTING), port);

  std::string error;
  if (!PR::Start(port, &error))
  {
    ShowError(tr("Não foi possível ligar o servidor: %1\n\nSe a porta estiver em uso, escolha "
                 "outra. Se os celulares não conseguirem abrir a página, permita conexões de "
                 "entrada para o Dolphin no firewall do macOS.")
                  .arg(QString::fromStdString(error)));
    Refresh();
    return false;
  }

  m_error->hide();
  m_last_states = {};
  Refresh();
  return true;
}

void PhoneRemoteWindow::Refresh()
{
  const PR::Status status = PR::GetStatus();

  m_toggle->setText(status.running ? tr("Desligar") : tr("Ligar"));
  m_port->setEnabled(!status.running);

  if (status.running && m_address->count() > 0)
  {
    UpdateQrCode(PR::BuildPairingUrl(m_address->currentText().toStdString(), status.port,
                                     status.pairing_token));
  }
  else if (!m_shown_url.empty() || m_qr->text().isEmpty() || m_was_running != status.running)
  {
    m_shown_url.clear();
    m_qr->clear();
    m_qr->setText(status.running ? tr("Nenhuma rede encontrada.") :
                                   tr("Clique em Ligar para mostrar o QR code."));
    m_url->clear();
  }
  m_was_running = status.running;

  for (int i = 0; i < PR::NUM_SLOTS; ++i)
  {
    const PR::SlotStatus& slot = status.slot_status[i];
    SlotRow& row = m_rows[i];
    row.state->setText(StateText(slot.state));
    row.release->setEnabled(slot.state != PR::SlotState::Free);

    const bool show_rtt = slot.state == PR::SlotState::Connected && slot.rtt_ms > 0;
    row.rtt->setText(show_rtt ? tr("%1 ms").arg(slot.rtt_ms) : QString());
    // Restyling is costly and this runs four times a second: only when it changes.
    const bool slow = show_rtt && slot.rtt_ms > SLOW_RTT_MS;
    if (slow != row.slow)
    {
      row.slow = slow;
      row.rtt->setStyleSheet(slow ? QStringLiteral("color: #d9534f;") : QString());
    }

    // A phone taking a free slot gets the profile; a phone coming back does not. The slot may
    // already read Reconnecting if the phone joined and dropped between two refreshes.
    if (m_last_states[i] == PR::SlotState::Free && slot.state != PR::SlotState::Free)
      ApplyProfile(i);
    m_last_states[i] = slot.state;

    // The phone's own setting, applied when it arrives and whenever the player changes it.
    if (slot.state == PR::SlotState::Free)
    {
      m_applied_sensitivity[i] = 0;
    }
    else if (slot.pointer_sensitivity != m_applied_sensitivity[i])
    {
      ApplyPointerSensitivity(i, slot.pointer_sensitivity);
      m_applied_sensitivity[i] = slot.pointer_sensitivity;
    }
  }
}

void PhoneRemoteWindow::UpdateQrCode(const std::string& url)
{
  if (url == m_shown_url)
    return;
  m_shown_url = url;
  const QPixmap pixmap = QPixmap::fromImage(RenderQrCode(url));
  m_qr->setPixmap(pixmap);
  // Reserve the image's real size and grow the dialog, so the URL below is never covered.
  m_qr->setMinimumSize(pixmap.size());
  m_url->setText(QString::fromStdString(url));
  adjustSize();
}

void PhoneRemoteWindow::ApplyProfile(int slot)
{
  // Loading the profile puts the pointer settings back to their defaults.
  m_applied_sensitivity[slot] = 0;

  Common::IniFile ini;
  const std::string path =
      File::GetSysDirectory() + "Profiles" DIR_SEP "Wiimote" DIR_SEP + std::string(PROFILE_FILE);
  if (!ini.Load(path))
  {
    ShowError(tr("Perfil não encontrado: %1").arg(QString::fromStdString(path)));
    return;
  }

  // During netplay the controller setup belongs to the session; leave it alone.
  if (NetPlay::IsNetPlayRunning())
  {
    ShowError(tr("Jogo em rede em andamento: o mapeamento do Jogador %1 não foi alterado.")
                  .arg(slot + 1));
    return;
  }

  const std::string device = PR::GetDeviceQualifiedName(slot);
  auto* section = ini.GetOrCreateSection("Profile");
  section->Set("Device", device);

  // If this Wii Remote is already mapped to this slot's phone with the current profile, leave
  // it alone: the user may have fine-tuned it (dead zone, pointer range, ...).
  auto* controller = Wiimote::GetConfig()->GetController(slot);
  const QString version_key = QStringLiteral("phoneremote/profile_version_%1").arg(slot);
  const bool already_mapped =
      controller->GetDefaultDevice().ToString() == device &&
      Settings::GetQSettings().value(version_key, 0).toInt() == PROFILE_VERSION;
  if (!already_mapped)
  {
    {
      const auto lock = ControllerEmu::EmulatedController::GetStateLock();
      controller->LoadConfig(section);
      controller->UpdateReferences(g_controller_interface);
    }
    Wiimote::GetConfig()->GenerateControllerTextures();
    Wiimote::GetConfig()->SaveConfig();
    Settings::GetQSettings().setValue(version_key, PROFILE_VERSION);
  }

  // With Bluetooth passthrough the emulated Wii Remotes are not used at all, and that mode
  // cannot be changed while a game runs: say so instead of silently doing nothing.
  if (Config::Get(Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
  {
    ShowError(tr("O modo de passthrough do adaptador Bluetooth está ativo. Para jogar com o "
                 "celular, escolha a opção de emular o adaptador Bluetooth do Wii nas "
                 "configurações de controles."));
    return;
  }

  if (Config::Get(Config::GetInfoForWiimoteSource(slot)) != WiimoteSource::Emulated)
  {
    {
      Config::ConfigChangeCallbackGuard config_guard;
      Config::SetBaseOrCurrent(Config::GetInfoForWiimoteSource(slot), WiimoteSource::Emulated);
    }
    SConfig::GetInstance().SaveSettings();
  }
}

void PhoneRemoteWindow::ApplyPointerSensitivity(int slot, u8 percent)
{
  // Only a Wii Remote that is mapped to this slot's phone, and never during netplay.
  if (NetPlay::IsNetPlayRunning())
    return;
  auto* controller = Wiimote::GetConfig()->GetController(slot);
  if (controller->GetDefaultDevice().ToString() != PR::GetDeviceQualifiedName(slot))
    return;

  ControllerEmu::NumericSetting<double>* fov_x = nullptr;
  ControllerEmu::NumericSetting<double>* fov_y = nullptr;
  ControllerEmu::NumericSetting<double>* total_yaw = nullptr;
  auto* group = Wiimote::GetWiimoteGroup(slot, WiimoteEmu::WiimoteGroup::IMUPoint);
  for (const auto& setting : group->numeric_settings)
  {
    if (setting->GetType() != ControllerEmu::SettingType::Double)
      continue;
    auto* value = static_cast<ControllerEmu::NumericSetting<double>*>(setting.get());
    const std::string_view name = setting->GetININame();
    if (name == "Horizontal FOV")
      fov_x = value;
    else if (name == "Vertical FOV")
      fov_y = value;
    else if (name == "Total Yaw")
      total_yaw = value;
  }
  if (!fov_x || !fov_y || !total_yaw)
    return;

  const PR::PointerTuning tuning = PR::GetPointerTuning(
      percent, fov_x->GetDefaultValue(), fov_y->GetDefaultValue(), total_yaw->GetDefaultValue());
  const auto lock = ControllerEmu::EmulatedController::GetStateLock();
  fov_x->SetValue(tuning.fov_x);
  fov_y->SetValue(tuning.fov_y);
  total_yaw->SetValue(tuning.total_yaw);
}

void PhoneRemoteWindow::RefreshAddresses()
{
  // The network may have changed since Dolphin started (e.g. switching to a phone's hotspot).
  const QString selected = m_address->currentText();
  const QSignalBlocker blocker(m_address);
  m_address->clear();
  for (const std::string& ip : PR::GetLocalAddresses())
    m_address->addItem(QString::fromStdString(ip));
  // Last, the computer's name: it survives address changes, so it is the one to use for a
  // controller saved to a phone's home screen.
  if (const std::string name = PR::GetBonjourName(); !name.empty())
    m_address->addItem(QString::fromStdString(name));
  const int index = m_address->findText(selected);
  m_address->setCurrentIndex(index >= 0 ? index : 0);
  m_shown_url.clear();
}

void PhoneRemoteWindow::showEvent(QShowEvent* event)
{
  RefreshAddresses();
  Refresh();
  QDialog::showEvent(event);
}

void PhoneRemoteWindow::ShowError(const QString& text)
{
  m_error->setText(text);
  m_error->show();
}
