// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "memorycardsettingswidget.h"
#include "qthost.h"
#include "settingswindow.h"

#include "core/arcade/systems/konami/system573/konami_system573.h"
#include "core/system.h"

#include "common/error.h"
#include "common/path.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

namespace {

constexpr std::array<const char*, 2> SETTING_KEYS = {"MemoryCard1", "MemoryCard2"};
constexpr qint64 MEMORY_CARD_SIZE = 128 * 1024;

QString CardFilter()
{
  return MemoryCardSettingsWidget::tr("PlayStation Memory Cards (*.mcd *.mcr)");
}

} // namespace

MemoryCardSettingsWidget::MemoryCardSettingsWidget(SettingsWindow* dialog, std::string serial, QWidget* parent)
  : QWidget(parent), m_dialog(dialog), m_serial(std::move(serial))
{
  QVBoxLayout* layout = new QVBoxLayout(this);
  for (int slot = 0; slot < 2; slot++)
  {
    QGroupBox* group = new QGroupBox(slot == 0 ? tr("Player 1 Memory Card") : tr("Player 2 Memory Card"), this);
    QFormLayout* form = new QFormLayout(group);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    Slot& s = m_slots[slot];
    s.path = new QLineEdit(group);
    s.path->setReadOnly(true);
    s.path->setPlaceholderText(tr("No card"));
    s.path->setText(
      QString::fromStdString(m_dialog->getEffectiveStringValue("ArcadeSystem573", SETTING_KEYS[slot], "")));
    form->addRow(tr("Card file:"), s.path);

    QHBoxLayout* buttons = new QHBoxLayout();
    QPushButton* browse_button = new QPushButton(tr("Browse..."), group);
    QPushButton* create_button = new QPushButton(tr("Create Blank Card..."), group);
    QPushButton* clear_button = new QPushButton(tr("Clear"), group);
    s.insert_eject = new QPushButton(tr("Insert"), group);
    s.replace_file = new QPushButton(tr("Replace File..."), group);
    s.replace_file->setVisible(false);
    buttons->addWidget(browse_button);
    buttons->addWidget(create_button);
    buttons->addWidget(clear_button);
    buttons->addStretch();
    buttons->addWidget(s.replace_file);
    buttons->addWidget(s.insert_eject);
    form->addRow(buttons);

    s.status = new QLabel(group);
    s.status->setWordWrap(true);
    s.status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("Status:"), s.status);
    layout->addWidget(group);

    connect(browse_button, &QPushButton::clicked, this, [this, slot]() { browse(slot); });
    connect(create_button, &QPushButton::clicked, this, [this, slot]() { createBlank(slot); });
    connect(clear_button, &QPushButton::clicked, this, [this, slot]() { setCardPath(slot, QString()); });
    connect(s.insert_eject, &QPushButton::clicked, this, [this, slot]() { toggleInserted(slot); });
    connect(s.replace_file, &QPushButton::clicked, this, [this, slot]() { replaceFile(slot); });
  }

  QLabel* note = new QLabel(
    tr(
      "Each player's card is a raw 128 KiB PlayStation memory card image (.mcd or .mcr). The selected card is inserted "
      "when the game starts. While the game runs, use Insert and Eject here or the Insert/Eject Memory Card hotkeys; "
      "selecting a different file does not change a card that is already inserted. Eject a card before removing or "
      "copying its file: ejecting saves what the game has written. The same card can be used by several games, but "
      "not in both ports at once."),
    this);
  note->setWordWrap(true);
  layout->addWidget(note);
  layout->addStretch();

  m_status_timer = new QTimer(this);
  connect(m_status_timer, &QTimer::timeout, this, &MemoryCardSettingsWidget::refreshStatus);
  m_status_timer->start(1000);
  refreshStatus();
}

void MemoryCardSettingsWidget::setCardPath(int slot, const QString& path)
{
  m_slots[slot].path->setText(path);

  // Clearing means no card for this game. Where the base settings name a card, an empty value keeps it from applying.
  if (path.isEmpty() && !Host::ContainsBaseSettingValue("ArcadeSystem573", SETTING_KEYS[slot]))
    m_dialog->removeSettingValue("ArcadeSystem573", SETTING_KEYS[slot]);
  else
    m_dialog->setStringSettingValue("ArcadeSystem573", SETTING_KEYS[slot], path.toUtf8().constData());
  refreshStatus();
}

void MemoryCardSettingsWidget::browse(int slot)
{
  const QString path =
    QDir::toNativeSeparators(QFileDialog::getOpenFileName(this, tr("Select Memory Card"), m_slots[slot].path->text(),
                                                          CardFilter() + QStringLiteral(";;") + tr("All Files (*)")));
  if (path.isEmpty())
    return;

  if (QFileInfo(path).size() != MEMORY_CARD_SIZE)
  {
    QMessageBox::critical(this, tr("Select Memory Card"),
                          tr("%1 is not a raw PlayStation memory card image: it must be exactly 131,072 bytes.")
                            .arg(QFileInfo(path).fileName()));
    return;
  }

  setCardPath(slot, path);
}

void MemoryCardSettingsWidget::createBlank(int slot)
{
  const QString path = QDir::toNativeSeparators(
    QFileDialog::getSaveFileName(this, tr("Create Blank Memory Card"), m_slots[slot].path->text(), CardFilter()));
  if (path.isEmpty())
    return;

  // The card is written on the CPU thread, which knows the running game's inserted cards and refuses their files.
  Host::RunOnCPUThread([widget = QPointer<MemoryCardSettingsWidget>(this), slot, path]() {
    Error error;
    const bool created = KonamiSystem573::CreateBlankMemoryCard(path.toStdString(), &error);
    QtHost::RunOnUIThread(
      [widget, slot, path, created, description = QString::fromStdString(error.GetDescription())]() {
        if (!widget)
          return;

        if (!created)
        {
          QMessageBox::critical(widget, tr("Create Blank Memory Card"),
                                tr("The memory card could not be created: %1").arg(description));
          return;
        }

        widget->setCardPath(slot, path);
      });
  });
}

