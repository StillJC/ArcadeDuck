// SPDX-FileCopyrightText: 2019-2024 Connor McLaughlin <stenzek@gmail.com>
// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only
//
// Modified for ArcadeDuck by StillJC, 2026.

#include "gamelistwidget.h"
#include "gamelistmodel.h"
#include "gamelistrefreshthread.h"
#include "qthost.h"
#include "qtutils.h"

#include "core/arcade/arcade_database.h"
#include "core/game_list.h"
#include "core/host.h"


#include "common/assert.h"
#include "common/path.h"
#include "common/string_util.h"

#include <QtCore/QScopedValueRollback>
#include <QtCore/QSortFilterProxyModel>
#include <QtCore/QStringList>
#include <QtGui/QGuiApplication>
#include <QtGui/QPainter>
#include <QtGui/QPixmap>
#include <QtGui/QWheelEvent>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QMenu>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QStyledItemDelegate>
#include <QtWidgets/QTreeView>

#include <algorithm>
#include <array>
#include <unordered_map>

static constexpr float MIN_SCALE = 0.1f;
static constexpr float MAX_SCALE = 2.0f;

static const char* SUPPORTED_FORMATS_STRING =
  QT_TRANSLATE_NOOP(GameListWidget, ".zip (Arcade Sets)");

class GameListSortModel final : public QSortFilterProxyModel
{
public:
  explicit GameListSortModel(GameListModel* parent) : QSortFilterProxyModel(parent), m_model(parent) {}

  void setFilterName(const QString& name)
  {
    m_filter_name = name;
    invalidateRowsFilter();
  }

  bool filterAcceptsRow(int source_row, const QModelIndex& source_parent) const override
  {
    if (!m_filter_name.isEmpty() &&
        !m_model->index(source_row, GameListModel::Column_Title).data().toString().contains(m_filter_name,
                                                                                         Qt::CaseInsensitive))
      return false;

    return QSortFilterProxyModel::filterAcceptsRow(source_row, source_parent);
  }

  bool lessThan(const QModelIndex& source_left, const QModelIndex& source_right) const override
  {
    return m_model->lessThan(source_left, source_right, source_left.column());
  }

private:
  GameListModel* m_model;
  QString m_filter_name;
};

static QString TreeExpansionKey(const QModelIndex& index)
{
  const QString serial = index.siblingAtColumn(GameListModel::Column_Serial).data().toString();
  const QByteArray path = index.data(GameListModel::PathRole).toString().toUtf8();
  return serial + QLatin1Char(':') + QString::fromLatin1(path.toBase64());
}

class GameListTreeModel final : public QAbstractItemModel
{
public:
  explicit GameListTreeModel(GameListModel* model) : QAbstractItemModel(model), m_model(model)
  {
    connect(model, &QAbstractItemModel::modelAboutToBeReset, this, [this]() { beginResetModel(); });
    connect(model, &QAbstractItemModel::modelReset, this, [this]() {
      rebuild();
      endResetModel();
    });
    rebuild();
  }

  void setIncludeHiddenClones(bool enabled)
  {
    if (m_include_hidden_clones == enabled)
      return;
    beginResetModel();
    m_include_hidden_clones = enabled;
    rebuild();
    endResetModel();
  }

  QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override
  {
    if (!hasIndex(row, column, parent))
      return {};
    const auto& children = parent.isValid() ? node(parent).children : m_roots;
    return createIndex(row, column, static_cast<quintptr>(children[row]));
  }

  QModelIndex parent(const QModelIndex& index) const override
  {
    if (!index.isValid())
      return {};
    const int parent_id = node(index).parent;
    return parent_id >= 0 ? createIndex(m_nodes[parent_id].row, 0, static_cast<quintptr>(parent_id)) : QModelIndex();
  }

  int rowCount(const QModelIndex& parent = {}) const override
  {
    if (parent.isValid() && parent.column() != 0)
      return 0;
    return static_cast<int>(parent.isValid() ? node(parent).children.size() : m_roots.size());
  }

  int columnCount(const QModelIndex& parent = {}) const override { return GameListModel::Column_Count; }

  QVariant headerData(int section, Qt::Orientation orientation, int role) const override
  {
    return m_model->headerData(section, orientation, role);
  }

  QVariant data(const QModelIndex& index, int role) const override
  {
    if (!index.isValid())
      return {};
    const Node& n = node(index);
    if (role == Qt::DisplayRole && index.column() == GameListModel::Column_Title && !n.children.empty())
    {
      const QString title = n.source_row >= 0 ? m_model->index(n.source_row, index.column()).data().toString() :
                                               GameListWidget::tr("%1 (Parent not in list)").arg(n.title);
      return QStringLiteral("%1 (%2)").arg(title).arg(static_cast<int>(n.children.size()));
    }
    if (n.source_row >= 0)
    {
      if (role == Qt::DisplayRole && index.column() == GameListModel::Column_Title && !n.revision.isEmpty())
        return m_model->data(m_model->index(n.source_row, index.column()), role).toString() + n.revision;
      return m_model->data(m_model->index(n.source_row, index.column()),
                           role == Qt::ToolTipRole ? GameListModel::PathRole : role);
    }

    if (n.hidden_entry >= 0)
    {
      const GameList::Entry& entry = m_hidden_entries[n.hidden_entry];
      if (role == Qt::DecorationRole && index.column() == GameListModel::Column_Cover)
        return {};
      if (role == Qt::DisplayRole && index.column() == GameListModel::Column_Title)
        return QString::fromStdString(entry.title) + n.revision;
      const auto lock = GameList::GetLock();
      return m_model->data(index, role == Qt::ToolTipRole ? GameListModel::PathRole : role, &entry);
    }

    if (role == Qt::ToolTipRole)
      return GameListWidget::tr("Parent ROM is not in the game list.");
    if (role != Qt::DisplayRole && role != Qt::InitialSortOrderRole)
      return {};
    switch (index.column())
    {
      case GameListModel::Column_Serial:
        return n.serial;
      case GameListModel::Column_Title:
        return role == Qt::DisplayRole ? GameListWidget::tr("%1 (Parent not in list)").arg(n.title) : n.title;
      case GameListModel::Column_System:
        return n.system;
      default:
        return {};
    }
  }

