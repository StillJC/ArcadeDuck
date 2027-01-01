// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "arcadecontrollerbindingwidget.h"

#include "controllersettingswindow.h"
#include "inputbindingwidgets.h"
#include "qtutils.h"

#include "core/arcade/arcade_bemanitools.h"
#include "core/arcade/arcade_control_registry.h"
#include "core/arcade/arcade_database.h"
#include "core/host.h"
#include "core/settings.h"

#include "common/path.h"

#include <QtCore/QCollator>
#include <QtCore/QDir>
#include <QtCore/QSignalBlocker>
#include <QtCore/QPointer>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtWidgets/QAbstractItemView>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLayout>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QSlider>
#include <QtWidgets/QSpinBox>
#include <QtWidgets/QTabWidget>
#include <QtWidgets/QVBoxLayout>

#include <algorithm>
#include <array>
#include <utility>

namespace {

void ConfigureComboBoxPopup(QComboBox* combo, int max_visible_items = 18)
{
  if (!combo)
    return;

  combo->setMaxVisibleItems(max_visible_items);
  combo->view()->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
}

bool IsLegacyPointerDeviceSetting(const QString& identifier)
{
  return identifier == QStringLiteral("Mouse") || identifier == QStringLiteral("SystemMouse") ||
         identifier == QStringLiteral("RawMouse") || identifier == QStringLiteral("Pointer-0") ||
         identifier == QStringLiteral("Pointer-1") || identifier == QStringLiteral("Pointer-2") ||
         identifier == QStringLiteral("Pointer-3");
}

QString StripDisplayDuplicateSuffix(QString name)
{
  const int suffix_start = name.lastIndexOf(QStringLiteral(" ("));
  if (suffix_start < 0 || !name.endsWith(QLatin1Char(')')))
    return name;

  bool is_number = false;
  name.mid(suffix_start + 2, name.size() - suffix_start - 3).toUInt(&is_number);
  return is_number ? name.left(suffix_start) : name;
}

QString ImportCrosshairImage(QWidget* parent, const QString& source_filename)
{
  const QFileInfo source_info(source_filename);
  if (!source_info.exists() || !source_info.isFile())
  {
    QMessageBox::critical(parent, QObject::tr("Crosshair Image Error"),
                          QObject::tr("The selected crosshair image does not exist."));
    return {};
  }

  const QString suffix = source_info.suffix().toLower();
  if (suffix != QStringLiteral("png"))
  {
    QMessageBox::critical(parent, QObject::tr("Crosshair Image Error"),
                          QObject::tr("The selected file is not a supported crosshair image."));
    return {};
  }

  const QString crosshair_directory = QString::fromStdString(EmuFolders::Crosshairs);
  if (!QDir().mkpath(crosshair_directory))
  {
    QMessageBox::critical(
      parent, QObject::tr("Crosshair Image Error"),
      QObject::tr("Failed to create the crosshair directory '%1'.").arg(QDir::toNativeSeparators(crosshair_directory)));
    return {};
  }

  QString stem = QString::fromStdString(Path::SanitizeFileName(source_info.completeBaseName().toStdString()));
  if (stem.isEmpty())
    stem = QStringLiteral("crosshair");

  QString managed_filename = stem + QLatin1Char('.') + suffix;
  QString destination = QDir(crosshair_directory).filePath(managed_filename);
  if (QFileInfo(source_filename) == QFileInfo(destination))
    return managed_filename;

  for (int duplicate_index = 2; QFile::exists(destination); duplicate_index++)
  {
    managed_filename = QStringLiteral("%1-%2.%3").arg(stem).arg(duplicate_index).arg(suffix);
    destination = QDir(crosshair_directory).filePath(managed_filename);
  }

  if (!QFile::copy(source_filename, destination))
  {
    QMessageBox::critical(
      parent, QObject::tr("Crosshair Image Error"),
      QObject::tr("Failed to copy crosshair image to '%1'.").arg(QDir::toNativeSeparators(destination)));
    return {};
  }

  return managed_filename;
}

QString ExtractVidPid(const QString& value)
{
  const int vid = value.indexOf(QStringLiteral("VID_"), 0, Qt::CaseInsensitive);
  const int pid = value.indexOf(QStringLiteral("PID_"), 0, Qt::CaseInsensitive);
  if (vid >= 0 && pid >= 0 && (vid + 8) <= value.size() && (pid + 8) <= value.size())
    return value.mid(vid + 4, 4).toUpper() + QLatin1Char(':') + value.mid(pid + 4, 4).toUpper();

  const int open = value.lastIndexOf(QLatin1Char('['));
  const int close = value.indexOf(QLatin1Char(']'), open);
  if (open >= 0 && close > open)
    return value.mid(open + 1, close - open - 1).toUpper();
  return {};
}

QString ExtractSerial(const QString& value)
{
  const int serial = value.indexOf(QStringLiteral(" - SN "));
  if (serial < 0)
    return {};
  const int end = value.indexOf(QLatin1Char('['), serial);
  return value.mid(serial + 6, end >= 0 ? end - serial - 6 : -1).trimmed();
}

bool IsGenericPointerName(const QString& name)
{
  return StripDisplayDuplicateSuffix(name).startsWith(QStringLiteral("Windows Raw Mouse"), Qt::CaseInsensitive);
}

constexpr const char* ARCADE_BINDING_KEYS[] = {
  "Up", "Down", "Left", "Right", "Button1", "Button2", "Button3", "Button4", "Button5", "Button6",
  "Button7", "Button8", "Coin", "Start", "TrackballX", "TrackballY", "TrackballLeft", "TrackballRight", "TrackballUp", "TrackballDown",
  "GunX", "GunY", "GunLeft", "GunRight", "GunUp", "GunDown", "Trigger", "Reload", "GSRIncrease",
  "GSRDecrease", "Steering", "SteeringLeft", "SteeringRight", "Accelerator", "Brake", "Clutch",
  "AcceleratorButton", "BrakeButton", "ClutchButton", "SpeedLeverDecrease", "SpeedLeverIncrease",
  "GearUp", "GearDown", "Handbrake",
  "View", "Horn", "MusicNext", "MusicPrevious", "Select", "SelectUp", "SelectDown", "SelectLeft",
  "SelectRight", "Enter", "Sensor", "Effect", "VEFX", "VolumeKnob1", "VolumeKnob2", "VolumeKnob3", "VolumeKnob4",
  "VolumeKnob5", "VolumeKnob1Decrease", "VolumeKnob1Increase", "VolumeKnob2Decrease", "VolumeKnob2Increase",
  "VolumeKnob3Decrease", "VolumeKnob3Increase", "VolumeKnob4Decrease", "VolumeKnob4Increase", "VolumeKnob5Decrease",
  "VolumeKnob5Increase"};
constexpr const char* ARCADE_CONTROLLER_VALUE_KEYS[] = {
  "InputMode", "PhysicalDevice", "PhysicalDeviceName", "Screen", "XSensitivity", "YSensitivity", "InvertX",
  "InvertY", "OffscreenReload", "CrosshairEnabled", "CrosshairImagePath", "CrosshairSize", "CrosshairScale",
  "SindenBorder", "SindenBorderWidth", "UseButtonsAsAxis", "GunAimMode", "SteeringDeadzone", "SteeringSensitivity",
  "AcceleratorDeadzone", "AcceleratorSensitivity", "BrakeDeadzone", "BrakeSensitivity", "ClutchDeadzone",
  "ClutchSensitivity", "StickXSensitivity", "StickYSensitivity", "StickInvertX", "StickInvertY", "StickDeadzone",
  "SpeedLeverStep", "SpeedLeverHoldDelay", "SpeedLeverTravelTime", "SpeedLeverInvert", "DialButtonsAsAxis", "CircularAxis"};

} // namespace

ArcadeControllerBindingWidget::ArcadeControllerBindingWidget(QWidget* parent, ControllerSettingsWindow* dialog, u32 port)
  : QWidget(parent), m_dialog(dialog), m_port_number(port)
{
  rebuildPage();
}

QString ArcadeControllerBindingWidget::getDisplayName() const
{
  const Arcade::ArcadeControllerTypeInfo* info = Arcade::GetArcadeControllerTypeInfo(getType());
  return info ? QString::fromUtf8(info->display_name.data(), static_cast<int>(info->display_name.size())) : tr("Not Connected");
}

std::string ArcadeControllerBindingWidget::getConfigSection() const
{
  return std::string("ArcadeControllerPort") + std::to_string(m_port_number + 1);
}

Arcade::ArcadeControllerType ArcadeControllerBindingWidget::getType() const
{
  if (const Arcade::ArcadePortProfile* const port_profile = m_dialog->getGamePortProfile(m_port_number))
    return port_profile->controller_type;

  const std::string section = getConfigSection();
  const std::string type_name = m_dialog->getStringValue(section.c_str(), "Type", "none");
  for (const Arcade::ArcadeControllerTypeInfo& info : Arcade::GetArcadeControllerTypeInfos())
  {
    if (info.name == type_name)
      return info.type;
  }
  return Arcade::ArcadeControllerType::None;
}

