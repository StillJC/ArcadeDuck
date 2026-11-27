// SPDX-FileCopyrightText: 2019-2024 Connor McLaughlin <stenzek@gmail.com>
// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only
//
// Modified for ArcadeDuck by StillJC, 2026.

#include "settingswindow.h"
#include "advancedsettingswidget.h"
#include "audiosettingswidget.h"
#include "consolesettingswidget.h"
#include "controllersettingswindow.h"
#include "memorycardsettingswidget.h"
#include "systemlinksettingswidget.h"

#include "achievementsettingswidget.h"
#include "foldersettingswidget.h"
#include "gamelistsettingswidget.h"
#include "gamesummarywidget.h"
#include "graphicssettingswidget.h"
#include "interfacesettingswidget.h"
#include "inputbindingwidgets.h"
#include "mainwindow.h"
#include "operatorsettingswidget.h"
#include "postprocessingsettingswidget.h"
#include "qthost.h"

#include "core/achievements.h"
#include "core/arcade/arcade_control_registry.h"
#include "core/arcade/arcade_input.h"
#include "core/arcade/arcade_database.h"
#include "core/arcade/devices/jvs/namco_cyberlead.h"
#include "core/arcade/systems/konami/system573/konami_system573.h"
#include "core/game_database.h"
#include "core/host.h"
#include "core/system.h"

#include "util/ini_settings_interface.h"

#include "common/assert.h"
#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"

#include <QtGui/QGuiApplication>
#include <QtGui/QIcon>
#include <QtGui/QScreen>
#include <QtGui/QWheelEvent>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QLabel>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QTextEdit>
#include <QtCore/QTimer>
#include <QtWidgets/QVBoxLayout>

#include <algorithm>

Log_SetChannel(SettingsWindow);

static QList<SettingsWindow*> s_open_game_properties_dialogs;

SettingsWindow::SettingsWindow() : QWidget()
{
  m_ui.setupUi(this);
  setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);
  addPages();
  connectUi();
  scheduleResizeToContents();
}

SettingsWindow::SettingsWindow(const std::string& path, const std::string& serial, const GameDatabase::Entry* entry,
                               std::unique_ptr<INISettingsInterface> sif)
  : QWidget(), m_sif(std::move(sif)), m_database_entry(entry), m_game_serial(serial)
{
  const Arcade::Database::GameDefinition* arcade_game = Arcade::Database::GetGame(serial);
  if (!arcade_game)
    arcade_game = Arcade::Database::IdentifyArchive(path);
  if (arcade_game)
  {
    m_game_serial = arcade_game->id;
    m_is_arcade_game = true;
  }

  m_ui.setupUi(this);
  setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);

  addWidget(new GameSummaryWidget(path, m_game_serial, this, m_ui.settingsContainer), tr("Summary"),
            QStringLiteral(":/icons/arcadeduck/summary.png"),
            tr("<strong>Summary</strong><hr>This page shows information and per-game settings for the selected arcade "
               "set."));
  addPages();
  connectUi();

  if (m_is_arcade_game)
    setWindowTitle(tr("%1 - Game Properties").arg(windowTitle()));

  scheduleResizeToContents();
  s_open_game_properties_dialogs.push_back(this);
}

SettingsWindow::~SettingsWindow()
{
  if (isPerGameSettings())
    s_open_game_properties_dialogs.removeOne(this);
}

void SettingsWindow::closeEvent(QCloseEvent* event)
{
  // we need to clean up ourselves, since we're not modal
  if (isPerGameSettings())
    deleteLater();
}

void SettingsWindow::showEvent(QShowEvent* event)
{
  QWidget::showEvent(event);
  scheduleResizeToContents();
}