  Qt::ItemFlags flags(const QModelIndex& index) const override
  {
    if (!index.isValid())
      return Qt::NoItemFlags;
    const Node& n = node(index);
    return (n.source_row >= 0 || n.hidden_entry >= 0) ? Qt::ItemIsEnabled | Qt::ItemIsSelectable : Qt::ItemIsEnabled;
  }

  const GameList::Entry* entry(const QModelIndex& index) const
  {
    if (!index.isValid())
      return nullptr;
    const Node& n = node(index);
    if (n.hidden_entry >= 0)
      return &m_hidden_entries[n.hidden_entry];
    return n.source_row >= 0 ? GameList::GetEntryByIndex(static_cast<u32>(n.source_row)) : nullptr;
  }

private:
  struct Node
  {
    int source_row = -1;
    int hidden_entry = -1;
    int parent = -1;
    int row = 0;
    std::vector<int> children;
    QString serial;
    QString title;
    QString system;
    QString revision;
  };

  const Node& node(const QModelIndex& index) const { return m_nodes[index.internalId()]; }

  int append(Node n, int parent = -1)
  {
    const int id = static_cast<int>(m_nodes.size());
    auto& siblings = parent >= 0 ? m_nodes[parent].children : m_roots;
    n.parent = parent;
    n.row = static_cast<int>(siblings.size());
    siblings.push_back(id);
    m_nodes.push_back(std::move(n));
    return id;
  }

  void rebuild()
  {
    m_nodes.clear();
    m_roots.clear();
    m_hidden_entries.clear();

    const auto lock = GameList::GetLock();
    const int count = m_model->rowCount();
    m_nodes.reserve(count);
    std::unordered_map<std::string, std::vector<int>> parents;
    std::vector<std::pair<int, const Arcade::Database::GameDefinition*>> clones;

    for (int row = 0; row < count; row++)
    {
      const std::string serial = m_model->data(m_model->index(row, GameListModel::Column_Serial)).toString().toStdString();
      const Arcade::Database::GameDefinition* game = Arcade::Database::GetGame(serial);
      if (game && !game->parent.empty())
      {
        clones.emplace_back(row, game);
        continue;
      }

      Node n;
      n.source_row = row;
      const int id = append(std::move(n));
      parents[serial].push_back(id);
    }

    const auto add_clone = [this, &parents](Node n, const Arcade::Database::GameDefinition& game,
                                           const QString& path, const QString& system) {
      auto& candidates = parents[game.parent];
      if (candidates.empty())
      {
        const auto* parent_game = Arcade::Database::GetGame(game.parent);
        Node placeholder;
        placeholder.serial = QString::fromStdString(game.parent);
        placeholder.title = parent_game ? QString::fromStdString(parent_game->title) : placeholder.serial;
        placeholder.system = system;
        candidates.push_back(append(std::move(placeholder)));
      }

      int parent_id = candidates.front();
      const std::string clone_path = path.toStdString();
      for (int candidate : candidates)
      {
        const int row = m_nodes[candidate].source_row;
        if (row < 0)
          continue;
        const std::string parent_path =
          m_model->index(row, GameListModel::Column_Serial).data(GameListModel::PathRole).toString().toStdString();
        if (parent_path == clone_path)
        {
          parent_id = candidate;
          break;
        }
        if (Path::GetDirectory(parent_path) == Path::GetDirectory(clone_path))
          parent_id = candidate;
      }

      if (!game.region.empty())
        n.revision += QStringLiteral(" - ") + QString::fromStdString(game.region);
      if (!game.revision.empty())
        n.revision += QStringLiteral(" - ") + QString::fromStdString(game.revision);
      append(std::move(n), parent_id);
    };

    for (const auto& [row, game] : clones)
    {
      Node n;
      n.source_row = row;
      add_clone(std::move(n), *game, m_model->index(row, 0).data(GameListModel::PathRole).toString(),
                m_model->index(row, GameListModel::Column_System).data().toString());
    }

    if (m_include_hidden_clones && !m_model->hasTakenGameList())
    {
      m_hidden_entries = GameList::GetTreeCloneEntries();
      for (int i = 0; i < static_cast<int>(m_hidden_entries.size()); i++)
      {
        const auto& entry = m_hidden_entries[i];
        const auto* game = Arcade::Database::GetGame(entry.serial);
        if (!game || game->parent.empty())
          continue;
        Node n;
        n.hidden_entry = i;
        add_clone(std::move(n), *game, QString::fromStdString(entry.path), QString::fromStdString(entry.system));
      }
    }
  }

  GameListModel* m_model;
  std::vector<Node> m_nodes;
  std::vector<int> m_roots;
  GameList::EntryList m_hidden_entries;
  bool m_include_hidden_clones = false;
};

class GameListTreeSortModel final : public QSortFilterProxyModel
{
public:
  explicit GameListTreeSortModel(GameListTreeModel* model) : QSortFilterProxyModel(model)
  {
    setSourceModel(model);
    setFilterCaseSensitivity(Qt::CaseInsensitive);
    setRecursiveFilteringEnabled(true);
    setAutoAcceptChildRows(true);
    setSortCaseSensitivity(Qt::CaseInsensitive);
    setSortRole(Qt::InitialSortOrderRole);
  }

  void setFilterName(const QString& name)
  {
    m_filter_name = name;
    invalidateRowsFilter();
  }

protected:
  bool filterAcceptsRow(int row, const QModelIndex& parent) const override
  {
    if (m_filter_name.isEmpty())
      return true;
    const QString title = sourceModel()->index(row, GameListModel::Column_Title, parent).data().toString();
    const QString serial = sourceModel()->index(row, GameListModel::Column_Serial, parent).data().toString();
    return title.contains(m_filter_name, Qt::CaseInsensitive) || serial.contains(m_filter_name, Qt::CaseInsensitive);
  }

private:
  QString m_filter_name;
};

