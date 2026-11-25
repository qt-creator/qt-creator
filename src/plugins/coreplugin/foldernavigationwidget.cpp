// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "foldernavigationwidget.h"

#include "actionmanager/actionmanager.h"
#include "actionmanager/command.h"
#include "coreicons.h"
#include "coreplugintr.h"
#include "documentmanager.h"
#include "editormanager/editormanager.h"
#include "editormanager/editormanager_p.h"
#include "editormanager/ieditor.h"
#include "fileutils.h"
#include "icontext.h"
#include "icore.h"
#include "idocument.h"
#include "iversioncontrol.h"
#include "iwizardfactory.h"
#include "vcsmanager.h"

#include <utils/algorithm.h>
#include <utils/filepath.h>
#include <utils/fsengine/fileiconprovider.h>
#include <utils/guard.h>
#include <utils/hostosinfo.h>
#include <utils/layoutbuilder.h>
#include <utils/navigationtreeview.h>
#include <utils/qtcassert.h>
#include <utils/store.h>
#include <utils/stringutils.h>
#include <utils/stylehelper.h>
#include <utils/utilsicons.h>
#include <utils/widgets.h>

#include <utils/filesystemmodel.h>

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDir>
#include <QHeaderView>
#include <QMenu>
#include <QMessageBox>
#include <QScrollBar>
#include <QSize>
#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>

#ifdef WITH_TESTS
#include <utils/temporarydirectory.h>
#include <QScopeGuard>
#include <QSet>
#include <QTest>
#endif

using namespace Utils;

const int PATH_ROLE = Qt::UserRole;
const int ID_ROLE = Qt::UserRole + 1;
const int SORT_ROLE = Qt::UserRole + 2;
const int ROOT_NAME_ROLE = Qt::UserRole + 3;

const char PROJECTSDIRECTORYROOT_ID[] = "A.Projects";
const char C_FOLDERNAVIGATIONWIDGET[] = "ProjectExplorer.FolderNavigationWidget";

const char kSettingsBase[] = "FolderNavigationWidget.";
const char kHiddenFilesKey[] = ".HiddenFilesFilter";
const char kSyncKey[] = ".SyncWithEditor";
const char kShowBreadCrumbs[] = ".ShowBreadCrumbs";
const char kSyncRootWithEditor[] = ".SyncRootWithEditor";
const char kShowFoldersOnTop[] = ".ShowFoldersOnTop";

const char ADDNEWFILE[] = "QtCreator.FileSystem.AddNewFile";
const char RENAMEFILE[] = "QtCreator.FileSystem.RenameFile";
const char REMOVEFILE[] = "QtCreator.FileSystem.RemoveFile";

namespace Core {

static FolderNavigationWidgetFactory *m_instance = nullptr;
static QList<FolderNavigationWidgetFactory::RootDirectory> m_rootDirectories;
static FilePath m_fallbackSyncFilePath;

FolderNavigationWidgetFactory *FolderNavigationWidgetFactory::instance()
{
    return m_instance;
}

namespace Internal {

// Call delayLayoutOnce to delay reporting the new heightForWidget by the double-click interval.
// Call setScrollBarOnce to set a scroll bar's value once during layouting (where heightForWidget
// is called).
class DelayedFileCrumbLabel : public FileCrumbLabel
{
public:
    DelayedFileCrumbLabel(QWidget *parent) : FileCrumbLabel(parent) {}

    int immediateHeightForWidth(int w) const;
    int heightForWidth(int w) const final;
    void delayLayoutOnce();
    void setScrollBarOnce(QScrollBar *bar, int value);

private:
    void setScrollBarOnce() const;

    QPointer<QScrollBar> m_bar;
    int m_barValue = 0;
    bool m_delaying = false;
};

// FolderNavigationModel: Shows path as tooltip and version control state as foreground color.
class FolderNavigationModel : public FileSystemModel
{
public:
    explicit FolderNavigationModel(QObject *parent = nullptr);
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const final;
    Qt::DropActions supportedDragActions() const final;
    Qt::ItemFlags flags(const QModelIndex &index) const final;
    bool setData(const QModelIndex &index, const QVariant &value, int role) final;

    void setRootDir(const Utils::FilePath &rootDir);
    void updateVCStatusFor(const Utils::FilePath &root, const QStringList &files);

private:
    Utils::FilePath m_rootDir;
};

class FolderNavigationTreeView final : public NavigationTreeView
{
public:
    using NavigationTreeView::NavigationTreeView;

    void setCurrentIndexWithoutModifiers(const QModelIndex &index)
    {
        GuardLocker locker(m_programmaticSelection);
        setCurrentIndex(index);
    }

private:
    QItemSelectionModel::SelectionFlags selectionCommand(const QModelIndex &index,
                                                         const QEvent *event) const override
    {
        if (m_programmaticSelection.isLocked())
            return QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows;
        return NavigationTreeView::selectionCommand(index, event);
    }

