// Copyright (C) 2024 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "workspaceproject.h"

#include "buildconfiguration.h"
#include "buildinfo.h"
#include "buildsteplist.h"
#include "buildsystem.h"
#include "processstep.h"
#include "projectexplorer.h"
#include "projectexplorerconstants.h"
#include "projectexplorertr.h"
#include "projectmanager.h"
#include "projecttree.h"
#include "runconfiguration.h"
#include "runconfigurationaspects.h"
#include "runcontrol.h"
#include "target.h"
#include "taskhub.h"
#include "treescanner.h"

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/iversioncontrol.h>
#include <coreplugin/progressmanager/futureprogress.h>
#include <coreplugin/progressmanager/progressmanager.h>
#include <coreplugin/vcsmanager.h>

#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/filesystemwatcher.h>
#include <utils/fileutils.h>
#include <utils/processinterface.h>
#include <utils/stringutils.h>

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <memory>

#ifdef WITH_TESTS
#include "kitmanager.h"

#include <utils/temporarydirectory.h>

#include <QScopeGuard>
#include <QTest>
#endif

using namespace Utils;
using namespace Core;

namespace ProjectExplorer {

static Q_LOGGING_CATEGORY(wsbs, "qtc.projectexplorer.workspace.buildsystem", QtWarningMsg);
static Q_LOGGING_CATEGORY(wsp, "qtc.projectexplorer.workspace.project", QtWarningMsg);

const QLatin1StringView FOLDER_MIMETYPE{"inode/directory"};
const QLatin1StringView WORKSPACE_MIMETYPE{"text/x-workspace-project"};
const char WORKSPACE_PROJECT_ID[] = "ProjectExplorer.WorkspaceProject";

const QLatin1StringView PROJECT_NAME_KEY{"project.name"};
const QLatin1StringView FILES_EXCLUDE_KEY{"files.exclude"};
const QLatin1StringView FILES_SCAN_LIMIT_KEY{"files.scanLimit"};
const QLatin1StringView TARGETS_KEY{"targets"};
const char EXCLUDE_ACTION_ID[] = "ProjectExplorer.ExcludeFromWorkspace";
const char RESCAN_ACTION_ID[] = "ProjectExplorer.RescanWorkspace";

static const Result<QJsonObject> projectDefinition(const FilePath &path)
{
    if (auto fileContents = path.fileContents())
        return QJsonDocument::fromJson(*fileContents).object();
    return {};
}

static DirFilterFlags workspaceDirFilter = DirFilterFlag::AllEntries | DirFilterFlag::NoDotAndDotDot | DirFilterFlag::Hidden;

class WorkspaceBuildSystem final : public BuildSystem
{
public:
    WorkspaceBuildSystem(BuildConfiguration *bc);
    ~WorkspaceBuildSystem() final;

    static QString name() { return "Workspace"; }

    void reparse(bool force);
    void triggerParsing() final;

    bool addFiles(Node *context, const FilePaths &filePaths, FilePaths *notAdded) final;
    RemovedFilesFromProject removeFiles(Node *context, const FilePaths &filePaths, FilePaths *notRemoved) final;
    bool deleteFiles(Node *context, const FilePaths &filePaths) final;
    bool renameFiles(Node *context, const FilePairs &filesToRename, FilePaths *notRenamed) final;
    bool supportsAction(Node *context, ProjectAction action, const Node *node) const final;

    void handleDirectoryChanged(const FilePath &directory);