void SettingsWindow::addPages()
{
  addWidget(
    m_interface_settings = new InterfaceSettingsWidget(this, m_ui.settingsContainer), tr("Interface"),
    QStringLiteral(":/icons/arcadeduck/interface.png"),
    tr("<strong>Interface Settings</strong><hr>These options control how the emulator looks and "
       "behaves.<br><br>Mouse over an option for additional information, and Shift+Wheel to scroll this panel."));

  if (isArcadeGameSettings())
  {
    addWidget(m_console_settings = new ConsoleSettingsWidget(this, m_ui.settingsContainer), tr("Machine"),
              QStringLiteral(":/icons/arcadeduck/machine.png"),
              tr("<strong>Machine Settings</strong><hr>These options determine the configuration of the simulated "
                 "arcade machine."));
    addWidget(createArcadeOperatorPage(), tr("Operator"), QStringLiteral(":/icons/arcadeduck/operator.png"),
              tr("<strong>Operator Settings</strong><hr>Configure game-specific physical DIP switches and cabinet "
                 "options where supported."));
    m_arcade_controls_category_index = m_ui.settingsCategory->count();
    addWidget(createArcadeControlsPage(), tr("Controls"), QStringLiteral(":/icons/arcadeduck/controls.png"),
              tr("<strong>Controls</strong><hr>Configure input mappings for this game."));

    const Arcade::Database::GameDefinition* const arcade_game = Arcade::Database::GetGame(m_game_serial);
    if (arcade_game && KonamiSystem573::GameHasMemoryCardReader(*arcade_game))
    {
      addWidget(new MemoryCardSettingsWidget(this, m_game_serial, m_ui.settingsContainer), tr("Memory Cards"),
                QStringLiteral(":/icons/arcadeduck/savestate.png"),
                tr("<strong>Memory Card Settings</strong><hr>Choose the PlayStation memory card each player uses with "
                   "this game's memory card reader, create blank cards, and insert or eject cards while the game "
                   "runs."));
    }

    if (arcade_game && arcade_game->supports_system_link)
    {
      addWidget(
        new SystemLinkSettingsWidget(this, m_ui.settingsContainer), tr("System Link"),
        QStringLiteral(":/icons/arcadeduck/systemlink.png"),
        tr("<strong>System Link Settings</strong><hr>Configure network transport and cabinet ID for this game's "
           "linked cabinet hardware. Additional hardware-specific link options remain controlled by the game's "
           "service/operator settings."));
    }

    addWidget(m_graphics_settings = new GraphicsSettingsWidget(this, m_ui.settingsContainer), tr("Graphics"),
              QStringLiteral(":/icons/arcadeduck/graphics.png"),
              tr("<strong>Graphics Settings</strong><hr>ArcadeDuck defaults prioritize accurate arcade display "
                 "geometry, stable physical aspect ratio, original rendering behavior, and broad compatibility. "
                 "Visual enhancements can be enabled globally or overridden for individual games."));
    addWidget(m_post_processing_settings = new PostProcessingSettingsWidget(this, m_ui.settingsContainer),
              tr("Post-Processing"), QStringLiteral(":/icons/arcadeduck/postprocessing.png"),
              tr("<strong>Post-Processing Settings</strong><hr>Post processing alters the displayed image with filters."));
    addWidget(m_audio_settings = new AudioSettingsWidget(this, m_ui.settingsContainer), tr("Audio"),
              QStringLiteral(":/icons/arcadeduck/audio.png"),
              tr("<strong>Audio Settings</strong><hr>These options control per-game audio output."));

    return;
  }

  if (!isPerGameSettings())
  {
    addWidget(
      m_game_list_settings = new GameListSettingsWidget(this, m_ui.settingsContainer), tr("Game List"),
      QStringLiteral(":/icons/arcadeduck/gamelist.png"),
      tr("<strong>Game List Settings</strong><hr>The list above shows ArcadeDuck content directories. Recognized "
         "game archives populate the game list, and the same directories are searched for supporting media. "
         "Directories can be added, removed, and switched to recursive/non-recursive game scanning."));
    addWidget(
      m_folder_settings = new FolderSettingsWidget(this, m_ui.settingsContainer), tr("Folders"),
      QStringLiteral(":/icons/arcadeduck/addgamedirectory.png"),
      tr("<strong>Folder Settings</strong><hr>These options control where ArcadeDuck will save runtime data files."));
  }

  addWidget(
    m_console_settings = new ConsoleSettingsWidget(this, m_ui.settingsContainer), tr("Machine"),
    QStringLiteral(":/icons/arcadeduck/machine.png"),
    tr("<strong>Machine Settings</strong><hr>These options determine the configuration of the emulated "
       "machine.<br><br>Mouse over an option for additional information, and Shift+Wheel to scroll this panel."));

  if (!isPerGameSettings())
  {
    addWidget(
      m_operator_settings = new OperatorSettingsWidget(this, m_ui.settingsContainer), tr("Operator"),
      QStringLiteral(":/icons/arcadeduck/operator.png"),
      tr("<strong>Operator Settings</strong><hr>Configure cabinet operator controls, BIOS file storage, and future "
         "machine-switch options.<br><br>Test and Service bindings are global and are not stored in game profiles."));
    addWidget(m_controller_settings = new ControllerSettingsWindow(nullptr, m_ui.settingsContainer, false, nullptr, true),
              tr("Controls"), QStringLiteral(":/icons/arcadeduck/controls.png"),
              tr("<strong>Controls</strong><hr>Configure global input sources and hotkeys."));
  }

  addWidget(m_graphics_settings = new GraphicsSettingsWidget(this, m_ui.settingsContainer), tr("Graphics"),
            QStringLiteral(":/icons/arcadeduck/graphics.png"),
            tr("<strong>Graphics Settings</strong><hr>ArcadeDuck defaults prioritize accurate arcade display geometry, "
               "stable physical aspect ratio, original rendering behavior, and broad compatibility. Visual "
               "enhancements can be enabled globally or overridden for individual games."));
  addWidget(
    m_post_processing_settings = new PostProcessingSettingsWidget(this, m_ui.settingsContainer), tr("Post-Processing"),
    QStringLiteral(":/icons/arcadeduck/postprocessing.png"),
    tr("<strong>Post-Processing Settings</strong><hr>Post processing allows you to alter the appearance of the image "
       "displayed on the screen with various filters. Shaders will be executed in sequence."));
  addWidget(
    m_audio_settings = new AudioSettingsWidget(this, m_ui.settingsContainer), tr("Audio"),
    QStringLiteral(":/icons/arcadeduck/audio.png"),
    tr("<strong>Audio Settings</strong><hr>These options control the audio output of the machine. Mouse over an option "
       "for additional information."));

  if (!isPerGameSettings())
  {
    addWidget(m_advanced_settings = new AdvancedSettingsWidget(this, m_ui.settingsContainer), tr("Advanced"),
              QStringLiteral(":/icons/arcadeduck/advanced.png"),
              tr("<strong>Advanced Settings</strong><hr>These options control logging and internal behavior of the "
                 "emulator. Mouse over an option for additional information, and Shift+Wheel to scroll this panel."));

    connect(m_advanced_settings, &AdvancedSettingsWidget::onShowDebugOptionsChanged, m_graphics_settings,
            &GraphicsSettingsWidget::onShowDebugSettingsChanged);
  }
}

void SettingsWindow::addAchievementsPage()
{
  QString title(tr("Achievements"));
  QString icon_text(QStringLiteral("trophy-line"));
  QString help_text(
    tr("<strong>Achievement Settings</strong><hr>ArcadeDuck uses RetroAchievements as an achievement database and "
       "for tracking progress. To use achievements, please sign up for an account at retroachievements.org. To view "
       "the achievement list in-game, press the hotkey for <strong>Open Pause Menu</strong> and select "
       "<strong>Achievements</strong> from the menu. Mouse over an option for additional information, and "
       "Shift+Wheel to scroll this panel."));

  addWidget(m_achievement_settings = new AchievementSettingsWidget(this, m_ui.settingsContainer), std::move(title),
            std::move(icon_text), std::move(help_text));
}