namespace {
class GameListIconStyleDelegate final : public QStyledItemDelegate
{
public:
  GameListIconStyleDelegate(QWidget* parent) : QStyledItemDelegate(parent) {}
  ~GameListIconStyleDelegate() = default;

  void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
  {
    Q_ASSERT(index.isValid());

    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, index);
    opt.icon = QIcon();
    QApplication::style()->drawControl(QStyle::CE_ItemViewItem, &opt, painter, nullptr);

    const QPixmap pix = qvariant_cast<QPixmap>(index.data(Qt::DecorationRole));
    const qreal scale = pix.devicePixelRatio();
    const QSize logical_size(static_cast<int>(pix.width() / scale), static_cast<int>(pix.height() / scale));
    QRect target(QPoint(0, 0), logical_size);
    target.moveCenter(option.rect.center());
    painter->drawPixmap(target.topLeft(), pix);
  }
};

class GameListTreeStyleDelegate final : public QStyledItemDelegate
{
public:
  GameListTreeStyleDelegate(const QTableView* table_view, QWidget* parent)
    : QStyledItemDelegate(parent), m_table_view(table_view)
  {
  }

  QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
  {
    QSize size = QStyledItemDelegate::sizeHint(option, index);
    size.setHeight(std::max(size.height(), m_table_view->verticalHeader()->defaultSectionSize()));
    return size;
  }

private:
  const QTableView* m_table_view;
};
} // namespace

GameListWidget::GameListWidget(QWidget* parent /* = nullptr */) : QWidget(parent)
{
}

GameListWidget::~GameListWidget() = default;

