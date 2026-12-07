// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "projectmodels.h"

#include "buildsystem.h"
#include "project.h"
#include "projectnodes.h"
#include "projectexplorer.h"
#include "projectexplorertr.h"
#include "projectmanager.h"
#include "projecttree.h"
#include "target.h"

#include <coreplugin/documentmanager.h>
#include <coreplugin/icore.h>
#include <coreplugin/iversioncontrol.h>
#include <coreplugin/session.h>
#include <coreplugin/vcsmanager.h>

#include <utils/algorithm.h>
#include <utils/dropsupport.h>
#include <utils/environment.h>
#include <utils/fsengine/fileiconprovider.h>
#include <utils/pathchooser.h>
#include <utils/qtcassert.h>
#include <utils/qtcprocess.h>
#include <utils/stringutils.h>
#include <utils/theme/theme.h>
#include <utils/utilsicons.h>

#include <QButtonGroup>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QLabel>
#include <QLoggingCategory>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QRadioButton>
#include <QVBoxLayout>

#include <functional>
#include <iterator>
#include <tuple>
#include <vector>

using namespace Core;
using namespace Utils;

namespace ProjectExplorer::Internal {

static Q_LOGGING_CATEGORY(projectModelLog, "qtc.pm.projectModel", QtWarningMsg)
static Q_LOGGING_CATEGORY(projectModelTimingLog, "qtc.pm.projectModelTiming", QtWarningMsg)

/// An output iterator whose assignment operator appends a clone of the operand to the list of
/// children of the WrapperNode passed to the constructor.
class Appender
{
public:
    using iterator_category = std::output_iterator_tag;
    using value_type = void;
    using difference_type = void;
    using pointer = void;
    using reference = void;

    explicit Appender(WrapperNode *parent) : m_parent(parent) {}

    Appender &operator=(const WrapperNode *node)
    {
        if (node)
            m_parent->appendClone(*node);
        return *this;
    }