QWidget* SettingsWindow::createArcadeOperatorPage()
{
  QWidget* page = new QWidget(m_ui.settingsContainer);
  QVBoxLayout* layout = new QVBoxLayout(page);
  QGroupBox* group = new QGroupBox(tr("Machine Configuration"), page);
  QVBoxLayout* group_layout = new QVBoxLayout(group);
  QLabel* description = new QLabel(group);
  description->setWordWrap(true);
  group_layout->addWidget(description);

  QFormLayout* form = new QFormLayout();
  group_layout->addLayout(form);

  auto add_switch = [this, group, form](const QString& label, const char* key, bool default_value,
                                        const QString& disabled_text, const QString& enabled_text,
                                        const QString& recommended_value, const QString& help_text) {
    QComboBox* combo = new QComboBox(group);
    combo->addItem(disabled_text, false);
    combo->addItem(enabled_text, true);

    const bool value = getBoolValue("ArcadeMachine", key, default_value).value_or(default_value);
    combo->setCurrentIndex(value ? 1 : 0);

    connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, combo, key](int index) {
              setBoolSettingValue("ArcadeMachine", key, combo->itemData(index).toBool());
            });

    form->addRow(label, combo);
    registerWidgetHelp(combo, label, recommended_value, help_text);
  };

  const Arcade::Database::GameDefinition* arcade_game = Arcade::Database::GetGame(m_game_serial);
  const bool is_namco_system11 = arcade_game && arcade_game->system_id == "namco_system11";
  const bool has_cyber_lead_led = Arcade::JVS::NamcoCyberLead::IsCyberLeadGame(m_game_serial);
  const bool is_bust_a_move_2 = m_game_serial == "bam2" || m_game_serial == "bam2a";
  const bool is_video_system_zn1 =
    arcade_game && arcade_game->system_id == "video_system_zn1";
  const bool is_sony_zn =
    arcade_game &&
    (arcade_game->system_id == "capcom_zn1" ||
     arcade_game->system_id == "taito_fx1" ||
     arcade_game->system_id == "acclaim_zn1" ||
     arcade_game->system_id == "time_warner_zn1" ||
     arcade_game->system_id == "atlus_zn1" ||
     arcade_game->system_id == "video_system_zn1" ||
     arcade_game->system_id == "eighting_raizing_zn1" ||
     arcade_game->system_id == "tecmo_tps");
  const bool has_s551_4_game_test =
    arcade_game &&
    (arcade_game->system_id == "taito_fx1" ||
     arcade_game->hardware_profile == "coh1002e");

  if (m_game_serial == "cryptklr")
  {
    description->setText(
      tr("Crypt Killer GQ420 physical DIP switches.\nRestart the game after changing a switch."));

    add_switch(tr("Sound Output:"), "CryptKillerStereo", true, tr("Mono"), tr("Stereo"), tr("Stereo"),
               tr("Physical DIP switch 1. Selects stereo or mono cabinet audio output."));
    add_switch(tr("Stage Set:"), "CryptKillerEndlessStages", false, tr("6 Stage End"), tr("Endless"),
               tr("6 Stage End"), tr("Physical DIP switch 2. Selects the normal six-stage ending or endless play."));
    add_switch(tr("Mirror:"), "CryptKillerMirror", false, tr("No"), tr("Yes"), tr("No"),
               tr("Physical DIP switch 3. Enables the cabinet mirror configuration."));
    add_switch(tr("Woofer:"), "CryptKillerWoofer", false, tr("No"), tr("Yes"), tr("No"),
               tr("Physical DIP switch 4. Enables the cabinet woofer configuration."));
    add_switch(tr("Number of Players:"), "CryptKillerThreePlayers", true, tr("2"), tr("3"), tr("3"),
               tr("Physical DIP switch 5. Selects a two-player or three-player cabinet."));
    add_switch(tr("Coin Mechanism (2-player only):"), "CryptKillerCommonCoinMechanism", true, tr("Independent"),
               tr("Common"), tr("Common"),
               tr("Physical DIP switch 6. Selects common or independent coin mechanisms in two-player mode."));
  }
  else if (is_namco_system11)
  {
    description->setText(
      tr("Namco System 11 physical DIP SW2 switches.\nRestart the game after changing a switch."));

    add_switch(tr("DIP1 Test (SW2:1):"), "NamcoSystem11DIPTest", false,
               tr("Off"), tr("On"), tr("Off"),
               tr("Physical DIP SW2:1. This is separate from the cabinet Test switch/hotkey."));
    add_switch(tr("DIP2 Freeze (SW2:2):"), "NamcoSystem11DIPFreeze", false,
               tr("Off"), tr("On"), tr("Off"),
               tr("Physical DIP SW2:2. Freezes game execution when enabled by the game hardware."));
  }
  else if (is_video_system_zn1)
  {
    description->setText(
      tr("Video System COH-1002V motherboard S551 DIP switches.\nRestart the game after changing a switch."));

    add_switch(tr("BIOS Service Mode (S551:2):"), "VideoSystemZN1BIOSServiceMode", false,
               tr("Off"), tr("On"), tr("Off"),
               tr("Physical motherboard DIP S551:2. Forces the ZN BIOS service/test-mode configuration."));
    add_switch(tr("Game Test Mode (S551:3):"), "VideoSystemZN1TestMode", false,
               tr("Off"), tr("On"), tr("Off"),
               tr("Physical motherboard DIP S551:3 used by the Video System game software for test mode."));
    add_switch(tr("Save (S551:4):"), "VideoSystemZN1Save", true,
               tr("No"), tr("Yes"), tr("Yes"),
               tr("Physical motherboard DIP S551:4. Yes is the normal setting; No disables the game's save setting."));
  }
  else if (is_bust_a_move_2)
  {
    description->setText(
      tr("Bust-A-Move 2 COH-1002E motherboard S551 DIP switches.\nRestart the game after changing a switch."));

    QComboBox* cabinet_combo = new QComboBox(group);
    cabinet_combo->addItem(tr("Generic Cab (Unsupported)"), false);
    cabinet_combo->addItem(tr("Dedicated Cab"), true);
    cabinet_combo->setCurrentIndex(1);
    cabinet_combo->setEnabled(false);

    const QString cabinet_label = tr("Cabinet Type (S551:1):");
    form->addRow(cabinet_label, cabinet_combo);
    registerWidgetHelp(
      cabinet_combo, cabinet_label, tr("Dedicated Cab"),
      tr("Physical motherboard DIP S551:1 exists, but Generic Cab support is currently disabled in ArcadeDuck. "
         "Bust-A-Move 2 is fixed to the verified Dedicated Cab wiring."));    add_switch(tr("BIOS Service Mode (S551:2):"), "SonyZNBIOSServiceMode", false,
               tr("Off"), tr("On"), tr("Off"),
               tr("Physical motherboard DIP S551:2. Forces the ZN BIOS service/test-mode configuration."));

    QComboBox* region_combo = new QComboBox(group);
    region_combo->addItem(tr("English"), 0);
    region_combo->addItem(tr("Japanese (2)"), 1);
    region_combo->addItem(tr("Korean"), 2);
    region_combo->addItem(tr("Japanese"), 3);

    int region_value = getIntValue("ArcadeMachine", "BustAMove2Region", 3).value_or(3);
    if (region_value < 0 || region_value > 3)
      region_value = 3;
    region_combo->setCurrentIndex(region_value);

    connect(region_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, region_combo](int index) {
              setIntSettingValue("ArcadeMachine", "BustAMove2Region", region_combo->itemData(index).toInt());
            });

    const QString region_label = tr("Region (S551:3-4):");
    form->addRow(region_label, region_combo);
    registerWidgetHelp(region_combo, region_label, tr("Japanese"),
                       tr("Physical motherboard DIP S551:3-4 region encoding used by Bust-A-Move 2."));
  }
  else if (is_sony_zn)
  {
    description->setText(
      tr("Sony ZN motherboard S551 physical DIP switches.\nRestart the game after changing a switch."));

    add_switch(tr("BIOS Service Mode (S551:2):"), "SonyZNBIOSServiceMode", false,
               tr("Off"), tr("On"), tr("Off"),
               tr("Physical motherboard DIP S551:2. Forces the ZN BIOS service/test-mode configuration."));

    if (has_s551_4_game_test)
    {
      add_switch(tr("Game Test Mode (S551:4):"), "SonyZNGameTestMode", false,
                 tr("Off"), tr("On"), tr("Off"),
                 tr("Physical motherboard DIP S551:4 used by this hardware profile for game test mode."));
    }
  }
  else if (KonamiSystem573::IsPunchMatrixGame(m_game_serial))
  {
    description->setText(tr("Punch Mania cabinet LED panel (64 x 16 dot matrix). The game controls the display colors. "
                            "These settings are independent of the punch-pad overlay."));

    QComboBox* mode_combo = new QComboBox(group);
    mode_combo->addItem(tr("Off"), 0);
    mode_combo->addItem(tr("Above Game"), 1);
    mode_combo->addItem(tr("Below Game"), 2);
    mode_combo->addItem(tr("Separate Window"), 3);

    mode_combo->setCurrentIndex(std::clamp(getIntValue("ArcadeMachine", "PunchMatrixMode", 0).value_or(0), 0, 3));

    const QString mode_label = tr("LED Display Mode:");
    form->addRow(mode_label, mode_combo);
    registerWidgetHelp(mode_combo, mode_label, tr("Off"),
                       tr("Places the Punch Mania LED panel above or below the game without covering it, or renders "
                          "the panel in a separate window."));

    QComboBox* size_combo = new QComboBox(group);
    size_combo->addItem(tr("Small"), 1);
    size_combo->addItem(tr("Medium"), 2);
    size_combo->addItem(tr("Large"), 3);
    size_combo->setCurrentIndex(
      std::clamp(getIntValue("ArcadeMachine", "PunchMatrixSize", 2).value_or(2), 1, 3) - 1);
    connect(size_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, size_combo](int index) {
      setIntSettingValue("ArcadeMachine", "PunchMatrixSize", size_combo->itemData(index).toInt());
    });
    const QString size_label = tr("LED Display Size:");
    form->addRow(size_label, size_combo);
    registerWidgetHelp(size_combo, size_label, tr("Medium"),
                       tr("Controls the attached panel height and the initial size of the separate LED window."));

    QComboBox* monitor_combo = new QComboBox(group);
    monitor_combo->addItem(tr("Default / Current Monitor"), QString());
    const QList<QScreen*> screens = QGuiApplication::screens();
    for (qsizetype i = 0; i < screens.size(); i++)
    {
      const QScreen* const screen = screens.at(i);
      monitor_combo->addItem(tr("Monitor %1 - %2").arg(static_cast<int>(i + 1)).arg(screen->name()), screen->name());
    }

    const QString monitor_name = QString::fromStdString(
      getStringValue("ArcadeMachine", "PunchMatrixMonitor", "").value_or(""));
    const int monitor_index = monitor_combo->findData(monitor_name);
    monitor_combo->setCurrentIndex((monitor_index >= 0) ? monitor_index : 0);

    connect(monitor_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, monitor_combo](int index) {
              const QByteArray value = monitor_combo->itemData(index).toString().toUtf8();
              setStringSettingValue("ArcadeMachine", "PunchMatrixMonitor", value.constData());
            });
    const QString monitor_label = tr("LED Display Monitor:");
    form->addRow(monitor_label, monitor_combo);
    registerWidgetHelp(monitor_combo, monitor_label, tr("Default / Current Monitor"),
                       tr("Selects the monitor used by Separate Window mode. The saved screen name is used instead of "
                          "a numeric monitor index so display reordering does not change the target."));

    QCheckBox* fullscreen_check = new QCheckBox(tr("Borderless Fullscreen"), group);
    fullscreen_check->setChecked(
      getBoolValue("ArcadeMachine", "PunchMatrixBorderlessFullscreen", false).value_or(false));
    connect(fullscreen_check, &QCheckBox::toggled, this, [this](bool checked) {
      setBoolSettingValue("ArcadeMachine", "PunchMatrixBorderlessFullscreen", checked);
    });
    const QString fullscreen_label = tr("Separate Window:");
    form->addRow(fullscreen_label, fullscreen_check);
    registerWidgetHelp(fullscreen_check, fullscreen_label, tr("Unchecked"),
                       tr("Makes the separate Punch Mania LED window frameless and fills the selected monitor."));

    const auto update_options = [mode_combo, size_combo, monitor_combo, fullscreen_check]() {
      const int mode = mode_combo->currentData().toInt();
      size_combo->setEnabled(mode != 0);
      monitor_combo->setEnabled(mode == 3);
      fullscreen_check->setEnabled(mode == 3);
    };
    connect(mode_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, mode_combo, update_options](int index) {
              setIntSettingValue("ArcadeMachine", "PunchMatrixMode", mode_combo->itemData(index).toInt());
              update_options();
            });
    update_options();
  }
  else if (has_cyber_lead_led)
  {
    using Arcade::JVS::NamcoCyberLead;
    const NamcoCyberLead::CabinetSupport cabinet_support = NamcoCyberLead::GetCabinetSupport(m_game_serial);

    QString led_behavior;
    switch (NamcoCyberLead::GetLEDCapability(m_game_serial))
    {
      case NamcoCyberLead::LEDCapability::Upload:
        led_behavior = tr("This game installs its own LED graphics into the panel. Some games first ask the operator "
                          "whether to transfer them; if the transfer is declined, the panel keeps the board's factory "
                          "display.");
        break;
      case NamcoCyberLead::LEDCapability::Enable:
        led_behavior = tr("This game enables the panel without installing graphics, so the panel plays the Cyber "
                          "Lead board's factory display.");
        break;
      case NamcoCyberLead::LEDCapability::Control:
        led_behavior = tr("This game selects the panel's scenes directly without installing graphics.");
        break;
      case NamcoCyberLead::LEDCapability::None:
        led_behavior = tr("This game sends no LED commands. In a Cyber Lead cabinet the panel plays the board's "
                          "factory display (cabinet default) once the I/O board's own setup timeout expires, about a "
                          "minute after the game addresses the cabinet's JVS I/O.");
        break;
    }

    description->setText(tr("Namco Cyber Lead cabinet LED panel (96 x 16 dot matrix). %1\n"
                            "Attached modes reserve space above or below the game image. Separate Window can be "
                            "placed on another monitor. The firmware-backed display needs namco_cyberlead_led.zip "
                            "(or loose cl1-leda.ic5) in the BIOS folder.")
                           .arg(led_behavior));

    QCheckBox* hardware_check = new QCheckBox(group);
    hardware_check->setChecked(
      getBoolValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDHardwareEnabled", false).value_or(false));
    connect(hardware_check, &QCheckBox::toggled, this, [this](bool checked) {
      setBoolSettingValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDHardwareEnabled", checked);
    });
    const QString hardware_label = tr("Enable LED Hardware Emulation:");
    form->addRow(hardware_label, hardware_check);
    if (cabinet_support == NamcoCyberLead::CabinetSupport::Compatible)
    {
      registerWidgetHelp(hardware_check, hardware_label, tr("Disabled"),
                         tr("Connects the game to a Namco Cyber Lead cabinet's JVS I/O board and runs its LED firmware "
                            "board. When disabled the game keeps its original I/O. On System 12 the cabinet's JVS "
                            "controls replace the motherboard inputs; on System 10 the game decides whether it reads "
                            "the cabinet's JVS controls or its own board inputs. ArcadeDuck drives both from the same "
                            "controller bindings. Restart the game after changing this setting."));
    }
    else
    {
      registerWidgetHelp(hardware_check, hardware_label, tr("Disabled"),
                         tr("Runs the Cyber Lead LED firmware board. Restart the game after changing this setting. "
                            "Cabinet JVS controls remain available when it is disabled."));
    }

    QComboBox* mode_combo = new QComboBox(group);
    mode_combo->addItem(tr("Off"), 0);
    mode_combo->addItem(tr("Above Game"), 1);
    mode_combo->addItem(tr("Below Game"), 2);
    mode_combo->addItem(tr("Separate Window"), 3);

    int mode_value = 0;
    if (containsSettingValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDMode"))
    {
      mode_value = getIntValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDMode", 0).value_or(0);
    }
    else if (containsSettingValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDPosition"))
    {
      const int legacy_position =
        getIntValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDPosition", 1).value_or(1);
      mode_value = (legacy_position == 0) ? 0 : 1;
    }
    mode_combo->setCurrentIndex(std::clamp(mode_value, 0, 3));

    const QString mode_label = tr("LED Display Mode:");
    form->addRow(mode_label, mode_combo);
    registerWidgetHelp(mode_combo, mode_label, tr("Off"),
                       tr("Places the Cyber Lead LED panel above or below the game without covering it, or renders "
                          "the panel in a separate window."));

    QComboBox* size_combo = new QComboBox(group);
    size_combo->addItem(tr("Small"), 1);
    size_combo->addItem(tr("Medium"), 2);
    size_combo->addItem(tr("Large"), 3);
    size_combo->setCurrentIndex(
      std::clamp(getIntValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDSize", 2).value_or(2), 1, 3) - 1);
    connect(size_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, size_combo](int index) {
      setIntSettingValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDSize", size_combo->itemData(index).toInt());
    });
    const QString size_label = tr("LED Display Size:");
    form->addRow(size_label, size_combo);
    registerWidgetHelp(size_combo, size_label, tr("Medium"),
                       tr("Controls the attached panel height and the initial size of the separate LED window."));

    QComboBox* color_combo = new QComboBox(group);
    color_combo->addItem(tr("Amber"), 0);
    color_combo->addItem(tr("Red"), 1);
    color_combo->addItem(tr("Orange"), 2);
    color_combo->addItem(tr("Yellow"), 3);
    color_combo->addItem(tr("Green"), 4);
    color_combo->addItem(tr("Cyan"), 5);
    color_combo->addItem(tr("Blue"), 6);
    color_combo->addItem(tr("Violet"), 7);
    color_combo->addItem(tr("White"), 8);
    color_combo->setCurrentIndex(
      std::clamp(getIntValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDColor", 0).value_or(0), 0, 8));
    connect(color_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, color_combo](int index) {
      setIntSettingValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDColor", color_combo->itemData(index).toInt());
    });
    const QString color_label = tr("LED Color:");
    form->addRow(color_label, color_combo);
    registerWidgetHelp(color_combo, color_label, tr("Amber"),
                       tr("Selects the presentation tint for the four intensity levels produced by the LED firmware."));

    InputBindingWidget* mode_a_binding =
      new InputBindingWidget(group, getSettingsInterface(), InputBindingInfo::Type::Button, "ArcadeMachine",
                             "NamcoSystem12CyberLeadLEDModeA");
    const QString mode_a_label = tr("LED Mode A:");
    form->addRow(mode_a_label, mode_a_binding);
    registerWidgetHelp(mode_a_binding, mode_a_label, tr("Not Bound"),
                       tr("Binds the Cyber Lead SW1 (A) push button. Hold Mode A and Mode B together to enter the LED "
                          "firmware menu."));

    InputBindingWidget* mode_b_binding =
      new InputBindingWidget(group, getSettingsInterface(), InputBindingInfo::Type::Button, "ArcadeMachine",
                             "NamcoSystem12CyberLeadLEDModeB");
    const QString mode_b_label = tr("LED Mode B:");
    form->addRow(mode_b_label, mode_b_binding);
    registerWidgetHelp(mode_b_binding, mode_b_label, tr("Not Bound"),
                       tr("Binds the Cyber Lead SW2 (B) push button. Hold Mode A and Mode B together to enter the LED "
                          "firmware menu."));

    QComboBox* monitor_combo = new QComboBox(group);
    monitor_combo->addItem(tr("Default / Current Monitor"), QString());
    const QList<QScreen*> screens = QGuiApplication::screens();
    for (qsizetype i = 0; i < screens.size(); i++)
    {
      const QScreen* const screen = screens.at(i);
      monitor_combo->addItem(tr("Monitor %1 - %2").arg(static_cast<int>(i + 1)).arg(screen->name()), screen->name());
    }

    const QString monitor_name = QString::fromStdString(
      getStringValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDMonitor", "").value_or(""));
    const int monitor_index = monitor_combo->findData(monitor_name);
    monitor_combo->setCurrentIndex((monitor_index >= 0) ? monitor_index : 0);

    connect(monitor_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, monitor_combo](int index) {
              const QByteArray value = monitor_combo->itemData(index).toString().toUtf8();
              setStringSettingValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDMonitor", value.constData());
            });
    const QString monitor_label = tr("LED Display Monitor:");
    form->addRow(monitor_label, monitor_combo);
    registerWidgetHelp(monitor_combo, monitor_label, tr("Default / Current Monitor"),
                       tr("Selects the monitor used by Separate Window mode. The saved screen name is used instead of "
                          "a numeric monitor index so display reordering does not change the target."));

    QCheckBox* fullscreen_check = new QCheckBox(tr("Borderless Fullscreen"), group);
    fullscreen_check->setChecked(
      getBoolValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDBorderlessFullscreen", false).value_or(false));
    connect(fullscreen_check, &QCheckBox::toggled, this, [this](bool checked) {
      setBoolSettingValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDBorderlessFullscreen", checked);
    });
    const QString fullscreen_label = tr("Separate Window:");
    form->addRow(fullscreen_label, fullscreen_check);
    registerWidgetHelp(fullscreen_check, fullscreen_label, tr("Unchecked"),
                       tr("Makes the separate Cyber Lead LED window frameless and fills the selected monitor."));

    const auto update_separate_window_options = [hardware_check, mode_combo, size_combo, color_combo,
                                                 mode_a_binding, mode_b_binding, monitor_combo, fullscreen_check]() {
      const bool hardware_enabled = hardware_check->isChecked();
      mode_combo->setEnabled(hardware_enabled);
      size_combo->setEnabled(hardware_enabled);
      color_combo->setEnabled(hardware_enabled);
      mode_a_binding->setEnabled(hardware_enabled);
      mode_b_binding->setEnabled(hardware_enabled);
      const bool separate_window = hardware_enabled && mode_combo->currentData().toInt() == 3;
      monitor_combo->setEnabled(separate_window);
      fullscreen_check->setEnabled(separate_window);
    };
    connect(hardware_check, &QCheckBox::toggled, this, update_separate_window_options);
    connect(mode_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, mode_combo, update_separate_window_options](int index) {
              setIntSettingValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDMode",
                                 mode_combo->itemData(index).toInt());
              update_separate_window_options();
            });
    update_separate_window_options();
  }
  else
  {
    description->setText(tr("No physical DIP switch settings are available for this game."));
  }

  layout->addWidget(group);
  layout->addStretch(1);
  return page;
}

QWidget* SettingsWindow::createArcadeControlsPage()
{
  QWidget* page = new QWidget(m_ui.settingsContainer);
  QVBoxLayout* layout = new QVBoxLayout(page);

  const Arcade::ArcadeGameControlProfile* const profile = Arcade::GetArcadeGameControlProfile(m_game_serial);
  const bool use_game_settings = m_sif->GetBoolValue("ArcadeProfiles", "UseGameSettingsForArcadeInput", false);
  const std::string legacy_profile_name = m_sif->GetStringValue("ArcadeProfiles", "InputProfileName", "");

  bool has_controller_settings = false;
  for (u32 port = 0; port < Arcade::NUM_ARCADE_CONTROLLER_PORTS; port++)
  {
    const std::string section = std::string("ArcadeControllerPort") + std::to_string(port + 1);
    if (m_sif->ContainsValue(section.c_str(), "Type") || m_sif->ContainsValue(section.c_str(), "Layout"))
    {
      has_controller_settings = true;
      break;
    }
  }

  if (!use_game_settings || !has_controller_settings)
  {
    bool copied_legacy_profile = false;
    if (!use_game_settings && !legacy_profile_name.empty())
    {
      INISettingsInterface profile_settings(System::GetInputProfilePath(legacy_profile_name));
      if (FileSystem::FileExists(profile_settings.GetFileName().c_str()) && profile_settings.Load())
      {
        ArcadeInput::CopyControllerConfiguration(m_sif.get(), profile_settings, profile);
        copied_legacy_profile = true;
      }
    }

    if (!copied_legacy_profile)
    {
      const auto lock = Host::GetSettingsLock();
      ArcadeInput::CopyControllerConfiguration(
        m_sif.get(), *Host::Internal::GetBaseSettingsLayer(), profile);
    }
  }
  else if (profile)
  {
    for (u32 port = 0; port < Arcade::NUM_ARCADE_CONTROLLER_PORTS; port++)
    {
      const Arcade::ArcadePortProfile& port_profile = profile->ports[port];
      const Arcade::ArcadeControllerTypeInfo* const type_info =
        Arcade::GetArcadeControllerTypeInfo(port_profile.controller_type);
      const std::string section = std::string("ArcadeControllerPort") + std::to_string(port + 1);
      m_sif->SetStringValue(section.c_str(), "Type", type_info ? type_info->name.data() : "none");
      m_sif->SetStringValue(section.c_str(), "Layout", port_profile.game_layout_key.data());
    }
  }

  m_sif->DeleteValue("ArcadeProfiles", "InputProfileName");
  m_sif->SetBoolValue("ArcadeProfiles", "UseGameSettingsForArcadeInput", true);
  m_sif->SetBoolValue("ArcadeProfiles", "GameSettingsInitialized", true);
  saveAndReloadGameSettings();

  m_arcade_game_controls = new ControllerSettingsWindow(m_sif.get(), page, true, profile);
  layout->addWidget(m_arcade_game_controls);
  return page;
}

void SettingsWindow::reloadPages()
{
  m_arcade_game_controls = nullptr;
  m_arcade_controls_category_index = -1;
  if (m_ui.clearControlMapping)
    m_ui.clearControlMapping->hide();

  const int min_count = isPerGameSettings() ? 1 : 0;
  while (m_ui.settingsContainer->count() > min_count)
  {
    const int row = m_ui.settingsContainer->count() - 1;

    delete m_ui.settingsCategory->takeItem(row);

    QWidget* widget = m_ui.settingsContainer->widget(row);
    m_ui.settingsContainer->removeWidget(widget);
    delete widget;
  }

  addPages();
  scheduleResizeToContents();
}

void SettingsWindow::connectUi()
{
  if (isPerGameSettings())
  {
    m_ui.footerLayout->removeWidget(m_ui.restoreDefaults);
    m_ui.restoreDefaults->deleteLater();
    m_ui.restoreDefaults = nullptr;
  }
  else
  {
    m_ui.footerLayout->removeWidget(m_ui.copyGlobalSettings);
    m_ui.copyGlobalSettings->deleteLater();
    m_ui.copyGlobalSettings = nullptr;
    m_ui.footerLayout->removeWidget(m_ui.clearGameSettings);
    m_ui.clearGameSettings->deleteLater();
    m_ui.clearGameSettings = nullptr;
  }

  m_ui.settingsCategory->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Minimum);
  m_ui.settingsCategory->setCurrentRow(0);
  m_ui.settingsContainer->setCurrentIndex(0);
  m_ui.helpText->setText(m_category_help_text[0]);
  connect(m_ui.settingsCategory, &QListWidget::currentRowChanged, this, &SettingsWindow::onCategoryCurrentRowChanged);
  connect(m_ui.close, &QPushButton::clicked, this, &SettingsWindow::close);
  if (m_ui.restoreDefaults)
    connect(m_ui.restoreDefaults, &QPushButton::clicked, this, &SettingsWindow::onRestoreDefaultsClicked);
  if (m_ui.copyGlobalSettings)
    connect(m_ui.copyGlobalSettings, &QPushButton::clicked, this, &SettingsWindow::onCopyGlobalSettingsClicked);
  if (m_ui.clearGameSettings)
    connect(m_ui.clearGameSettings, &QPushButton::clicked, this, &SettingsWindow::onClearSettingsClicked);
  if (m_ui.clearControlMapping)
  {
    m_ui.clearControlMapping->hide();
    connect(m_ui.clearControlMapping, &QPushButton::clicked, this, &SettingsWindow::onClearControlMappingClicked);
  }
}

void SettingsWindow::addWidget(QWidget* widget, QString title, QString icon, QString help_text)
{
  const int index = m_ui.settingsCategory->count();

  QListWidgetItem* item = new QListWidgetItem(m_ui.settingsCategory);
  item->setText(title);
  if (!icon.isEmpty())
    item->setIcon(icon.startsWith(QStringLiteral(":/")) ? QIcon(icon) : QIcon::fromTheme(icon));

  QScrollArea* scroll_area = new QScrollArea(m_ui.settingsContainer);
  scroll_area->setFrameShape(QFrame::NoFrame);
  scroll_area->setWidgetResizable(true);
  scroll_area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scroll_area->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  scroll_area->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
  scroll_area->setWidget(widget);
  m_ui.settingsContainer->addWidget(scroll_area);

  m_category_help_text[index] = std::move(help_text);
}

void SettingsWindow::setCategory(const char* category)
{
  // the titles in the category list will be translated.
  const QString translated_category(tr(category));

  for (int i = 0; i < m_ui.settingsCategory->count(); i++)
  {
    if (translated_category == m_ui.settingsCategory->item(i)->text())
    {
      // will also update the visible widget
      m_ui.settingsCategory->setCurrentRow(i);
      break;
    }
  }
}

int SettingsWindow::getCategoryRow() const
{
  return m_ui.settingsCategory->currentRow();
}

void SettingsWindow::setCategoryRow(int index)
{
  m_ui.settingsCategory->setCurrentRow(index);
}

void SettingsWindow::setControlsCategory(ControllerSettingsWindow::Category category)
{
  if (m_controller_settings)
    m_controller_settings->setCategory(category);
}

void SettingsWindow::scheduleResizeToContents()
{
  QTimer::singleShot(0, this, &SettingsWindow::resizeToContents);
}

void SettingsWindow::resizeToContents()
{
  if (!layout())
    return;

  layout()->activate();

  QSize page_hint;
  for (int i = 0; i < m_ui.settingsContainer->count(); i++)
  {
    QScrollArea* const scroll_area = qobject_cast<QScrollArea*>(m_ui.settingsContainer->widget(i));
    QWidget* const page = scroll_area ? scroll_area->widget() : m_ui.settingsContainer->widget(i);
    if (!page)
      continue;

    if (page->layout())
      page->layout()->activate();
    page_hint = page_hint.expandedTo(page->sizeHint()).expandedTo(page->minimumSizeHint());
  }

  const QMargins margins = m_ui.gridLayout->contentsMargins();
  const int spacing = m_ui.gridLayout->spacing();
  const int body_height = std::max(page_hint.height(), m_ui.settingsCategory->sizeHint().height());
  const int footer_height = m_ui.footerLayout->sizeHint().height();
  const int desired_height = margins.top() + body_height + m_ui.helpText->height() + footer_height +
                             (spacing * 2) + margins.bottom();
  const int desired_width = margins.left() + m_ui.settingsCategory->width() + page_hint.width() + spacing +
                            margins.right();

  QScreen* target_screen = QGuiApplication::screenAt(frameGeometry().center());
  if (!target_screen)
    target_screen = screen() ? screen() : QGuiApplication::primaryScreen();
  if (!target_screen)
  {
    resize(std::max(780, desired_width), desired_height);
    return;
  }

  const QRect available = target_screen->availableGeometry().adjusted(8, 8, -8, -8);
  const QRect current_frame = frameGeometry();
  const int frame_width = std::max(0, current_frame.width() - width());
  const int frame_height = std::max(0, current_frame.height() - height());
  const int maximum_width = std::max(1, std::min(920, available.width() - frame_width));
  const int minimum_width = std::min(780, maximum_width);
  const int maximum_height = std::max(1, available.height() - frame_height);
  resize(std::clamp(desired_width, minimum_width, maximum_width), std::min(desired_height, maximum_height));

  const QRect resized_frame = frameGeometry();
  QPoint target_position = pos();
  if (resized_frame.left() < available.left())
    target_position.rx() += available.left() - resized_frame.left();
  else if (resized_frame.right() > available.right())
    target_position.rx() -= resized_frame.right() - available.right();
  if (resized_frame.top() < available.top())
    target_position.ry() += available.top() - resized_frame.top();
  else if (resized_frame.bottom() > available.bottom())
    target_position.ry() -= resized_frame.bottom() - available.bottom();
  if (target_position != pos())
    move(target_position);
}

void SettingsWindow::onCategoryCurrentRowChanged(int row)
{
  DebugAssert(row < static_cast<int>(MAX_SETTINGS_WIDGETS));
  m_ui.settingsContainer->setCurrentIndex(row);
  m_ui.helpText->setText(m_category_help_text[row]);
  if (m_ui.clearControlMapping)
    m_ui.clearControlMapping->setVisible(m_arcade_game_controls && row == m_arcade_controls_category_index);
  scheduleResizeToContents();
}

void SettingsWindow::onRestoreDefaultsClicked()
{
  if (QMessageBox::question(this, tr("Confirm Restore Defaults"),
                            tr("Are you sure you want to restore the default settings? Any preferences will be lost."),
                            QMessageBox::Yes, QMessageBox::No) != QMessageBox::Yes)
  {
    return;
  }

  g_emu_thread->setDefaultSettings(true, false);
}

void SettingsWindow::onCopyGlobalSettingsClicked()
{
  if (!isPerGameSettings())
    return;

  if (QMessageBox::question(
        this, tr("ArcadeDuck Settings"),
        tr("The configuration for this game will be replaced by the current global settings.\n\nAny current setting "
           "values will be overwritten.\n\nDo you want to continue?"),
        QMessageBox::Yes, QMessageBox::No) != QMessageBox::Yes)
  {
    return;
  }

  {
    auto lock = Host::GetSettingsLock();
    Settings temp;
    temp.Load(*Host::Internal::GetBaseSettingsLayer(), *Host::Internal::GetBaseSettingsLayer());
    temp.Save(*m_sif.get(), true);
  }
  saveAndReloadGameSettings();

  reloadPages();

  QMessageBox::information(this, tr("ArcadeDuck Settings"), tr("Per-game configuration copied from global settings."));
}

void SettingsWindow::onClearSettingsClicked()
{
  if (!isPerGameSettings())
    return;

  if (QMessageBox::question(this, tr("ArcadeDuck Settings"),
                            tr("The configuration for this game will be cleared.\n\nAny current setting values will be "
                               "lost.\n\nDo you want to continue?"),
                            QMessageBox::Yes, QMessageBox::No) != QMessageBox::Yes)
  {
    return;
  }

  Settings::Clear(*m_sif.get());
  saveAndReloadGameSettings();

  reloadPages();

  QMessageBox::information(this, tr("ArcadeDuck Settings"), tr("Per-game configuration cleared."));
}

void SettingsWindow::onClearControlMappingClicked()
{
  if (m_arcade_game_controls)
    m_arcade_game_controls->clearCurrentArcadeMapping();
}

void SettingsWindow::registerWidgetHelp(QObject* object, QString title, QString recommended_value, QString text)
{
  // construct rich text with formatted description
  QString full_text;
  full_text += "<table width='100%' cellpadding='0' cellspacing='0'><tr><td><strong>";
  full_text += title;
  full_text += "</strong></td><td align='right'><strong>";
  full_text += tr("Recommended Value");
  full_text += ": </strong>";
  full_text += recommended_value;
  full_text += "</td></table><hr>";
  full_text += text;

  m_widget_help_text_map[object] = std::move(full_text);
  object->installEventFilter(this);
}

bool SettingsWindow::eventFilter(QObject* object, QEvent* event)
{
  if (event->type() == QEvent::Enter)
  {
    auto iter = m_widget_help_text_map.constFind(object);
    if (iter != m_widget_help_text_map.end())
    {
      m_current_help_widget = object;
      m_ui.helpText->setText(iter.value());
    }
  }
  else if (event->type() == QEvent::Leave)
  {
    if (m_current_help_widget)
    {
      m_current_help_widget = nullptr;
      m_ui.helpText->setText(m_category_help_text[m_ui.settingsCategory->currentRow()]);
    }
  }
  else if (event->type() == QEvent::Wheel)
  {
    if (handleWheelEvent(static_cast<QWheelEvent*>(event)))
      return true;
  }

  return QWidget::eventFilter(object, event);
}

bool SettingsWindow::handleWheelEvent(QWheelEvent* event)
{
  if (!(event->modifiers() & Qt::ShiftModifier))
    return false;

  const int amount = event->hasPixelDelta() ? event->pixelDelta().y() : (event->angleDelta().y() / 20);

  QScrollBar* sb = m_ui.helpText->verticalScrollBar();
  if (!sb)
    return false;

  sb->setSliderPosition(std::max(sb->sliderPosition() - amount, 0));
  return true;
}

void SettingsWindow::wheelEvent(QWheelEvent* event)
{
  if (handleWheelEvent(event))
    return;

  QWidget::wheelEvent(event);
}

bool SettingsWindow::getEffectiveBoolValue(const char* section, const char* key, bool default_value) const
{
  bool value;
  if (m_sif && m_sif->GetBoolValue(section, key, &value))
    return value;
  else
    return Host::GetBaseBoolSettingValue(section, key, default_value);
}

int SettingsWindow::getEffectiveIntValue(const char* section, const char* key, int default_value) const
{
  int value;
  if (m_sif && m_sif->GetIntValue(section, key, &value))
    return value;
  else
    return Host::GetBaseIntSettingValue(section, key, default_value);
}

float SettingsWindow::getEffectiveFloatValue(const char* section, const char* key, float default_value) const
{
  float value;
  if (m_sif && m_sif->GetFloatValue(section, key, &value))
    return value;
  else
    return Host::GetBaseFloatSettingValue(section, key, default_value);
}

std::string SettingsWindow::getEffectiveStringValue(const char* section, const char* key,
                                                    const char* default_value) const
{
  std::string value;
  if (!m_sif || !m_sif->GetStringValue(section, key, &value))
    value = Host::GetBaseStringSettingValue(section, key, default_value);
  return value;
}

Qt::CheckState SettingsWindow::getCheckState(const char* section, const char* key, bool default_value)
{
  bool value;
  if (m_sif)
  {
    if (!m_sif->GetBoolValue(section, key, &value))
      return Qt::PartiallyChecked;
  }
  else
  {
    value = Host::GetBaseBoolSettingValue(section, key, default_value);
  }

  return value ? Qt::Checked : Qt::Unchecked;
}

std::optional<bool> SettingsWindow::getBoolValue(const char* section, const char* key,
                                                 std::optional<bool> default_value) const
{
  std::optional<bool> value;
  if (m_sif)
  {
    bool bvalue;
    if (m_sif->GetBoolValue(section, key, &bvalue))
      value = bvalue;
    else
      value = default_value;
  }
  else
  {
    value = Host::GetBaseBoolSettingValue(section, key, default_value.value_or(false));
  }

  return value;
}

std::optional<int> SettingsWindow::getIntValue(const char* section, const char* key,
                                               std::optional<int> default_value) const
{
  std::optional<int> value;
  if (m_sif)
  {
    int ivalue;
    if (m_sif->GetIntValue(section, key, &ivalue))
      value = ivalue;
    else
      value = default_value;
  }
  else
  {
    value = Host::GetBaseIntSettingValue(section, key, default_value.value_or(0));
  }

  return value;
}

std::optional<float> SettingsWindow::getFloatValue(const char* section, const char* key,
                                                   std::optional<float> default_value) const
{
  std::optional<float> value;
  if (m_sif)
  {
    float fvalue;
    if (m_sif->GetFloatValue(section, key, &fvalue))
      value = fvalue;
    else
      value = default_value;
  }
  else
  {
    value = Host::GetBaseFloatSettingValue(section, key, default_value.value_or(0.0f));
  }

  return value;
}

std::optional<std::string> SettingsWindow::getStringValue(const char* section, const char* key,
                                                          std::optional<const char*> default_value) const
{
  std::optional<std::string> value;
  if (m_sif)
  {
    std::string svalue;
    if (m_sif->GetStringValue(section, key, &svalue))
      value = std::move(svalue);
    else if (default_value.has_value())
      value = default_value.value();
  }
  else
  {
    value = Host::GetBaseStringSettingValue(section, key, default_value.value_or(""));
  }

  return value;
}

void SettingsWindow::setBoolSettingValue(const char* section, const char* key, std::optional<bool> value)
{
  if (m_sif)
  {
    value.has_value() ? m_sif->SetBoolValue(section, key, value.value()) : m_sif->DeleteValue(section, key);
    saveAndReloadGameSettings();
  }
  else
  {
    value.has_value() ? Host::SetBaseBoolSettingValue(section, key, value.value()) :
                        Host::DeleteBaseSettingValue(section, key);
    Host::CommitBaseSettingChanges();
    g_emu_thread->applySettings();
  }
}

void SettingsWindow::setIntSettingValue(const char* section, const char* key, std::optional<int> value)
{
  if (m_sif)
  {
    value.has_value() ? m_sif->SetIntValue(section, key, value.value()) : m_sif->DeleteValue(section, key);
    saveAndReloadGameSettings();
  }
  else
  {
    value.has_value() ? Host::SetBaseIntSettingValue(section, key, value.value()) :
                        Host::DeleteBaseSettingValue(section, key);
    Host::CommitBaseSettingChanges();
    g_emu_thread->applySettings();
  }
}

void SettingsWindow::setFloatSettingValue(const char* section, const char* key, std::optional<float> value)
{
  if (m_sif)
  {
    value.has_value() ? m_sif->SetFloatValue(section, key, value.value()) : m_sif->DeleteValue(section, key);
    saveAndReloadGameSettings();
  }
  else
  {
    value.has_value() ? Host::SetBaseFloatSettingValue(section, key, value.value()) :
                        Host::DeleteBaseSettingValue(section, key);
    Host::CommitBaseSettingChanges();
    g_emu_thread->applySettings();
  }
}

void SettingsWindow::setStringSettingValue(const char* section, const char* key, std::optional<const char*> value)
{
  if (m_sif)
  {
    value.has_value() ? m_sif->SetStringValue(section, key, value.value()) : m_sif->DeleteValue(section, key);
    saveAndReloadGameSettings();
  }
  else
  {
    value.has_value() ? Host::SetBaseStringSettingValue(section, key, value.value()) :
                        Host::DeleteBaseSettingValue(section, key);
    Host::CommitBaseSettingChanges();
    g_emu_thread->applySettings();
  }
}

bool SettingsWindow::containsSettingValue(const char* section, const char* key) const
{
  if (m_sif)
    return m_sif->ContainsValue(section, key);
  else
    return Host::ContainsBaseSettingValue(section, key);
}

void SettingsWindow::removeSettingValue(const char* section, const char* key)
{
  if (m_sif)
  {
    m_sif->DeleteValue(section, key);
    saveAndReloadGameSettings();
  }
  else
  {
    Host::DeleteBaseSettingValue(section, key);
    Host::CommitBaseSettingChanges();
    g_emu_thread->applySettings();
  }
}

void SettingsWindow::saveAndReloadGameSettings()
{
  DebugAssert(m_sif);
  QtHost::SaveGameSettings(m_sif.get(), true);
  g_emu_thread->reloadGameSettings(false);
}

bool SettingsWindow::hasGameTrait(GameDatabase::Trait trait)
{
  return (m_database_entry && m_database_entry->HasTrait(trait) &&
          m_sif->GetBoolValue("Main", "ApplyCompatibilitySettings", true));
}

void SettingsWindow::openGamePropertiesDialog(const std::string& path, const std::string& serial)
{
  const Arcade::Database::GameDefinition* arcade_game = Arcade::Database::GetGame(serial);
  if (!arcade_game)
    arcade_game = Arcade::Database::IdentifyArchive(path);

  const std::string real_serial = arcade_game ? arcade_game->id : serial;
  const std::string ini_filename = System::GetGameSettingsPath(real_serial);

  // Reuse an existing dialog for the same per-set settings file.
  for (SettingsWindow* dialog : s_open_game_properties_dialogs)
  {
    if (dialog->isPerGameSettings() &&
        static_cast<INISettingsInterface*>(dialog->getSettingsInterface())->GetFileName() == ini_filename)
    {
      dialog->show();
      dialog->raise();
      dialog->activateWindow();
      dialog->setFocus();
      return;
    }
  }

  Error error;
  std::unique_ptr<INISettingsInterface> sif = System::LoadGameSettings(real_serial, &error);
  if (!sif)
  {
    Host::ReportErrorAsync(tr("Game Settings Error").toStdString(), error.GetDescription());
    return;
  }

  SettingsWindow* dialog = new SettingsWindow(path, real_serial, nullptr, std::move(sif));
  dialog->show();
}

void SettingsWindow::closeGamePropertiesDialogs()
{
  for (SettingsWindow* dialog : s_open_game_properties_dialogs)
  {
    dialog->close();
    dialog->deleteLater();
  }
}

bool SettingsWindow::setGameSettingsBoolForSerial(const std::string& serial, const char* section, const char* key,
                                                  bool value)
{
  std::string ini_filename = System::GetGameSettingsPath(serial);
  if (ini_filename.empty())
    return false;

  INISettingsInterface sif(std::move(ini_filename));
  if (FileSystem::FileExists(sif.GetFileName().c_str()))
    sif.Load();

  sif.SetBoolValue(section, key, value);
  return sif.Save();
}