const Arcade::ArcadeControlLayoutInfo* ArcadeControllerBindingWidget::getLayoutInfo() const
{
  if (const Arcade::ArcadePortProfile* const port_profile = m_dialog->getGamePortProfile(m_port_number))
    return Arcade::GetArcadeControlLayoutInfo(port_profile->game_layout_key);

  const std::string section = getConfigSection();
  return Arcade::GetArcadeControlLayoutInfo(m_dialog->getStringValue(section.c_str(), "Layout", ""));
}

bool ArcadeControllerBindingWidget::hasDial() const
{
  return getType() == Arcade::ArcadeControllerType::Arcade && Arcade::HasArcadeDial(getLayoutInfo());
}

bool ArcadeControllerBindingWidget::dialButtonsAsAxis() const
{
  const std::string section = getConfigSection();
  return m_dialog->getBoolValue(section.c_str(), "DialButtonsAsAxis", true);
}

bool ArcadeControllerBindingWidget::hasPunchManiaOverlay() const
{
  const Arcade::ArcadePortProfile* const profile = m_dialog->getGamePortProfile(m_port_number);
  return m_dialog->isEditingGameSettings() && m_port_number == 0 && profile &&
         profile->game_layout_key == "pnchmn";
}

namespace {

Arcade::Bemanitools::Interface GetCabinetIOInterface(const ControllerSettingsWindow* dialog, u32 port)
{
  const Arcade::ArcadeGameControlProfile* const profile = dialog->getGameControlProfile();
  if (!dialog->isGameControlsEditor() || !dialog->isEditingGameSettings() || port != 0 || !profile)
    return Arcade::Bemanitools::Interface::None;

  const Arcade::Database::GameDefinition* const game = Arcade::Database::GetGame(profile->game_id);
  return game ? Arcade::Bemanitools::GetInterface(*game) : Arcade::Bemanitools::Interface::None;
}

} // namespace

bool ArcadeControllerBindingWidget::hasCabinetIOSettings() const
{
  return GetCabinetIOInterface(m_dialog, m_port_number) != Arcade::Bemanitools::Interface::None;
}

bool ArcadeControllerBindingWidget::hasShortPressSettings() const
{
  // One setting for the game, shown with its first controller.
  return m_dialog->isGameControlsEditor() && m_dialog->isEditingGameSettings() && m_port_number == 0 &&
         m_dialog->getGameControlProfile();
}

bool ArcadeControllerBindingWidget::hasAdditionalSettings() const
{
  return hasControllerSettings() || hasCabinetIOSettings() || hasShortPressSettings();
}

bool ArcadeControllerBindingWidget::hasControllerSettings() const
{
  const Arcade::ArcadeControllerType type = getType();
  return type == Arcade::ArcadeControllerType::Trackball || type == Arcade::ArcadeControllerType::Lightgun ||
         type == Arcade::ArcadeControllerType::Driving || type == Arcade::ArcadeControllerType::Turntable || hasDial() ||
         hasPunchManiaOverlay() ||
         (type == Arcade::ArcadeControllerType::Arcade && Arcade::HasArcadeStickAxes(getLayoutInfo()));
}

bool ArcadeControllerBindingWidget::usesNativeDevice() const
{
  const std::string section = getConfigSection();
  return m_dialog->getStringValue(section.c_str(), "InputMode", "BoundAxis") == "NativeRawInputDevice";
}

void ArcadeControllerBindingWidget::setStringValue(const char* key, const char* value)
{
  const std::string section = getConfigSection();
  if (m_dialog->getStringValue(section.c_str(), key, "") != value)
    m_dialog->setStringValue(section.c_str(), key, value);
}

void ArcadeControllerBindingWidget::setBoolValue(const char* key, bool value)
{
  const std::string section = getConfigSection();
  if (m_dialog->getBoolValue(section.c_str(), key, !value) != value)
    m_dialog->setBoolValue(section.c_str(), key, value);
}

void ArcadeControllerBindingWidget::setIntValue(const char* key, s32 value)
{
  const std::string section = getConfigSection();
  if (m_dialog->getIntValue(section.c_str(), key, value - 1) != value)
    m_dialog->setIntValue(section.c_str(), key, value);
}

void ArcadeControllerBindingWidget::clearAllBindingValues()
{
  const std::string section = getConfigSection();
  for (const char* key : ARCADE_BINDING_KEYS)
    m_dialog->clearSettingValue(section.c_str(), key);
  for (const Arcade::ArcadeStickAxisInfo& axis : Arcade::ARCADE_STICK_AXES)
  {
    m_dialog->clearSettingValue(section.c_str(), axis.key);
    m_dialog->clearSettingValue(section.c_str(), axis.negative);
    m_dialog->clearSettingValue(section.c_str(), axis.positive);
  }
}

void ArcadeControllerBindingWidget::clearControllerSpecificValues()
{
  const std::string section = getConfigSection();
  for (const char* key : ARCADE_CONTROLLER_VALUE_KEYS)
    m_dialog->clearSettingValue(section.c_str(), key);
}

void ArcadeControllerBindingWidget::rebuildLayoutList()
{
  const Arcade::ArcadeControllerType type = getType();
  const std::string section = getConfigSection();
  const std::string current_layout = m_dialog->getStringValue(section.c_str(), "Layout", "");
  QSignalBlocker blocker(m_layout_combo);
  m_layout_combo->clear();
  if (type == Arcade::ArcadeControllerType::None)
  {
    m_layout_combo->addItem(tr("Not Applicable"), QString());
    m_layout_combo->setCurrentIndex(0);
    m_layout_combo->setEnabled(false);
    return;
  }

  std::vector<const Arcade::ArcadeControlLayoutInfo*> matching_layouts;
  for (const Arcade::ArcadeControlLayoutInfo& info : Arcade::GetArcadeControlLayoutInfos())
  {
    if (info.controller_type == type)
      matching_layouts.push_back(&info);
  }

  QCollator collator;
  collator.setCaseSensitivity(Qt::CaseInsensitive);
  collator.setNumericMode(true);
  std::sort(matching_layouts.begin(), matching_layouts.end(), [&collator](const auto* lhs, const auto* rhs) {
    const QString lhs_name = QString::fromUtf8(lhs->display_name.data(), static_cast<int>(lhs->display_name.size()));
    const QString rhs_name = QString::fromUtf8(rhs->display_name.data(), static_cast<int>(rhs->display_name.size()));
    return collator.compare(lhs_name, rhs_name) < 0;
  });

  m_layout_combo->setEnabled(true);
  for (const Arcade::ArcadeControlLayoutInfo* info : matching_layouts)
  {
    const QString key = QString::fromUtf8(info->layout_key.data(), static_cast<int>(info->layout_key.size()));
    m_layout_combo->addItem(
      QString::fromUtf8(info->display_name.data(), static_cast<int>(info->display_name.size())), key);
  }

  const Arcade::ArcadeControlLayoutInfo* const resolved_layout = Arcade::GetArcadeControlLayoutInfo(current_layout);
  const QString resolved_key =
    resolved_layout ?
      QString::fromUtf8(resolved_layout->layout_key.data(), static_cast<int>(resolved_layout->layout_key.size())) :
      QString::fromStdString(current_layout);
  const int index = m_layout_combo->findData(resolved_key);
  m_layout_combo->setCurrentIndex(index >= 0 ? index : 0);
}

void ArcadeControllerBindingWidget::addBinding(QFormLayout* layout, const char* key, const QString& label,
                                               InputBindingInfo::Type type)
{
  const std::string section = getConfigSection();
  layout->addRow(label, new InputBindingWidget(this, m_dialog->getEditingSettingsInterface(), type, section, key));
}