    Guard m_programmaticSelection;
};


FolderNavigationModel::FolderNavigationModel(QObject *parent) : FileSystemModel(parent)
{
    connect(VcsManager::instance(), &VcsManager::updateFileState,
            this, &FolderNavigationModel::updateVCStatusFor);
}

void FolderNavigationModel::setRootDir(const Utils::FilePath &rootDir)
{
    if (rootDir == m_rootDir)
        return;

    m_rootDir = rootDir;

    if (rootDir.isEmpty())
        return;

    VcsManager::monitorDirectory(m_rootDir, true);
}

void FolderNavigationModel::updateVCStatusFor(const FilePath &rootDir, const QStringList &files)
{
    if ((m_rootDir != rootDir) && !m_rootDir.isChildOf(rootDir))
        return;

    for (const QString &fileName : files) {
        const QModelIndex idx = index(rootDir.pathAppended(fileName));
        if (QTC_GUARD(idx.isValid()))
            emit dataChanged(idx, idx, {Qt::ForegroundRole});
    }
}

QVariant FolderNavigationModel::data(const QModelIndex &index, int role) const
{
    if (role == Qt::ToolTipRole) {
        const FilePath fp = filePath(index);
        QString tooltip = fp.toUserOutput();
        const VcsFileState state = VcsManager::fileState(fp);
        if (state != VcsFileState::Unknown)
            tooltip += "<p>" + VcsManager::fileStateDescription(state);
        return tooltip;
    } else if (role == Qt::ForegroundRole) {
        return VcsManager::fileStateColor(VcsManager::fileState(filePath(index)));
    }

    return FileSystemModel::data(index, role);
}

Qt::DropActions FolderNavigationModel::supportedDragActions() const
{
    return Qt::MoveAction;
}

Qt::ItemFlags FolderNavigationModel::flags(const QModelIndex &index) const
{
    if (index.isValid() && index.parent().isValid())
        return FileSystemModel::flags(index) | Qt::ItemIsEditable;
    return FileSystemModel::flags(index);
}

bool FolderNavigationModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    QTC_ASSERT(index.isValid() && parent(index).isValid() && index.column() == 0
                   && role == Qt::EditRole && value.canConvert<QString>(),
               return false);
    const FilePath beforeFilePath = filePath(index);
    const FilePath afterFilePath = filePath(parent(index)).pathAppended(value.toString());
    if (beforeFilePath == afterFilePath)
        return false;
    const bool isFile = !isDir(index);
    const HandleIncludeGuards handleGuards = isFile ? HandleIncludeGuards::Yes
                                                    : HandleIncludeGuards::No;
    const bool success = Core::FileUtils::renameFile(beforeFilePath, afterFilePath, handleGuards);
    if (success) {
        informAboutRename(index, value, role);
        if (isFile)
            emit m_instance->fileRenamed(beforeFilePath, afterFilePath);
    }
    return success;
}

static void showOnlyFirstColumn(QTreeView *view)
{
    const int columnCount = view->header()->count();
    for (int i = 1; i < columnCount; ++i)
        view->setColumnHidden(i, true);
}

static bool isChildOf(const QModelIndex &index, const QModelIndex &parent)
{
    if (index == parent)
        return true;
    QModelIndex current = index;
    while (current.isValid()) {
        current = current.parent();
        if (current == parent)
            return true;
    }
    return false;
}

} // namespace Internal

using namespace Internal;

class FolderItemDelegate final : public QStyledItemDelegate
{
public:
    FolderItemDelegate(QObject *parent = nullptr)
        : QStyledItemDelegate(parent)
    {}

    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const final
    {
        QStyledItemDelegate::initStyleOption(option, index);
        option->palette.setColor(QPalette::HighlightedText, option->palette.color(QPalette::Text));
    }
};