    void scan(const FilePath &path);

private:
    ParseGuard m_parseGuard;
};

static FolderNode *findAvailableParent(ProjectNode *root, const FilePath &path)
{
    FolderNode *result = nullptr;
    FolderNode *child = root;
    do {
        result = child;
        child = result->findChildFolderNode(
            [&path](FolderNode *fn) { return path.isChildOf(fn->path()) || path == fn->path(); });
    } while (child);
    return result;
}

WorkspaceBuildSystem::WorkspaceBuildSystem(BuildConfiguration *bc)
    : BuildSystem(bc)
{
    connect(project(), &Project::projectFileIsDirty, this, &BuildSystem::requestDelayedParse);
    requestDelayedParse();
}

WorkspaceBuildSystem::~WorkspaceBuildSystem()
{
    // Trigger any pending parsingFinished signals before destroying any other build system part:
    m_parseGuard = {};
}

void WorkspaceBuildSystem::reparse(bool force)
{
    if (!m_parseGuard.guardsProject())
        m_parseGuard = guardParsingRun();

    const auto project = qobject_cast<WorkspaceProject *>(this->project());

    const QList<QRegularExpression> oldFilters = project->filters();
    const int oldScanLimit = project->scanLimit();
    QList<QRegularExpression> filters;
    FilePath projectPath = project->projectDirectory();

    const QJsonObject json = projectDefinition(project->projectFilePath()).value_or(QJsonObject());
    const QJsonValue projectNameValue = json.value(PROJECT_NAME_KEY);
    if (projectNameValue.isString())
        project->setDisplayName(projectNameValue.toString());
    const QJsonArray excludesJson = json.value(FILES_EXCLUDE_KEY).toArray();
    for (const QJsonValue &excludeJson : excludesJson) {
        if (excludeJson.isString()) {
            FilePath absolute = projectPath.pathAppended(excludeJson.toString());
            filters << QRegularExpression(
                wildcardToRegularExpression(absolute.path()),
                QRegularExpression::CaseInsensitiveOption);
        }
    }
    project->setFilters(filters);
    const int configuredLimit = json.value(FILES_SCAN_LIMIT_KEY).toInt(WorkspaceScanEntryLimit);
    const int scanLimit = configuredLimit < 0 ? WorkspaceScanEntryLimit : configuredLimit;
    project->setScanLimit(scanLimit);

    QList<BuildTargetInfo> targetInfos;

    const QJsonArray targets = json.value(TARGETS_KEY).toArray();
    int i = 0;
    for (const QJsonValue &target : targets) {
        i++;
        QTC_ASSERT(target.isObject(), continue);
        const QJsonObject targetObject = target.toObject();

        QJsonArray args = targetObject["arguments"].toArray();
        QStringList arguments = transform<QStringList>(args, [](const QJsonValue &arg) {
            return arg.toString();
        });
        FilePath workingDirectory = FilePath::fromUserInput(
            targetObject["workingDirectory"].toString());

        const QString name = targetObject["name"].toString();
        const FilePath executable = FilePath::fromUserInput(
            targetObject["executable"].toString());

        if (name.isEmpty() || executable.isEmpty())
            continue;

        BuildTargetInfo bti;
        bti.buildKey = name + QString::number(i);
        bti.displayName = name;
        bti.displayNameUniquifier = QString(" (%1)").arg(i);
        bti.targetFilePath = executable;
        bti.projectFilePath = project->projectFilePath();
        bti.workingDirectory = workingDirectory;
        bti.additionalData = QVariantMap{{"arguments", arguments}};
        bti.usesTerminal = targetObject["useTerminal"].toBool(false);

        targetInfos << bti;
    }

    setApplicationTargets(targetInfos);

    if (force || oldFilters != filters || oldScanLimit != scanLimit)
        scan(project->projectDirectory());
    else
        emitBuildSystemUpdated();

    m_parseGuard.markAsSuccess();
    m_parseGuard = {};
}

void WorkspaceBuildSystem::triggerParsing()
{
    reparse(false);
}

bool WorkspaceBuildSystem::addFiles(Node *, const FilePaths &, FilePaths *)
{
    // nothing to do here since the changes will be picked up by the file system watcher
    return true;
}

RemovedFilesFromProject WorkspaceBuildSystem::removeFiles(Node *, const FilePaths &, FilePaths *)
{
    // nothing to do here since the changes will be picked up by the file system watcher
    return RemovedFilesFromProject::Ok;
}

bool WorkspaceBuildSystem::deleteFiles(Node *, const FilePaths &)
{
    // nothing to do here since the changes will be picked up by the file system watcher
    return true;
}

bool WorkspaceBuildSystem::renameFiles(Node *, const FilePairs &, FilePaths *)
{
    // nothing to do here since the changes will be picked up by the file system watcher
    return true;
}

bool WorkspaceBuildSystem::supportsAction(Node *, ProjectAction action, const Node *) const
{
    return action == ProjectAction::Rename || action == ProjectAction::AddNewFile
           || action == ProjectAction::EraseFile;
}

void WorkspaceProject::handleDirectoryChanged(const FilePath &directory)
{
    if (m_scanTruncated)
        return;

    ProjectNode *root = rootProjectNode();
    QTC_ASSERT(root, return);
    auto node = root->findNode(
        [&directory](Node *node) {
            if (node->asFolderNode()) {
                qCDebug(wsbs) << "comparing" << node->filePath() << directory;
                return node->filePath() == directory;
            }
            return false;
        });
    if (!directory.exists()) {
        m_watcher->removeDirectory(directory);
        if (node)
            node->parentFolderNode()->replaceSubtree(node, nullptr);
    } else if (node) {
        FolderNode *fn = node->asFolderNode();
        QTC_ASSERT(fn, return);
        const FilePaths entries = directory.dirEntries(workspaceDirFilter);
        const QList<IVersionControl *> &versionControls = VcsManager::versionControls();
        // One directory can gain or lose any number of entries at once, and a change
        // reported per entry walks and sorts the whole project each time. Collect them
        // and report once, the way scan() adds a freshly scanned directory.
        bool changed = false;
        for (auto entry : entries) {
            if (isFiltered(entry, versionControls))
                continue;
            if (entry.isDir()) {
                if (!fn->folderNode(entry))
                    scan(entry);
            } else if (!fn->fileNode(entry)) {
                fn->addNode(std::make_unique<FileNode>(entry, Node::fileTypeForFileName(entry)));
                changed = true;
            }
        }
        QList<Node *> toRemove;
        auto filter = [&entries, &toRemove](Node *n) {
            if (!entries.contains(n->filePath()))
                toRemove << n;
        };
        fn->forEachFileNode(filter);
        fn->forEachFolderNode(filter);
        // Kept alive until after the notification, as replaceSubtree() does.
        std::vector<std::unique_ptr<Node>> removed;
        removed.reserve(toRemove.size());
        for (auto n : std::as_const(toRemove)) {
            removed.push_back(fn->takeNode(n));
            changed = true;
        }
        if (changed)
            fn->notifySubtreeChanged();
    } else {
        scan(directory);
    }
}

void WorkspaceBuildSystem::scan(const FilePath &path)
{
    qobject_cast<WorkspaceProject *>(project())->scan(path);
    emitBuildSystemUpdated();
}

void WorkspaceProject::scan(const FilePath &path)
{
    if (!Utils::insert(m_scanSet, path))
        return;

    const auto scanLimit = std::make_shared<int>();
    using ResultType = TreeScanner::Result;
    const auto onSetup = [this, path, scanLimit](Async<ResultType> &task) {
        if (path != projectDirectory() && m_scanTruncated)
            return QtTaskTree::SetupResult::StopWithSuccess;
        *scanLimit = m_scanLimit;
        const auto filter = [filters = m_filters](const MimeType &, const FilePath &filePath) {
            return anyOf(filters, [filePath](const QRegularExpression &filter) {
                return filter.match(filePath.path()).hasMatch();
            });
        };
        task.setConcurrentCallData(&TreeScanner::scanForFilesWithLimit, path, filter,
                                   workspaceDirFilter, &TreeScanner::genericFileType,
                                   *scanLimit);
        connect(&task, &AsyncBase::started, this, [&task] {
            auto progress = ProgressManager::addTask(task.future(), Tr::tr("Scanning Workspace"),
                                                     "ProjectExplorer.WorkspaceScan");
            progress->setCancelEnabled(false);
        });
        return QtTaskTree::SetupResult::Continue;
    };
    const auto onDone = [this, path, scanLimit](const Async<ResultType> &task) {
        if (!task.isResultAvailable())
            return;

        if (path == projectDirectory())
            TaskHub::clearAndRemoveTask(m_scanLimitWarning);

        TreeScanner::Result result = task.takeResult();
        m_scanTruncated = result.entryLimitReached;
        if (m_scanTruncated) {
            m_scanLimitWarning = OtherTask(
                Task::Warning,
                Tr::tr("Stopped scanning %1 after %2 entries. Exclude generated directories "
                       "or adjust files.scanLimit in the workspace file, then rescan.")
                    .arg(path.toUserOutput(), QString::number(*scanLimit)));
            TaskHub::addTask(m_scanLimitWarning);
            if (m_watcher)
                m_watcher->clear();
        }
        auto addNodes = [this, &result](FolderNode *parent) {
            QElapsedTimer timer;
            timer.start();
            const QList<IVersionControl *> versionControls = VcsManager::versionControls();
            for (auto &node : result.firstLevelNodes)
                parent->addNode(std::move(node));
            qCDebug(wsbs) << "Added nodes in" << timer.elapsed() << "ms";
            if (m_scanTruncated)
                return;
            FilePaths toWatch;
            auto collectWatchFolders = [this, &toWatch, &versionControls](FolderNode *fn) {
                if (!isFiltered(fn->path(), versionControls))
                    toWatch << fn->path();
            };
            collectWatchFolders(parent);
            parent->forEachNode({}, collectWatchFolders);
            qCDebug(wsbs) << "Added and collected nodes in" << timer.elapsed() << "ms"
                          << toWatch.size() << "dirs";
            m_watcher->addDirectories(toWatch, FileSystemWatcher::WatchAllChanges);
            qCDebug(wsbs) << "Added and and collected and watched nodes in" << timer.elapsed()
                          << "ms";
        };

        if (path == projectDirectory()) {
            qCDebug(wsbs) << "Finished scanning new root" << path;
            auto root = std::make_unique<ProjectNode>(path);
            root->setDisplayName(displayName());
            m_watcher.reset(new FileSystemWatcher);
            connect(m_watcher.get(), &FileSystemWatcher::directoryChanged, this,
                    [this](const FilePath &path) { handleDirectoryChanged(path); });

            addNodes(root.get());
            setRootProjectNode(std::move(root));
        } else {
            qCDebug(wsbs) << "Finished scanning subdir" << path;
            FolderNode *parent = findAvailableParent(rootProjectNode(), path);
            const FilePath relativePath = path.relativeChildPath(parent->filePath());
            const QString firstRelativeFolder = relativePath.path().left(
                relativePath.path().indexOf('/'));
            const FilePath nodePath = parent->filePath() / firstRelativeFolder;
            auto newNode = std::make_unique<FolderNode>(nodePath);
            newNode->setDisplayName(firstRelativeFolder);
            addNodes(newNode.get());
            parent->replaceSubtree(nullptr, std::move(newNode));
        }
    };

    const auto onTreeSetup = [this, path] { m_scanSet.remove(path); };

    m_taskTreeRunner.enqueue({AsyncTask<ResultType>(onSetup, onDone)}, onTreeSetup);
}

void WorkspaceProject::addTargetForExecutable(const Utils::FilePath &path)
{
    QTC_ASSERT(projectFilePath().exists(), return);
    if (Result<QJsonObject> json = projectDefinition(projectFilePath())) {
        QJsonArray targets = (*json)[TARGETS_KEY].toArray();
        for (const QJsonValue &target : std::as_const(targets)) {
            QTC_ASSERT(target.isObject(), continue);
            const QJsonObject targetObject = target.toObject();
            const FilePath executable = FilePath::fromUserInput(
                targetObject["executable"].toString());

            if (executable == path) // path is already a target so do not add it a second time
                return;
        }

        QJsonObject target;
        target["name"] = path.baseName();
        target["executable"] = QString("%{ActiveProject:ProjectDirectory}/%1")
                                   .arg(path.relativePathFromDir(projectDirectory()));
        targets << target;
        json->insert(TARGETS_KEY, targets);
        saveProjectDefinition(*json);
    }
}

bool WorkspaceProject::isFiltered(const FilePath &path, QList<IVersionControl *> versionControls) const
{
    const bool explicitlyExcluded = anyOf(m_filters, [path](const QRegularExpression &filter) {
        return filter.match(path.path()).hasMatch();
    });
    if (explicitlyExcluded)
        return true;
    return anyOf(versionControls, [path](const IVersionControl *vc) {
        return vc->isVcsFileOrDirectory(path);
    });
}

class WorkspaceRunConfiguration : public RunConfiguration
{
public:
    WorkspaceRunConfiguration(BuildConfiguration *bc, Id id)
        : RunConfiguration(bc, id)
    {
        enabled.setVisible(false);
        environment.setSupportForBuildEnvironment(bc);

        hint.setText(Tr::tr("Clone the configuration to change it, or edit the \"%1\" file.")
                         .arg(QString(ProjectExplorer::Constants::PROJECT_QTC_DIR)
                              + "/project.json"));

        const BuildTargetInfo bti = buildTargetInfo();
        executable.setLabelText(Tr::tr("Executable:"));
        executable.setExecutable(bti.targetFilePath);
        executable.setSettingsKey("Workspace.RunConfiguration.Executable");
        executable.setEnvironment(environment.environment());
        connect(&environment, &EnvironmentAspect::environmentChanged, this, [this]  {
            executable.setEnvironment(environment.environment());
        });

        auto argumentsAsString = [this]() {
            return CommandLine{
                "", buildTargetInfo().additionalData.toMap()["arguments"].toStringList()}
                .arguments();
        };

        arguments.setLabelText(Tr::tr("Arguments:"));
        arguments.setArguments(argumentsAsString());
        arguments.setSettingsKey("Workspace.RunConfiguration.Arguments");

        workingDirectory.setLabelText(Tr::tr("Working directory:"));
        if (!bti.workingDirectory.isEmpty())
            workingDirectory.setDefaultWorkingDirectory(bti.workingDirectory);
        workingDirectory.setSettingsKey("Workspace.RunConfiguration.WorkingDirectory");
        workingDirectory.setEnvironment(&environment);

        setUpdater([this, argumentsAsString] {
            if (enabled.value()) // skip the update for cloned run configurations
                return;
            const BuildTargetInfo bti = buildTargetInfo();
            executable.setExecutable(bti.targetFilePath);
            arguments.setArguments(argumentsAsString());
            if (!bti.workingDirectory.isEmpty())
                workingDirectory.setDefaultWorkingDirectory(bti.workingDirectory);

            // Workaround: TerminalAspect::setUseTerminalHint will only enable if the project settings
            // allow it. So instead we fake the user having set the value via "fromMap" here.
            static_cast<BaseAspect *>(&terminal)->fromMap(
                Utils::storeFromVariant(
                    QVariantMap{{"RunConfiguration.UseTerminal", bti.usesTerminal}}));
            // terminal.setUseTerminalHint(bti.usesTerminal);
        });

        setRunnableModifier([this](Utils::ProcessRunData &prcsRunData) {
            prcsRunData.command.setExecutable(findIfRelative(prcsRunData.command.executable()));
            prcsRunData.workingDirectory = findIfRelative(prcsRunData.workingDirectory, true);
        });

        auto enabledUpdater = [this] { setEnabled(enabled.value()); };
        connect(&enabled, &BaseAspect::changed, this, enabledUpdater);
        connect(this, &AspectContainer::fromMapFinished, this, enabledUpdater);
        enabledUpdater();
        enabled.setSettingsKey("Workspace.RunConfiguration.Enabled");
    }