void ArcadeControllerBindingWidget::addPhysicalDeviceRow(QFormLayout* form, QWidget* parent)
{
  const std::string section = getConfigSection();
  QComboBox* device = new QComboBox(parent);
  ConfigureComboBoxPopup(device);
  device->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  device->setMinimumContentsLength(24);
  device->addItem(tr("No device"), "");
  for (const PointerDeviceInfo& info : m_dialog->getPointerDeviceList())
  {
    if (info.identifier.starts_with("RawInput:"))
    {
      device->addItem(QString::fromStdString(info.display_name), QString::fromStdString(info.identifier));
#ifdef __linux__
      device->setItemData(device->count() - 1, info.permission_denied, Qt::UserRole + 1);
#endif
    }
  }
  QString selected_device = QString::fromStdString(m_dialog->getStringValue(section.c_str(), "PhysicalDevice", ""));
  if (IsLegacyPointerDeviceSetting(selected_device))
  {
    selected_device.clear();
    setStringValue("PhysicalDevice", "");
  }
  int selected_index = device->findData(selected_device);
  if (selected_index < 0 && selected_device.startsWith(QStringLiteral("RawInput:")))
  {
    const QString saved_name = QString::fromStdString(m_dialog->getStringValue(section.c_str(), "PhysicalDeviceName", ""));
    const QString saved_serial = ExtractSerial(saved_name);
    const QString saved_vid_pid = ExtractVidPid(selected_device).isEmpty() ? ExtractVidPid(saved_name) :
                                                                            ExtractVidPid(selected_device);
    const QString saved_display_name = StripDisplayDuplicateSuffix(saved_name);
    int matching_index = -1;
    for (int index = 1; index < device->count(); index++)
    {
      const QString connected_name = device->itemText(index);
      const QString connected_identifier = device->itemData(index).toString();
      const QString connected_serial = ExtractSerial(connected_name);
      const QString connected_vid_pid = ExtractVidPid(connected_identifier).isEmpty() ? ExtractVidPid(connected_name) :
                                                                                         ExtractVidPid(connected_identifier);
      const bool serial_match = !saved_serial.isEmpty() && saved_serial == connected_serial;
      const bool vid_pid_match = !saved_vid_pid.isEmpty() && saved_vid_pid == connected_vid_pid;
      const bool name_match = !saved_display_name.isEmpty() && !IsGenericPointerName(saved_display_name) &&
                              saved_display_name == StripDisplayDuplicateSuffix(connected_name);
      if (!serial_match && !vid_pid_match && !name_match)
        continue;
      if (matching_index >= 0)
      {
        matching_index = -2;
        break;
      }
      matching_index = index;
    }
    if (matching_index >= 0)
    {
      selected_index = matching_index;
      selected_device = device->itemData(selected_index).toString();
      setStringValue("PhysicalDevice", selected_device.toUtf8().constData());
      setStringValue("PhysicalDeviceName", device->itemText(selected_index).toUtf8().constData());
    }
  }
  if (selected_index >= 0 && !selected_device.isEmpty())
    setStringValue("PhysicalDeviceName", device->itemText(selected_index).toUtf8().constData());
  else if (selected_device.startsWith(QStringLiteral("RawInput:")))
  {
    const QString last_known_name = QString::fromStdString(m_dialog->getStringValue(section.c_str(), "PhysicalDeviceName", ""));
    device->addItem(last_known_name.isEmpty() ? tr("Assigned Raw Input device - Disconnected") :
                                              tr("%1 - Disconnected").arg(last_known_name), selected_device);
  }
  device->setCurrentIndex(device->findData(selected_device));
  connect(device, &QComboBox::currentIndexChanged, this, [this, device](int) {
    const QString identifier = device->currentData().toString();
    setStringValue("PhysicalDevice", identifier.toUtf8().constData());
    if (identifier.startsWith(QStringLiteral("RawInput:")))
      setStringValue("PhysicalDeviceName", device->currentText().toUtf8().constData());
  });
  QWidget* device_row = new QWidget(parent);
  QHBoxLayout* device_layout = new QHBoxLayout(device_row);
  device_layout->setContentsMargins(0, 0, 0, 0);
  device_layout->addWidget(device, 1);
  form->addRow(tr("Physical device"), device_row);

#ifdef __linux__
  QLabel* warning = new QLabel(parent);
  warning->setTextFormat(Qt::PlainText);
  warning->setWordWrap(true);
  warning->setTextInteractionFlags(Qt::TextSelectableByMouse);
  warning->setText(tr("Permission denied: ArcadeDuck cannot read this input device. On distributions using "
                      "the input group, run the following command once in a terminal:\n\n%1\n\n"
                      "Log out and back in (or reboot), then restart ArcadeDuck. The input group can also "
                      "grant access to keyboard events.")
                     .arg(QStringLiteral("sudo usermod -aG input \"$USER\"")));
  form->addRow(warning);
  warning->setVisible(device->currentData(Qt::UserRole + 1).toBool());
  connect(device, &QComboBox::currentIndexChanged, warning, [device, warning](int) {
    warning->setVisible(device->currentData(Qt::UserRole + 1).toBool());
  });
#endif
}

void ArcadeControllerBindingWidget::addSliderBinding(QFormLayout* layout, const std::string& key, const QString& label)
{
  const std::string section = getConfigSection();
  QWidget* row = new QWidget(this);
  QHBoxLayout* row_layout = new QHBoxLayout(row);
  row_layout->setContentsMargins(0, 0, 0, 0);
  row_layout->addWidget(new QLabel(QStringLiteral("-"), row));
  row_layout->addWidget(new InputBindingWidget(row, m_dialog->getEditingSettingsInterface(),
                                               InputBindingInfo::Type::Button, section, key + "Decrease"), 1);
  row_layout->addWidget(new QLabel(QStringLiteral("+"), row));
  row_layout->addWidget(new InputBindingWidget(row, m_dialog->getEditingSettingsInterface(),
                                               InputBindingInfo::Type::Button, section, key + "Increase"), 1);
  layout->addRow(label, row);
}

void ArcadeControllerBindingWidget::addTurntableBindings(QVBoxLayout* layout)
{
  const std::string section = getConfigSection();
  const bool native_input = usesNativeDevice();
  const bool buttons_as_axis = !native_input && m_dialog->getBoolValue(section.c_str(), "UseButtonsAsAxis", false);
  const Arcade::ArcadeControlLayoutInfo* layout_info = getLayoutInfo();

  QFormLayout* form = new QFormLayout();
  QGroupBox* panel_group = nullptr;
  QFormLayout* panel_form = nullptr;
  if (layout_info && layout_info->controller_type == Arcade::ArcadeControllerType::Turntable)
  {
    for (const Arcade::ArcadeControlLayoutBindingInfo& binding : layout_info->bindings)
    {
      const QString name = QString::fromUtf8(binding.display_name.data(), static_cast<int>(binding.display_name.size()));
      if (binding.binding_key == "TrackballX")
      {
        if (native_input)
          continue;
        if (buttons_as_axis)
        {
          addBinding(form, "TrackballLeft", tr("Counterclockwise"), InputBindingInfo::Type::Button);
          addBinding(form, "TrackballRight", tr("Clockwise"), InputBindingInfo::Type::Button);
        }
        else
        {
          addBinding(form, "TrackballX", name, InputBindingInfo::Type::Axis);
        }
        continue;
      }

      // Effect controls are on the shared panel rather than a player's side.
      const bool panel_control = binding.kind == Arcade::ArcadeControlBindingKind::Slider ||
                                 binding.binding_key == "Effect" || binding.binding_key == "VEFX";
      QFormLayout* target = form;
      if (panel_control)
      {
        if (!panel_group)
        {
          panel_group = new QGroupBox(tr("Effect Panel"), this);
          panel_form = new QFormLayout(panel_group);
        }
        target = panel_form;
      }

      if (binding.kind == Arcade::ArcadeControlBindingKind::Slider)
        addSliderBinding(target, std::string(binding.binding_key), name);
      else
        addBinding(target, binding.binding_key.data(), name, InputBindingInfo::Type::Button);
    }
  }
  else
  {
    form->addRow(new QLabel(tr("No compatible control layout is selected."), this));
  }

  layout->addLayout(form);
  if (panel_group)
    layout->addWidget(panel_group);
  if (!m_dialog->isGameControlsEditor())
    layout->addStretch(1);
}

const Arcade::ArcadeControlLayoutInfo* ArcadeControllerBindingWidget::getMartialBeatRightLayout() const
{
  const Arcade::ArcadeControlLayoutInfo* const layout_info = getLayoutInfo();
  const Arcade::ArcadePortProfile* const right_port = m_dialog->getGamePortProfile(1);
  if (!m_dialog->isGameControlsEditor() || m_port_number != 0 || !layout_info ||
      layout_info->layout_key != "mrtlbeat_left" || !right_port || right_port->game_layout_key != "mrtlbeat_right")
  {
    return nullptr;
  }

  return Arcade::GetArcadeControlLayoutInfo(right_port->game_layout_key);
}