void GameListWidget::initialize()
{
  const float cover_scale = Host::GetBaseFloatSettingValue("UI", "GameListCoverArtScale", 0.45f);
  const bool show_cover_titles = Host::GetBaseBoolSettingValue("UI", "GameListShowCoverTitles", true);
  const bool show_game_icons = Host::GetBaseBoolSettingValue("UI", "GameListShowGameIcons", true);
  m_model = new GameListModel(cover_scale, show_cover_titles, show_game_icons, this);
  m_model->updateCacheSize(width(), height());

  m_sort_model = new GameListSortModel(m_model);
  m_sort_model->setSourceModel(m_model);

  m_ui.setupUi(this);

  connect(m_ui.viewGameList, &QPushButton::clicked, this, &GameListWidget::showGameList);
  connect(m_ui.viewGameGrid, &QPushButton::clicked, this, &GameListWidget::showGameGrid);
  connect(m_ui.viewGameTree, &QToolButton::clicked, this, &GameListWidget::showGameTree);
  connect(m_ui.gridScale, &QSlider::valueChanged, this, &GameListWidget::gridIntScale);
  connect(m_ui.viewGridTitles, &QPushButton::toggled, this, &GameListWidget::setShowCoverTitles);

  m_table_view = new QTableView(m_ui.stack);
  m_table_view->setModel(m_sort_model);
  m_table_view->setSortingEnabled(true);
  m_table_view->setSelectionMode(QAbstractItemView::SingleSelection);
  m_table_view->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_table_view->setContextMenuPolicy(Qt::CustomContextMenu);
  m_table_view->setAlternatingRowColors(true);
  m_table_view->setShowGrid(false);
  m_table_view->setCurrentIndex({});
  m_table_view->horizontalHeader()->setHighlightSections(false);
  m_table_view->horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
  m_table_view->verticalHeader()->hide();
  m_table_view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  m_table_view->setVerticalScrollMode(QAbstractItemView::ScrollMode::ScrollPerPixel);
  m_table_view->setItemDelegateForColumn(0, new GameListIconStyleDelegate(this));

  loadTableViewColumnVisibilitySettings();
  loadTableViewColumnSortSettings();

  connect(m_table_view->selectionModel(), &QItemSelectionModel::currentChanged, this,
          &GameListWidget::onSelectionModelCurrentChanged);
  connect(m_table_view, &QTableView::activated, this, &GameListWidget::onTableViewItemActivated);
  connect(m_table_view, &QTableView::customContextMenuRequested, this,
          &GameListWidget::onTableViewContextMenuRequested);
  connect(m_table_view->horizontalHeader(), &QHeaderView::customContextMenuRequested, this,
          &GameListWidget::onTableViewHeaderContextMenuRequested);
  connect(m_table_view->horizontalHeader(), &QHeaderView::sortIndicatorChanged, this,
          &GameListWidget::onTableViewHeaderSortIndicatorChanged);

  m_ui.stack->insertWidget(0, m_table_view);

  m_list_view = new GameListGridListView(m_ui.stack);
  m_list_view->setModel(m_sort_model);
  m_list_view->setModelColumn(GameListModel::Column_Cover);
  m_list_view->setSelectionMode(QAbstractItemView::SingleSelection);
  m_list_view->setViewMode(QListView::IconMode);
  m_list_view->setResizeMode(QListView::Adjust);
  m_list_view->setUniformItemSizes(true);
  m_list_view->setItemAlignment(Qt::AlignHCenter);
  m_list_view->setContextMenuPolicy(Qt::CustomContextMenu);
  m_list_view->setFrameStyle(QFrame::NoFrame);
  m_list_view->setVerticalScrollMode(QAbstractItemView::ScrollMode::ScrollPerPixel);
  m_list_view->verticalScrollBar()->setSingleStep(15);
  onCoverScaleChanged();

  connect(m_list_view->selectionModel(), &QItemSelectionModel::currentChanged, this,
          &GameListWidget::onSelectionModelCurrentChanged);
  connect(m_list_view, &GameListGridListView::zoomIn, this, &GameListWidget::gridZoomIn);
  connect(m_list_view, &GameListGridListView::zoomOut, this, &GameListWidget::gridZoomOut);
  connect(m_list_view, &QListView::activated, this, &GameListWidget::onListViewItemActivated);
  connect(m_list_view, &QListView::customContextMenuRequested, this, &GameListWidget::onListViewContextMenuRequested);
  connect(m_model, &GameListModel::coverScaleChanged, this, &GameListWidget::onCoverScaleChanged);

  m_ui.stack->insertWidget(1, m_list_view);

  m_tree_model = new GameListTreeModel(m_model);
  m_tree_sort_model = new GameListTreeSortModel(m_tree_model);
  m_tree_view = new QTreeView(m_ui.stack);
  m_tree_view->setModel(m_tree_sort_model);
  m_tree_view->setFont(m_table_view->font());
  m_tree_view->setItemDelegate(new GameListTreeStyleDelegate(m_table_view, m_tree_view));
  m_tree_view->setSelectionMode(QAbstractItemView::SingleSelection);
  m_tree_view->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_tree_view->setContextMenuPolicy(Qt::CustomContextMenu);
  m_tree_view->setAlternatingRowColors(true);
  m_tree_view->setUniformRowHeights(true);
  m_tree_view->setExpandsOnDoubleClick(false);
  m_tree_view->setRootIsDecorated(true);
  m_tree_view->setItemsExpandable(true);
  m_tree_view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  m_tree_view->setVerticalScrollMode(QAbstractItemView::ScrollMode::ScrollPerPixel);
  m_tree_view->header()->setHighlightSections(false);
  m_tree_view->header()->setStretchLastSection(false);
  m_tree_view->header()->setSectionResizeMode(QHeaderView::Interactive);
  m_tree_view->header()->setContextMenuPolicy(Qt::CustomContextMenu);
  m_tree_view->setSortingEnabled(true);
  m_tree_view->sortByColumn(m_table_view->horizontalHeader()->sortIndicatorSection(),
                            m_table_view->horizontalHeader()->sortIndicatorOrder());
  connect(m_tree_view->header(), &QHeaderView::customContextMenuRequested, this,
          &GameListWidget::onTableViewHeaderContextMenuRequested);
  connect(m_tree_view->header(), &QHeaderView::sortIndicatorChanged, this, [this](int column, Qt::SortOrder order) {
    m_table_view->sortByColumn(column, order);
  });
  connect(m_tree_view->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this]() {
    if (isShowingGameTree())
      emit selectionChanged();
  });
  connect(m_tree_view, &QTreeView::activated, this, [this](const QModelIndex& index) {
    if (!m_refresh_thread && !m_model->hasTakenGameList() &&
        (m_tree_sort_model->flags(index) & Qt::ItemIsSelectable))
    {
      emit entryActivated();
    }
  });
  connect(m_tree_view, &QTreeView::customContextMenuRequested, this, [this](const QPoint& point) {
    const QModelIndex index = m_tree_view->indexAt(point);
    if (index.isValid() && (m_tree_sort_model->flags(index) & Qt::ItemIsSelectable))
      m_tree_view->setCurrentIndex(index);
    else
      m_tree_view->selectionModel()->clear();
    emit entryContextMenuRequested(m_tree_view->viewport()->mapToGlobal(point));
  });
  const QStringList expanded_sets =
    QString::fromStdString(Host::GetBaseStringSettingValue("GameListTreeView", "ExpandedSets"))
      .split(QLatin1Char(','), Qt::SkipEmptyParts);
  for (const QString& key : expanded_sets)
    m_expanded_tree_sets.insert(key);

  connect(m_tree_view, &QTreeView::expanded, this, [this](const QModelIndex& index) {
    if (!m_restoring_tree_expansion && m_ui.searchText->text().isEmpty() && m_tree_sort_model->hasChildren(index))
    {
      const QString key = TreeExpansionKey(index);
      if (!m_expanded_tree_sets.contains(key))
      {
        m_expanded_tree_sets.insert(key);
        saveTreeExpansion();
      }
    }
  });
  connect(m_tree_view, &QTreeView::collapsed, this, [this](const QModelIndex& index) {
    if (!m_restoring_tree_expansion && m_ui.searchText->text().isEmpty() &&
        m_expanded_tree_sets.remove(TreeExpansionKey(index)))
    {
      saveTreeExpansion();
    }
  });
  connect(m_tree_sort_model, &QAbstractItemModel::modelAboutToBeReset, this,
          [this]() { m_restoring_tree_expansion = true; });
  connect(m_tree_sort_model, &QAbstractItemModel::modelReset, this, [this]() {
    m_restoring_tree_expansion = false;
    restoreTreeExpansion();
  });
  m_ui.stack->insertWidget(2, m_tree_view);
  syncTreeColumns();
  connect(m_tree_view->header(), &QHeaderView::sectionResized, this, [this](int column, int, int width) {
    if (m_syncing_tree_columns || m_restoring_tree_expansion || !isShowingGameTree() || width <= 0 ||
        m_tree_view->isColumnHidden(column))
      return;

    Host::SetBaseIntSettingValue("GameListTreeView",
                                GameListModel::getColumnName(static_cast<GameListModel::Column>(column)), width);
    Host::CommitBaseSettingChanges();
  });
  connect(m_ui.searchText, &QLineEdit::textChanged, this, [this](const QString& text) {
    m_sort_model->setFilterName(text);
    m_restoring_tree_expansion = true;
    m_tree_sort_model->setFilterName(text);
    m_restoring_tree_expansion = false;
    restoreTreeExpansion();
  });

  m_empty_widget = new QWidget(m_ui.stack);
  m_empty_ui.setupUi(m_empty_widget);
  m_empty_ui.supportedFormats->setText(qApp->translate("GameListWidget", SUPPORTED_FORMATS_STRING));
  connect(m_empty_ui.addGameDirectory, &QPushButton::clicked, this, [this]() { emit addGameDirectoryRequested(); });
  connect(m_empty_ui.scanForNewGames, &QPushButton::clicked, this, [this]() { refresh(false); });
  m_ui.stack->insertWidget(3, m_empty_widget);

  restoreView();
  resizeTableViewColumnsToFit();
}

bool GameListWidget::isShowingGameList() const
{
  return m_ui.stack->currentIndex() == 0;
}

bool GameListWidget::isShowingGameGrid() const
{
  return m_ui.stack->currentIndex() == 1;
}

bool GameListWidget::isShowingGameTree() const
{
  return m_ui.stack->currentWidget() == m_tree_view;
}