    RunConfiguration *clone(BuildConfiguration *bc) override
    {
        RunConfiguration *result = RunConfiguration::clone(bc);
        dynamic_cast<WorkspaceRunConfiguration *>(result)->enabled.setValue(true);
        return result;
    }

    FilePath findIfRelative(const FilePath &fp, bool isDir = false) const
    {
        if (fp.isAbsolutePath())
            return fp;

        const BuildSystem *bs = buildSystem();
        if (!bs)
            return fp;

        const Project *project = bs->project();
        if (!project)
            return fp;

        if (auto bc = activeBuildConfig(bs->project())) {
            const FilePath inBuildDirPath = bc->buildDirectory().resolvePath(fp);
            if ((isDir && inBuildDirPath.isDir()) || inBuildDirPath.isExecutableFile())
                return inBuildDirPath;
        }

        const FilePath inProjectDirPath = project->projectDirectory().resolvePath(fp);

        if ((isDir && inProjectDirPath.isDir()) || inProjectDirPath.isExecutableFile())
            return inProjectDirPath;

        return fp;
    }

    TextDisplay hint{this};
    EnvironmentAspect environment{this};
    ExecutableAspect executable{this};
    ArgumentsAspect arguments{this};
    WorkingDirectoryAspect workingDirectory{this};
    BoolAspect enabled{this};
    TerminalAspect terminal{this};
};

class WorkspaceProjectRunConfigurationFactory : public RunConfigurationFactory
{
public:
    WorkspaceProjectRunConfigurationFactory()
    {
        registerRunConfiguration<WorkspaceRunConfiguration>(Id(Constants::WORKSPACE_RUNCONFIG_ID));
        addSupportedProjectType(WORKSPACE_PROJECT_ID);
    }
};

class WorkspaceBuildConfiguration : public BuildConfiguration
{
    Q_OBJECT
public:
    WorkspaceBuildConfiguration(Target *target, Id id)
        : BuildConfiguration(target, id)
    {
        setInitializer([this](const BuildInfo &info) {
            const QVariantMap extraInfos = info.extraInfo.toMap();
            if (extraInfos.empty())
                return;
            BuildStepList *steps = buildSteps();
            for (const QVariant &buildStep : extraInfos["steps"].toList()) {
                const QVariantMap bs = buildStep.toMap();
                auto step = new Internal::ProcessStep(steps, Constants::CUSTOM_PROCESS_STEP);
                step->setCommand(FilePath::fromUserInput(bs["executable"].toString()));
                step->setArguments(bs["arguments"].toStringList());
                FilePath wd = FilePath::fromUserInput(bs["workingDirectory"].toString());
                if (wd.isEmpty())
                    wd = "%{ActiveProject:BuildConfig:Path}";
                step->setWorkingDirectory(wd, project()->projectDirectory());
                steps->appendStep(step);
            }
            initializeExtraInfo(extraInfos);
        });
        setBuildDirectoryHistoryCompleter("Workspace.BuildDir.History");
        setConfigWidgetDisplayName(Tr::tr("Workspace Manager"));
    }