void ArcadeControllerBindingWidget::addBindingsPage(QVBoxLayout* layout)
{
  const Arcade::ArcadeControllerType type = getType();
  if (type == Arcade::ArcadeControllerType::None)
  {
    layout->addWidget(new QLabel(tr("This arcade controller port is not connected."), this));
    layout->addStretch(1);
    return;
  }
  if (type == Arcade::ArcadeControllerType::Turntable)
  {
    addTurntableBindings(layout);
    return;
  }

  const Arcade::ArcadeControlLayoutInfo* layout_info = getLayoutInfo();
  const std::string section = getConfigSection();
  const bool use_buttons_as_axis =
    (type == Arcade::ArcadeControllerType::Driving ||
     (type == Arcade::ArcadeControllerType::Arcade && Arcade::HasArcadeStickAxes(layout_info)) ||
     ((type == Arcade::ArcadeControllerType::Trackball || type == Arcade::ArcadeControllerType::Lightgun) &&
      !usesNativeDevice())) &&
    m_dialog->getBoolValue(section.c_str(), "UseButtonsAsAxis", false);

  const bool has_dial = hasDial();
  const bool dial_buttons = has_dial && dialButtonsAsAxis();
  QFormLayout* form = new QFormLayout();
  bool has_coin_binding = false;
  bool has_start_binding = false;
  QString coin_label;
  QString start_label;

  const auto add_pointer_axis = [&](const char* key, const QString& name, bool x_axis) {
    const bool gun = type == Arcade::ArcadeControllerType::Lightgun;
    if (use_buttons_as_axis)
    {
      addBinding(form, gun ? (x_axis ? "GunLeft" : "GunUp") : (x_axis ? "TrackballLeft" : "TrackballUp"),
                 tr("%1 %2").arg(name, x_axis ? tr("Left") : tr("Up")), InputBindingInfo::Type::Button);
      addBinding(form, gun ? (x_axis ? "GunRight" : "GunDown") : (x_axis ? "TrackballRight" : "TrackballDown"),
                 tr("%1 %2").arg(name, x_axis ? tr("Right") : tr("Down")), InputBindingInfo::Type::Button);
    }
    else
    {
      addBinding(form, key, name, InputBindingInfo::Type::Axis);
    }
  };

  const auto add_layout_bindings = [&]() {
    if (!layout_info || layout_info->controller_type != type)
      return false;

    if (type == Arcade::ArcadeControllerType::Lightgun && !usesNativeDevice())
    {
      for (const Arcade::ArcadeControlLayoutBindingInfo& binding : layout_info->bindings)
      {
        if (binding.binding_key != "GunX" && binding.binding_key != "GunY")
          continue;

        const QString binding_name =
          QString::fromUtf8(binding.display_name.data(), static_cast<int>(binding.display_name.size()));
        add_pointer_axis(binding.binding_key.data(), binding_name, binding.binding_key == "GunX");
      }
    }

    for (const Arcade::ArcadeControlLayoutBindingInfo& binding : layout_info->bindings)
    {
      has_coin_binding |= (binding.binding_key == "Coin");
      has_start_binding |= (binding.binding_key == "Start");

      if (binding.binding_key == "SelectLeft")
      {
        if (const Arcade::ArcadeControlLayoutInfo* const right_layout = getMartialBeatRightLayout())
        {
          for (const Arcade::ArcadeControlLayoutBindingInfo& right_binding : right_layout->bindings)
          {
            const QString right_name = QString::fromUtf8(right_binding.display_name.data(),
                                                        static_cast<int>(right_binding.display_name.size()));
            form->addRow(right_name, new InputBindingWidget(this, m_dialog->getEditingSettingsInterface(),
                                                          InputBindingInfo::Type::Button, "ArcadeControllerPort2",
                                                          right_binding.binding_key.data()));
          }
        }
      }

      const QString binding_name =
        QString::fromUtf8(binding.display_name.data(), static_cast<int>(binding.display_name.size()));
      if (binding.binding_key == "Coin")
      {
        coin_label = binding_name;
        continue;
      }
      if (binding.binding_key == "Start")
      {
        start_label = binding_name;
        continue;
      }

      if (type == Arcade::ArcadeControllerType::Lightgun &&
          (binding.binding_key == "GunX" || binding.binding_key == "GunY"))
      {
        continue;
      }

      if (has_dial && (binding.binding_key == "TrackballX" || binding.binding_key == "TrackballLeft" ||
                        binding.binding_key == "TrackballRight"))
      {
        if (binding.binding_key == "TrackballX" ? usesNativeDevice() : !dial_buttons)
          continue;
      }
      const bool native_pointer_axis =
        usesNativeDevice() && type == Arcade::ArcadeControllerType::Trackball &&
        (binding.binding_key == "TrackballX" || binding.binding_key == "TrackballY");
      if (native_pointer_axis)
        continue;

      const InputBindingInfo::Type binding_type =
        binding.kind == Arcade::ArcadeControlBindingKind::Axis ? InputBindingInfo::Type::Axis :
                                                                 InputBindingInfo::Type::Button;
      if (type == Arcade::ArcadeControllerType::Trackball &&
          (binding.binding_key == "TrackballX" || binding.binding_key == "TrackballY"))
      {
        add_pointer_axis(binding.binding_key.data(), binding_name, binding.binding_key == "TrackballX");
      }
      else if (type == Arcade::ArcadeControllerType::Arcade && use_buttons_as_axis &&
               binding.kind == Arcade::ArcadeControlBindingKind::Axis &&
               Arcade::GetArcadeStickAxisInfo(binding.binding_key))
      {
        const Arcade::ArcadeStickAxisInfo& axis = *Arcade::GetArcadeStickAxisInfo(binding.binding_key);
        addBinding(form, axis.negative, tr("%1 %2").arg(binding_name, axis.x_axis ? tr("Left") : tr("Up")),
                   InputBindingInfo::Type::Button);
        addBinding(form, axis.positive, tr("%1 %2").arg(binding_name, axis.x_axis ? tr("Right") : tr("Down")),
                   InputBindingInfo::Type::Button);
      }
      else if (type == Arcade::ArcadeControllerType::Driving && use_buttons_as_axis &&
               binding.kind == Arcade::ArcadeControlBindingKind::Axis)
      {
        if (binding.binding_key == "Steering")
        {
          addBinding(form, binding.binding_key.data(), binding_name, binding_type);
          addBinding(form, "SteeringLeft", tr("Steering Left"), InputBindingInfo::Type::Button);
          addBinding(form, "SteeringRight", tr("Steering Right"), InputBindingInfo::Type::Button);
        }
        else if (layout_info->layout_key == "aplarail" && binding.binding_key == "Accelerator")
        {
          addBinding(form, "SpeedLeverIncrease", tr("Speed Lever Increase"), InputBindingInfo::Type::Button);
          addBinding(form, "SpeedLeverDecrease", tr("Speed Lever Decrease"), InputBindingInfo::Type::Button);
        }
        else if (const char* key = Arcade::GetArcadePedalButtonKey(layout_info->layout_key, binding.binding_key))
        {
          addBinding(form, binding.binding_key.data(), binding_name, binding_type);
          addBinding(form, key, tr("%1 Button").arg(binding_name), InputBindingInfo::Type::Button);
        }
        else
        {
          addBinding(form, binding.binding_key.data(), binding_name, binding_type);
        }
      }
      else
      {
        addBinding(form, binding.binding_key.data(), binding_name, binding_type);
      }
    }
    return true;
  };

  const bool used_layout = add_layout_bindings();
  if (!used_layout)
  {
    if (type == Arcade::ArcadeControllerType::Tokimeki)
    {
      addBinding(form, "Up", tr("Up"), InputBindingInfo::Type::Button);
      addBinding(form, "Down", tr("Down"), InputBindingInfo::Type::Button);
      addBinding(form, "Left", tr("Left"), InputBindingInfo::Type::Button);
      addBinding(form, "Right", tr("Right"), InputBindingInfo::Type::Button);
      addBinding(form, "Button1", tr("Action / Select"), InputBindingInfo::Type::Button);
      addBinding(form, "GSRIncrease", tr("Increase Excitement"), InputBindingInfo::Type::Button);
      addBinding(form, "GSRDecrease", tr("Decrease Excitement"), InputBindingInfo::Type::Button);
    }
    else if (type == Arcade::ArcadeControllerType::Trackball)
    {
      if (!usesNativeDevice())
      {
        add_pointer_axis("TrackballX", tr("Trackball X fallback"), true);
        add_pointer_axis("TrackballY", tr("Trackball Y fallback"), false);
      }
      addBinding(form, "Button1", tr("Left Action / Select"), InputBindingInfo::Type::Button);
      addBinding(form, "Button2", tr("Right Action / Select"), InputBindingInfo::Type::Button);
    }
    else if (type == Arcade::ArcadeControllerType::Lightgun)
    {
      if (!usesNativeDevice())
      {
        add_pointer_axis("GunX", tr("Gun X fallback"), true);
        add_pointer_axis("GunY", tr("Gun Y fallback"), false);
      }
      addBinding(form, "Trigger", tr("Trigger"), InputBindingInfo::Type::Button);
      addBinding(form, "Reload", tr("Reload"), InputBindingInfo::Type::Button);
    }
    else
    {
      form->addRow(new QLabel(tr("No compatible control layout is selected."), this));
    }
  }

  addBinding(form, "Coin", has_coin_binding && !coin_label.isEmpty() ? coin_label : tr("Coin"),
             InputBindingInfo::Type::Button);
  addBinding(form, "Start", has_start_binding && !start_label.isEmpty() ? start_label : tr("Start"),
             InputBindingInfo::Type::Button);

  layout->addLayout(form);
  if (!m_dialog->isGameControlsEditor())
    layout->addStretch(1);
}