void GameListWidget::restoreView()
{
  const bool tree_view = Host::GetBaseBoolSettingValue("UI", "GameListTreeView", false);
  const bool grid_view = Host::GetBaseBoolSettingValue("UI", "GameListGridView", false);
  QWidget* view = m_table_view;
  if (tree_view)
    view = m_tree_view;
  else if (grid_view)
    view = m_list_view;
  m_ui.stack->setCurrentWidget(view);
  m_tree_model->setIncludeHiddenClones(tree_view && !m_refresh_thread);
  setFocusProxy(view);
  if (tree_view)
    restoreTreeExpansion();
  updateToolbar();
}

void GameListWidget::restoreTreeExpansion()
{
  const QScopedValueRollback<bool> restoring(m_restoring_tree_expansion, true);
  if (!m_ui.searchText->text().isEmpty())
  {
    m_tree_view->expandAll();
  }
  else
  {
    for (int row = 0; row < m_tree_sort_model->rowCount(); row++)
    {
      const QModelIndex index = m_tree_sort_model->index(row, 0);
      m_tree_view->setExpanded(index, m_expanded_tree_sets.contains(TreeExpansionKey(index)));
    }
  }
}

void GameListWidget::saveTreeExpansion()
{
  QStringList keys;
  for (const QString& key : m_expanded_tree_sets)
    keys.append(key);
  keys.sort();
  Host::SetBaseStringSettingValue("GameListTreeView", "ExpandedSets", keys.join(QLatin1Char(',')).toUtf8().constData());
  Host::CommitBaseSettingChanges();
}

void GameListWidget::setTreeExpanded(bool expanded)
{
  const QScopedValueRollback<bool> restoring(m_restoring_tree_expansion, true);
  if (expanded)
    m_tree_view->expandAll();
  else
    m_tree_view->collapseAll();

  if (!m_ui.searchText->text().isEmpty())
    return;

  m_expanded_tree_sets.clear();
  if (expanded)
  {
    for (int row = 0; row < m_tree_sort_model->rowCount(); row++)
    {
      const QModelIndex index = m_tree_sort_model->index(row, 0);
      if (m_tree_sort_model->hasChildren(index))
        m_expanded_tree_sets.insert(TreeExpansionKey(index));
    }
  }
  saveTreeExpansion();
}

bool GameListWidget::isShowingGridCoverTitles() const
{
  return m_model->getShowCoverTitles();
}

bool GameListWidget::isShowingGameIcons() const
{
  return m_model->getShowGameIcons();
}

void GameListWidget::refresh(bool invalidate_cache)
{
  cancelRefresh();
  m_tree_model->setIncludeHiddenClones(false);

  if (!invalidate_cache)
    m_model->takeGameList();

  m_refresh_thread = new GameListRefreshThread(invalidate_cache);
  if (isShowingGameTree())
    emit selectionChanged();
  connect(m_refresh_thread, &GameListRefreshThread::refreshProgress, this, &GameListWidget::onRefreshProgress,
          Qt::QueuedConnection);
  connect(m_refresh_thread, &GameListRefreshThread::refreshComplete, this, &GameListWidget::onRefreshComplete,
          Qt::QueuedConnection);
  m_refresh_thread->start();
}

void GameListWidget::refreshModel()
{
  m_model->refresh();
}

void GameListWidget::cancelRefresh()
{
  if (!m_refresh_thread)
    return;

  m_refresh_thread->cancel();
  m_refresh_thread->wait();
  QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
  AssertMsg(!m_refresh_thread, "Game list thread should be unreferenced by now");
}

void GameListWidget::reloadThemeSpecificImages()
{
  m_model->reloadThemeSpecificImages();
}

void GameListWidget::onRefreshProgress(const QString& status, int current, int total, float time)
{
  // Avoid spamming the UI on very short refresh (e.g. game exit).
  static constexpr float SHORT_REFRESH_TIME = 0.5f;
  if (!m_model->hasTakenGameList())
    m_model->refresh();

  // switch away from the placeholder while we scan, in case we find anything
  if (m_ui.stack->currentWidget() == m_empty_widget)
    restoreView();

  if (!m_model->hasTakenGameList() || time >= SHORT_REFRESH_TIME)
    emit refreshProgress(status, current, total);
}

void GameListWidget::onRefreshComplete()
{
  m_model->refresh();
  emit refreshComplete();

  AssertMsg(m_refresh_thread, "Has a refresh thread");
  m_refresh_thread->wait();
  delete m_refresh_thread;
  m_refresh_thread = nullptr;
  m_tree_model->setIncludeHiddenClones(isShowingGameTree());

  // if we still had no games, switch to the helper widget
  if (m_model->rowCount() == 0)
  {
    m_ui.stack->setCurrentWidget(m_empty_widget);
    setFocusProxy(nullptr);
  }
  else if (m_ui.stack->currentWidget() == m_empty_widget)
  {
    restoreView();
  }
  updateToolbar();
  emit selectionChanged();
}

void GameListWidget::onSelectionModelCurrentChanged(const QModelIndex& current, const QModelIndex& previous)
{
  const QModelIndex source_index = m_sort_model->mapToSource(current);
  if (!source_index.isValid() || source_index.row() >= static_cast<int>(GameList::GetEntryCount()))
    return;

  emit selectionChanged();
}

void GameListWidget::onTableViewItemActivated(const QModelIndex& index)
{
  const QModelIndex source_index = m_sort_model->mapToSource(index);
  if (!source_index.isValid() || source_index.row() >= static_cast<int>(GameList::GetEntryCount()))
    return;

  emit entryActivated();
}

void GameListWidget::onTableViewContextMenuRequested(const QPoint& point)
{
  emit entryContextMenuRequested(m_table_view->mapToGlobal(point));
}

void GameListWidget::onListViewItemActivated(const QModelIndex& index)
{
  const QModelIndex source_index = m_sort_model->mapToSource(index);
  if (!source_index.isValid() || source_index.row() >= static_cast<int>(GameList::GetEntryCount()))
    return;

  emit entryActivated();
}