    void initializeExtraInfo(const QVariantMap &extraInfos)
    {
        resetExtraInfo();
        if (extraInfos["forSetup"].toBool()) {
            originalExtraInfo = extraInfos;
            setEnabled(false);
            buildInfoResetConnection = connect(
                this, &BaseAspect::changed, this, &WorkspaceBuildConfiguration::resetExtraInfo);
            for (BuildStep *step : buildSteps()->steps())
                step->setEnabled(false);
        }
        if (extraInfos.contains("env")) {
            EnvironmentItems envItems = extraInfos["env"].value<EnvironmentItems>();
            for (auto &envItem : envItems)
                envItem.value = macroExpander()->expand(envItem.value);

            setUserEnvironmentChanges(EnvironmentChanges(envItems));
            originalExtraInfo->remove("env");
        }
    }

    void fromMap(const Store &map) override
    {
        BuildConfiguration::fromMap(map);
        initializeExtraInfo(mapFromStore(storeFromVariant(map.value("extraInfo"))));
    }

    void toMap(Store &map) const override
    {
        BuildConfiguration::toMap(map);
        if (originalExtraInfo)
            map.insert("extraInfo", *originalExtraInfo);
    }

    BuildConfiguration *clone(Target *target) const override
    {
        auto clone = BuildConfiguration::clone(target);
        if (auto bc = qobject_cast<WorkspaceBuildConfiguration *>(clone); QTC_GUARD(bc))
            bc->resetExtraInfo();
        return clone;
    }