/*!
    \class FolderNavigationWidget

    Shows a file system tree, with the root directory selectable from a dropdown.

    \internal
*/
FolderNavigationWidget::FolderNavigationWidget(QWidget *parent) : QWidget(parent),
    m_listView(new FolderNavigationTreeView(this)),
    m_fileSystemModel(new FolderNavigationModel(this)),
    m_sortProxyModel(new Utils::FileSystemProxyModel(m_fileSystemModel)),
    m_filterHiddenFilesAction(new QAction(Tr::tr("Show Hidden Files"), this)),
    m_showBreadCrumbsAction(new QAction(Tr::tr("Show Bread Crumbs"), this)),
    m_showFoldersOnTopAction(new QAction(Tr::tr("Show Folders on Top"), this)),
    m_toggleSync(new QToolButton(this)),
    m_toggleRootSync(new QToolButton(this)),
    m_rootSelector(new QComboBox),
    m_crumbLabel(new DelayedFileCrumbLabel(this))
{
    IContext::attach(this, Context(C_FOLDERNAVIGATIONWIDGET));

    m_listView->setItemDelegate(new FolderItemDelegate(m_listView));

    setBackgroundRole(QPalette::Base);
    setAutoFillBackground(true);
    m_sortProxyModel->setSourceModel(m_fileSystemModel);
    m_sortProxyModel->setSortRole(FileSystemModel::FileSortRole);
    m_sortProxyModel->sort(0);
    m_filterHiddenFilesAction->setCheckable(true);
    m_showBreadCrumbsAction->setCheckable(true);
    m_showFoldersOnTopAction->setCheckable(true);
    m_listView->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_listView->setIconSize(QSize(16,16));
    m_listView->setModel(m_sortProxyModel);
    m_listView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_listView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_listView->setDragEnabled(true);
    m_listView->setDragDropMode(QAbstractItemView::DragOnly);
    m_listView->viewport()->installEventFilter(this);
    showOnlyFirstColumn(m_listView);
    setFocusProxy(m_listView);

    auto selectorWidget = new StyledBar(this);
    selectorWidget->setLightColored(true);

    m_crumbLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);

    m_toggleSync->setIcon(Utils::Icons::LINK_TOOLBAR.icon());
    m_toggleSync->setCheckable(true);
    m_toggleSync->setToolTip(Tr::tr("Synchronize with Editor"));

    m_toggleRootSync->setIcon(Utils::Icons::LINK.icon());
    m_toggleRootSync->setCheckable(true);
    m_toggleRootSync->setToolTip(Tr::tr("Synchronize Root Directory with Editor"));

    m_rootSelector->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);

    using namespace Layouting;
    Row {
        m_rootSelector,
        m_toggleRootSync,
        noMargin, spacing(0),
    }.attachTo(selectorWidget);

    Column {
        selectorWidget,
        Widget {
            bindTo(&m_crumbContainer),
            Column {
                Column {
                    m_crumbLabel,
                    customMargins(4, 4, 4, 4),
                },
                hr,
                noMargin, spacing(0),
            },
        },
        m_listView,
        noMargin, spacing(0),
    }.attachTo(this);

    setHiddenFilesFilter(false);
    setShowBreadCrumbs(true);
    setShowFoldersOnTop(true);

    // connections
    connect(EditorManager::instance(), &EditorManager::currentEditorChanged,
            this, &FolderNavigationWidget::handleCurrentEditorChanged);
    connect(m_listView, &QAbstractItemView::activated, this, [this](const QModelIndex &index) {
        const QModelIndexList selected = selectedSourceIndexes();
        if (selected.size() > 1) {
            for (const QModelIndex &sourceIndex : selected)
                openItem(sourceIndex);
        } else {
            openItem(m_sortProxyModel->mapToSource(index));
        }
    });
    // Delay updating crumble path by event loop cylce, because that can scroll, which doesn't
    // work well when done directly in currentChanged (the wrong item can get highlighted).
    // We cannot use Qt::QueuedConnection directly, because the QModelIndex could get invalidated
    // in the meantime, so use a queued invokeMethod instead.
    connect(m_listView->selectionModel(),
            &QItemSelectionModel::currentChanged,
            this,
            [this](const QModelIndex &index) {
                const QModelIndex sourceIndex = m_sortProxyModel->mapToSource(index);
                const auto filePath = m_fileSystemModel->filePath(sourceIndex);
                QMetaObject::invokeMethod(this, [this, filePath] { setCrumblePath(filePath); },
                                          Qt::QueuedConnection);
            });
    connect(m_crumbLabel, &FileCrumbLabel::pathClicked, this, [this](const FilePath &path) {
        const FilePath rootFilePath = m_fileSystemModel->filePath(
            m_sortProxyModel->mapToSource(m_listView->rootIndex()));
        if (path != rootFilePath && !path.isChildOf(rootFilePath))
            selectBestRootForFile(path);
        selectFile(path);
    });
    connect(m_filterHiddenFilesAction,
            &QAction::toggled,
            this,
            &FolderNavigationWidget::setHiddenFilesFilter);
    connect(m_showBreadCrumbsAction,
            &QAction::toggled,
            this,
            &FolderNavigationWidget::setShowBreadCrumbs);
    connect(m_showFoldersOnTopAction,
            &QAction::toggled,
            this,
            &FolderNavigationWidget::setShowFoldersOnTop);
    connect(m_toggleSync,
            &QAbstractButton::clicked,
            this,
            &FolderNavigationWidget::toggleAutoSynchronization);
    connect(m_toggleRootSync, &QAbstractButton::clicked,
            this, [this] { setRootAutoSynchronization(!m_rootAutoSync); });
    connect(VcsManager::instance(), &VcsManager::topicChanged, this,
            [this](const FilePath &repository) {
        for (int i = 0; i < m_rootSelector->count(); ++i) {
            FilePath topLevel;
            VcsManager::findVersionControlForDirectory(
                m_rootSelector->itemData(i, PATH_ROLE).value<FilePath>(), &topLevel);
            if (topLevel == repository) {
                updateRootTopic();
                return;
            }
        }
    });
    connect(m_rootSelector, &QComboBox::currentIndexChanged, this, [this](int index) {
        const auto directory = m_rootSelector->itemData(index, PATH_ROLE).value<FilePath>();
        setRootDirectory(directory);
        const QModelIndex rootIndex = m_sortProxyModel->mapToSource(m_listView->rootIndex());
        const QModelIndex fileIndex = m_sortProxyModel->mapToSource(m_listView->currentIndex());
        if (!isChildOf(fileIndex, rootIndex))
            selectFile(directory);
    });

    setAutoSynchronization(true);
    setRootAutoSynchronization(true);
}

void FolderNavigationWidget::toggleAutoSynchronization()
{
    setAutoSynchronization(!m_autoSync);
}

void FolderNavigationWidget::setShowBreadCrumbs(bool show)
{
    m_showBreadCrumbsAction->setChecked(show);
    m_crumbContainer->setVisible(show);
}

void FolderNavigationWidget::setShowFoldersOnTop(bool onTop)
{
    m_showFoldersOnTopAction->setChecked(onTop);
    m_sortProxyModel->setSortRole(onTop ? int(FileSystemModel::FileSortRole)
                                        : int(FileSystemModel::FileNameRole));
}

static bool itemLessThan(QComboBox *combo,
                         int index,
                         const FolderNavigationWidgetFactory::RootDirectory &directory)
{
    return combo->itemData(index, SORT_ROLE).toInt() < directory.sortValue
           || (combo->itemData(index, SORT_ROLE).toInt() == directory.sortValue
               && combo->itemData(index, ROOT_NAME_ROLE).toString() < directory.displayName);
}

void FolderNavigationWidget::insertRootDirectory(
    const FolderNavigationWidgetFactory::RootDirectory &directory, bool isProjectDirectory)
{
    // Find existing. Do not remove yet, to not mess up the current selection.
    int previousIndex = 0;
    while (previousIndex < m_rootSelector->count()
           && m_rootSelector->itemData(previousIndex, ID_ROLE).toString() != directory.id)
        ++previousIndex;
    // Insert sorted.
    int index = 0;
    while (index < m_rootSelector->count() && itemLessThan(m_rootSelector, index, directory))
        ++index;
    m_rootSelector->insertItem(index, directory.displayName);
    if (index <= previousIndex) // item was inserted, update previousIndex
        ++previousIndex;
    m_rootSelector->setItemData(index, QVariant::fromValue(directory.path), PATH_ROLE);
    m_rootSelector->setItemData(index, directory.id, ID_ROLE);
    m_rootSelector->setItemData(index, directory.sortValue, SORT_ROLE);
    m_rootSelector->setItemData(index, directory.path.toUserOutput(), Qt::ToolTipRole);
    m_rootSelector->setItemIcon(index, directory.icon);
    m_rootSelector->setItemData(index, directory.displayName, ROOT_NAME_ROLE);
    delete m_rootTopicOwners.take(directory.id);
    if (m_rootSelector->currentIndex() == index)
        setRootDirectory(directory.path);
    if (m_rootSelector->currentIndex() == previousIndex)
        m_rootSelector->setCurrentIndex(index);
    if (previousIndex < m_rootSelector->count())
        m_rootSelector->removeItem(previousIndex);
    updateRootTopic();
    if (EditorManager::currentEditor()) {
        if (m_autoSync) // we might find a better root for current selection now
            handleCurrentEditorChanged(EditorManager::currentEditor());
    } else if (m_rootAutoSync && isProjectDirectory) {
        // assume the new root is better (e.g. because a project was opened)
        m_rootSelector->setCurrentIndex(index);
    }
}