void MemoryCardSettingsWidget::toggleInserted(int slot)
{
  // The button acts on the state it showed. If a hotkey inserted or ejected a card meanwhile, nothing is done and the
  // status refresh shows the new state.
  const std::string path = m_slots[slot].path->text().toStdString();
  const std::optional<std::string> shown = m_inserted[slot];
  m_slots[slot].insert_eject->setEnabled(false);
  Host::RunOnCPUThread([slot, path, shown, serial = m_serial]() {
    if (!System::IsValid() || System::GetGameSerial() != serial ||
        KonamiSystem573::GetInsertedMemoryCard(slot) != shown)
    {
      return;
    }

    if (shown.has_value())
      KonamiSystem573::EjectMemoryCard(slot);
    else
      KonamiSystem573::InsertMemoryCard(slot, path);
  });
  QTimer::singleShot(200, this, &MemoryCardSettingsWidget::refreshStatus);
}

void MemoryCardSettingsWidget::replaceFile(int slot)
{
  // The replacement acts on the inserted card's file, which need not be the one selected for the port.
  if (!m_inserted[slot].has_value())
    return;

  const std::string inserted = *m_inserted[slot];
  const QString file = QDir::toNativeSeparators(QString::fromStdString(inserted));
  if (QMessageBox::question(this, tr("Replace Memory Card File"),
                            tr("Another program changed %1 after the card was inserted. Replace the file with the "
                               "game's data?\n\nThe other program's version is kept beside it as a .external.mcd "
                               "file.")
                              .arg(file),
                            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
  {
    return;
  }

  Host::RunOnCPUThread([widget = QPointer<MemoryCardSettingsWidget>(this), slot, inserted, serial = m_serial]() {
    if (!System::IsValid() || System::GetGameSerial() != serial)
      return;

    // A card ejected or exchanged after the question was asked is not the file the user agreed to replace.
    Error error;
    if (KonamiSystem573::GetInsertedMemoryCard(slot) != inserted)
      Error::SetStringView(&error, tr("A different card is inserted now.").toStdString());
    else if (KonamiSystem573::ReplaceMemoryCardFile(slot, &error))
      return;

    QtHost::RunOnUIThread([widget, description = QString::fromStdString(error.GetDescription())]() {
      if (widget)
      {
        QMessageBox::critical(widget, tr("Replace Memory Card File"),
                              tr("The file could not be replaced: %1").arg(description));
      }
    });
  });
  QTimer::singleShot(200, this, &MemoryCardSettingsWidget::refreshStatus);
}

void MemoryCardSettingsWidget::refreshStatus()
{
  Host::RunOnCPUThread([widget = QPointer<MemoryCardSettingsWidget>(this), serial = m_serial]() {
    const bool running =
      System::IsValid() && System::GetGameSerial() == serial && KonamiSystem573::HasMemoryCardReader();
    std::array<std::optional<std::string>, 2> inserted;
    std::array<std::optional<KonamiSystem573::MemoryCardSaveFailure>, 2> failures;
    if (running)
    {
      for (u32 slot = 0; slot < inserted.size(); slot++)
      {
        inserted[slot] = KonamiSystem573::GetInsertedMemoryCard(slot);
        failures[slot] = KonamiSystem573::GetMemoryCardSaveFailure(slot);
      }
    }

    QtHost::RunOnUIThread([widget, running, inserted = std::move(inserted), failures = std::move(failures)]() {
      if (!widget)
        return;

      widget->m_inserted = inserted;
      for (size_t slot = 0; slot < widget->m_slots.size(); slot++)
      {
        Slot& s = widget->m_slots[slot];
        const std::optional<KonamiSystem573::MemoryCardSaveFailure>& failure = failures[slot];
        s.insert_eject->setEnabled(running && (inserted[slot].has_value() || !s.path->text().isEmpty()));
        s.insert_eject->setText(inserted[slot].has_value() ? tr("Eject") : tr("Insert"));
        s.replace_file->setVisible(failure.has_value() && failure->changed_externally);
        if (!running)
        {
          s.status->setText(tr("The game is not running."));
        }
        else if (failure.has_value())
        {
          // A card that cannot be saved stays inserted; say why, where the game's data went and how to retry.
          QString text = tr("Inserted: %1. Not saved: %2. The card stays inserted until it can be saved.")
                           .arg(QString::fromStdString(std::string(Path::GetFileName(*inserted[slot]))))
                           .arg(QString::fromStdString(failure->reason));
          text += QLatin1Char(' ');
          if (failure->recovery_path.empty())
          {
            text += tr("The game's data is still on the inserted card.");
          }
          else
          {
            text += tr("The game's unsaved data was written to %1.")
                      .arg(QDir::toNativeSeparators(QString::fromStdString(failure->recovery_path)));
          }
          text += QLatin1Char(' ');
          text += failure->changed_externally ?
                    tr("Restore the file and press Eject, or press Replace File to overwrite it.") :
                    tr("Fix the problem (for example, make the file writable), then press Eject to try again.");
          s.status->setText(text);
        }
        else if (inserted[slot].has_value())
        {
          s.status->setText(
            tr("Inserted: %1").arg(QString::fromStdString(std::string(Path::GetFileName(*inserted[slot])))));
        }
        else
        {
          s.status->setText(tr("No card inserted."));
        }
      }
    });
  });
}