    void resetExtraInfo()
    {
        originalExtraInfo.reset();
        disconnect(buildInfoResetConnection);
        setEnabled(true);
        for (auto step : buildSteps()->steps())
            step->setEnabled(true);
    }

    std::optional<QVariantMap> originalExtraInfo;
    QMetaObject::Connection buildInfoResetConnection;
};

class WorkspaceBuildConfigurationFactory : public BuildConfigurationFactory
{
public:
    static WorkspaceBuildConfigurationFactory *m_instance;

    WorkspaceBuildConfigurationFactory()
    {
        QTC_CHECK(m_instance == nullptr);
        m_instance = this;
        registerBuildConfiguration<WorkspaceBuildConfiguration>
                ("WorkspaceProject.BuildConfiguration");

        setSupportedProjectType(WORKSPACE_PROJECT_ID);
        setSupportedProjectMimeTypeName(WORKSPACE_MIMETYPE);

        setBuildGenerator([this](const Kit *, const FilePath &projectPath, bool forSetup) {
            QList<BuildInfo> result = parseBuildConfigurations(projectPath, forSetup);

            // We always add a default empty build configuration. This fixes several issues:
            // - If there are no build configurations defined in the project.json file,
            //   there is at least one build configuration to select.
            // - If the user changes all build configurations at once, there is always one
            //   that remains valid. The rest of the application cannot cope with there being
            //   a target without any build configurations.
            BuildInfo info;
            info.buildSystemName = WorkspaceBuildSystem::name();
            info.factory = this;
            info.typeName = Tr::tr("Empty");
            info.projectDirectory = projectPath.parentDir().parentDir();
            info.buildDirectory = info.projectDirectory.pathAppended("build");
            info.displayName = msgBuildConfigurationDefault();
            result << info;

            return result;
        });
    }