void GameListWidget::onListViewContextMenuRequested(const QPoint& point)
{
  emit entryContextMenuRequested(m_list_view->mapToGlobal(point));
}

void GameListWidget::onTableViewHeaderContextMenuRequested(const QPoint& point)
{
  QMenu menu;
  const bool tree_view = (sender() == m_tree_view->header());
  QHeaderView* header = tree_view ? m_tree_view->header() : m_table_view->horizontalHeader();
  if (tree_view)
  {
    connect(menu.addAction(tr("Expand All")), &QAction::triggered, this, [this]() { setTreeExpanded(true); });
    connect(menu.addAction(tr("Collapse All")), &QAction::triggered, this, [this]() { setTreeExpanded(false); });
    menu.addSeparator();
  }

  for (int column = 0; column < GameListModel::Column_Count; column++)
  {
    if (column == GameListModel::Column_Cover || column == GameListModel::Column_Icon ||
        column == GameListModel::Column_FileSize || column == GameListModel::Column_UncompressedSize)
    {
      continue;
    }

    QAction* action = menu.addAction(m_model->getColumnDisplayName(column));
    action->setCheckable(true);
    action->setChecked(!m_table_view->isColumnHidden(column));
    connect(action, &QAction::toggled, [this, column](bool enabled) {
      m_table_view->setColumnHidden(column, !enabled);
      saveTableViewColumnVisibilitySettings(column);
      resizeTableViewColumnsToFit();
    });
  }

  menu.exec(header->mapToGlobal(point));
}

void GameListWidget::onTableViewHeaderSortIndicatorChanged(int, Qt::SortOrder)
{
  saveTableViewColumnSortSettings();
  if (m_tree_view)
  {
    const QHeaderView* header = m_table_view->horizontalHeader();
    if (m_tree_view->header()->sortIndicatorSection() != header->sortIndicatorSection() ||
        m_tree_view->header()->sortIndicatorOrder() != header->sortIndicatorOrder())
    {
      m_tree_view->sortByColumn(header->sortIndicatorSection(), header->sortIndicatorOrder());
    }
  }
}

void GameListWidget::onCoverScaleChanged()
{
  m_model->updateCacheSize(width(), height());

  m_list_view->setSpacing(m_model->getCoverArtSpacing());

  QFont font;
  font.setPointSizeF(20.0f * m_model->getCoverScale());
  m_list_view->setFont(font);
}

void GameListWidget::listZoom(float delta)
{
  const float new_scale = std::clamp(m_model->getCoverScale() + delta, MIN_SCALE, MAX_SCALE);
  Host::SetBaseFloatSettingValue("UI", "GameListCoverArtScale", new_scale);
  Host::CommitBaseSettingChanges();
  m_model->setCoverScale(new_scale);
  updateToolbar();

  m_model->refresh();
}

void GameListWidget::gridZoomIn()
{
  listZoom(0.05f);
}

void GameListWidget::gridZoomOut()
{
  listZoom(-0.05f);
}

void GameListWidget::gridIntScale(int int_scale)
{
  const float new_scale = std::clamp(static_cast<float>(int_scale) / 100.0f, MIN_SCALE, MAX_SCALE);

  Host::SetBaseFloatSettingValue("UI", "GameListCoverArtScale", new_scale);
  Host::CommitBaseSettingChanges();
  m_model->setCoverScale(new_scale);
  updateToolbar();

  m_model->refresh();
}

void GameListWidget::refreshGridCovers()
{
  m_model->refreshCovers();
}

void GameListWidget::switchView(QAbstractItemView* view)
{
  QAbstractItemView* old_view = nullptr;
  if (isShowingGameTree())
    old_view = m_tree_view;
  else if (isShowingGameList())
    old_view = m_table_view;
  else if (isShowingGameGrid())
    old_view = m_list_view;

  QModelIndex current;
  if (old_view && old_view->selectionModel()->hasSelection())
    current = old_view->currentIndex();

  const QString serial = current.siblingAtColumn(GameListModel::Column_Serial).data().toString();
  const QString path = current.data(GameListModel::PathRole).toString();

  m_ui.stack->setCurrentWidget(view);
  m_tree_model->setIncludeHiddenClones(view == m_tree_view && !m_refresh_thread);
  setFocusProxy(view);
  if (view == m_tree_view)
    restoreTreeExpansion();

  QModelIndex match;
  if (!path.isEmpty())
  {
    const auto matches = [&serial, &path](const QModelIndex& index) {
      return index.siblingAtColumn(GameListModel::Column_Serial).data().toString() == serial &&
             index.data(GameListModel::PathRole).toString() == path;
    };
    const QAbstractItemModel* model = view->model();
    QModelIndex parent_match;
    const auto* game = Arcade::Database::GetGame(serial.toStdString());
    const QString parent_serial = game ? QString::fromStdString(game->parent) : QString();
    const std::string selected_path = path.toStdString();
    for (int row = 0; row < model->rowCount() && !match.isValid(); row++)
    {
      const QModelIndex index = model->index(row, 0);
      if (matches(index))
      {
        match = index;
        break;
      }
      if (view == m_tree_view)
      {
        for (int child = 0; child < model->rowCount(index); child++)
        {
          const QModelIndex child_index = model->index(child, 0, index);
          if (matches(child_index))
          {
            match = child_index;
            break;
          }
        }
      }
      else if (!parent_serial.isEmpty() &&
               index.siblingAtColumn(GameListModel::Column_Serial).data().toString() == parent_serial)
      {
        const std::string parent_path = index.data(GameListModel::PathRole).toString().toStdString();
        if (parent_path == selected_path ||
            (!parent_match.isValid() && Path::GetDirectory(parent_path) == Path::GetDirectory(selected_path)))
          parent_match = index;
      }
    }
    if (!match.isValid())
      match = parent_match;
  }

  if (!match.isValid())
  {
    view->selectionModel()->clear();
    return;
  }

  int column = GameListModel::Column_Cover;
  if (view == m_tree_view)
  {
    column = m_tree_view->treePosition();
    if (match.parent().isValid())
      m_tree_view->expand(match.parent());
  }
  else if (view == m_table_view)
  {
    column = 0;
    while (column < GameListModel::Column_Count - 1 && m_table_view->isColumnHidden(column))
      column++;
  }
  match = match.siblingAtColumn(column);
  view->setCurrentIndex(match);
  view->scrollTo(match);
}