void ArcadeControllerBindingWidget::addShortPressSettings(QVBoxLayout* layout)
{
  if (!hasShortPressSettings())
    return;

  QGroupBox* group = new QGroupBox(tr("Short Presses"), this);
  QVBoxLayout* group_layout = new QVBoxLayout(group);
  QCheckBox* preserve = new QCheckBox(tr("Preserve Short Presses"), group);
  preserve->setChecked(m_dialog->getBoolValue("ArcadeInput", "PreserveShortPresses", false));
  preserve->setToolTip(tr("Holds a press or release that is too quick for the game to see until the next frame. This "
                          "lengthens short presses and short gaps, and can change how presses of different buttons "
                          "overlap. Does not apply to Bemanitools cabinet inputs."));
  connect(preserve, &QCheckBox::toggled, this,
          [this](bool value) { m_dialog->setBoolValue("ArcadeInput", "PreserveShortPresses", value); });
  group_layout->addWidget(preserve);
  layout->addWidget(group);
  layout->addStretch(1);
}

void ArcadeControllerBindingWidget::addCabinetIOSettings(QVBoxLayout* layout)
{
  const Arcade::Bemanitools::Interface io_interface = GetCabinetIOInterface(m_dialog, m_port_number);
  if (io_interface == Arcade::Bemanitools::Interface::None)
    return;

  QGroupBox* group = new QGroupBox(tr("Cabinet I/O"), this);
  QFormLayout* form = new QFormLayout(group);

  QCheckBox* enabled = new QCheckBox(group);
  enabled->setChecked(m_dialog->getBoolValue("Bemanitools", "Enabled", false));
  enabled->setToolTip(tr("Drive the cabinet through a Bemanitools 5 I/O library for this game. Changes apply the next "
                         "time the game starts."));
  form->addRow(tr("Enable Bemanitools 5 (BT5) I/O"), enabled);

  QWidget* library_row = new QWidget(group);
  QHBoxLayout* library_layout = new QHBoxLayout(library_row);
  library_layout->setContentsMargins(0, 0, 0, 0);
  QLineEdit* library = new QLineEdit(library_row);
  library->setText(QString::fromStdString(m_dialog->getStringValue("Bemanitools", "Library", "")));
  library->setToolTip((io_interface == Arcade::Bemanitools::Interface::DDR) ?
                        tr("The x64 BT5 library for this game's I/O board, such as ddrio.dll or ddrio-p3io.dll.") :
                        tr("The x64 BT5 library for this game's I/O board, such as iidxio.dll or iidxio-bio2.dll."));
  QPushButton* browse = new QPushButton(tr("Browse..."), library_row);
  library_layout->addWidget(library, 1);
  library_layout->addWidget(browse);
  connect(library, &QLineEdit::editingFinished, this, [this, library]() {
    m_dialog->setStringValue("Bemanitools", "Library", library->text().trimmed().toUtf8().constData());
  });
  connect(browse, &QPushButton::clicked, this, [this, library]() {
    const QString path = QFileDialog::getOpenFileName(this, tr("Select I/O Library"), library->text(),
                                                      tr("Dynamic Link Libraries (*.dll)"));
    if (path.isEmpty())
      return;
    library->setText(QDir::toNativeSeparators(path));
    m_dialog->setStringValue("Bemanitools", "Library", library->text().toUtf8().constData());
  });
  form->addRow(tr("I/O Library"), library_row);

  QComboBox* poll = new QComboBox(group);
  ConfigureComboBoxPopup(poll);
  for (const int interval : {1, 2, 4, 8, 16})
    poll->addItem(tr("%1 ms").arg(interval), interval);
  const int poll_index = poll->findData(m_dialog->getIntValue("Bemanitools", "PollInterval", 1));
  poll->setCurrentIndex(std::max(poll_index, 0));
  poll->setToolTip(tr("The shortest time between two exchanges with the library. The board's own response time "
                      "limits the real rate."));
  connect(poll, &QComboBox::currentIndexChanged, this,
          [this, poll](int) { m_dialog->setIntValue("Bemanitools", "PollInterval", poll->currentData().toInt()); });
  form->addRow(tr("Polling Interval"), poll);

  QCheckBox* lights = new QCheckBox(group);
  lights->setChecked(m_dialog->getBoolValue("Bemanitools", "Lights", true));
  connect(lights, &QCheckBox::toggled, this,
          [this](bool value) { m_dialog->setBoolValue("Bemanitools", "Lights", value); });
  form->addRow(tr("Enable Cabinet Lighting"), lights);

  QCheckBox* display = nullptr;
  if (io_interface == Arcade::Bemanitools::Interface::IIDX)
  {
    display = new QCheckBox(group);
    display->setChecked(m_dialog->getBoolValue("Bemanitools", "Display", true));
    display->setToolTip(tr("Show the game's text on the cabinet's 16-segment display."));
    connect(display, &QCheckBox::toggled, this,
            [this](bool value) { m_dialog->setBoolValue("Bemanitools", "Display", value); });
    form->addRow(tr("Enable Cabinet Display"), display);
  }

  QCheckBox* standard_inputs = new QCheckBox(group);
  standard_inputs->setChecked(m_dialog->getBoolValue("Bemanitools", "StandardInputs", true));
  standard_inputs->setToolTip((io_interface == Arcade::Bemanitools::Interface::DDR) ?
                                tr("Accept this game's button and panel bindings alongside the cabinet.") :
                                tr("Accept this game's button bindings alongside the cabinet. Turntables and sliders "
                                   "always come from the cabinet while BT5 I/O is enabled."));
  connect(standard_inputs, &QCheckBox::toggled, this,
          [this](bool value) { m_dialog->setBoolValue("Bemanitools", "StandardInputs", value); });
  form->addRow(tr("Allow Standard Input Bindings"), standard_inputs);

  const auto update_enabled = [library_row, poll, lights, display, standard_inputs](bool value) {
    for (QWidget* widget : {library_row, static_cast<QWidget*>(poll), static_cast<QWidget*>(lights),
                            static_cast<QWidget*>(display), static_cast<QWidget*>(standard_inputs)})
    {
      if (widget)
        widget->setEnabled(value);
    }
  };
  update_enabled(enabled->isChecked());
  connect(enabled, &QCheckBox::toggled, this, [this, update_enabled](bool value) {
    m_dialog->setBoolValue("Bemanitools", "Enabled", value);
    update_enabled(value);
  });

  layout->addWidget(group);
}