void FolderNavigationWidget::removeRootDirectory(const QString &id)
{
    for (int i = 0; i < m_rootSelector->count(); ++i) {
        if (m_rootSelector->itemData(i, ID_ROLE).toString() == id) {
            delete m_rootTopicOwners.take(id);
            m_rootSelector->removeItem(i);
            break;
        }
    }
    if (m_autoSync) // we might need to find a new root for current selection
        handleCurrentEditorChanged(EditorManager::currentEditor());
}

void FolderNavigationWidget::addNewItem()
{
    const QModelIndex current = m_sortProxyModel->mapToSource(m_listView->currentIndex());
    if (!current.isValid())
        return;
    const FilePath filePath = m_fileSystemModel->filePath(current);
    const FilePath path = filePath.isDir() ? filePath : filePath.parentDir();
    ICore::showNewItemDialog(Tr::tr("New File", "Title of dialog"),
                             Utils::filtered(IWizardFactory::allWizardFactories(),
                                             Utils::equal(&IWizardFactory::kind,
                                                          IWizardFactory::FileWizard)),
                             path);
}

void FolderNavigationWidget::editCurrentItem()
{
    const QModelIndex current = m_listView->currentIndex();
    if (m_listView->model()->flags(current) & Qt::ItemIsEditable)
        m_listView->edit(current);
}

void FolderNavigationWidget::removeSelectedItems()
{
    FilePaths filePaths;
    FilePaths dirPaths;
    for (const QModelIndex &index : selectedSourceIndexes()) {
        const FilePath filePath = m_fileSystemModel->filePath(index);
        if (m_fileSystemModel->isDir(index))
            dirPaths.append(filePath);
        else
            filePaths.append(filePath);
    }
    const int count = int(filePaths.size() + dirPaths.size());
    if (count == 0)
        return;

    if (count == 1) {
        RemoveFileDialog dialog(filePaths.isEmpty() ? dirPaths.first() : filePaths.first());
        dialog.setDeleteFileVisible(false);
        if (dialog.exec() != QDialog::Accepted)
            return;
    } else {
        QMessageBox box(QMessageBox::Question,
                        Tr::tr("Remove Items"),
                        Tr::tr("Remove these %n items from the file system?", nullptr, count),
                        QMessageBox::Yes | QMessageBox::No,
                        ICore::dialogParent());
        box.setDetailedText(Utils::transform(filePaths + dirPaths, &FilePath::toUserOutput)
                                .join('\n'));
        if (box.exec() != QMessageBox::Yes)
            return;
    }

    for (const FilePath &filePath : std::as_const(filePaths)) {
        emit m_instance->aboutToRemoveFile(filePath);
        DocumentManager::expectFileChange(filePath);
    }
    // One call, so that version control asks about the whole set at once.
    FileUtils::removeFiles(filePaths, true /*delete from disk*/);
    for (const FilePath &filePath : std::as_const(filePaths))
        DocumentManager::unexpectFileChange(filePath);

    for (const FilePath &dirPath : std::as_const(dirPaths)) {
        const Result<> result = dirPath.removeRecursively();
        if (!result)
            QMessageBox::critical(ICore::dialogParent(), Tr::tr("Error"), result.error());
    }
}

QList<QModelIndex> FolderNavigationWidget::selectedSourceIndexes() const
{
    QList<QModelIndex> result;
    for (const QModelIndex &index : m_listView->selectionModel()->selectedRows()) {
        const QModelIndex sourceIndex = m_sortProxyModel->mapToSource(index);
        if (sourceIndex.isValid())
            result.append(sourceIndex);
    }
    return result;
}

void FolderNavigationWidget::syncWithFilePath(const FilePath &filePath)
{
    if (filePath.isEmpty())
        return;
    if (m_rootAutoSync)
        selectBestRootForFile(filePath);
    selectFile(filePath);
}

bool FolderNavigationWidget::eventFilter(QObject *obj, QEvent *event)
{
    if (obj == m_listView->viewport()) {
        if (event->type() == QEvent::MouseButtonPress) {
            // select the current root when clicking outside any other item
            auto me = static_cast<QMouseEvent *>(event);
            const QModelIndex index = m_listView->indexAt(me->pos());
            if (!index.isValid())
                m_listView->setCurrentIndexWithoutModifiers(m_listView->rootIndex());
        }
    }
    return false;
}

bool FolderNavigationWidget::autoSynchronization() const
{
    return m_autoSync;
}

void FolderNavigationWidget::setAutoSynchronization(bool sync)
{
    m_toggleSync->setChecked(sync);
    m_toggleRootSync->setEnabled(sync);
    m_toggleRootSync->setChecked(sync ? m_rootAutoSync : false);
    if (sync == m_autoSync)
        return;
    m_autoSync = sync;
    if (m_autoSync)
        handleCurrentEditorChanged(EditorManager::currentEditor());
}

void FolderNavigationWidget::setRootAutoSynchronization(bool sync)
{
    m_toggleRootSync->setChecked(sync);
    if (sync == m_rootAutoSync)
        return;
    m_rootAutoSync = sync;
    if (m_rootAutoSync)
        handleCurrentEditorChanged(EditorManager::currentEditor());
}