void GameListWidget::showGameList()
{
  if (m_ui.stack->currentIndex() == 0 || m_model->rowCount() == 0)
  {
    updateToolbar();
    return;
  }

  Host::SetBaseBoolSettingValue("UI", "GameListGridView", false);
  Host::SetBaseBoolSettingValue("UI", "GameListTreeView", false);
  Host::CommitBaseSettingChanges();
  switchView(m_table_view);
  resizeTableViewColumnsToFit();
  updateToolbar();
  emit selectionChanged();
  emit layoutChange();
}

void GameListWidget::showGameGrid()
{
  if (m_ui.stack->currentIndex() == 1 || m_model->rowCount() == 0)
  {
    updateToolbar();
    return;
  }

  Host::SetBaseBoolSettingValue("UI", "GameListGridView", true);
  Host::SetBaseBoolSettingValue("UI", "GameListTreeView", false);
  Host::CommitBaseSettingChanges();
  switchView(m_list_view);
  updateToolbar();
  emit selectionChanged();
  emit layoutChange();
}

void GameListWidget::showGameTree()
{
  if (isShowingGameTree() || m_model->rowCount() == 0)
  {
    updateToolbar();
    return;
  }

  Host::SetBaseBoolSettingValue("UI", "GameListGridView", false);
  Host::SetBaseBoolSettingValue("UI", "GameListTreeView", true);
  Host::CommitBaseSettingChanges();
  switchView(m_tree_view);
  syncTreeColumns();
  updateToolbar();
  emit selectionChanged();
  emit layoutChange();
}

void GameListWidget::setShowCoverTitles(bool enabled)
{
  if (m_model->getShowCoverTitles() == enabled)
  {
    updateToolbar();
    return;
  }

  Host::SetBaseBoolSettingValue("UI", "GameListShowCoverTitles", enabled);
  Host::CommitBaseSettingChanges();
  m_model->setShowCoverTitles(enabled);
  if (isShowingGameGrid())
    m_model->refresh();
  updateToolbar();
  emit layoutChange();
}

void GameListWidget::setShowGameIcons(bool enabled)
{
  if (m_model->getShowGameIcons() == enabled)
    return;

  Host::SetBaseBoolSettingValue("UI", "GameListShowGameIcons", enabled);
  Host::CommitBaseSettingChanges();
  m_model->setShowGameIcons(enabled);
}

void GameListWidget::updateToolbar()
{
  const bool grid_view = isShowingGameGrid();
  {
    QSignalBlocker sb(m_ui.viewGameGrid);
    m_ui.viewGameGrid->setChecked(grid_view);
  }
  {
    QSignalBlocker sb(m_ui.viewGameList);
    m_ui.viewGameList->setChecked(!grid_view && !isShowingGameTree());
  }
  {
    QSignalBlocker sb(m_ui.viewGameTree);
    m_ui.viewGameTree->setChecked(isShowingGameTree());
  }
  {
    QSignalBlocker sb(m_ui.viewGridTitles);
    m_ui.viewGridTitles->setChecked(m_model->getShowCoverTitles());
  }

  {
    QSignalBlocker sb(m_ui.gridScale);
    m_ui.gridScale->setValue(static_cast<int>(m_model->getCoverScale() * 100.0f));
  }

  m_ui.viewGridTitles->setEnabled(grid_view);
  m_ui.gridScale->setEnabled(grid_view);
}

void GameListWidget::resizeEvent(QResizeEvent* event)
{
  QWidget::resizeEvent(event);
  resizeTableViewColumnsToFit();
}

void GameListWidget::resizeTableViewColumnsToFit()
{
  QtUtils::ResizeColumnsForTableView(m_table_view, {
                                                     45,  // type
                                                     80,  // code
                                                     -1,  // title
                                                     160, // system
                                                     -1,  // file title
                                                     200, // developer
                                                     200, // publisher
                                                     200, // genre
                                                     50,  // year
                                                     100, // players
                                                     80,  // time played
                                                     80,  // last played
                                                     80,  // file size
                                                     80   // size
                                                   });
  if (m_tree_view)
    syncTreeColumns();
}

void GameListWidget::syncTreeColumns()
{
  static constexpr std::array<int, GameListModel::Column_Count> DEFAULT_WIDTHS = {{
    45,  // icon
    140, // set (including tree indentation)
    0,   // title (remaining space)
    180, // system
    0,   // file title (remaining space)
    200, // developer
    200, // publisher
    200, // genre
    60,  // year
    100, // players
    100, // time played
    100, // last played
    80,  // file size
    80,  // raw size
    0,   // cover (hidden)
  }};

  const QScopedValueRollback<bool> syncing(m_syncing_tree_columns, true);
  QHeaderView* header = m_tree_view->header();
  std::array<int, GameListModel::Column_Count> widths = DEFAULT_WIDTHS;
  // The list view may be hidden and have stale geometry when restoring Tree View.
  int remaining_width = width() - 2 * m_tree_view->frameWidth() - m_tree_view->verticalScrollBar()->sizeHint().width();
  int flexible_columns = 0;
  int tree_column = -1;
  for (int column = 0; column < GameListModel::Column_Count; column++)
  {
    const bool hidden = m_table_view->isColumnHidden(column) || column == GameListModel::Column_Cover;
    m_tree_view->setColumnHidden(column, hidden);
    if (hidden)
      continue;

    if (tree_column < 0)
      tree_column = column;
    const int saved_width = Host::GetBaseIntSettingValue(
      "GameListTreeView", GameListModel::getColumnName(static_cast<GameListModel::Column>(column)), 0);
    if (saved_width > 0)
      widths[column] = saved_width;
    if (widths[column] > 0)
      remaining_width -= widths[column];
    else
      flexible_columns++;
  }

  for (int column = 0; column < GameListModel::Column_Count; column++)
  {
    if (m_tree_view->isColumnHidden(column))
      continue;

    int column_width = widths[column];
    if (column_width == 0)
    {
      column_width = std::max(260, remaining_width / flexible_columns);
      remaining_width -= column_width;
      flexible_columns--;
    }
    header->resizeSection(column, column_width);
  }
  m_tree_view->setTreePosition(tree_column >= 0 ? tree_column : GameListModel::Column_Serial);
}