void ArcadeControllerBindingWidget::addSettingsPage(QVBoxLayout* layout)
{
  const Arcade::ArcadeControllerType type = getType();
  if (!hasControllerSettings())
    return;

  if (hasPunchManiaOverlay())
  {
    QGroupBox* group = new QGroupBox(tr("Cabinet Output Overlay"), this);
    QFormLayout* form = new QFormLayout(group);

    QComboBox* placement = new QComboBox(group);
    placement->addItem(tr("Disabled"));
    placement->addItem(tr("Bezel Area"));
    placement->addItem(tr("On-Screen Hit Areas"));
    placement->addItem(tr("Both"));
    placement->setCurrentIndex(std::clamp(m_dialog->getIntValue("Display", "FightingManiaOverlay", 2), 0, 3));
    connect(placement, &QComboBox::currentIndexChanged, this, [this](int value) {
      m_dialog->setIntValue("Display", "FightingManiaOverlay", value);
    });
    form->addRow(tr("Overlay Placement"), placement);

    QComboBox* color = new QComboBox(group);
    color->addItem(tr("Red"));
    color->addItem(tr("Amber"));
    color->addItem(tr("Green"));
    color->addItem(tr("White"));
    color->setCurrentIndex(std::clamp(m_dialog->getIntValue("Display", "FightingManiaOverlayColor", 0), 0, 3));
    connect(color, &QComboBox::currentIndexChanged, this, [this](int value) {
      m_dialog->setIntValue("Display", "FightingManiaOverlayColor", value);
    });
    form->addRow(tr("Indicator Color"), color);

    QSpinBox* opacity = new QSpinBox(group);
    opacity->setRange(10, 100);
    opacity->setSuffix("%");
    opacity->setValue(m_dialog->getIntValue("Display", "FightingManiaOverlayOpacity", 85));
    connect(opacity, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int value) {
      m_dialog->setIntValue("Display", "FightingManiaOverlayOpacity", value);
    });
    form->addRow(tr("Indicator Opacity"), opacity);

    QSpinBox* size = new QSpinBox(group);
    size->setRange(50, 150);
    size->setSuffix("%");
    size->setValue(m_dialog->getIntValue("Display", "FightingManiaOverlaySize", 100));
    connect(size, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int value) {
      m_dialog->setIntValue("Display", "FightingManiaOverlaySize", value);
    });
    form->addRow(tr("Indicator Size"), size);

    QCheckBox* inactive = new QCheckBox(group);
    inactive->setChecked(m_dialog->getBoolValue("Display", "FightingManiaShowInactive", true));
    connect(inactive, &QCheckBox::toggled, this, [this](bool enabled) {
      m_dialog->setBoolValue("Display", "FightingManiaShowInactive", enabled);
    });
    form->addRow(tr("Show Inactive Bezel Indicators"), inactive);

    layout->addWidget(group);
    if (!m_dialog->isGameControlsEditor())
      layout->addStretch(1);
    return;
  }

  const std::string section = getConfigSection();
  QGroupBox* group = new QGroupBox(tr("Controller Settings"), this);
  QFormLayout* form = new QFormLayout(group);

  if (type == Arcade::ArcadeControllerType::Arcade && Arcade::HasArcadeStickAxes(getLayoutInfo()))
  {
    QGroupBox* stick_group = new QGroupBox(tr("Analog Stick Settings"), this);
    QFormLayout* stick_form = new QFormLayout(stick_group);
    QCheckBox* buttons = new QCheckBox(stick_group);
    buttons->setChecked(m_dialog->getBoolValue(section.c_str(), "UseButtonsAsAxis", false));
    buttons->setToolTip(tr("Use directional buttons instead of analog axes. Release to return to center."));
    connect(buttons, &QCheckBox::toggled, this, [this](bool enabled) {
      setBoolValue("UseButtonsAsAxis", enabled);
      queueRebuild();
    });
    stick_form->addRow(tr("Use Buttons as Axis"), buttons);
    for (const auto& [label, key] : {std::pair<QString, const char*>{tr("X sensitivity"), "StickXSensitivity"},
                                     {tr("Y sensitivity"), "StickYSensitivity"}})
    {
      QSpinBox* spin = new QSpinBox(stick_group);
      spin->setRange(1, 500);
      spin->setSuffix("%");
      spin->setValue(m_dialog->getIntValue(section.c_str(), key, 100));
      connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, key](int v) { setIntValue(key, v); });
      stick_form->addRow(label, spin);
    }
    for (const auto& [label, key] : {std::pair<QString, const char*>{tr("Invert X"), "StickInvertX"},
                                     {tr("Invert Y"), "StickInvertY"}})
    {
      QCheckBox* check = new QCheckBox(stick_group);
      check->setChecked(m_dialog->getBoolValue(section.c_str(), key, false));
      connect(check, &QCheckBox::toggled, this, [this, key](bool v) { setBoolValue(key, v); });
      stick_form->addRow(label, check);
    }
    QSpinBox* deadzone = new QSpinBox(stick_group);
    deadzone->setRange(0, 50);
    deadzone->setSuffix("%");
    deadzone->setValue(m_dialog->getIntValue(section.c_str(), "StickDeadzone", 0));
    deadzone->setEnabled(!buttons->isChecked());
    connect(deadzone, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int v) { setIntValue("StickDeadzone", v); });
    stick_form->addRow(tr("Deadzone"), deadzone);
    layout->addWidget(stick_group);
    if (!hasDial())
    {
      delete group;
      if (!m_dialog->isGameControlsEditor())
        layout->addStretch(1);
      return;
    }
  }

  if (type == Arcade::ArcadeControllerType::Turntable || hasDial())
  {
    const bool turntable = type == Arcade::ArcadeControllerType::Turntable;
    QString name = tr("Turntable");
    if (!turntable)
    {
      const Arcade::ArcadeControlLayoutInfo* const layout_info = getLayoutInfo();
      const auto dial = std::find_if(
        layout_info->bindings.begin(), layout_info->bindings.end(),
        [](const Arcade::ArcadeControlLayoutBindingInfo& binding) { return binding.binding_key == "TrackballX"; });
      name = QString::fromUtf8(dial->display_name.data(), static_cast<int>(dial->display_name.size()));
      group->setTitle(tr("%1 Settings").arg(name));
    }

    QComboBox* mode = new QComboBox(group);
    ConfigureComboBoxPopup(mode);
    mode->addItem(tr("Native Raw Input Device"), "NativeRawInputDevice");
    mode->addItem(tr("Mapped Axis"), "BoundAxis");
    const bool native_input = usesNativeDevice();
    if (native_input)
      m_dialog->ensureRawInputEnabled();
    mode->setCurrentIndex(
      mode->findData(native_input ? QStringLiteral("NativeRawInputDevice") : QStringLiteral("BoundAxis")));
    connect(mode, &QComboBox::currentIndexChanged, this, [this, mode](int) {
      if (mode->currentData().toString() == QStringLiteral("NativeRawInputDevice"))
        m_dialog->ensureRawInputEnabled();
      setStringValue("InputMode", mode->currentData().toString().toUtf8().constData());
      queueRebuild();
    });
    form->addRow(tr("Input Mode"), mode);
    if (native_input)
      addPhysicalDeviceRow(form, group);
    if (!native_input || !turntable)
    {
      const char* key = turntable ? "UseButtonsAsAxis" : "DialButtonsAsAxis";
      QCheckBox* buttons = new QCheckBox(group);
      buttons->setChecked(turntable ? m_dialog->getBoolValue(section.c_str(), key, false) : dialButtonsAsAxis());
      buttons->setToolTip(tr("Hold a direction to accelerate rotation. Release to stop."));
      connect(buttons, &QCheckBox::toggled, this, [this, key](bool enabled) {
        setBoolValue(key, enabled);
        queueRebuild();
      });
      form->addRow(turntable ? tr("Use Buttons as Axis") : tr("Enable Dial Buttons"), buttons);
    }

    if (turntable && !native_input && !m_dialog->getBoolValue(section.c_str(), "UseButtonsAsAxis", false))
    {
      QCheckBox* circular = new QCheckBox(group);
      circular->setChecked(m_dialog->getBoolValue(section.c_str(), "CircularAxis", false));
      circular->setToolTip(tr("Enable for controllers that report continuous rotational position rather than joystick deflection. Supports optical, magnetic, and other rotary encoder-based controllers."));
      connect(circular, &QCheckBox::toggled, this, [this](bool enabled) { setBoolValue("CircularAxis", enabled); });
      form->addRow(tr("Encoder Mode"), circular);
    }

    QSpinBox* sensitivity = new QSpinBox(group);
    sensitivity->setRange(1, 500);
    sensitivity->setSuffix("%");
    sensitivity->setValue(m_dialog->getIntValue(section.c_str(), "XSensitivity", 100));
    connect(sensitivity, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { setIntValue("XSensitivity", value); });
    form->addRow(tr("%1 Sensitivity").arg(name), sensitivity);

    QCheckBox* reverse = new QCheckBox(group);
    reverse->setChecked(m_dialog->getBoolValue(section.c_str(), "InvertX", false));
    connect(reverse, &QCheckBox::toggled, this, [this](bool enabled) { setBoolValue("InvertX", enabled); });
    form->addRow(tr("Reverse Direction"), reverse);

    layout->addWidget(group);
    if (!m_dialog->isGameControlsEditor())
      layout->addStretch(1);
    return;
  }

  if (type == Arcade::ArcadeControllerType::Driving)
  {
    const Arcade::ArcadeControlLayoutInfo* layout_info = getLayoutInfo();
    const bool speed_lever = layout_info && layout_info->layout_key == "aplarail";
    const bool digital_lever = speed_lever && m_dialog->getBoolValue(section.c_str(), "UseButtonsAsAxis", false);
    const auto has_axis = [layout_info](const char* key) {
      if (!layout_info)
        return true;

      return std::any_of(layout_info->bindings.begin(), layout_info->bindings.end(),
                         [key](const Arcade::ArcadeControlLayoutBindingInfo& binding) {
                           return binding.kind == Arcade::ArcadeControlBindingKind::Axis && binding.binding_key == key;
                         });
    };
    const auto add_axis_adjustments = [this, group, form, &section](const QString& name, const char* deadzone_key,
                                                                    const char* sensitivity_key) {
      QSpinBox* deadzone = new QSpinBox(group);
      deadzone->setRange(0, 50);
      deadzone->setSuffix("%");
      deadzone->setValue(m_dialog->getIntValue(section.c_str(), deadzone_key, 0));
      deadzone->setToolTip(
        tr("Ignores small movement at the neutral end of this axis, then rescales the remaining travel."));
      connect(deadzone, QOverload<int>::of(&QSpinBox::valueChanged), this,
              [this, deadzone_key](int value) { setIntValue(deadzone_key, value); });
      form->addRow(tr("%1 Deadzone").arg(name), deadzone);

      QSpinBox* sensitivity = new QSpinBox(group);
      sensitivity->setRange(1, 500);
      sensitivity->setSuffix("%");
      sensitivity->setValue(m_dialog->getIntValue(section.c_str(), sensitivity_key, 100));
      sensitivity->setToolTip(tr(
        "Adjusts the response curve while preserving full axis travel. 100% is linear and matches the default input."));
      connect(sensitivity, QOverload<int>::of(&QSpinBox::valueChanged), this,
              [this, sensitivity_key](int value) { setIntValue(sensitivity_key, value); });
      form->addRow(tr("%1 Sensitivity").arg(name), sensitivity);
    };

    if (has_axis("Steering"))
      add_axis_adjustments(tr("Steering"), "SteeringDeadzone", "SteeringSensitivity");
    if (has_axis("Accelerator") && !digital_lever)
      add_axis_adjustments(speed_lever ? tr("Speed Lever") : tr("Accelerator"), "AcceleratorDeadzone",
                           "AcceleratorSensitivity");
    if (has_axis("Brake"))
      add_axis_adjustments(tr("Brake"), "BrakeDeadzone", "BrakeSensitivity");
    if (has_axis("Clutch"))
      add_axis_adjustments(tr("Clutch"), "ClutchDeadzone", "ClutchSensitivity");

    if (has_axis("Steering") || (layout_info &&
                                 (has_axis("Accelerator") || has_axis("Brake") || has_axis("Clutch"))))
    {
      QCheckBox* use_buttons_as_axis = new QCheckBox(group);
      use_buttons_as_axis->setChecked(m_dialog->getBoolValue(section.c_str(), "UseButtonsAsAxis", false));
      use_buttons_as_axis->setToolTip(
        speed_lever ? tr("Tap to adjust the lever; hold to move continuously. Release to retain the position.") :
                      tr("Adds digital steering and pedal bindings alongside mapped analog axes."));
      connect(use_buttons_as_axis, &QCheckBox::toggled, this, [this](bool enabled) {
        setBoolValue("UseButtonsAsAxis", enabled);
        queueRebuild();
      });
      form->addRow(tr("Use Buttons as Axis"), use_buttons_as_axis);
    }

    if (digital_lever)
    {
      const auto add_lever_setting = [this, group, form, &section](const QString& label, const char* key,
                                                                  int default_value, int minimum, int maximum,
                                                                  const QString& suffix) {
        QSpinBox* spin = new QSpinBox(group);
        spin->setRange(minimum, maximum);
        spin->setSuffix(suffix);
        spin->setValue(m_dialog->getIntValue(section.c_str(), key, default_value));
        connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this,
                [this, key](int value) { setIntValue(key, value); });
        form->addRow(label, spin);
      };
      add_lever_setting(tr("Lever Step Size"), "SpeedLeverStep", 5, 1, 25, "%");
      add_lever_setting(tr("Lever Hold Delay"), "SpeedLeverHoldDelay", 250, 0, 1000, tr(" ms"));
      add_lever_setting(tr("Lever Travel Time"), "SpeedLeverTravelTime", 2000, 250, 5000, tr(" ms"));
      QCheckBox* invert = new QCheckBox(group);
      invert->setChecked(m_dialog->getBoolValue(section.c_str(), "SpeedLeverInvert", false));
      connect(invert, &QCheckBox::toggled, this, [this](bool value) { setBoolValue("SpeedLeverInvert", value); });
      form->addRow(tr("Invert Lever Directions"), invert);
    }

    layout->addWidget(group);
    if (!m_dialog->isGameControlsEditor())
      layout->addStretch(1);
    return;
  }
    QComboBox* mode = new QComboBox(group);
    ConfigureComboBoxPopup(mode);
    mode->addItem(tr("Native Raw Input Device"), "NativeRawInputDevice");
    mode->addItem(tr("Mapped Axis"), "BoundAxis");
    const bool native_input = usesNativeDevice();
    if (native_input)
      m_dialog->ensureRawInputEnabled();
    mode->setCurrentIndex(mode->findData(native_input ? QStringLiteral("NativeRawInputDevice") :
                                                        QStringLiteral("BoundAxis")));
    connect(mode, &QComboBox::currentIndexChanged, this, [this, mode](int) {
      if (mode->currentData().toString() == QStringLiteral("NativeRawInputDevice"))
        m_dialog->ensureRawInputEnabled();
      setStringValue("InputMode", mode->currentData().toString().toUtf8().constData());
      queueRebuild();
    });
    form->addRow(tr("Input Mode"), mode);

    if (!native_input)
    {
      QCheckBox* buttons = new QCheckBox(group);
      buttons->setChecked(m_dialog->getBoolValue(section.c_str(), "UseButtonsAsAxis", false));
      buttons->setToolTip(type == Arcade::ArcadeControllerType::Lightgun ?
                            tr("Use directional buttons to aim instead of mapped analog axes.") :
                            tr("Hold a direction to accelerate from slow movement to full speed over 1 second. "
                               "Release to stop; reversing starts slowly in the new direction."));
      connect(buttons, &QCheckBox::toggled, this, [this](bool enabled) {
        setBoolValue("UseButtonsAsAxis", enabled);
        queueRebuild();
      });
      form->addRow(tr("Use Buttons as Axis"), buttons);
      if (type == Arcade::ArcadeControllerType::Lightgun && buttons->isChecked())
      {
        QComboBox* aim_mode = new QComboBox(group);
        ConfigureComboBoxPopup(aim_mode);
        aim_mode->addItem(tr("Relative - Retain Position"), "Relative");
        aim_mode->addItem(tr("Joystick - Return to Center"), "Joystick");
        aim_mode->setCurrentIndex(m_dialog->getStringValue(section.c_str(), "GunAimMode", "Relative") == "Joystick" ?
                                    1 : 0);
        aim_mode->setToolTip(tr("Relative mode moves the aim while held and stops on release. "
                                "Joystick mode returns each axis to center when released."));
        connect(aim_mode, &QComboBox::currentIndexChanged, this, [this, aim_mode](int) {
          setStringValue("GunAimMode", aim_mode->currentData().toString().toUtf8().constData());
        });
        form->addRow(tr("Directional Aiming Mode"), aim_mode);
      }
    }

    if (native_input)
      addPhysicalDeviceRow(form, group);

    for (const auto& [label, key] : {std::pair<QString, const char*>{tr("X sensitivity"), "XSensitivity"}, {tr("Y sensitivity"), "YSensitivity"}})
    {
      QSpinBox* spin = new QSpinBox(group); spin->setRange(1, 500); spin->setSuffix("%"); spin->setValue(m_dialog->getIntValue(section.c_str(), key, 100));
      connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, key](int v) { setIntValue(key, v); }); form->addRow(label, spin);
    }
    for (const auto& [label, key] : {std::pair<QString, const char*>{tr("Invert X"), "InvertX"}, {tr("Invert Y"), "InvertY"}})
    {
      QCheckBox* check = new QCheckBox(group); check->setChecked(m_dialog->getBoolValue(section.c_str(), key, false));
      connect(check, &QCheckBox::toggled, this, [this, key](bool v) { setBoolValue(key, v); }); form->addRow(label, check);
    }
    if (type == Arcade::ArcadeControllerType::Lightgun)
    {
      QCheckBox* reload = new QCheckBox(group); reload->setChecked(m_dialog->getBoolValue(section.c_str(), "OffscreenReload", true));
      connect(reload, &QCheckBox::toggled, this, [this](bool v) { setBoolValue("OffscreenReload", v); }); form->addRow(tr("Off-screen reload"), reload);
      if (m_port_number == 0)
      {
        QCheckBox* sinden_border = new QCheckBox(group);
        sinden_border->setChecked(m_dialog->getBoolValue(section.c_str(), "SindenBorder", false));
        QSpinBox* sinden_border_width = new QSpinBox(group);
        sinden_border_width->setRange(1, 64);
        sinden_border_width->setSuffix(tr(" px"));
        sinden_border_width->setValue(m_dialog->getIntValue(section.c_str(), "SindenBorderWidth", 4));
        sinden_border_width->setEnabled(sinden_border->isChecked());
        connect(sinden_border, &QCheckBox::toggled, this, [this, sinden_border_width](bool enabled) {
          setBoolValue("SindenBorder", enabled);
          sinden_border_width->setEnabled(enabled);
        });
        connect(sinden_border_width, QOverload<int>::of(&QSpinBox::valueChanged), this,
                [this](int value) { setIntValue("SindenBorderWidth", value); });
        form->addRow(tr("Draw Sinden Border"), sinden_border);
        form->addRow(tr("Sinden Border Width"), sinden_border_width);
      }
      QCheckBox* crosshair = new QCheckBox(group); crosshair->setChecked(m_dialog->getBoolValue(section.c_str(), "CrosshairEnabled", false));
      connect(crosshair, &QCheckBox::toggled, this, [this](bool v) { setBoolValue("CrosshairEnabled", v); }); form->addRow(tr("Show crosshair"), crosshair);
      QLineEdit* image_path = new QLineEdit(QString::fromStdString(m_dialog->getStringValue(section.c_str(), "CrosshairImagePath", "")), group); image_path->setReadOnly(true);
      QPushButton* browse = new QPushButton(tr("Browse..."), group); QPushButton* builtin = new QPushButton(tr("Built-in"), group);
      QWidget* image_row = new QWidget(group); QHBoxLayout* image_layout = new QHBoxLayout(image_row); image_layout->setContentsMargins(0,0,0,0); image_layout->addWidget(image_path, 1); image_layout->addWidget(browse); image_layout->addWidget(builtin); form->addRow(tr("Crosshair image"), image_row);
      QSlider* crosshair_scale = new QSlider(Qt::Horizontal, group);
      crosshair_scale->setRange(0, 20);
      crosshair_scale->setSingleStep(1);
      crosshair_scale->setPageStep(1);
      const int saved_crosshair_scale =
        std::clamp(m_dialog->getIntValue(section.c_str(), "CrosshairScale", 100), 0, 200);
      crosshair_scale->setValue((saved_crosshair_scale + 5) / 10);
      QLabel* crosshair_scale_value = new QLabel(tr("%1%").arg(crosshair_scale->value() * 10), group);
      crosshair_scale_value->setMinimumWidth(
        crosshair_scale_value->fontMetrics().horizontalAdvance(QStringLiteral("200%")));
      crosshair_scale_value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
      QWidget* crosshair_scale_row = new QWidget(group);
      QHBoxLayout* crosshair_scale_layout = new QHBoxLayout(crosshair_scale_row);
      crosshair_scale_layout->setContentsMargins(0, 0, 0, 0);
      crosshair_scale_layout->addWidget(crosshair_scale, 1);
      crosshair_scale_layout->addWidget(crosshair_scale_value);
      form->addRow(tr("Crosshair scale"), crosshair_scale_row);
      connect(crosshair_scale, &QSlider::valueChanged, this, [this, crosshair_scale_value](int value) {
        const int percent = value * 10;
        crosshair_scale_value->setText(tr("%1%").arg(percent));
        setIntValue("CrosshairScale", percent);
      });
      connect(browse, &QPushButton::clicked, this, [this, image_path]() {
        QString initial_path = image_path->text();
        if (initial_path.isEmpty())
          initial_path = QString::fromStdString(EmuFolders::Crosshairs);
        else if (!QFileInfo(initial_path).isAbsolute())
          initial_path = QDir(QString::fromStdString(EmuFolders::Crosshairs)).filePath(initial_path);

        const QString path = QFileDialog::getOpenFileName(this, tr("Select Crosshair Image"), initial_path,
                                                          tr("PNG Images (*.png)"));
        if (path.isEmpty())
          return;

        const QString managed_filename = ImportCrosshairImage(this, path);
        if (managed_filename.isEmpty())
          return;

        image_path->setText(QDir::toNativeSeparators(managed_filename));
        const QByteArray utf8_path = managed_filename.toUtf8();
        setStringValue("CrosshairImagePath", utf8_path.constData());
      });
      connect(builtin, &QPushButton::clicked, this, [this, image_path]() { image_path->clear(); setStringValue("CrosshairImagePath", ""); });
      const auto set_crosshair_controls_enabled =
        [image_path, browse, builtin, crosshair_scale, crosshair_scale_value](bool enabled) {
          image_path->setEnabled(enabled);
          browse->setEnabled(enabled);
          builtin->setEnabled(enabled);
          const bool custom_image_enabled = enabled && !image_path->text().isEmpty();
          crosshair_scale->setEnabled(custom_image_enabled);
          crosshair_scale_value->setEnabled(custom_image_enabled);
        };
      set_crosshair_controls_enabled(crosshair->isChecked());
      connect(crosshair, &QCheckBox::toggled, this, set_crosshair_controls_enabled);
      connect(image_path, &QLineEdit::textChanged, this, [crosshair, set_crosshair_controls_enabled](const QString&) {
        set_crosshair_controls_enabled(crosshair->isChecked());
      });
    }
  layout->addWidget(group);
  if (!m_dialog->isGameControlsEditor())
    layout->addStretch(1);
}