    static QList<BuildInfo> parseBuildConfigurations(const FilePath &projectPath, bool forSetup = false)
    {
        const QJsonObject json = projectDefinition(projectPath).value_or(QJsonObject());
        const QJsonArray buildConfigs = json.value("build.configuration").toArray();
        QList<BuildInfo> buildInfos;
        for (const QJsonValue &buildConfig : buildConfigs) {
            QTC_ASSERT(buildConfig.isObject(), continue);

            BuildInfo buildInfo;
            const QJsonObject buildConfigObject = buildConfig.toObject();
            buildInfo.displayName = buildConfigObject["name"].toString();
            if (buildInfo.displayName.isEmpty())
                continue;
            buildInfo.typeName = Tr::tr("Copy of %1").arg(buildInfo.displayName);
            buildInfo.factory = m_instance;
            buildInfo.buildDirectory = FilePath::fromUserInput(
                buildConfigObject["buildDirectory"].toString());
            if (buildInfo.buildDirectory.isRelativePath()) {
                buildInfo.buildDirectory = projectPath.parentDir().parentDir().resolvePath(
                    buildInfo.buildDirectory);
            }

            QVariantList buildSteps;
            for (const QJsonValue &step : buildConfigObject["steps"].toArray()) {
                if (step.isObject() && step.toObject().contains("executable"))
                    buildSteps.append(step.toObject().toVariantMap());
            }
            if (buildSteps.isEmpty())
                continue;
            QVariantMap extraInfo = buildConfigObject.toVariantMap();
            extraInfo["forSetup"] = forSetup;

            if (buildConfigObject.contains("env")) {
                QJsonObject envObject = buildConfigObject["env"].toObject();
                EnvironmentItems envItems;

                for (QString key : envObject.keys()) {
                    QString value = envObject[key].toString();
                    EnvironmentItem::Operation op = EnvironmentItem::Operation::SetEnabled;
                    if (key.startsWith('+')) {
                        key = key.mid(1).trimmed();
                        op = EnvironmentItem::Operation::Prepend;
                    } else if (key.endsWith('+')) {
                        key = key.left(key.length() - 1).trimmed();
                        op = EnvironmentItem::Operation::Append;
                    } else if (key.startsWith('-')) {
                        key = key.mid(1).trimmed();
                        op = EnvironmentItem::Operation::Unset;
                    }

                    envItems.append(EnvironmentItem(key, value, op));
                }

                extraInfo["env"] = QVariant::fromValue(envItems);
            }

            buildInfo.extraInfo = extraInfo;

            buildInfos.append(buildInfo);
        }
        return buildInfos;
    }
};

WorkspaceBuildConfigurationFactory *WorkspaceBuildConfigurationFactory::m_instance = nullptr;

WorkspaceProject::~WorkspaceProject()
{
    TaskHub::clearAndRemoveTask(m_scanLimitWarning);
}

WorkspaceProject::WorkspaceProject(const FilePath &file, const QJsonObject &defaultConfiguration)
    : Project(FOLDER_MIMETYPE, file.isDir() ? file / Constants::PROJECT_QTC_DIR / "project.json"
                                            : file)
{
    QTC_CHECK(projectFilePath().absolutePath().ensureWritableDir());
    if (!projectFilePath().exists() && QTC_GUARD(projectFilePath().ensureExistingFile())) {
        QJsonObject projectJson = defaultConfiguration;
        projectJson.insert("$schema", "https://download.qt.io/official_releases/qtcreator/latest/installer_source/jsonschemas/project.json");
        QJsonArray excludes = projectJson.value(FILES_EXCLUDE_KEY).toArray();
        excludes.append(QString(ProjectExplorer::Constants::PROJECT_QTC_DIR
                                + QString("/project.json.user")));
        projectJson.insert(FILES_EXCLUDE_KEY, excludes);
        projectFilePath().writeFileContents(QJsonDocument(projectJson).toJson());
    }

    setType(WORKSPACE_PROJECT_ID);
    setDisplayName(projectDirectory().fileName());
    setBuildSystemCreator<WorkspaceBuildSystem>();

    connect(this, &Project::projectFileIsDirty, this, &WorkspaceProject::updateBuildConfigurations);
}

FilePath WorkspaceProject::projectDirectory() const
{
    return Project::projectDirectory().parentDir();
}

Project::RestoreResult WorkspaceProject::fromMap(const Store &map, QString *errorMessage)
{
    if (const RestoreResult res = Project::fromMap(map, errorMessage); res != RestoreResult::Ok)
        return res;

    if (!activeTarget()) {
        addTargetForDefaultKit();
    } else {
        // For projects created with Qt Creator < 17.
        for (Target *const t : targets()) {
            if (t->buildConfigurations().isEmpty())
                t->updateDefaultBuildConfigurations();
            QTC_CHECK(!t->buildConfigurations().isEmpty());
        }
    }
    return RestoreResult::Ok;
}

void WorkspaceProject::updateBuildConfigurations()
{
    qCDebug(wsp) << "Updating build configurations for" << displayName();
    const QList<BuildInfo> buildInfos
        = WorkspaceBuildConfigurationFactory::parseBuildConfigurations(projectFilePath(), true);
    for (Target *target : targets()) {
        qCDebug(wsp) << "Updating build configurations for target" << target->displayName();
        QList<BuildInfo> toAdd = buildInfos;
        QString removedActiveBuildConfiguration;
        for (BuildConfiguration *bc : target->buildConfigurations()) {
            auto *wbc = qobject_cast<WorkspaceBuildConfiguration *>(bc);
            if (!wbc)
                continue;
            if (std::optional<QVariantMap> extraInfo = wbc->originalExtraInfo) {
                // remove the buildConfiguration if it is unchanged from the project file
                auto equalExtraInfo = [&extraInfo](const BuildInfo &info) {
                    return info.extraInfo == *extraInfo;
                };
                if (toAdd.removeIf(equalExtraInfo) == 0) {
                    qCDebug(wsp) << " Removing build configuration" << wbc->displayName();
                    if (target->activeBuildConfiguration() == wbc)
                        removedActiveBuildConfiguration = wbc->displayName();
                    target->removeBuildConfiguration(bc);
                }
            }
        }
        for (const BuildInfo &buildInfo : toAdd) {
            if (BuildConfiguration *bc = buildInfo.factory->create(target, buildInfo)) {
                qCDebug(wsp) << " Adding build configuration" << bc->displayName();
                target->addBuildConfiguration(bc);
                if (!removedActiveBuildConfiguration.isEmpty()
                    && (bc->displayName() == removedActiveBuildConfiguration
                        || toAdd.size() == 1)) {
                    target->setActiveBuildConfiguration(bc, SetActive::NoCascade);
                }
            }
        }
    }
}

void WorkspaceProject::saveProjectDefinition(const QJsonObject &json)
{
    FileSaver saver(projectFilePath());
    saver.write(QJsonDocument(json).toJson());
    saver.finalize();
}

void WorkspaceProject::excludePath(const FilePath &path)
{
    QTC_ASSERT(projectFilePath().exists(), return);
    if (Result<QJsonObject> json = projectDefinition(projectFilePath())) {
        QJsonArray excludes = (*json)[FILES_EXCLUDE_KEY].toArray();
        const QString relative = path.relativePathFromDir(projectDirectory());
        if (excludes.contains(relative))
            return;
        excludes << relative;
        json->insert(FILES_EXCLUDE_KEY, excludes);
        saveProjectDefinition(*json);
    }
}

void WorkspaceProject::excludeNode(Node *node)
{
    node->setEnabled(false);
    if (auto fileNode = node->asFileNode()) {
        excludePath(fileNode->path());
    } else if (auto folderNode = node->asFolderNode()) {
        folderNode->forEachNode([](Node *node) { node->setEnabled(false); });
        excludePath(folderNode->path());
    }
}

void setupWorkspaceProject(QObject *guard)
{
    ProjectManager::registerProjectType<WorkspaceProject>(FOLDER_MIMETYPE);
    ProjectManager::registerProjectType<WorkspaceProject>(WORKSPACE_MIMETYPE);

    QAction *excludeAction = nullptr;
    ActionBuilder(guard, EXCLUDE_ACTION_ID)
        .setContext(WORKSPACE_PROJECT_ID)
        .setText(Tr::tr("Exclude from Project"))
        .addToContainer(Constants::M_FOLDERCONTEXT, Constants::G_FOLDER_OTHER)
        .addToContainer(Constants::M_FILECONTEXT, Constants::G_FILE_OTHER)
        .bindContextAction(&excludeAction)
        .setCommandAttribute(Command::CA_Hide)
        .addOnTriggered(guard, [] {
            Node *node = ProjectTree::currentNode();
            QTC_ASSERT(node, return);
            const auto project = qobject_cast<WorkspaceProject *>(node->getProject());
            QTC_ASSERT(project, return);
            project->excludeNode(node);
        });

    QAction *rescanAction = nullptr;
    ActionBuilder(guard, RESCAN_ACTION_ID)
        .setContext(WORKSPACE_PROJECT_ID)
        .setText(Tr::tr("Rescan Workspace"))
        .addToContainer(Constants::M_PROJECTCONTEXT, Constants::G_PROJECT_REBUILD)
        .bindContextAction(&rescanAction)
        .setCommandAttribute(Command::CA_Hide)
        .addOnTriggered(guard, [] {
            Node *node = ProjectTree::currentNode();
            QTC_ASSERT(node, return);
            const auto project = qobject_cast<WorkspaceProject *>(node->getProject());
            QTC_ASSERT(project, return);
            if (auto buildSystem = dynamic_cast<WorkspaceBuildSystem *>(project->activeBuildSystem()))
                buildSystem->reparse(true);
        });

    QObject::connect(
        ProjectTree::instance(),
        &ProjectTree::aboutToShowContextMenu,
        ProjectExplorerPlugin::instance(),
        [excludeAction, rescanAction](Node *node) {
            const bool visible = node && qobject_cast<WorkspaceProject *>(node->getProject());
            excludeAction->setVisible(visible);
            rescanAction->setVisible(visible);
            if (visible) {
                excludeAction->setEnabled(node->isEnabled());
                bool enableRescan = false;
                if (BuildSystem *buildSystem = activeBuildSystem(node->getProject()))
                    enableRescan = !buildSystem->isParsing();
                rescanAction->setEnabled(enableRescan);
            }
        });

    static WorkspaceProjectRunConfigurationFactory theRunConfigurationFactory;
    static ProcessRunnerFactory theRunWorkerFactory{{Constants::WORKSPACE_RUNCONFIG_ID}};
    static WorkspaceBuildConfigurationFactory theBuildConfigurationFactory;
}

#ifdef WITH_TESTS
class WorkspaceProjectTest final : public QObject
{
    Q_OBJECT

private slots:
    void testWorkspaceScanLimitChange()
    {
        Kit *createdKit = nullptr;
        if (!KitManager::defaultKit()) {
            createdKit = KitManager::registerKit([](Kit *) {});
            KitManager::setDefaultKit(createdKit);
        }
        const auto cleanupKit = qScopeGuard([createdKit] {
            if (createdKit)
                KitManager::deregisterKit(createdKit);
        });
        const TemporaryDirectory directory("qtc-workspace-limit-XXXXXX");
        QVERIFY(directory.isValid());
        const FilePath configuration = directory.filePath(".qtcreator/project.json");
        QVERIFY(configuration.parentDir().ensureWritableDir());
        QVERIFY(configuration.writeFileContents(R"({"files.scanLimit": 1})"));
        const FilePath source = directory.filePath("example.cpp");
        QVERIFY(source.writeFileContents("int main() {}\n"));

        int activeWarnings = 0;
        const QMetaObject::Connection addedConnection = connect(
            &taskHub(), &TaskHub::taskAdded, this, [&activeWarnings](const Task &task) {
                if (task.description().contains("files.scanLimit"))
                    ++activeWarnings;
            });
        const QMetaObject::Connection removedConnection = connect(
            &taskHub(), &TaskHub::taskRemoved, this, [&activeWarnings](const Task &task) {
                if (task.description().contains("files.scanLimit"))
                    --activeWarnings;
            });
        const auto disconnectSignals = qScopeGuard([&] {
            disconnect(addedConnection);
            disconnect(removedConnection);
        });
        const OpenProjectResult result = ProjectExplorerPlugin::openProject(directory.path(), false);
        QVERIFY2(result.project(), qPrintable(result.errorMessage()));
        auto *project = qobject_cast<WorkspaceProject *>(result.project());
        QVERIFY(project);
        const auto cleanup = qScopeGuard([project] { ProjectManager::removeProject(project); });
        QTRY_COMPARE(project->scanLimit(), 1);
        QTRY_COMPARE(activeWarnings, 1);
        QTRY_VERIFY(project->rootProjectNode());

        QVERIFY(configuration.writeFileContents(R"({"files.scanLimit": 0})"));
        emit project->projectFileIsDirty(configuration);
        QTRY_COMPARE(project->scanLimit(), 0);
        QTRY_COMPARE(activeWarnings, 0);
        QTRY_VERIFY(project->rootProjectNode()->findNode([&source](Node *node) {
            return node->filePath() == source;
        }));

        const FilePath added = directory.filePath("later.cpp");
        QVERIFY(added.writeFileContents("int later;\n"));
        QTRY_VERIFY(project->rootProjectNode()->findNode([&added](Node *node) {
            return node->filePath() == added;
        }));
        QCOMPARE(activeWarnings, 0);
    }

};

QObject *createWorkspaceProjectTest()
{
    return new WorkspaceProjectTest;
}
#endif

} // namespace ProjectExplorer

#include "workspaceproject.moc"