void FolderNavigationWidget::handleCurrentEditorChanged(IEditor *editor)
{
    if (!m_autoSync || !editor || editor->document()->filePath().isEmpty()
            || editor->document()->isTemporary())
        return;
    syncWithFilePath(editor->document()->filePath());
}

void FolderNavigationWidget::selectBestRootForFile(const FilePath &filePath)
{
    const int bestRootIndex = bestRootForFile(filePath);
    m_rootSelector->setCurrentIndex(bestRootIndex);
}

void FolderNavigationWidget::selectFile(const FilePath &filePath)
{
    const QModelIndex fileIndex = m_sortProxyModel->mapFromSource(
        m_fileSystemModel->index(filePath));
    if (fileIndex.isValid() || filePath.isEmpty() /* Computer root */) {
        // TODO This only scrolls to the right position if all directory contents are loaded.
        // Unfortunately listening to directoryLoaded was still not enough (there might also
        // be some delayed sorting involved?).
        // Use magic timer for scrolling.
        m_listView->setCurrentIndexWithoutModifiers(fileIndex);
        QTimer::singleShot(200, this, [this, filePath] {
            const QModelIndex fileIndex = m_sortProxyModel->mapFromSource(
                m_fileSystemModel->index(filePath));
            if (fileIndex == m_listView->rootIndex()) {
                m_listView->horizontalScrollBar()->setValue(0);
                m_listView->verticalScrollBar()->setValue(0);
            } else {
                m_listView->scrollTo(fileIndex);
            }
            setCrumblePath(filePath);
        });
    } else {
        // Path not yet populated in the async model. Walk up to the deepest
        // ancestor that is already in the index and trigger a fetch there,
        // then retry once the relevant directory is loaded.
        FilePath ancestor = filePath.parentDir();
        while (ancestor != filePath) {
            const QModelIndex ancestorIndex = m_fileSystemModel->index(ancestor);
            if (ancestorIndex.isValid()) {
                if (m_fileSystemModel->canFetchMore(ancestorIndex))
                    m_fileSystemModel->fetchMore(ancestorIndex);
                break;
            }
            const FilePath next = ancestor.parentDir();
            if (next == ancestor)
                break;
            ancestor = next;
        }
        auto *conn = new QMetaObject::Connection;
        *conn = connect(m_fileSystemModel,
                        &FileSystemModel::directoryLoaded,
                        this,
                        [this, filePath, conn](const Utils::FilePath &loaded) {
                            if (filePath.isChildOf(loaded) || loaded == filePath.parentDir()) {
                                disconnect(*conn);
                                delete conn;
                                selectFile(filePath);
                            }
                        });
    }
}

void FolderNavigationWidget::updateRootTopic()
{
    const int current = m_rootSelector->currentIndex();

    for (int i = 0; i < m_rootSelector->count(); ++i) {
        QString name = m_rootSelector->itemData(i, ROOT_NAME_ROLE).toString();
        if (name.isEmpty())
            continue;
        const FilePath directory = m_rootSelector->itemData(i, PATH_ROLE).value<FilePath>();
        FilePath repository;
        IVersionControl *vcs = VcsManager::findVersionControlForDirectory(directory, &repository);
        const QString topic = vcs ? vcs->vcsTopic(repository).topic : QString();
        if (vcs) {
            const QString id = m_rootSelector->itemData(i, ID_ROLE).toString();
            QObject *&owner = m_rootTopicOwners[id];
            if (!owner)
                owner = new QObject(this);
            vcs->monitorTopic(repository, owner);
        }
        if (!topic.isEmpty())
            name += " [" + topic + ']';
        if (m_rootSelector->itemText(i) != name)
            m_rootSelector->setItemText(i, name);
        QString tooltip = directory.toUserOutput();
        if (!topic.isEmpty())
            tooltip += " [" + topic + ']';
        m_rootSelector->setItemData(i, tooltip, Qt::ToolTipRole);
    }

    m_rootSelector->setToolTip(m_rootSelector->itemData(current, Qt::ToolTipRole).toString());
}

void FolderNavigationWidget::setRootDirectory(const FilePath &directory)
{
    m_fileSystemModel->setRootPath(directory);
    const QModelIndex rootSource = directory.isEmpty() ? QModelIndex{}
                                                       : m_fileSystemModel->index(directory);
    m_listView->setRootIndex(m_sortProxyModel->mapFromSource(rootSource));
    m_fileSystemModel->setRootDir(directory);

    updateRootTopic();
}

int FolderNavigationWidget::bestRootForFile(const FilePath &filePath)
{
    int index = 0; // Computer is default
    int commonLength = 0;
    for (int i = 1; i < m_rootSelector->count(); ++i) {
        const auto root = m_rootSelector->itemData(i, PATH_ROLE).value<FilePath>();
        if ((filePath == root || filePath.isChildOf(root))
            && root.toFSPathString().size() > commonLength) {
            index = i;
            commonLength = root.toFSPathString().size();
        }
    }
    return index;
}

void FolderNavigationWidget::openItem(const QModelIndex &index)
{
    QTC_ASSERT(index.isValid(), return);
    // signal "activate" is also sent when double-clicking folders
    // but we don't want to do anything in that case
    if (m_fileSystemModel->isDir(index))
        return;
    EditorManager::openEditor(m_fileSystemModel->filePath(index), {}, EditorManager::AllowExternalEditor);
}

void FolderNavigationWidget::createNewFolder(const QModelIndex &parent)
{
    static const QString baseName = Tr::tr("New Folder");
    // find non-existing name
    const QDir dir(m_fileSystemModel->filePath(parent).toFSPathString());
    const QSet<FilePath> existingItems
        = Utils::transform<QSet>(dir.entryList({baseName + '*'}, QDir::AllEntries),
                                 &FilePath::fromString);
    const FilePath name = Utils::makeUniquelyNumbered(FilePath::fromString(baseName),
                                                   existingItems);
    // create directory and edit
    const QModelIndex index = m_sortProxyModel->mapFromSource(
        m_fileSystemModel->mkdir(parent, name.fileName()));
    if (!index.isValid())
        return;
    m_listView->setCurrentIndexWithoutModifiers(index);
    m_listView->edit(index);
}