void ArcadeControllerBindingWidget::clearBindings()
{
  m_dialog->beginSettingsBatch();
  clearAllBindingValues();
  if (const Arcade::ArcadeControlLayoutInfo* const right_layout = getMartialBeatRightLayout())
  {
    for (const Arcade::ArcadeControlLayoutBindingInfo& binding : right_layout->bindings)
      m_dialog->clearSettingValue("ArcadeControllerPort2", binding.binding_key.data());
  }
  m_dialog->endSettingsBatch();
  queueRebuild();
}

void ArcadeControllerBindingWidget::rebuildPage()
{
  if (QLayout* old_layout = layout())
  {
    while (QLayoutItem* item = old_layout->takeAt(0))
    {
      if (QWidget* widget = item->widget())
      {
        widget->setParent(nullptr);
        widget->deleteLater();
      }
      delete item;
    }
    delete old_layout;
  }

  m_type_combo = nullptr;
  m_layout_combo = nullptr;
  m_tabs = nullptr;

  QVBoxLayout* main = new QVBoxLayout(this);
  if (m_dialog->isGameControlsEditor())
  {
    main->setAlignment(Qt::AlignTop);
  }
  else
  {
    QGroupBox* header = new QGroupBox(tr("Arcade Controller Port %1").arg(m_port_number + 1), this);
    QHBoxLayout* header_layout = new QHBoxLayout(header);

    m_type_combo = new QComboBox(header);
    m_layout_combo = new QComboBox(header);
    ConfigureComboBoxPopup(m_type_combo, 10);
    ConfigureComboBoxPopup(m_layout_combo);
    for (const Arcade::ArcadeControllerTypeInfo& info : Arcade::GetArcadeControllerTypeInfos())
    {
      m_type_combo->addItem(
        QString::fromUtf8(info.display_name.data(), static_cast<int>(info.display_name.size())),
        static_cast<int>(info.type));
    }
    m_type_combo->setCurrentIndex(m_type_combo->findData(static_cast<int>(getType())));
    header_layout->addWidget(new QLabel(tr("Controller Type"), header));
    header_layout->addWidget(m_type_combo);
    header_layout->addWidget(new QLabel(tr("Game / Layout"), header));
    header_layout->addWidget(m_layout_combo);
    rebuildLayoutList();

    connect(m_type_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
      const auto* info = Arcade::GetArcadeControllerTypeInfo(
        static_cast<Arcade::ArcadeControllerType>(m_type_combo->currentData().toInt()));
      if (!info)
        return;

      const Arcade::ArcadeControlLayoutInfo* default_layout = nullptr;
      for (const Arcade::ArcadeControlLayoutInfo& candidate : Arcade::GetArcadeControlLayoutInfos())
      {
        if (candidate.controller_type == info->type)
        {
          default_layout = &candidate;
          break;
        }
      }

      m_dialog->beginSettingsBatch();
      clearAllBindingValues();
      clearControllerSpecificValues();
      setStringValue("Type", info->name.data());
      setStringValue("Layout", default_layout ? default_layout->layout_key.data() : "");
      m_dialog->endSettingsBatch();
      queueRebuild();
    });
    connect(m_layout_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
      const QString layout = m_layout_combo->currentData().toString();
      const QByteArray layout_utf8 = layout.toUtf8();
      const std::string section = getConfigSection();
      const Arcade::ArcadeControlLayoutInfo* const current_info =
        Arcade::GetArcadeControlLayoutInfo(m_dialog->getStringValue(section.c_str(), "Layout", ""));
      if (current_info && current_info->layout_key == layout_utf8.constData())
        return;

      m_dialog->beginSettingsBatch();
      clearAllBindingValues();
      setStringValue("Layout", layout_utf8.constData());
      m_dialog->endSettingsBatch();
      queueRebuild();
    });

    QPushButton* clear = new QPushButton(tr("Clear Mapping"), header);
    header_layout->addWidget(clear);
    connect(clear, &QPushButton::clicked, this, &ArcadeControllerBindingWidget::clearBindings);
    main->addWidget(header);
  }

  m_tabs = new QTabWidget(this);
  if (m_dialog->isGameControlsEditor())
    m_tabs->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
  QWidget* bindings = new QWidget(m_tabs);
  QVBoxLayout* bindings_layout = new QVBoxLayout(bindings);
  addBindingsPage(bindings_layout);
  m_tabs->addTab(bindings, tr("Bindings"));

  if (hasAdditionalSettings())
  {
    QWidget* settings = new QWidget(m_tabs);
    QVBoxLayout* settings_layout = new QVBoxLayout(settings);
    addSettingsPage(settings_layout);
    addCabinetIOSettings(settings_layout);
    addShortPressSettings(settings_layout);
    m_tabs->addTab(settings, tr("Settings"));
  }

  main->addWidget(m_tabs);
}

void ArcadeControllerBindingWidget::queueRebuild()
{
  if (m_rebuild_queued)
    return;

  m_rebuild_queued = true;
  const QPointer<ArcadeControllerBindingWidget> guard(this);
  const QPointer<ControllerSettingsWindow> dialog_guard(m_dialog);
  QMetaObject::invokeMethod(
    this,
    [guard, dialog_guard]() {
      if (!guard)
        return;

      guard->m_rebuild_queued = false;
      guard->rebuildPage();
      if (dialog_guard)
        dialog_guard->updateArcadeListDescription(guard->getPortNumber(), guard->getDisplayName());
    },
    Qt::QueuedConnection);
}
