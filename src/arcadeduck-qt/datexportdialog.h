// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "ui_datexportdialog.h"

#include "core/arcade/arcade_dat_exporter.h"

#include <QtWidgets/QDialog>

class QPushButton;

class DATExportDialog final : public QDialog
{
  Q_OBJECT

public:
  explicit DATExportDialog(QWidget* parent = nullptr);
  ~DATExportDialog() override;

private Q_SLOTS:
  void onSelectAllClicked();
  void onClearAllClicked();
  void onBrowseClicked();
  void onGenerateClicked();
  void onOptionsChanged();

private:
  void populateSystems();
  void setAllSystemsChecked(bool checked);
  Arcade::DATExport::Options getOptions() const;
  bool isCombinedSelected() const;
  bool isPerSystemSelected() const;
  void updateFilename();
  void updatePreview();

  Ui::DATExportDialog m_ui;
  QPushButton* m_generate_button = nullptr;
  std::string m_default_filename;
  bool m_updating = false;
};