void FolderNavigationWidget::setCrumblePath(const FilePath &filePath)
{
    const QModelIndex index = m_fileSystemModel->index(filePath);
    const int width = m_crumbLabel->width();
    const int previousHeight = m_crumbLabel->immediateHeightForWidth(width);
    m_crumbLabel->setPath(filePath);
    const int currentHeight = m_crumbLabel->immediateHeightForWidth(width);
    const int diff = currentHeight - previousHeight;
    if (diff != 0 && m_crumbLabel->isVisible()) {
        // try to fix scroll position, otherwise delay layouting
        QScrollBar *bar = m_listView->verticalScrollBar();
        const int newBarValue = bar ? bar->value() + diff : 0;
        const QRect currentItemRect = m_listView->visualRect(index);
        const int currentItemVStart = currentItemRect.y();
        const int currentItemVEnd = currentItemVStart + currentItemRect.height();
        const bool currentItemStillVisibleAsBefore = (diff < 0 || currentItemVStart > diff
                                                      || currentItemVEnd <= 0);
        if (bar && bar->minimum() <= newBarValue && bar->maximum() >= newBarValue
                && currentItemStillVisibleAsBefore) {
            // we need to set the scroll bar when the layout request from the crumble path is
            // handled, otherwise it will flicker
            m_crumbLabel->setScrollBarOnce(bar, newBarValue);
        } else {
            m_crumbLabel->delayLayoutOnce();
        }
    }
}

void FolderNavigationWidget::contextMenuEvent(QContextMenuEvent *ev)
{
    QMenu menu;
    // Open current item
    const QModelIndex current = m_sortProxyModel->mapToSource(m_listView->currentIndex());
    const bool hasCurrentItem = current.isValid();
    QAction *newFolder = nullptr;
    const bool isDir = m_fileSystemModel->isDir(current);
    const FilePath filePath = hasCurrentItem ? m_fileSystemModel->filePath(current) : FilePath();
    const QList<QModelIndex> selected = selectedSourceIndexes();
    FilePaths selectedPaths = Utils::transform(selected, [this](const QModelIndex &index) {
        return m_fileSystemModel->filePath(index);
    });
    if (selectedPaths.size() < 2)
        selectedPaths = hasCurrentItem ? FilePaths{filePath} : FilePaths{};
    EditorManager::addContextMenuActions(&menu, selectedPaths);
    menu.addSeparator();

    if (hasCurrentItem) {
        menu.addAction(ActionManager::command(ADDNEWFILE)->action());
        newFolder = menu.addAction(Tr::tr("New Folder"));
        if (selected.size() == 1
            && (m_fileSystemModel->flags(current) & Qt::ItemIsEditable)) {
            menu.addAction(ActionManager::command(RENAMEFILE)->action());
        }
        menu.addAction(ActionManager::command(REMOVEFILE)->action());
    }

    menu.addSeparator();
    const QAction *collapseAllAction = menu.addAction(Tr::tr("Collapse All"));

    const QAction *action = menu.exec(ev->globalPos());
    if (!action)
        return;

    ev->accept();
    if (action == newFolder) {
        if (isDir)
            createNewFolder(current);
        else
            createNewFolder(current.parent());
    } else if (action == collapseAllAction) {
        m_listView->collapseAll();
    }
}

bool FolderNavigationWidget::rootAutoSynchronization() const
{
    return m_rootAutoSync;
}

void FolderNavigationWidget::setHiddenFilesFilter(bool filter)
{
    static_cast<Utils::FileSystemProxyModel *>(m_sortProxyModel)->setShowHiddenFiles(filter);
    m_filterHiddenFilesAction->setChecked(filter);
}

bool FolderNavigationWidget::hiddenFilesFilter() const
{
    return m_filterHiddenFilesAction->isChecked();
}

bool FolderNavigationWidget::isShowingBreadCrumbs() const
{
    return m_showBreadCrumbsAction->isChecked();
}

bool FolderNavigationWidget::isShowingFoldersOnTop() const
{
    return m_showFoldersOnTopAction->isChecked();
}

// --------------------FolderNavigationWidgetFactory
FolderNavigationWidgetFactory::FolderNavigationWidgetFactory()
{
    m_instance = this;
    setDisplayName(Tr::tr("File System"));
    setPriority(400);
    setId("File System");
    setActivationSequence(QKeySequence(useMacShortcuts ? Tr::tr("Meta+Y,Meta+F")
                                                       : Tr::tr("Alt+Y,Alt+F")));
    insertRootDirectory({QLatin1String("A.Computer"),
                         0 /*sortValue*/,
                         Tr::tr("Computer"),
                         FilePath(),
                         Icons::DESKTOP_DEVICE_SMALL.icon()});
    insertRootDirectory({QLatin1String("A.Home"),
                         10 /*sortValue*/,
                         Tr::tr("Home"),
                         FilePath::fromString(QDir::homePath()),
                         Utils::Icons::HOME.icon()});
    updateProjectsDirectoryRoot();
    connect(DocumentManager::instance(),
            &DocumentManager::projectsDirectoryChanged,
            this,
            &FolderNavigationWidgetFactory::updateProjectsDirectoryRoot);
    registerActions();
}