    Appender &operator*() { return *this; }
    Appender &operator++() { return *this; }
    Appender &operator++(int) { return *this; }

private:
    WrapperNode *m_parent;
};

static bool compareNodes(const Node *n1, const QString &displayName1,
                         const Node *n2, const QString &displayName2)
{
    if (n1->priority() > n2->priority())
        return true;
    if (n1->priority() < n2->priority())
        return false;

    const int displayNameResult = caseFriendlyCompare(displayName1, displayName2);
    if (displayNameResult != 0)
        return displayNameResult < 0;

    const int filePathResult = caseFriendlyCompare(n1->filePath().toUrlishString(),
                                 n2->filePath().toUrlishString());
    return filePathResult < 0;
}

bool compareNodes(const Node *n1, const Node *n2)
{
    return compareNodes(n1, n1->displayName(), n2, n2->displayName());
}

static bool sortWrapperNodes(const WrapperNode *w1, const WrapperNode *w2)
{
    return compareNodes(w1->node(), w1->displayName(), w2->node(), w2->displayName());
}

/// Sorts the children of `parent` by display name, asking each of them for it once.
///
/// The comparison needs the name of both sides, and a node builds that out of its
/// file path every time it is asked: find the last '/', copy what follows. A sort
/// asks each node for it as often as it compares it, so the same name is built
/// over and over. The names cannot change while the sort runs, so gathering them
/// up front answers every comparison from the same work.
static void sortChildrenByName(WrapperNode *parent)
{
    QHash<const WrapperNode *, QString> displayNames;
    displayNames.reserve(parent->childCount());
    parent->forFirstLevelChildren([&displayNames](WrapperNode *child) {
        displayNames.insert(child, child->displayName());
    });

    parent->sortChildren([&displayNames](const WrapperNode *w1, const WrapperNode *w2) {
        return compareNodes(w1->node(), displayNames.value(w1),
                            w2->node(), displayNames.value(w2));
    });
}

static void sortWrapperNodesRecursively(WrapperNode *parent)
{
    sortChildrenByName(parent);
    parent->forFirstLevelChildren(&sortWrapperNodesRecursively);
}

/// Appends to `dest` clones of children of `first` and `second`, removing duplicates (recursively).
///
/// \param first, second
///   Nodes with children sorted by sortWrapperNodes.
/// \param dest
///   Node to which to append clones of children of `first` and `second`, with duplicates removed.
static void appendMergedChildren(const WrapperNode *first, const WrapperNode *second, WrapperNode *dest)
{
    setUnionMerge(first->begin(), first->end(),
                  second->begin(), second->end(),
                  Appender(dest),
                  [dest](const WrapperNode *childOfFirst, const WrapperNode *childOfSecond)
                  -> const WrapperNode * {
                      if (childOfSecond->hasChildren()) {
                          if (childOfFirst->hasChildren()) {
                              WrapperNode *mergeResult = new WrapperNode(childOfFirst->node());
                              dest->appendChild(mergeResult);
                              appendMergedChildren(childOfFirst, childOfSecond, mergeResult);
                              // mergeResult has already been appended to the parent's list of
                              // children -- there's no need for the Appender to do it again.
                              // That's why we return a null pointer.
                              return nullptr;
                          } else {
                              return childOfSecond;
                          }
                      } else {
                          return childOfFirst;
                      }
                  },
                  sortWrapperNodes);
}

/// Given a node `parent` with children sorted by the criteria defined in sortWrapperNodes(), merge
/// any children that are equal according to those criteria.
static void mergeDuplicates(WrapperNode *parent)
{
    // We assume all descendants of 'parent' are sorted
    int childIndex = 0;
    while (childIndex + 1 < parent->childCount()) {
        const WrapperNode *child = parent->childAt(childIndex);
        const WrapperNode *nextChild = parent->childAt(childIndex + 1);
        Q_ASSERT_X(!sortWrapperNodes(nextChild, child), __func__, "Children are not sorted");
        if (!sortWrapperNodes(child, nextChild)) {
            // child and nextChild must have the same priorities, display names and folder paths.
            // Replace them by a single node 'mergeResult` containing the union of their children.
            auto mergeResult = new WrapperNode(child->node());
            parent->insertChild(childIndex, mergeResult);
            appendMergedChildren(child, nextChild, mergeResult);
            // Now we can remove the original children
            parent->removeChildAt(childIndex + 2);
            parent->removeChildAt(childIndex + 1);
        } else {
            ++childIndex;
        }
    }
}

void WrapperNode::appendClone(const WrapperNode &node)
{
    WrapperNode *clone = new WrapperNode(node.m_node);
    appendChild(clone);
    for (const WrapperNode *child : node)
        clone->appendClone(*child);
}

// "Compress" a tree of folder nodes such that those with exactly one folder node as a child
// are merged into one. This e.g. turns a sequence of FolderNodes "foo" "bar" "baz" into one
// FolderNode named "foo/bar/baz", saving a lot of clicks in the Project View to get to the actual
// files.
void WrapperNode::compress()
{
    qCDebug(projectModelLog) << "visiting node" << m_node << m_node->displayName() << "with"
                             << childCount() << "children";

    // Child nodes need to be compressed first.
    forFirstLevelChildren([](WrapperNode *n) { n->compress(); });

    if (!m_node->isCompressable())
        return;

    // There must be exactly one child node, which has to be of the same type as this node.
    if (childCount() != 1)
        return;
    WrapperNode * const childWrapper = childAt(0);
    const auto subFolder = childWrapper->m_node->asFolderNode();
    if (!subFolder)
        return;
    const bool sameType = (m_node->isFolderNodeType() && subFolder->isFolderNodeType())
                          || (m_node->isProjectNodeType() && subFolder->isProjectNodeType())
                          || (m_node->isVirtualFolderType() && subFolder->isVirtualFolderType());
    if (!sameType)
        return;

    qCDebug(projectModelLog) << "merging sole child node" << childAt(0)->displayName() << "into"
                             << displayName();

    // Now do the compression by moving the child node's children into this node
    // and removing the child node.
    while (childWrapper->hasChildren()) {
        WrapperNode * const toMove = childWrapper->takeChildAt(0);
        appendChild(toMove);
        qCDebug(projectModelLog) << "  moving node" << toMove->displayName() << "here";
    }
    m_displayName = QDir::toNativeSeparators(displayName() + "/" + childWrapper->displayName());
    m_node = subFolder;
    removeChildAt(0);
    qCDebug(projectModelLog) << "now have" << childCount() << "children";
}

QString WrapperNode::displayName() const
{
    if (!m_displayName.isEmpty())
        return m_displayName;
    if (m_node)
        return m_node->displayName();
    return {};
}

QVariant WrapperNode::data(int column, int role) const
{
    Q_UNUSED(column)

    if (!m_node)
        return {};

    const FolderNode * const folderNode = m_node->asFolderNode();
    const FileNode * const fileNode = m_node->asFileNode();
    const ContainerNode * const containerNode = m_node->asContainerNode();
    const Project * const project = containerNode ? containerNode->project() : nullptr;
    const BuildSystem * const bs = activeBuildSystem(project);

    switch (role) {
    case Qt::DisplayRole:
        return displayName();
    case Qt::EditRole:
        return m_node->filePath().fileName();
    case Qt::ToolTipRole: {
        QString tooltip = m_node->tooltip();
        if (project) {
            if (project->activeKit()) {
                QString projectIssues = toHtml(project->projectIssues(project->activeKit()));
                if (!projectIssues.isEmpty())
                    tooltip += "<p>" + projectIssues;
            } else {
                tooltip += "<p>" + Tr::tr("No kits are enabled for this project. "
                                          "Enable kits in the \"Projects\" mode.");
            }
        } else if (fileNode) {
            const QString &stateText =
                VcsManager::fileStateDescription(fileNode->modificationState());
            if (!stateText.isEmpty())
                tooltip += "<p>" + stateText;
        }
        return tooltip;
    }
    case Qt::DecorationRole: {
        QTC_ASSERT(fileNode || folderNode, return {});
        if (!folderNode)
            return fileNode->icon();
        if (!project)
            return folderNode->icon();
        static QIcon warnIcon = Utils::Icons::WARNING.icon();
        static QIcon emptyIcon = Utils::Icons::EMPTY16.icon();
        if (project->needsConfiguration())
            return warnIcon;
        if (bs && bs->isParsing())
            return emptyIcon;
        if (!project->activeKit() || !project->projectIssues(project->activeKit()).isEmpty())
            return warnIcon;
        return containerNode->rootProjectNode() ? containerNode->rootProjectNode()->icon()
                                                : folderNode->icon();
    }
    case Qt::FontRole: {
        QFont font;
        if (project == ProjectManager::startupProject())
            font.setBold(true);
        return font;
    }
    case Qt::ForegroundRole:
        if (fileNode) {
            Core::VcsFileState state = fileNode->modificationState();
            if (state != Core::VcsFileState::Unknown)
                return VcsManager::fileStateColor(state);
        }
        return m_node->isEnabled() ? QVariant()
                                 : Utils::creatorColor(Utils::Theme::TextColorDisabled);
    case Project::isParsingRole:
        return project && bs ? bs->isParsing() && !project->needsConfiguration() : false;
    case Project::UseUnavailableMarkerRole:
        return fileNode ? fileNode->useUnavailableMarker() : false;
    case Project::NodeRole:
        return QVariant::fromValue(m_node);
    }
    return {};
}

Qt::ItemFlags WrapperNode::flags(int column) const
{
    Q_UNUSED(column)

    // We claim that everything is editable
    // That's slightly wrong
    // We control the only view, and that one does the checks
    Qt::ItemFlags f = Qt::ItemIsSelectable|Qt::ItemIsEnabled|Qt::ItemIsDragEnabled;
    if (m_node) {
        if (!m_node->asProjectNode()) {
            // either folder or file node
            if (m_node->supportsAction(Rename, m_node))
                f = f | Qt::ItemIsEditable;
        } else if (m_node->supportsAction(ProjectAction::AddExistingFile, m_node)) {
            f |= Qt::ItemIsDropEnabled;
        }
    }
    return f;
}

bool WrapperNode::setData(int column, const QVariant &value, int role)
{
    Q_UNUSED(column)

    if (role != Qt::EditRole)
        return false;

    QTC_ASSERT(m_node, return false);

    const QString valuePath = value.toString();
    const FilePath orgFilePath = m_node->filePath();
    const FilePath newFilePath = orgFilePath.parentDir().pathAppended(valuePath);

    auto selectedFile = std::make_tuple(m_node, orgFilePath, newFilePath);

    using RenameVector = std::vector<std::tuple<Node *, FilePath, FilePath>>;

    const auto rename = [m = model()](const RenameVector &toRename) {
        QList<std::pair<Node *, FilePath>> renameList;
        for (const auto &f : toRename)
            renameList << std::make_pair(std::get<0>(f), std::get<2>(f));
        const QList<std::pair<FilePath, FilePath>> renamedList = ProjectExplorerPlugin::renameFiles(
            renameList);
        if (m) {
            for (const auto &[oldFilePath, newFilePath] : renamedList)
                emit qobject_cast<FlatModel *>(m)->renamed(oldFilePath, newFilePath);
        }
    };

    // The base name of the file was changed. Go look for other files with the same base name
    // and offer to rename them as well.
    if (!orgFilePath.equalsCaseSensitive(newFilePath)
        && orgFilePath.suffix() == newFilePath.suffix()) {
        const QList<Node *> candidateNodes = ProjectTree::siblingsWithSameBaseName(m_node);
        if (!candidateNodes.isEmpty()) {
            QStringList fileNames = transform<QStringList>(candidateNodes, [](const Node *n) {
                return n->filePath().fileName();
            });
            fileNames.removeDuplicates();

            QMessageBox *msgBox = new QMessageBox(Core::ICore::dialogParent());
            msgBox->setAttribute(Qt::WA_DeleteOnClose);
            msgBox->setIcon(QMessageBox::Question);
            msgBox->setWindowTitle(Tr::tr("Rename More Files?"));
            msgBox->setText(
                Tr::tr("Would you like to rename these files as well?\n    %1")
                    .arg(fileNames.join("\n    ")));
            msgBox->setStandardButtons(QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);
            msgBox->setDefaultButton(QMessageBox::Yes);

            const auto onFinished =
                [candidateNodes, valuePath, orgFilePath, msgBox, selectedFile, rename]() {
                    if (msgBox->result() == QMessageBox::Cancel)
                        return;

                    if (msgBox->result() == QMessageBox::No) {
                        rename({selectedFile});
                        return;
                    }

                    RenameVector allToRename = {selectedFile};
                    const FilePath dir = orgFilePath.parentDir();
                    for (Node *const n : candidateNodes) {
                        FilePath targetFilePath = dir
                                                  / dir.pathAppended(valuePath).completeBaseName();
                        const QString suffix = n->filePath().suffix();
                        if (!suffix.isEmpty())
                            targetFilePath = targetFilePath.stringAppended('.' + suffix);
                        allToRename.emplace_back(std::make_tuple(n, n->filePath(), targetFilePath));
                    }
                    rename(allToRename);
                };

            QObject::connect(msgBox, &QMessageBox::finished, msgBox, onFinished);

            msgBox->show();
            return false;
        }
    }

    rename({selectedFile});
    return true;
}

FlatModel::FlatModel(QObject *parent)
    : TreeModel<WrapperNode, WrapperNode>(new WrapperNode(nullptr), parent)
{
    ProjectTree *tree = ProjectTree::instance();
    connect(tree, &ProjectTree::subtreeChanged, this, &FlatModel::updateSubtree);

    ProjectManager *sm = ProjectManager::instance();
    SessionManager *sb = SessionManager::instance();
    connect(sm, &ProjectManager::projectRemoved, this, &FlatModel::handleProjectRemoved);
    connect(sb, &SessionManager::aboutToLoadSession, this, &FlatModel::loadExpandData);
    connect(sb, &SessionManager::aboutToSaveSession, this, &FlatModel::saveExpandData);
    connect(sm, &ProjectManager::projectAdded, this, &FlatModel::handleProjectAdded);
    connect(sm, &ProjectManager::startupProjectChanged, this, [this] { emit layoutChanged(); });

    // A session restored before this model existed (startup) misses
    // aboutToLoadSession, so load the expand state now.
    loadExpandData();

    for (Project *project : ProjectManager::projects())
        handleProjectAdded(project);

    connect(VcsManager::instance(), &VcsManager::updateFileState,
            this, &FlatModel::updateVCStatusFor);
    connect(VcsManager::instance(), &VcsManager::clearFileState,
            this, &FlatModel::clearVCStatusFor);
    connect(VcsManager::instance(), &VcsManager::topicChanged,
            this, &FlatModel::updateVcsTopic);
}

static bool compareProjectNames(const WrapperNode *lhs, const WrapperNode *rhs)
{
    Node *p1 = lhs->node();
    Node *p2 = rhs->node();
    const int displayNameResult = caseFriendlyCompare(p1->displayName(), p2->displayName());
    if (displayNameResult != 0)
        return displayNameResult < 0;
    return p1 < p2; // sort by pointer value
}

// Append to same-named siblings the shortest tail of their directory path that tells them apart.
static void disambiguateSiblingNames(WrapperNode *parent)
{
    QHash<QString, QList<WrapperNode *>> byDisplayName;
    parent->forFirstLevelChildren([&byDisplayName](WrapperNode *child) {
        if (child->node())
            byDisplayName[child->displayName()] << child;
    });

    for (const QList<WrapperNode *> &sameName : std::as_const(byDisplayName)) {
        if (sameName.size() < 2)
            continue;

        const QList<QStringList> dirs = Utils::transform(sameName, [](const WrapperNode *child) {
            return child->node()->filePath().parentDir().path().split('/', Qt::SkipEmptyParts);
        });
        QList<int> depths(dirs.size(), 1);
        const auto hintsForDepths = [&dirs, &depths] {
            QStringList hints;
            for (int i = 0; i < dirs.size(); ++i) {
                const QStringList &dir = dirs.at(i);
                hints << QStringList(dir.mid(qMax(0, dir.size() - depths.at(i)))).join('/');
            }
            return hints;
        };

        QStringList hints = hintsForDepths();
        while (true) {
            QHash<QString, int> occurrences;
            for (const QString &hint : std::as_const(hints))
                ++occurrences[hint];
            bool deepened = false;
            for (int i = 0; i < hints.size(); ++i) {
                if (occurrences.value(hints.at(i)) > 1 && depths.at(i) < dirs.at(i).size()) {
                    ++depths[i];
                    deepened = true;
                }
            }
            if (!deepened)
                break;
            hints = hintsForDepths();
        }

        for (int i = 0; i < sameName.size(); ++i) {
            WrapperNode * const child = sameName.at(i);
            const QString &hint = hints.at(i);
            if (!hint.isEmpty())
                child->setDisplayName(child->displayName() + " (" + hint + ')');
        }
    }

    parent->forFirstLevelChildren(&disambiguateSiblingNames);
}

void FlatModel::addOrRebuildProjectModel(Project *project)
{
    QElapsedTimer timer;
    timer.start();
    WrapperNode *container = nodeForProject(project);
    if (container) {
        takeItem(container);
        container->removeChildren();
    } else {
        container = new WrapperNode(project->containerNode());
    }
    m_projectFileNodes.erase(project);

    QSet<Node *> seen;

    if (ProjectNode *projectNode = project->rootProjectNode()) {
        addFolderNode(container, projectNode, &seen);
        if (!qtcEnvironmentVariableIsSet("QTC_PROJECT_NO_COMPRESS")) {
            QElapsedTimer t;
            t.start();
            container->compress();
            qCDebug(projectModelTimingLog) << "node compression took" << t.elapsed() << "ms";
        }
        if (m_trimEmptyDirectories)
            trimEmptyDirectories(container);
    }

    rootItem()->insertOrderedChild(container, &compareProjectNames);

    if (project->needsInitialExpansion())
        m_toExpand.insert(expandDataForNode(container->node()));

    if (container->childCount() == 0) {
        auto projectFileNode = std::make_unique<FileNode>(project->projectFilePath(),
                                                          FileType::Project);
        projectFileNode->setParentFolderNode(project->containerNode());
        container->appendChild(new WrapperNode(projectFileNode.get()));
        m_projectFileNodes[project] = std::move(projectFileNode);
    }

    disambiguateSiblingNames(container);

    sortWrapperNodesRecursively(container);

    requestExpansionFor(container);

    if (m_toExpand.contains(expandDataForNode(container->node())))
        emit requestExpansion(container->index());

    qCDebug(projectModelTimingLog) << "re-building model took" << timer.elapsed() << "ms";
}

void FlatModel::parsingStateChanged(Project *project)
{
    const WrapperNode *const node = nodeForProject(project);
    const QModelIndex nodeIdx = indexForNode(node->node());
    emit dataChanged(nodeIdx, nodeIdx);
}

void FlatModel::updateSubtree(FolderNode *node)
{
    QTC_ASSERT(node, return);

    // FIXME: This is still excessive, should be limited to the affected subtree.
    while (FolderNode *parent = node->parentFolderNode())
        node = parent;
    if (ContainerNode *container = node->asContainerNode())
        addOrRebuildProjectModel(container->project());
}

void FlatModel::updateVcsTopic(const FilePath &repository)
{
    for (Project *project : ProjectManager::projects()) {
        FilePath topLevel;
        VcsManager::findVersionControlForDirectory(project->projectDirectory(), &topLevel);
        if (topLevel == repository) {
            const QModelIndex index = indexForNode(project->containerNode());
            emit dataChanged(index, index, {Qt::DisplayRole, Qt::ToolTipRole});
        }
    }
}

void FlatModel::rebuildModel()
{
    const QList<Project *> projects = ProjectManager::projects();
    for (Project *project : projects)
        addOrRebuildProjectModel(project);
}

void FlatModel::onCollapsed(const QModelIndex &idx)
{
    m_toExpand.remove(expandDataForNode(nodeForIndex(idx)));
}

void FlatModel::onExpanded(const QModelIndex &idx)
{
    m_toExpand.insert(expandDataForNode(nodeForIndex(idx)));
}

void FlatModel::requestExpansionFor(WrapperNode *root)
{
    root->forAllChildren([this](WrapperNode *node) {
        if (!node->node() || m_toExpand.contains(expandDataForNode(node->node())))
            emit requestExpansion(node->index());
    });
}

void FlatModel::reapplyExpansion()
{
    // Emissions made while the model was built are lost when nothing was
    // connected yet or the expand state was not loaded, so repeat them.
    requestExpansionFor(rootItem());
}

ExpandData FlatModel::expandDataForNode(const Node *node) const
{
    QTC_ASSERT(node, return {});
    return {node->filePath().toUrlishString(), node->rawDisplayName(), node->priority()};
}

void FlatModel::handleProjectAdded(Project *project)
{
    QTC_ASSERT(project, return);

    connect(project, &Project::anyParsingStarted,
            this, [this, project]() {
        if (nodeForProject(project))
            parsingStateChanged(project);
    });
    connect(project, &Project::anyParsingFinished,
            this, [this, project]() {
        if (nodeForProject(project))
            parsingStateChanged(project);
        emit ProjectTree::instance()->nodeActionsChanged();
    });

    const FilePath &rootPath = project->rootProjectDirectory();
    VcsManager::monitorDirectory(rootPath, true);

    addOrRebuildProjectModel(project);
}

void FlatModel::updateVCStatusFor(const Utils::FilePath root, const QStringList &files)
{
    for (const QString &relFilePath : files) {
        for (const Project * const project : ProjectManager::projects()) {
            const QList<const Node *> nodes
                = project->nodesForFilePath(root.pathAppended(relFilePath), [](const Node *n) {
                      return n->listInProject() && n->asFileNode();
                  });
            for (const Node * const node : nodes) {
                FileNode * const fileNode = static_cast<FileNode *>(const_cast<Node *>(node));
                fileNode->resetModificationState();
                const QModelIndex index = indexForNode(fileNode);
                emit dataChanged(index, index, {Qt::ForegroundRole});
            }
        }
    }
}

void FlatModel::clearVCStatusFor(const Utils::FilePath &root)
{
    ProjectTree::forEachNode([this, root](Node *n) {
        FileNode *fileNode = n->asFileNode();
        if (!fileNode)
            return;
        if (fileNode->filePath().isChildOf(root)) {
            fileNode->resetModificationState();
            const QModelIndex index = indexForNode(fileNode);
            emit dataChanged(index, index, {Qt::ForegroundRole});
        }
    });
}

void FlatModel::handleProjectRemoved(Project *project)
{
    destroyItem(nodeForProject(project));

    if (!project)
        return;

    m_projectFileNodes.erase(project);

    const FilePath &rootPath = project->rootProjectDirectory();
    VcsManager::monitorDirectory(rootPath, false);
}

WrapperNode *FlatModel::nodeForProject(const Project *project) const
{
    QTC_ASSERT(project, return nullptr);
    ContainerNode *containerNode = project->containerNode();
    QTC_ASSERT(containerNode, return nullptr);
    return rootItem()->findFirstLevelChild([containerNode](WrapperNode *node) {
        return node->node() == containerNode;
    });
}

void FlatModel::loadExpandData()
{
    const QList<QVariant> data = SessionManager::value("ProjectTree.ExpandData").value<QList<QVariant>>();
    m_toExpand = Utils::transform<QSet>(data, &ExpandData::fromSettings);
    m_toExpand.remove(ExpandData());
    // On startup the projects are added before the session's expand state is
    // available here, so re-apply it to the already-built tree.
    reapplyExpansion();
}

void FlatModel::saveExpandData()
{
    // TODO if there are multiple ProjectTreeWidgets, the last one saves the data
    QList<QVariant> data = Utils::transform<QList>(m_toExpand, &ExpandData::toSettings);
    SessionManager::setValue("ProjectTree.ExpandData", data);
}

void FlatModel::addFolderNode(WrapperNode *parent, FolderNode *folderNode, QSet<Node *> *seen)
{
    bool hasHiddenSourcesOrHeaders = false;

    for (Node *node : folderNode->nodes()) {
        if (m_filterGeneratedFiles && node->isGenerated())
            continue;
        if (m_filterDisabledFiles && !node->isEnabled())
            continue;
        if (FolderNode *subFolderNode = node->asFolderNode()) {
            bool isHidden = m_filterProjects && !subFolderNode->showInSimpleTree();
            if (m_hideSourceGroups) {
                if (subFolderNode->isVirtualFolderType()) {
                    auto vnode = static_cast<VirtualFolderNode *>(subFolderNode);
                    if (vnode->isSourcesOrHeaders()) {
                        isHidden = true;
                        hasHiddenSourcesOrHeaders = true;
                    }
                }
            }
            if (!isHidden && Utils::insert(*seen, subFolderNode)) {
                auto node = new WrapperNode(subFolderNode);
                parent->appendChild(node);
                addFolderNode(node, subFolderNode, seen);
                sortChildrenByName(node);
            } else {
                addFolderNode(parent, subFolderNode, seen);
            }
        } else if (FileNode *fileNode = node->asFileNode()) {
            if (Utils::insert(*seen, fileNode))
                parent->appendChild(new WrapperNode(fileNode));
        }
    }

    if (hasHiddenSourcesOrHeaders) {
        sortChildrenByName(parent);
        mergeDuplicates(parent);
    }
}

bool FlatModel::trimEmptyDirectories(WrapperNode *parent)
{
    const FolderNode *fn = parent->node()->asFolderNode();
    if (!fn)
        return false;

    for (int i = parent->childCount() - 1; i >= 0; --i) {
        if (trimEmptyDirectories(parent->childAt(i)))
            parent->removeChildAt(i);
    }
    return parent->childCount() == 0 && !fn->showWhenEmpty();
}

Qt::DropActions FlatModel::supportedDragActions() const
{
    return Qt::CopyAction;
}

QStringList FlatModel::mimeTypes() const
{
    return Utils::DropSupport::mimeTypesForFilePaths();
}

QMimeData *FlatModel::mimeData(const QModelIndexList &indexes) const
{
    auto data = new DropMimeData;
    for (const QModelIndex &index : indexes) {
        if (Node *node = nodeForIndex(index)) {
            if (node->asFileNode())
                data->addFile(node->filePath());
            data->addValue(QVariant::fromValue(node));
        }
    }
    return data;
}

bool FlatModel::canDropMimeData(const QMimeData *data, Qt::DropAction, int, int,
                                const QModelIndex &) const
{
    // For now, we support only drops of Qt Creator file nodes.
    const auto * const dropData = dynamic_cast<const DropMimeData *>(data);
    if (!dropData)
        return false;
    QTC_ASSERT(!dropData->values().empty(), return false);
    return dropData->files().size() == dropData->values().size();
}

enum class DropAction { Copy, CopyWithFiles, Move, MoveWithFiles };

class DropFileDialog : public QDialog
{
public:
    DropFileDialog(const FilePath &defaultTargetDir)
        : m_buttonBox(new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel)),
          m_buttonGroup(new QButtonGroup(this))
    {
        setWindowTitle(Tr::tr("Choose Drop Action"));
        const bool offerFileIo = !defaultTargetDir.isEmpty();
        auto * const layout = new QVBoxLayout(this);
        const QString idename(QGuiApplication::applicationDisplayName());
        layout->addWidget(new QLabel(Tr::tr("You just dragged some files from one project node to "
                                        "another.\nWhat should %1 do now?").arg(idename), this));
        auto * const copyButton = new QRadioButton(this);
        m_buttonGroup->addButton(copyButton, int(DropAction::Copy));
        layout->addWidget(copyButton);
        auto * const moveButton = new QRadioButton(this);
        m_buttonGroup->addButton(moveButton, int(DropAction::Move));
        layout->addWidget(moveButton);
        if (offerFileIo) {
            copyButton->setText(Tr::tr("Copy Only File References"));
            moveButton->setText(Tr::tr("Move Only File References"));
            auto * const copyWithFilesButton
                    = new QRadioButton(Tr::tr("Copy file references and files"), this);
            m_buttonGroup->addButton(copyWithFilesButton, int(DropAction::CopyWithFiles));
            layout->addWidget(copyWithFilesButton);
            auto * const moveWithFilesButton
                    = new QRadioButton(Tr::tr("Move file references and files"), this);
            m_buttonGroup->addButton(moveWithFilesButton, int(DropAction::MoveWithFiles));
            layout->addWidget(moveWithFilesButton);
            moveWithFilesButton->setChecked(true);
            auto * const targetDirLayout = new QHBoxLayout;
            layout->addLayout(targetDirLayout);
            targetDirLayout->addWidget(new QLabel(Tr::tr("Target directory:"), this));
            m_targetDirChooser = new PathChooser(this);
            m_targetDirChooser->setExpectedKind(PathChooserKind::ExistingDirectory);
            m_targetDirChooser->setFilePath(defaultTargetDir);
            connect(m_targetDirChooser, &PathChooser::validChanged, this, [this](bool valid) {
                m_buttonBox->button(QDialogButtonBox::Ok)->setEnabled(valid);
            });
            targetDirLayout->addWidget(m_targetDirChooser);
            connect(m_buttonGroup, &QButtonGroup::buttonClicked, this, [this] {
                switch (dropAction()) {
                case DropAction::CopyWithFiles:
                case DropAction::MoveWithFiles:
                    m_targetDirChooser->setEnabled(true);
                    m_buttonBox->button(QDialogButtonBox::Ok)
                            ->setEnabled(m_targetDirChooser->isValid());
                    break;
                case DropAction::Copy:
                case DropAction::Move:
                    m_targetDirChooser->setEnabled(false);
                    m_buttonBox->button(QDialogButtonBox::Ok)->setEnabled(true);
                    break;
                }
            });
        } else {
            copyButton->setText(Tr::tr("Copy File References"));
            moveButton->setText(Tr::tr("Move File References"));
            moveButton->setChecked(true);
        }
        connect(m_buttonBox, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(m_buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
        layout->addWidget(m_buttonBox);
    }

    DropAction dropAction() const { return static_cast<DropAction>(m_buttonGroup->checkedId()); }
    FilePath targetDir() const
    {
        return m_targetDirChooser ? m_targetDirChooser->filePath() : FilePath();
    }

private:
    PathChooser *m_targetDirChooser = nullptr;
    QDialogButtonBox * const m_buttonBox;
    QButtonGroup * const m_buttonGroup;
};


bool FlatModel::dropMimeData(const QMimeData *data, Qt::DropAction action, int row, int column,
                             const QModelIndex &parent)
{
    Q_UNUSED(action)

    const auto * const dropData = dynamic_cast<const DropMimeData *>(data);
    QTC_ASSERT(dropData, return false);

    auto fileNodes = transform<QList<const Node *>>(dropData->values(),
        [](const QVariant &v) { return v.value<Node *>(); });
    QTC_ASSERT(!fileNodes.empty(), return true);

    // The drag operation does not block event handling, so it's possible that the project
    // was reparsed and the nodes in the drop data are now invalid. If that happens for any node,
    // we chicken out and abort the entire operation.
    // Note: In theory, it might be possible that the memory was reused in such an unlucky
    //       way that the pointers refer to different project nodes now, but...
    if (!allOf(fileNodes, [](const Node *n) { return ProjectTree::hasNode(n); }))
        return true;

    // We handle only proper file nodes, i.e. no project or folder nodes and no "pseudo"
    // file nodes that represent the project file.
    fileNodes = filtered(fileNodes, [](const Node *n) {
        return n->asFileNode() && n->asFileNode()->fileType() != FileType::Project;
    });
    if (fileNodes.empty())
        return true;

    // We can handle more than one file being dropped, as long as they have the same parent node.
    ProjectNode * const sourceProjectNode = fileNodes.first()->parentProjectNode();
    QTC_ASSERT(sourceProjectNode, return true);
    if (anyOf(fileNodes, [sourceProjectNode](const Node *n) {
              return n->parentProjectNode() != sourceProjectNode; })) {
        return true;
    }
    FolderNode * const sourceFolderNode = fileNodes.first()->parentFolderNode();
    const bool sourceNodeIsSubDir = sourceFolderNode != sourceProjectNode;
    Node *targetNode = nodeForIndex(index(row, column, parent));
    if (!targetNode)
        targetNode = nodeForIndex(parent);
    QTC_ASSERT(targetNode, return true);
    ProjectNode *targetProjectNode = targetNode->asProjectNode();
    if (!targetProjectNode)
        targetProjectNode = targetNode->parentProjectNode();
    QTC_ASSERT(targetProjectNode, return true);
    const bool targetNodeIsSubDir = targetNode != targetProjectNode && targetNode->asFolderNode();
    if (sourceProjectNode == targetProjectNode && !targetNodeIsSubDir && !sourceNodeIsSubDir)
        return true;

    // Node weirdness: Sometimes the "file path" is a directory, sometimes it's a file...
    const auto dirForFolderNode = [](const FolderNode *node) {
        const FilePath dir = node->filePath();
        if (dir.isDir())
            return dir;
        return FilePath::fromString(dir.toFileInfo().path());
    };
    FilePath targetDir = dirForFolderNode(targetNodeIsSubDir ? targetNode->asFolderNode()
                                                             : targetProjectNode);

    // Ask the user what to do now: Copy or add? With or without file transfer?
    DropFileDialog dlg(targetDir == dirForFolderNode(sourceFolderNode) ? FilePath() : targetDir);
    if (dlg.exec() != QDialog::Accepted)
        return true;
    if (!dlg.targetDir().isEmpty())
        targetDir = dlg.targetDir();

    // Check the nodes again.
    if (!allOf(fileNodes, [](const Node *n) { return ProjectTree::hasNode(n); }))
        return true;

    // Some helper functions for the file operations.
    const auto targetFilePath = [&targetDir](const FilePath &sourceFilePath) {
        return targetDir.pathAppended(sourceFilePath.fileName());
    };

    struct VcsInfo {
        Core::IVersionControl *vcs = nullptr;
        FilePath repoDir;
        bool operator==(const VcsInfo &other) const {
            return vcs == other.vcs && repoDir == other.repoDir;
        }
    };
    QHash<QString, VcsInfo> vcsHash;
    const auto vcsInfoForFile = [&vcsHash](const QString &filePath) {
        const QString dir = QFileInfo(filePath).path();
        const auto it = vcsHash.constFind(dir);
        if (it != vcsHash.constEnd())
            return it.value();
        VcsInfo vcsInfo;
        vcsInfo.vcs = VcsManager::findVersionControlForDirectory(FilePath::fromString(dir), &vcsInfo.repoDir);
        vcsHash.insert(dir, vcsInfo);
        return vcsInfo;
    };

    // Now do the actual work.
    const FilePaths sourceFiles = transform(fileNodes, [](const Node *n) { return n->filePath(); });
    FilePaths failedRemoveFromProject;
    FilePaths failedAddToProject;
    FilePaths failedCopyOrMove;
    FilePaths failedDelete;
    FilePaths failedVcsOp;
    switch (dlg.dropAction()) {
    case DropAction::CopyWithFiles: {
        FilePaths filesToAdd;
        IVersionControl * const vcs = VcsManager::findVersionControlForDirectory(targetDir);
        const bool addToVcs = vcs && vcs->supportsOperation(Core::IVersionControl::AddOperation);
        for (const FilePath &sourceFile : sourceFiles) {
            const FilePath targetFile = targetFilePath(sourceFile);
            if (sourceFile.copyFile(targetFile)) {
                filesToAdd << targetFile;
                if (addToVcs && !vcs->vcsAdd(targetFile))
                    failedVcsOp << targetFile;
            } else {
                failedCopyOrMove << sourceFile;
            }
        }
        targetProjectNode->addFiles(filesToAdd, &failedAddToProject);
        break;
    }
    case DropAction::Copy:
        targetProjectNode->addFiles(sourceFiles, &failedAddToProject);
        break;
    case DropAction::MoveWithFiles: {
        FilePaths filesToAdd;
        FilePaths filesToRemove;
        const VcsInfo targetVcs = vcsInfoForFile(targetDir.toUrlishString());
        const bool vcsAddPossible = targetVcs.vcs
                && targetVcs.vcs->supportsOperation(Core::IVersionControl::AddOperation);
        for (const FilePath &sourceFile : sourceFiles) {
            const FilePath targetFile = targetFilePath(sourceFile);
            const VcsInfo sourceVcs = vcsInfoForFile(sourceFile.toUrlishString());
            if (sourceVcs.vcs && targetVcs.vcs && sourceVcs == targetVcs
                    && sourceVcs.vcs->supportsOperation(Core::IVersionControl::MoveOperation)) {
                if (sourceVcs.vcs->vcsMove(sourceFile, targetFile)) {
                    filesToAdd << targetFile;
                    filesToRemove << sourceFile;
                } else {
                    failedCopyOrMove << sourceFile;
                }
                continue;
            }
            if (!sourceFile.copyFile(targetFile)) {
                failedCopyOrMove << sourceFile;
                continue;
            }
            filesToAdd << targetFile;
            filesToRemove << sourceFile;
            Core::FileChangeBlocker changeGuard(sourceFile);
            if (sourceVcs.vcs && sourceVcs.vcs->supportsOperation(
                        Core::IVersionControl::DeleteOperation)
                    && !sourceVcs.vcs->vcsDelete(sourceFile)) {
                failedVcsOp << sourceFile;
            }
            if (sourceFile.exists() && !sourceFile.removeFile())
                failedDelete << sourceFile;
            if (vcsAddPossible && !targetVcs.vcs->vcsAdd(targetFile))
                failedVcsOp << targetFile;
        }
        QList<std::pair<FilePath, FilePath>> renameList;
        for (int i = 0; i < filesToAdd.size(); ++i)
            renameList.emplaceBack(filesToRemove.at(i), filesToAdd.at(i));
        emit ProjectExplorerPlugin::instance()->filesRenamed(renameList);
        const RemovedFilesFromProject result
                = sourceProjectNode->removeFiles(filesToRemove, &failedRemoveFromProject);
        if (result == RemovedFilesFromProject::Wildcard)
            failedRemoveFromProject.clear();
        targetProjectNode->addFiles(filesToAdd, &failedAddToProject);
        break;
    }
    case DropAction::Move:
        sourceProjectNode->removeFiles(sourceFiles, &failedRemoveFromProject);
        targetProjectNode->addFiles(sourceFiles, &failedAddToProject);
        break;
    }

    // Summary for the user in case anything went wrong.
    const auto makeUserFileList = [](const FilePaths &files) {
        return files.toUserOutput("\n  ");
    };
    if (!failedAddToProject.empty() || !failedRemoveFromProject.empty()
            || !failedCopyOrMove.empty() || !failedDelete.empty() || !failedVcsOp.empty()) {
        QString message = Tr::tr("Not all operations finished successfully.");
        if (!failedCopyOrMove.empty()) {
            message.append('\n').append(Tr::tr("The following files could not be copied or moved:"))
                    .append("\n  ").append(makeUserFileList(failedCopyOrMove));
        }
        if (!failedRemoveFromProject.empty()) {
            message.append('\n').append(Tr::tr("The following files could not be removed from the "
                                           "project file:"))
                    .append("\n  ").append(makeUserFileList(failedRemoveFromProject));
        }
        if (!failedAddToProject.empty()) {
            message.append('\n').append(Tr::tr("The following files could not be added to the "
                                           "project file:"))
                    .append("\n  ").append(makeUserFileList(failedAddToProject));
        }
        if (!failedDelete.empty()) {
            message.append('\n').append(Tr::tr("The following files could not be deleted:"))
                    .append("\n  ").append(makeUserFileList(failedDelete));
        }
        if (!failedVcsOp.empty()) {
            message.append('\n').append(Tr::tr("A version control operation failed for the following "
                                           "files. Please check your repository."))
                    .append("\n  ").append(makeUserFileList(failedVcsOp));
        }
        QMessageBox::warning(Core::ICore::dialogParent(), Tr::tr("Failure Updating Project"), message);
    }

    return true;
}

WrapperNode *FlatModel::wrapperForNode(const Node *node) const
{
    return findNonRootItem([node](WrapperNode *item) {
        return item->node() == node;
    });
}

QModelIndex FlatModel::indexForNode(const Node *node) const
{
    WrapperNode *wrapper = wrapperForNode(node);
    return wrapper ? indexForItem(wrapper) : QModelIndex();
}

void FlatModel::setProjectFilterEnabled(bool filter)
{
    if (filter == m_filterProjects)
        return;
    m_filterProjects = filter;
    rebuildModel();
}

void FlatModel::setGeneratedFilesFilterEnabled(bool filter)
{
    if (filter == m_filterGeneratedFiles)
        return;
    m_filterGeneratedFiles = filter;
    rebuildModel();
}

void FlatModel::setDisabledFilesFilterEnabled(bool filter)
{
    if (filter == m_filterDisabledFiles)
        return;
    m_filterDisabledFiles = filter;
    rebuildModel();
}

void FlatModel::setTrimEmptyDirectories(bool filter)
{
    if (filter == m_trimEmptyDirectories)
        return;
    m_trimEmptyDirectories = filter;
    rebuildModel();
}

void FlatModel::setHideSourceGroups(bool filter)
{
    if (filter == m_hideSourceGroups)
        return;
    m_hideSourceGroups = filter;
    rebuildModel();
}

bool FlatModel::projectFilterEnabled()
{
    return m_filterProjects;
}

bool FlatModel::generatedFilesFilterEnabled()
{
    return m_filterGeneratedFiles;
}

bool FlatModel::trimEmptyDirectoriesEnabled()
{
    return m_trimEmptyDirectories;
}

Node *FlatModel::nodeForIndex(const QModelIndex &index) const
{
    WrapperNode *flatNode = itemForIndex(index);
    return flatNode ? flatNode->node() : nullptr;
}

const QLoggingCategory &FlatModel::logger()
{
    static QLoggingCategory logger("qtc.projectexplorer.flatmodel", QtWarningMsg);
    return logger;
}

} // namespace ProjectExplorer::Internal

#ifdef WITH_TESTS

#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

namespace ProjectExplorer::Internal {

class ProjectModelTest final : public QObject
{
    Q_OBJECT

private slots:
    void testCompressFolderChain();
    void testProjectFileNodePerModel();
};

void ProjectModelTest::testCompressFolderChain()
{
    FolderNode a(FilePath::fromString("/a"));
    FolderNode b(FilePath::fromString("/a/b"));
    FolderNode c(FilePath::fromString("/a/b/c"));
    FolderNode d(FilePath::fromString("/a/b/c/d"));
    FileNode file(FilePath::fromString("/a/b/c/d/file.cpp"), FileType::Source);
    a.setDisplayName("a");
    b.setDisplayName("b");
    c.setDisplayName("c");
    d.setDisplayName("d");

    WrapperNode wrapper(&a);
    auto wrapperB = new WrapperNode(&b);
    auto wrapperC = new WrapperNode(&c);
    auto wrapperD = new WrapperNode(&d);
    wrapper.appendChild(wrapperB);
    wrapperB->appendChild(wrapperC);
    wrapperC->appendChild(wrapperD);
    wrapperD->appendChild(new WrapperNode(&file));

    wrapper.compress();

    QCOMPARE(wrapper.node(), &d);
    QCOMPARE(wrapper.displayName(), QDir::toNativeSeparators("a/b/c/d"));
    QCOMPARE(wrapper.childCount(), 1);
    QCOMPARE(wrapper.childAt(0)->node(), &file);
}

void ProjectModelTest::testProjectFileNodePerModel()
{
    class TreelessProject : public Project
    {
    public:
        explicit TreelessProject(const FilePath &projectFile)
            : Project("text/plain", projectFile)
        {
            setType("ProjectExplorer.Test.TreelessProject");
            setDisplayName("TreelessProject");
        }
    };

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const FilePath projectFile = FilePath::fromString(tempDir.path()) / "project.txt";

    FlatModel modelA(nullptr);
    FlatModel modelB(nullptr);

    auto project = new TreelessProject(projectFile);
    ProjectManager::addProject(project);
    const auto removeProject = qScopeGuard([project] { ProjectManager::removeProject(project); });
    QVERIFY(!project->rootProjectNode());

    const auto projectFileNode = [project](const FlatModel &model) -> Node * {
        const WrapperNode *container = model.wrapperForNode(project->containerNode());
        if (!container || container->childCount() != 1)
            return nullptr;
        return container->childAt(0)->node();
    };

    // Rebuilding one model must not take away the node the other model shows.
    modelA.setHideSourceGroups(!modelA.hideSourceGroups());

    QVERIFY(project->containerNode()->isEmpty());
    Node * const nodeA = projectFileNode(modelA);
    Node * const nodeB = projectFileNode(modelB);
    QVERIFY(nodeA);
    QVERIFY(nodeB);
    QVERIFY(nodeA != nodeB);
    QCOMPARE(nodeB->filePath(), projectFile);
    QCOMPARE(ProjectTree::projectForNode(nodeA), project);
    QCOMPARE(ProjectTree::projectForNode(nodeB), project);
}

QObject *createProjectModelTest()
{
    return new ProjectModelTest;
}

} // namespace ProjectExplorer::Internal

#include "projectmodels.moc"

#endif // WITH_TESTS
