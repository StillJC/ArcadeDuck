// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <QtWidgets/QWidget>

#include <array>
#include <optional>
#include <string>

class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;
class SettingsWindow;

// Memory card files for the two ports of a System 573 game's memory card reader, and insertion and ejection while
// the game runs.
class MemoryCardSettingsWidget final : public QWidget
{
  Q_OBJECT

public:
  MemoryCardSettingsWidget(SettingsWindow* dialog, std::string serial, QWidget* parent);

private:
  struct Slot
  {
    QLineEdit* path;
    QPushButton* insert_eject;
    QPushButton* replace_file;
    QLabel* status;
  };

  void setCardPath(int slot, const QString& path);
  void browse(int slot);
  void createBlank(int slot);
  void toggleInserted(int slot);
  void replaceFile(int slot);
  void refreshStatus();

  SettingsWindow* m_dialog;
  std::string m_serial;
  std::array<Slot, 2> m_slots{};
  // The file inserted in each port while this game runs.
  std::array<std::optional<std::string>, 2> m_inserted;
  QTimer* m_status_timer;
};