NavigationView FolderNavigationWidgetFactory::createWidget()
{
    auto fnw = new FolderNavigationWidget;
    for (const RootDirectory &root : std::as_const(m_rootDirectories))
        fnw->insertRootDirectory(root);
    connect(this,
            &FolderNavigationWidgetFactory::rootDirectoryAdded,
            fnw,
            &FolderNavigationWidget::insertRootDirectory);
    connect(this,
            &FolderNavigationWidgetFactory::rootDirectoryRemoved,
            fnw,
            &FolderNavigationWidget::removeRootDirectory);
    connect(this, &FolderNavigationWidgetFactory::syncWithFilePathRequested,
            fnw, [fnw](const FilePath &filePath) {
                if (fnw->autoSynchronization())
                    fnw->syncWithFilePath(filePath);
            });
    if (!EditorManager::currentDocument() && !m_fallbackSyncFilePath.isEmpty())
        fnw->syncWithFilePath(m_fallbackSyncFilePath);

    NavigationView n;
    n.widget = fnw;
    auto filter = new QToolButton;
    filter->setIcon(Utils::Icons::FILTER.icon());
    filter->setToolTip(Tr::tr("Options"));
    filter->setPopupMode(QToolButton::InstantPopup);
    filter->setProperty(StyleHelper::C_NO_ARROW, true);
    auto filterMenu = new QMenu(filter);
    filterMenu->addAction(fnw->m_filterHiddenFilesAction);
    filterMenu->addAction(fnw->m_showBreadCrumbsAction);
    filterMenu->addAction(fnw->m_showFoldersOnTopAction);
    filter->setMenu(filterMenu);
    n.dockToolBarWidgets << filter << fnw->m_toggleSync;
    return n;
}

const bool kHiddenFilesDefault = false;
const bool kAutoSyncDefault = true;
const bool kShowBreadCrumbsDefault = true;
const bool kRootAutoSyncDefault = true;
const bool kShowFoldersOnTopDefault = true;

void FolderNavigationWidgetFactory::saveSettings(QtcSettings *settings,
                                                 int position,
                                                 QWidget *widget)
{
    auto fnw = qobject_cast<FolderNavigationWidget *>(widget);
    QTC_ASSERT(fnw, return);
    const Key base = numberedKey(kSettingsBase, position);
    settings->setValueWithDefault(base + kHiddenFilesKey,
                                  fnw->hiddenFilesFilter(),
                                  kHiddenFilesDefault);
    settings->setValueWithDefault(base + kSyncKey, fnw->autoSynchronization(), kAutoSyncDefault);
    settings->setValueWithDefault(base + kShowBreadCrumbs,
                                  fnw->isShowingBreadCrumbs(),
                                  kShowBreadCrumbsDefault);
    settings->setValueWithDefault(base + kSyncRootWithEditor,
                                  fnw->rootAutoSynchronization(),
                                  kRootAutoSyncDefault);
    settings->setValueWithDefault(base + kShowFoldersOnTop,
                                  fnw->isShowingFoldersOnTop(),
                                  kShowFoldersOnTopDefault);
}

void FolderNavigationWidgetFactory::restoreSettings(QtcSettings *settings, int position, QWidget *widget)
{
    auto fnw = qobject_cast<FolderNavigationWidget *>(widget);
    QTC_ASSERT(fnw, return);
    const Key base = numberedKey(kSettingsBase, position);
    fnw->setHiddenFilesFilter(settings->value(base + kHiddenFilesKey, kHiddenFilesDefault).toBool());
    fnw->setAutoSynchronization(settings->value(base + kSyncKey, kAutoSyncDefault).toBool());
    fnw->setShowBreadCrumbs(
        settings->value(base + kShowBreadCrumbs, kShowBreadCrumbsDefault).toBool());
    fnw->setRootAutoSynchronization(
        settings->value(base + kSyncRootWithEditor, kRootAutoSyncDefault).toBool());
    fnw->setShowFoldersOnTop(
        settings->value(base + kShowFoldersOnTop, kShowFoldersOnTopDefault).toBool());
}

void FolderNavigationWidgetFactory::insertRootDirectory(
    const RootDirectory &directory, bool isProjectDirectory)
{
    const int index = rootIndex(directory.id);
    if (index < 0)
        m_rootDirectories.append(directory);
    else
        m_rootDirectories[index] = directory;
    emit m_instance->rootDirectoryAdded(directory, isProjectDirectory);
}

bool FolderNavigationWidgetFactory::hasRootDirectory(const QString &id)
{
    return rootIndex(id) != -1;
}

void FolderNavigationWidgetFactory::removeRootDirectory(const QString &id)
{
    const int index = rootIndex(id);
    QTC_ASSERT(index >= 0, return );
    m_rootDirectories.removeAt(index);
    emit m_instance->rootDirectoryRemoved(id);
}

void FolderNavigationWidgetFactory::setFallbackSyncFilePath(const FilePath &filePath)
{
    m_fallbackSyncFilePath = filePath;
}

void FolderNavigationWidgetFactory::requestSyncWithFilePath(const FilePath &filePath)
{
    if (m_instance)
        emit m_instance->syncWithFilePathRequested(filePath);
}

int FolderNavigationWidgetFactory::rootIndex(const QString &id)
{
    return Utils::indexOf(m_rootDirectories,
                          [id](const RootDirectory &entry) { return entry.id == id; });
}

void FolderNavigationWidgetFactory::updateProjectsDirectoryRoot()
{
    insertRootDirectory({QLatin1String(PROJECTSDIRECTORYROOT_ID),
                         20 /*sortValue*/,
                         Tr::tr("Projects"),
                         DocumentManager::projectsDirectory(),
                         Utils::Icons::PROJECT.icon()});
}

static FolderNavigationWidget *currentFolderNavigationWidget()
{
    return qobject_cast<FolderNavigationWidget *>(ICore::currentContextWidget());
}

void FolderNavigationWidgetFactory::addRootPath(Id id, const QString &displayName, const QIcon &icon, const FilePath &path)
{
    if (path.isDir())
        insertRootDirectory({id.toString(), 0, displayName, path, icon});
}

void FolderNavigationWidgetFactory::removeRootPath(Id id)
{
    removeRootDirectory(id.toString());
}

