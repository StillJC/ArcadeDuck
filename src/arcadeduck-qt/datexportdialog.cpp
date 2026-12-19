// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "datexportdialog.h"
#include "qthost.h"
#include "qtutils.h"

#include "core/arcade/arcade_database.h"
#include "core/host.h"
#include "core/settings.h"

#include "common/error.h"
#include "common/file_system.h"
#include "common/path.h"
#include "common/string_util.h"

#include <QtCore/QDir>
#include <QtCore/QUrl>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>

#include <algorithm>

static constexpr const char* SETTINGS_SECTION = "DATExport";

DATExportDialog::DATExportDialog(QWidget* parent) : QDialog(parent)
{
  m_ui.setupUi(this);
  setWindowIcon(QtHost::GetAppIcon());

  m_generate_button = m_ui.buttonBox->addButton(tr("&Generate"), QDialogButtonBox::AcceptRole);
  m_generate_button->setDefault(true);

  // A separate folder keeps ROM managers away from the user's ROM collection.
  const std::string directory = Host::GetBaseStringSettingValue(
    SETTINGS_SECTION, "Directory", Path::Combine(EmuFolders::DataRoot, "dats").c_str());
  m_ui.directory->setText(QString::fromStdString(directory));

  populateSystems();

  connect(m_ui.systems, &QListWidget::itemChanged, this, &DATExportDialog::onOptionsChanged);
  connect(m_ui.selectAll, &QPushButton::clicked, this, &DATExportDialog::onSelectAllClicked);
  connect(m_ui.clearAll, &QPushButton::clicked, this, &DATExportDialog::onClearAllClicked);
  connect(m_ui.browse, &QPushButton::clicked, this, &DATExportDialog::onBrowseClicked);
  for (QRadioButton* button : {m_ui.allGames, m_ui.workingGames, m_ui.chdAll, m_ui.chdNoRhythm, m_ui.chdNone,
                               m_ui.nonMerged, m_ui.fullNonMerged, m_ui.split, m_ui.merged, m_ui.outputCombined,
                               m_ui.outputPerSystem, m_ui.outputBoth})
  {
    connect(button, &QRadioButton::toggled, this, &DATExportDialog::onOptionsChanged);
  }
  connect(m_ui.optionalFirmware, &QCheckBox::toggled, this, &DATExportDialog::onOptionsChanged);
  connect(m_ui.directory, &QLineEdit::textChanged, this, &DATExportDialog::onOptionsChanged);
  connect(m_ui.filename, &QLineEdit::textChanged, this, &DATExportDialog::onOptionsChanged);
  connect(m_generate_button, &QPushButton::clicked, this, &DATExportDialog::onGenerateClicked);
  connect(m_ui.buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

  onOptionsChanged();
}

DATExportDialog::~DATExportDialog() = default;

void DATExportDialog::populateSystems()
{
  if (!Arcade::Database::EnsureLoaded())
    return;

  const auto systems = Arcade::Database::GetSystems();
  const auto games = Arcade::Database::GetGames();
  m_updating = true;
  for (const Arcade::Database::SystemDefinition& system : systems)
  {
    const auto count = std::count_if(games.begin(), games.end(), [&system](const Arcade::Database::GameDefinition& game) {
      return game.system_id == system.id;
    });
    if (count == 0)
      continue;

    // Two systems can share a display name, so show the board family as well.
    const bool shared_name = std::count_if(systems.begin(), systems.end(), [&system](const auto& other) {
                               return other.name == system.name;
                             }) > 1;
    const QString name = shared_name ? QStringLiteral("%1 [%2]").arg(QString::fromStdString(system.name))
                                         .arg(QString::fromStdString(system.id)) :
                                       QString::fromStdString(system.name);

    QListWidgetItem* const item =
      new QListWidgetItem(tr("%1 (%n game(s))", nullptr, static_cast<int>(count)).arg(name), m_ui.systems);
    item->setData(Qt::UserRole, QString::fromStdString(system.id));
    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
    item->setCheckState(Qt::Checked);
  }
  m_updating = false;
}

void DATExportDialog::setAllSystemsChecked(bool checked)
{
  m_updating = true;
  for (int i = 0; i < m_ui.systems->count(); i++)
    m_ui.systems->item(i)->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
  m_updating = false;
  onOptionsChanged();
}

void DATExportDialog::onSelectAllClicked()
{
  setAllSystemsChecked(true);
}

void DATExportDialog::onClearAllClicked()
{
  setAllSystemsChecked(false);
}

void DATExportDialog::onBrowseClicked()
{
  const QString directory = QDir::toNativeSeparators(
    QFileDialog::getExistingDirectory(this, tr("Select DAT Output Folder"), m_ui.directory->text()));
  if (!directory.isEmpty())
    m_ui.directory->setText(directory);
}

Arcade::DATExport::Options DATExportDialog::getOptions() const
{
  Arcade::DATExport::Options options;
  for (int i = 0; i < m_ui.systems->count(); i++)
  {
    const QListWidgetItem* const item = m_ui.systems->item(i);
    if (item->checkState() == Qt::Checked)
      options.systems.push_back(item->data(Qt::UserRole).toString().toStdString());
  }

  options.games =
    m_ui.workingGames->isChecked() ? Arcade::DATExport::GameFilter::WorkingOnly : Arcade::DATExport::GameFilter::All;
  if (m_ui.chdNoRhythm->isChecked())
    options.chd = Arcade::DATExport::CHDFilter::ExcludeRhythm;
  else if (m_ui.chdNone->isChecked())
    options.chd = Arcade::DATExport::CHDFilter::ExcludeAll;
  if (m_ui.split->isChecked())
    options.layout = Arcade::DATExport::Layout::Split;
  else if (m_ui.merged->isChecked())
    options.layout = Arcade::DATExport::Layout::Merged;
  else if (m_ui.fullNonMerged->isChecked())
    options.layout = Arcade::DATExport::Layout::FullNonMerged;
  options.optional_firmware = m_ui.optionalFirmware->isChecked();
  return options;
}

bool DATExportDialog::isCombinedSelected() const
{
  return m_ui.outputCombined->isChecked() || m_ui.outputBoth->isChecked();
}

bool DATExportDialog::isPerSystemSelected() const
{
  return m_ui.outputPerSystem->isChecked() || m_ui.outputBoth->isChecked();
}

void DATExportDialog::onOptionsChanged()
{
  if (m_updating)
    return;

  updateFilename();
  updatePreview();
}

void DATExportDialog::updateFilename()
{
  const bool combined = isCombinedSelected();
  m_ui.filename->setEnabled(combined);
  m_ui.filenameLabel->setEnabled(combined);

  // Follow the options until the user types a name of their own.
  const std::string filename = Arcade::DATExport::GetCombinedFilename(getOptions());
  if (filename == m_default_filename)
    return;

  const QString current = m_ui.filename->text();
  if (current.isEmpty() || current.toStdString() == m_default_filename)
  {
    m_updating = true;
    m_ui.filename->setText(QString::fromStdString(filename));
    m_updating = false;
  }
  m_default_filename = filename;
}

void DATExportDialog::updatePreview()
{
  const Arcade::DATExport::Options options = getOptions();
  const int total = m_ui.systems->count();
  m_ui.selectedCount->setText(tr("%1 of %2 selected").arg(options.systems.size()).arg(total));

  bool can_generate = !options.systems.empty() && !m_ui.directory->text().trimmed().isEmpty() &&
                      (!isCombinedSelected() || !m_ui.filename->text().trimmed().isEmpty());
  if (options.systems.empty())
  {
    m_ui.statistics->setText(tr("Select at least one system."));
    m_ui.statistics->setToolTip(QString());
    m_generate_button->setEnabled(false);
    return;
  }

  Arcade::DATExport::Result result;
  Error error;
  if (!Arcade::DATExport::Generate(options, &result, &error))
  {
    m_ui.statistics->setText(tr("The DAT could not be generated: %1").arg(QString::fromStdString(error.GetDescription())));
    m_generate_button->setEnabled(false);
    return;
  }

  const Arcade::DATExport::Statistics& stats = result.stats;
  QString text = tr("%n game(s): %1 parent(s), %2 clone(s).", nullptr, static_cast<int>(stats.games))
                   .arg(stats.parents)
                   .arg(stats.clones);
  text += QLatin1Char(' ');
  text += tr("%1 BIOS set(s), %2 device firmware set(s), %3 ROM(s), %4 CHD(s).")
            .arg(stats.bios_sets)
            .arg(stats.device_sets)
            .arg(stats.roms)
            .arg(stats.disks);
  if (stats.parent_dependencies > 0)
    text += QLatin1Char(' ') + tr("%n parent set(s) added for split or merged clones.", nullptr, static_cast<int>(stats.parent_dependencies));
  if (stats.standalone_clones > 0)
    text += QLatin1Char(' ') +
            tr("%n clone(s) written as standalone sets because their parent is filtered out.", nullptr,
               static_cast<int>(stats.standalone_clones));
  if (stats.games == 0)
  {
    text = tr("No games match the selected filters.");
    can_generate = false;
  }

  QString tooltip;
  if (!result.warnings.empty())
  {
    text += QLatin1Char(' ') + tr("%n database note(s); hover for details.", nullptr, static_cast<int>(result.warnings.size()));
    for (const std::string& warning : result.warnings)
    {
      if (!tooltip.isEmpty())
        tooltip += QLatin1Char('\n');
      tooltip += QString::fromStdString(warning);
    }
  }

  m_ui.statistics->setText(text);
  m_ui.statistics->setToolTip(tooltip);
  m_generate_button->setEnabled(can_generate);
}

void DATExportDialog::onGenerateClicked()
{
  const Arcade::DATExport::Options options = getOptions();
  if (options.systems.empty())
    return;

  const std::string directory = QDir::toNativeSeparators(m_ui.directory->text().trimmed()).toStdString();
  std::string filename;
  if (isCombinedSelected())
  {
    filename = m_ui.filename->text().trimmed().toStdString();
    if (filename.find_first_of("\\/:*?\"<>|") != std::string::npos)
    {
      QMessageBox::critical(this, tr("Generate DAT File"), tr("The file name must not contain a folder or any of \\ / : * ? \" < > |"));
      return;
    }
    if (!StringUtil::EndsWithNoCase(filename, ".dat"))
      filename += ".dat";
  }

  if (!Path::IsAbsolute(directory))
  {
    QMessageBox::critical(this, tr("Generate DAT File"), tr("Choose a full path for the output folder."));
    return;
  }

  Error error;
  std::vector<std::string> paths;
  if (!Arcade::DATExport::GetOutputPaths(options, directory, filename, isPerSystemSelected(), &paths, &error))
  {
    QMessageBox::critical(this, tr("Generate DAT File"), QString::fromStdString(error.GetDescription()));
    return;
  }

  QStringList existing;
  for (const std::string& path : paths)
  {
    if (FileSystem::FileExists(path.c_str()))
      existing.append(QString::fromStdString(path));
  }
  if (!existing.isEmpty())
  {
    constexpr qsizetype MAX_LISTED = 10;
    QString list = existing.mid(0, MAX_LISTED).join(QLatin1Char('\n'));
    if (existing.size() > MAX_LISTED)
      list += QLatin1Char('\n') + tr("...and %n more.", nullptr, static_cast<int>(existing.size() - MAX_LISTED));
    if (QMessageBox::question(this, tr("Overwrite DAT Files"),
                              tr("%n file(s) already exist and will be replaced:", nullptr, static_cast<int>(existing.size())) +
                                QStringLiteral("\n\n") + list,
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
    {
      return;
    }
  }

  std::vector<std::string> written;
  if (!Arcade::DATExport::WriteDATs(options, directory, filename, isPerSystemSelected(), &written, &error))
  {
    QMessageBox::critical(this, tr("Generate DAT File"),
                          tr("Failed to write the DAT files:\n%1").arg(QString::fromStdString(error.GetDescription())));
    return;
  }

  Host::SetBaseStringSettingValue(SETTINGS_SECTION, "Directory", directory.c_str());
  Host::CommitBaseSettingChanges();

  QMessageBox message(QMessageBox::Information, tr("Generate DAT File"),
                      tr("Wrote %n DAT file(s) to:\n%1", nullptr, static_cast<int>(written.size()))
                        .arg(QString::fromStdString(directory)),
                      QMessageBox::Ok, this);
  QPushButton* const open_folder = message.addButton(tr("Open Folder"), QMessageBox::ActionRole);
  message.exec();
  if (message.clickedButton() == open_folder)
    QtUtils::OpenURL(this, QUrl::fromLocalFile(QString::fromStdString(directory)));
}