static TinyString getColumnVisibilitySettingsKeyName(int column)
{
  return TinyString::from_format("Show{}", GameListModel::getColumnName(static_cast<GameListModel::Column>(column)));
}

void GameListWidget::loadTableViewColumnVisibilitySettings()
{
  static constexpr std::array<bool, GameListModel::Column_Count> DEFAULT_VISIBILITY = {{
    false, // icon
    true,  // code
    true,  // title
    true,  // system
    false, // file title
    false, // developer
    false, // publisher
    false, // genre
    false, // year
    false, // players
    true,  // time played
    true,  // last played
    false, // file size
    false  // raw size
  }};

  for (int column = 0; column < GameListModel::Column_Count; column++)
  {
    const bool visible = Host::GetBaseBoolSettingValue("GameListTableView", getColumnVisibilitySettingsKeyName(column),
                                                       DEFAULT_VISIBILITY[column]);
    m_table_view->setColumnHidden(column, !visible);
  }

  // These internal columns are intentionally absent from ArcadeDuck's arcade game list.
  m_table_view->setColumnHidden(GameListModel::Column_Icon, true);
  m_table_view->setColumnHidden(GameListModel::Column_FileSize, true);
  m_table_view->setColumnHidden(GameListModel::Column_UncompressedSize, true);
}

void GameListWidget::saveTableViewColumnVisibilitySettings()
{
  for (int column = 0; column < GameListModel::Column_Count; column++)
  {
    const bool visible = !m_table_view->isColumnHidden(column);
    Host::SetBaseBoolSettingValue("GameListTableView", getColumnVisibilitySettingsKeyName(column), visible);
    Host::CommitBaseSettingChanges();
  }
}

void GameListWidget::saveTableViewColumnVisibilitySettings(int column)
{
  const bool visible = !m_table_view->isColumnHidden(column);
  Host::SetBaseBoolSettingValue("GameListTableView", getColumnVisibilitySettingsKeyName(column), visible);
  Host::CommitBaseSettingChanges();
}

void GameListWidget::loadTableViewColumnSortSettings()
{
  const GameListModel::Column DEFAULT_SORT_COLUMN = GameListModel::Column_Title;
  const bool DEFAULT_SORT_DESCENDING = false;

  GameListModel::Column sort_column =
    GameListModel::getColumnIdForName(Host::GetBaseStringSettingValue("GameListTableView", "SortColumn"))
      .value_or(DEFAULT_SORT_COLUMN);
  if (sort_column == GameListModel::Column_Icon || sort_column == GameListModel::Column_FileSize ||
      sort_column == GameListModel::Column_UncompressedSize)
  {
    sort_column = DEFAULT_SORT_COLUMN;
  }
  const bool sort_descending =
    Host::GetBaseBoolSettingValue("GameListTableView", "SortDescending", DEFAULT_SORT_DESCENDING);
  const Qt::SortOrder sort_order = sort_descending ? Qt::DescendingOrder : Qt::AscendingOrder;
  m_sort_model->sort(sort_column, sort_order);
  if (QHeaderView* hv = m_table_view->horizontalHeader())
    hv->setSortIndicator(sort_column, sort_order);
}

void GameListWidget::saveTableViewColumnSortSettings()
{
  const int sort_column = m_table_view->horizontalHeader()->sortIndicatorSection();
  const bool sort_descending = (m_table_view->horizontalHeader()->sortIndicatorOrder() == Qt::DescendingOrder);

  if (sort_column >= 0 && sort_column < GameListModel::Column_Count)
  {
    Host::SetBaseStringSettingValue("GameListTableView", "SortColumn",
                                    GameListModel::getColumnName(static_cast<GameListModel::Column>(sort_column)));
  }

  Host::SetBaseBoolSettingValue("GameListTableView", "SortDescending", sort_descending);
  Host::CommitBaseSettingChanges();
}

const GameList::Entry* GameListWidget::getSelectedEntry() const
{
  if (isShowingGameTree())
  {
    if (m_refresh_thread || m_model->hasTakenGameList())
      return nullptr;
    const QItemSelectionModel* selection_model = m_tree_view->selectionModel();
    if (!selection_model->hasSelection())
      return nullptr;
    return m_tree_model->entry(m_tree_sort_model->mapToSource(selection_model->currentIndex()));
  }
  if (m_ui.stack->currentWidget() == m_empty_widget)
    return nullptr;
  if (m_ui.stack->currentIndex() == 0)
  {
    const QItemSelectionModel* selection_model = m_table_view->selectionModel();
    if (!selection_model->hasSelection())
      return nullptr;

    const QModelIndexList selected_rows = selection_model->selectedRows();
    if (selected_rows.empty())
      return nullptr;

    const QModelIndex source_index = m_sort_model->mapToSource(selected_rows[0]);
    if (!source_index.isValid())
      return nullptr;

    return GameList::GetEntryByIndex(source_index.row());
  }
  else
  {
    const QItemSelectionModel* selection_model = m_list_view->selectionModel();
    if (!selection_model->hasSelection())
      return nullptr;

    const QModelIndex source_index = m_sort_model->mapToSource(selection_model->currentIndex());
    if (!source_index.isValid())
      return nullptr;

    return GameList::GetEntryByIndex(source_index.row());
  }
}

GameListGridListView::GameListGridListView(QWidget* parent /*= nullptr*/) : QListView(parent)
{
}

void GameListGridListView::wheelEvent(QWheelEvent* e)
{
  if (e->modifiers() & Qt::ControlModifier)
  {
    int dy = e->angleDelta().y();
    if (dy != 0)
    {
      if (dy < 0)
        zoomOut();
      else
        zoomIn();

      return;
    }
  }

  QListView::wheelEvent(e);
}