void FolderNavigationWidgetFactory::registerActions()
{
    const Context context(C_FOLDERNAVIGATIONWIDGET);

    ActionBuilder(this, ADDNEWFILE)
        .setText(Tr::tr("New File..."))
        .setContext(context)
        .addOnTriggered([] {
            if (auto navWidget = currentFolderNavigationWidget())
                navWidget->addNewItem();
        });

    ActionBuilder(this, RENAMEFILE)
        .setText(Tr::tr("Rename..."))
        .setContext(context)
        .addOnTriggered([] {
            if (auto navWidget = currentFolderNavigationWidget())
                navWidget->editCurrentItem();
        });

    ActionBuilder(this, REMOVEFILE)
        .setText(Tr::tr("Remove..."))
        .setContext(context)
        .setDefaultKeySequences({QKeySequence::Delete, QKeySequence::Backspace})
        .addOnTriggered([] {
            if (auto navWidget = currentFolderNavigationWidget())
                navWidget->removeSelectedItems();
        });
}

int DelayedFileCrumbLabel::immediateHeightForWidth(int w) const
{
    return FileCrumbLabel::heightForWidth(w);
}

int DelayedFileCrumbLabel::heightForWidth(int w) const
{
    static const int doubleDefaultInterval = 800;
    static QHash<int, int> oldHeight;
    setScrollBarOnce();
    int newHeight = FileCrumbLabel::heightForWidth(w);
    if (!m_delaying || !oldHeight.contains(w)) {
        oldHeight.insert(w, newHeight);
    } else if (oldHeight.value(w) != newHeight){
        auto that = const_cast<DelayedFileCrumbLabel *>(this);
        QTimer::singleShot(std::max(2 * QApplication::doubleClickInterval(), doubleDefaultInterval),
                           that,
                           [that, w, newHeight] {
                               oldHeight.insert(w, newHeight);
                               that->m_delaying = false;
                               that->updateGeometry();
                           });
    }
    return oldHeight.value(w);
}

void DelayedFileCrumbLabel::delayLayoutOnce()
{
    m_delaying = true;
}

void DelayedFileCrumbLabel::setScrollBarOnce(QScrollBar *bar, int value)
{
    m_bar = bar;
    m_barValue = value;
}

void DelayedFileCrumbLabel::setScrollBarOnce() const
{
    if (!m_bar)
        return;
    auto that = const_cast<DelayedFileCrumbLabel *>(this);
    that->m_bar->setValue(m_barValue);
    that->m_bar.clear();
}

} // namespace ProjectExplorer

#ifdef WITH_TESTS

namespace Core {

class FolderNavigationWidgetTest final : public QObject
{
    Q_OBJECT

private slots:
    void testFileSystemSynchronization_data()
    {
        QTest::addColumn<Qt::KeyboardModifiers>("modifiers");
        QTest::newRow("none") << Qt::KeyboardModifiers{};
        QTest::newRow("control") << Qt::KeyboardModifiers(Qt::ControlModifier);
        QTest::newRow("control-alt")
            << Qt::KeyboardModifiers(Qt::ControlModifier | Qt::AltModifier);
        QTest::newRow("shift") << Qt::KeyboardModifiers(Qt::ShiftModifier);
        QTest::newRow("control-shift")
            << Qt::KeyboardModifiers(Qt::ControlModifier | Qt::ShiftModifier);
    }

    void testFileSystemSynchronization()
    {
        QFETCH(Qt::KeyboardModifiers, modifiers);
        TemporaryDirectory directory("filesystem-sync");
        QVERIFY(directory.isValid());
        const FilePath source = directory.filePath("test.cpp");
        const FilePath header = directory.filePath("test.h");
        const FilePath after = directory.filePath("test.m");
        QVERIFY(source.writeFileContents("source"));
        QVERIFY(header.writeFileContents("header"));
        QVERIFY(after.writeFileContents("after"));

        FolderNavigationWidget widget;
        widget.setAutoSynchronization(false);
        widget.insertRootDirectory({"computer", 0, "Computer", {}, {}}, false);
        widget.insertRootDirectory({"test", 1, "Test", directory.path(), {}}, false);
        widget.show();
        auto tree = widget.findChild<QTreeView *>();
        QVERIFY(tree);
        const auto filePathOf = [](const QModelIndex &index) {
            return index.data(FileSystemModel::FilePathRole).value<FilePath>();
        };
        const auto selectedFilePaths = [tree, &filePathOf] {
            QSet<FilePath> result;
            for (const QModelIndex &index : tree->selectionModel()->selectedRows())
                result.insert(filePathOf(index));
            return result;
        };
        widget.syncWithFilePath(source);
        QTRY_COMPARE(filePathOf(tree->currentIndex()), source);
        QTRY_VERIFY(tree->visualRect(tree->currentIndex()).isValid());
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, {},
                          tree->visualRect(tree->currentIndex()).center());
        for (const FilePath &path : {header, source, header}) {
            QTest::keyPress(widget.windowHandle(), Qt::Key_F35, modifiers);
            const QScopeGuard releaseKey([&widget, modifiers] {
                QTest::keyRelease(widget.windowHandle(), Qt::Key_F35, modifiers);
            });
            const Qt::KeyboardModifiers held = QApplication::keyboardModifiers();
            widget.syncWithFilePath(path);
            const FilePath current = filePathOf(tree->currentIndex());
            QCOMPARE(held, modifiers);
            QCOMPARE(current, path);
            const QSet<FilePath> expectedSelection{path};
            QCOMPARE(selectedFilePaths(), expectedSelection);
        }

        QTest::keyClick(tree, Qt::Key_Down, Qt::ShiftModifier);
        const QSet<FilePath> expectedShiftSelection{header, after};
        QCOMPARE(selectedFilePaths(), expectedShiftSelection);
    }

};

QObject *createFolderNavigationWidgetTest()
{
    return new FolderNavigationWidgetTest;
}

} // namespace Core

#include "foldernavigationwidget.moc"
#endif
