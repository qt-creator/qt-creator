// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "westbuildstep.h"

#include "zephyrconstants.h"
#include "zephyrsettings.h"
#include "zephyrrun.h"
#include "zephyrtr.h"

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/messagemanager.h>

#include <projectexplorer/abstractprocessstep.h>
#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/buildmanager.h>
#include <projectexplorer/buildsteplist.h>
#include <projectexplorer/deployconfiguration.h>
#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/processparameters.h>
#include <projectexplorer/project.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/projectmanager.h>
#include <projectexplorer/target.h>
#include <projectexplorer/ioutputparser.h>
#include <projectexplorer/task.h>

#include <qtsupport/qtkitaspect.h>
#include <qtsupport/baseqtversion.h>

#include <utils/algorithm.h>
#include <utils/aspects.h>
#include <utils/layoutbuilder.h>
#include <utils/outputformatter.h>
#include <utils/pathchooser.h>
#include <utils/qtcprocess.h>
#include <utils/result.h>
#include <utils/shutdownguard.h>
#include <utils/terminalhooks.h>

#include <QCompleter>
#include <QDesktopServices>
#include <QDir>
#include <QSettings>
#include <QStringListModel>
#include <QUrlQuery>

#ifdef WITH_TESTS
#include <projectexplorer/kitmanager.h>

#include <utils/devicefileaccess.h>
#include <utils/hostosinfo.h>

#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#endif

using namespace Core;
using namespace ProjectExplorer;
using namespace QtTaskTree;
using namespace Utils;

namespace Zephyr::Internal {

static const char SDK_INSTALL_SCHEME[] = "zephyr-sdk-install";

// The build step summary asks on every edit, and each isDir() can be a round trip
// to a device. Parsing the project again looks again.
static QHash<FilePath, FilePath> &projectWorkspaces()
{
    static QHash<FilePath, FilePath> theProjectWorkspaces;
    return theProjectWorkspaces;
}

static FilePath projectWorkspace(const FilePath &projectDir)
{
    QHash<FilePath, FilePath> &workspaces = projectWorkspaces();
    if (const auto it = workspaces.constFind(projectDir); it != workspaces.cend())
        return *it;
    FilePath workspace;
    for (FilePath dir = projectDir; !dir.isEmpty(); dir = dir.parentDir()) {
        if ((dir / ".west").isDir()) {
            workspace = dir;
            break;
        }
        if (dir.isRootPath())
            break;
    }
    workspaces.insert(projectDir, workspace);
    return workspace;
}

void forgetProjectWorkspace(const FilePath &projectDir)
{
    projectWorkspaces().remove(projectDir);
}

// West looks for .west/ upwards from the working directory, so the workspace of
// a project wins over the configured one.
FilePath westWorkingDirectory(const Project *project)
{
    if (project) {
        if (const FilePath workspace = projectWorkspace(project->projectDirectory());
            !workspace.isEmpty()) {
            return workspace;
        }
    }
    const FilePath ws = settings().workspaceDir();
    return ws.isEmpty() && project ? project->projectDirectory() : ws;
}

// West runs on the build device of the kit, which sees the files of the host,
// for example in the mounts of a Docker container, under its own paths.
FilePath onBuildDevice(const Kit *kit, const FilePath &path)
{
    const IDeviceConstPtr device = BuildDeviceKitAspect::device(kit);
    if (!device || path.isEmpty() || path.isSameDevice(device->rootPath()))
        return path;
    return device->rootPath().withNewMappedPath(path);
}

FilePath westRunDirectory(const BuildConfiguration *bc)
{
    return onBuildDevice(bc->kit(), westWorkingDirectory(bc->project()));
}

// The setting names the west of the host. Another device has its own. Either is
// looked up in the PATH that west runs with, or else in the device's PATH. The build
// steps need it absolute, as they do not search a device's PATH, and the build step
// summary asks on every edit, so the outcome is kept until the devices change or a
// build starts.
static QHash<FilePaths, FilePath> &westExecutableCache()
{
    static QHash<FilePaths, FilePath> found;
    static const QMetaObject::Connection clearOnUpdate
        = QObject::connect(DeviceManager::instance(), &DeviceManager::updated,
                           DeviceManager::instance(), [] { found.clear(); });
    return found;
}

FilePath westExecutable(const FilePath &workingDir, const Environment &env)
{
    const FilePath west = settings().westFilePath();
    const FilePath onDevice = west.isSameDevice(workingDir) ? west : workingDir.withNewPath("west");
    const FilePaths dirs = Utils::transform(env.path(), [&workingDir](const FilePath &dir) {
        return workingDir.withNewPath(dir.path());
    });
    QHash<FilePaths, FilePath> &found = westExecutableCache();
    const FilePaths key = FilePaths{onDevice} + dirs;
    if (const auto it = found.constFind(key); it != found.cend())
        return *it;
    const FilePath result = dirs.isEmpty() ? onDevice.searchInPath()
                                           : onDevice.searchInDirectories(dirs);
    const FilePath westOnDevice = result.isEmpty() ? onDevice : result;
    found.insert(key, westOnDevice);
    return westOnDevice;
}

static void runWestInTerminal(const QStringList &westArgs, const FilePath &workingDir,
                              const std::optional<Environment> &env = std::nullopt)
{
    const OsType osType = workingDir.osType();
    const FilePath west = westExecutable(workingDir, env.value_or(Environment()));
    QString command = ProcessArgs::quoteArg(west.nativePath(), osType);
    for (const QString &arg : westArgs)
        command += ' ' + ProcessArgs::quoteArg(arg, osType);

    CommandLine cmd;
    if (osType == OsTypeWindows)
        cmd = CommandLine(workingDir.findCmdExe(), "/s /k \"" + command + '"',
                         CommandLine::Raw);
    else
        cmd = {workingDir.withNewPath("/bin/bash"), {"-c", command + "; exec $SHELL"}};
    Terminal::Hooks::instance().openTerminal({cmd, workingDir, env});
}

static QString sdkInstallUrl(const FilePath &workspaceDir)
{
    QUrlQuery query;
    // QUrlQuery takes the value as already encoded.
    query.addQueryItem("dir", QString::fromLatin1(QUrl::toPercentEncoding(
                                  workspaceDir.toSettings().toString(), "/:")));
    QUrl url;
    url.setScheme(SDK_INSTALL_SCHEME);
    url.setPath("install");
    url.setQuery(query);
    return url.toString(QUrl::FullyEncoded);
}

static FilePath sdkInstallDirectory(const QUrl &url)
{
    return FilePath::fromSettings(QUrlQuery(url).queryItemValue("dir", QUrl::FullyDecoded));
}

class WestSdkInstaller : public QObject
{
    Q_OBJECT

public:
    WestSdkInstaller()
    {
        QDesktopServices::setUrlHandler(SDK_INSTALL_SCHEME, this, "install");
    }

    ~WestSdkInstaller()
    {
        QDesktopServices::unsetUrlHandler(SDK_INSTALL_SCHEME);
    }

public slots:
    void install(const QUrl &url)
    {
        const FilePath dir = sdkInstallDirectory(url);
        if (const BuildConfiguration *bc = activeBuildConfigForActiveProject();
            bc && !dir.isEmpty() && westRunDirectory(bc) == dir) {
            runWestInTerminal({"sdk", "install"}, dir, bc->environment());
            return;
        }
        runWestInTerminal({"sdk", "install"}, dir.isEmpty() ? settings().workspaceDir() : dir);
    }
};

class ZephyrActions final : public QObject
{
public:
    ZephyrActions()
    {
        namespace PEC = ProjectExplorer::Constants;

        auto addAction = [this](const char *id, const QString &text, QAction **action,
                                const std::function<void(BuildConfiguration *)> &handler) {
            ActionBuilder(this, Id("Zephyr.").withSuffix(id))
                .setText(text)
                .bindContextAction(action)
                .setCommandAttribute(Command::CA_Hide)
                .addToContainer(PEC::M_BUILD_TOOL, PEC::G_BUILD_TOOL)
                .addOnTriggered(this, [handler] {
                    if (BuildConfiguration *bc = activeBuildConfigForActiveProject())
                        handler(bc);
                });
        };

        addAction("Menuconfig", Tr::tr("Run Zephyr menuconfig"), &m_menuconfigAction,
                  [](BuildConfiguration *bc) { runBuildTarget(bc, "menuconfig"); });
        addAction("Guiconfig", Tr::tr("Run Zephyr guiconfig"), &m_guiconfigAction,
                  [](BuildConfiguration *bc) { runBuildTarget(bc, "guiconfig"); });
        addAction("RamReport", Tr::tr("Show Zephyr RAM Report"), &m_ramReportAction,
                  [](BuildConfiguration *bc) { runBuildTarget(bc, "ram_report"); });
        addAction("RomReport", Tr::tr("Show Zephyr ROM Report"), &m_romReportAction,
                  [](BuildConfiguration *bc) { runBuildTarget(bc, "rom_report"); });
        addAction("WestUpdate", Tr::tr("Run west update"), &m_westUpdateAction,
                  [](BuildConfiguration *bc) {
                      runWestInTerminal({"update"}, westRunDirectory(bc), bc->environment());
                  });

        connect(ProjectManager::instance(), &ProjectManager::startupProjectChanged,
                this, &ZephyrActions::updateActions);
        connect(BuildManager::instance(), &BuildManager::buildStateChanged,
                this, &ZephyrActions::updateActions);
        updateActions();
    }

private:
    static QStringList buildTargetArgs(const BuildConfiguration *bc, const QString &target)
    {
        QStringList args{"build", "-d", bc->buildDirectory().nativePath()};
        const FilePath projectDir = bc->project()->projectDirectory();
        if (westWorkingDirectory(bc->project()) != projectDir)
            args << "--source-dir" << onBuildDevice(bc->kit(), projectDir).nativePath();
        return args + QStringList{"-t", target};
    }

    static bool isConfigured(const BuildConfiguration *bc)
    {
        if (bc->buildDirectory().pathAppended("CMakeCache.txt").exists())
            return true;
        MessageManager::writeDisrupting(
            Tr::tr("The build directory \"%1\" is not configured yet. Build the project first.")
                .arg(bc->buildDirectory().toUserOutput()));
        return false;
    }

    static void runBuildTarget(const BuildConfiguration *bc, const QString &target)
    {
        if (!isConfigured(bc))
            return;
        runWestInTerminal(buildTargetArgs(bc, target), westRunDirectory(bc), bc->environment());
    }

    void updateActions()
    {
        Project *project = ProjectManager::startupProject();
        const bool isZephyr = project && project->type() == Constants::ZEPHYR_PROJECT_ID;
        const bool enabled = isZephyr && !BuildManager::isBuilding(project);
        for (QAction *action : {m_menuconfigAction, m_guiconfigAction, m_ramReportAction,
                                m_romReportAction, m_westUpdateAction}) {
            action->setVisible(isZephyr);
            action->setEnabled(enabled);
        }
    }

    QAction *m_menuconfigAction = nullptr;
    QAction *m_guiconfigAction = nullptr;
    QAction *m_ramReportAction = nullptr;
    QAction *m_romReportAction = nullptr;
    QAction *m_westUpdateAction = nullptr;
};

class WestOutputParser final : public OutputTaskParser
{
public:
    explicit WestOutputParser(const FilePath &workspaceDir)
        : m_workspaceDir(workspaceDir) {}

private:
    Result handleLine(const QString &line, OutputFormat format) final
    {
        if (format != StdErrFormat)
            return Status::NotHandled;
        if (line.contains("Zephyr-sdk") && line.contains("Could not find")) {
            BuildSystemTask task(Task::Error,
                Tr::tr("Zephyr SDK (toolchain) not installed."));
            task.addLinkDetail(sdkInstallUrl(m_workspaceDir),
                Tr::tr("Run \"west sdk install\" in \"%1\"")
                    .arg(m_workspaceDir.toUserOutput()));
            scheduleTask(task, 1, 0);
            return Status::Done;
        }
        return Status::NotHandled;
    }

    FilePath m_workspaceDir;
};

static QStringList boardTargetsFromWestOutput(const QString &output)
{
    QStringList targets;
    for (const QString &line : output.split('\n')) {
        const int separator = line.indexOf(';');
        if (separator <= 0)
            continue;
        const QString name = line.left(separator).trimmed();
        targets.append(name);
        const QStringList qualifiers = line.mid(separator + 1).split(',', Qt::SkipEmptyParts);
        for (const QString &qualifier : qualifiers)
            targets.append(name + '/' + qualifier.trimmed());
    }
    return targets;
}

class BoardList final : public QObject
{
public:
    void update(const FilePath &workingDir, const Environment &env)
    {
        m_west = westExecutable(workingDir, env);
        m_workingDir = workingDir;
        m_env = env;
        if (m_process || !m_west.isExecutableFile())
            return;
        if (m_workingDir.isEmpty()) {
            m_model.setStringList({});
            return;
        }

        const FilePath west = m_west;
        const FilePath dir = m_workingDir;
        m_process.reset(new Process);
        m_process->setCommand({west, {"boards", "-f", "{name};{qualifiers}"}});
        m_process->setWorkingDirectory(dir);
        m_process->setEnvironment(m_env);
        connect(m_process.get(), &Process::done, this, [this, west, dir] {
            if (m_process->result() == ProcessResult::FinishedWithSuccess)
                m_model.setStringList(boardTargetsFromWestOutput(m_process->cleanedStdOut()));
            else
                m_model.setStringList({});
            m_process.release()->deleteLater();
            if (m_west != west || m_workingDir != dir)
                update(m_workingDir, m_env);
        });
        m_process->start();
    }

    QStringListModel m_model;

private:
    std::unique_ptr<Process> m_process;
    FilePath m_west;
    FilePath m_workingDir;
    Environment m_env;
};

static BoardList &boardList()
{
    static GuardedObject<BoardList> theBoardList;
    return theBoardList;
}

static QString boardFromWestConfig(const FilePath &workspaceDir)
{
    if (workspaceDir.isEmpty())
        return {};

    const FilePath configFile = workspaceDir.pathAppended(".west/config");
    if (!configFile.isReadableFile())
        return {};

    QSettings cfg(configFile.toFSPathString(), QSettings::IniFormat);
    QVariant board = cfg.value("build/board");
    return board.toString();
}

// West does not notice when a configured build directory changes between a single image
// and sysbuild, and a plain reconfigure fails on the other CMake source directory.
// Without an explicit choice west takes the mode from its own configuration.
static bool sysbuildSwitched(const FilePath &buildDir, const QString &sysbuildChoice)
{
    if (sysbuildChoice.isEmpty() || !(buildDir / "CMakeCache.txt").exists())
        return false;
    return (buildDir / "domains.yaml").exists() != (sysbuildChoice == "--sysbuild");
}

// West re-runs CMake only when it is given options that affect it, and Zephyr keeps
// command line Kconfig values in its cache. So when these options change, force a
// reconfigure and clear what the previous ones left behind.
static QStringList reconfigureArgs(const QStringList &configureArgs,
                                   const QStringList &lastConfigureArgs)
{
    if (configureArgs == lastConfigureArgs)
        return {};
    QStringList args{"--cmake", "--cmake-opt=-UCLI_CONFIG_*_OPTIMIZATIONS"};
    const auto hasArg = [&configureArgs](const QString &prefix) {
        return Utils::anyOf(configureArgs, [&prefix](const QString &arg) {
            return arg.startsWith(prefix);
        });
    };
    if (!hasArg("--extra-conf="))
        args.append("--cmake-opt=-DEXTRA_CONF_FILE=");
    if (!hasArg("--extra-dtc-overlay="))
        args.append("--cmake-opt=-DEXTRA_DTC_OVERLAY_FILE=");
    if (!hasArg("--cmake-opt=-DBOARD_FLASH_RUNNER="))
        args.append("--cmake-opt=-UBOARD_FLASH_RUNNER");
    if (!hasArg("--cmake-opt=-DBOARD_DEBUG_RUNNER="))
        args.append("--cmake-opt=-UBOARD_DEBUG_RUNNER");
    return args;
}

static Result<> writeConfigureStamp(const FilePath &stampFile, const QStringList &applied)
{
    if (!stampFile.parentDir().exists())
        return ResultOk;
    const Result<qint64> res = stampFile.writeFileContents(applied.join('\n').toUtf8());
    if (!res)
        return ResultError(res.error());
    return ResultOk;
}

static QStringList readConfigureStamp(const FilePath &stampFile)
{
    const QByteArray stamp = stampFile.fileContents().value_or(QByteArray());
    return QString::fromUtf8(stamp).split('\n', Qt::SkipEmptyParts);
}

static std::function<void(bool)> configureRecorder(const FilePath &stampFile,
                                                   const QStringList &applied)
{
    return [stampFile, applied](bool success) {
        const QStringList recorded = success ? applied : applied + QStringList{"<incomplete>"};
        if (const Result<> res = writeConfigureStamp(stampFile, recorded); !res)
            MessageManager::writeSilently(res.error());
    };
}

class WestBuildStep final : public AbstractProcessStep
{
public:
    WestBuildStep(BuildStepList *bsl, Id id)
        : AbstractProcessStep(bsl, id)
    {
        m_board.setSettingsKey("Zephyr.WestBuildStep.Board");
        m_board.setLabelText(Tr::tr("Board:"));
        m_board.setDisplayStyle(StringAspect::LineEditDisplay);
        m_board.setPlaceHolderText(Tr::tr("For example, qemu_x86"));
        m_board.setDefaultValue(boardFromWestConfig(westWorkingDirectory(project())));
        m_boardCompleter.setCaseSensitivity(Qt::CaseInsensitive);
        m_boardCompleter.setFilterMode(Qt::MatchContains);
        m_board.setCompleter(&m_boardCompleter);

        m_sysbuild.setSettingsKey("Zephyr.WestBuildStep.Sysbuild");
        m_sysbuild.setLabelText(Tr::tr("Sysbuild:"));
        m_sysbuild.setDisplayStyle(SelectionAspect::DisplayStyle::ComboBox);
        m_sysbuild.setUseDataAsSavedValue();
        m_sysbuild.addOption({Tr::tr("Workspace Default"), {}, QString()});
        m_sysbuild.addOption({Tr::tr("Enabled"), {}, QString("--sysbuild")});
        m_sysbuild.addOption({Tr::tr("Disabled"), {}, QString("--no-sysbuild")});
        m_sysbuild.setToolTip(Tr::tr("Build the application together with its bootloader "
                                     "and other images. The workspace default is the "
                                     "build.sysbuild setting of west."));

        m_optimization.setSettingsKey("Zephyr.WestBuildStep.Optimization");
        m_optimization.setLabelText(Tr::tr("Optimization:"));
        m_optimization.setDisplayStyle(SelectionAspect::DisplayStyle::ComboBox);
        m_optimization.setUseDataAsSavedValue();
        m_optimization.addOption({Tr::tr("Project Default"), {}, QString()});
        m_optimization.addOption({Tr::tr("Debug"), {}, QString("CONFIG_DEBUG_OPTIMIZATIONS")});
        m_optimization.addOption({Tr::tr("Size"), {}, QString("CONFIG_SIZE_OPTIMIZATIONS")});
        m_optimization.addOption({Tr::tr("Speed"), {}, QString("CONFIG_SPEED_OPTIMIZATIONS")});
        m_optimization.addOption({Tr::tr("None"), {}, QString("CONFIG_NO_OPTIMIZATIONS")});

        m_flashRunner.setSettingsKey("Zephyr.WestBuildStep.FlashRunner");
        m_flashRunner.setLabelText(Tr::tr("Flash runner:"));
        m_flashRunner.setDisplayStyle(StringAspect::LineEditDisplay);
        m_flashRunner.setPlaceHolderText(Tr::tr("Board default, for example jlink"));
        m_flashRunner.setToolTip(Tr::tr("The runner that flashing uses, "
                                        "such as openocd, jlink or nrfutil."));

        m_debugRunner.setSettingsKey("Zephyr.WestBuildStep.DebugRunner");
        m_debugRunner.setLabelText(Tr::tr("Debug runner:"));
        m_debugRunner.setDisplayStyle(StringAspect::LineEditDisplay);
        m_debugRunner.setPlaceHolderText(Tr::tr("Board default, for example jlink"));
        m_debugRunner.setToolTip(Tr::tr("The runner that debugging uses, "
                                        "such as openocd, jlink or pyocd."));

        m_extraConfFiles.setSettingsKey("Zephyr.WestBuildStep.ExtraConfFiles");
        m_extraConfFiles.setLabelText(Tr::tr("Extra Kconfig fragments:"));

        m_extraOverlays.setSettingsKey("Zephyr.WestBuildStep.ExtraOverlays");
        m_extraOverlays.setLabelText(Tr::tr("Extra devicetree overlays:"));

        m_extraArgs.setSettingsKey("Zephyr.WestBuildStep.ExtraArgs");
        m_extraArgs.setLabelText(Tr::tr("Extra arguments:"));
        m_extraArgs.setDisplayStyle(StringAspect::LineEditDisplay);

        setCommandLineProvider([this] { return westCommand(); });
        setWorkingDirectoryProvider([this] { return westRunDirectory(buildConfiguration()); });
        setUseEnglishOutput();
    }

    QWidget *createConfigWidget() final
    {
        auto updateDetails = [this] {
            ProcessParameters param;
            setupProcessParameters(&param);
            setSummaryText(param.summary(displayName()));
        };

        setDisplayName(Tr::tr("West Build"));

        boardList().update(westRunDirectory(buildConfiguration()),
                           buildConfiguration()->environment());
        updateDetails();

        m_board.addOnChanged(this, updateDetails);
        m_sysbuild.addOnChanged(this, updateDetails);
        m_optimization.addOnChanged(this, updateDetails);
        m_flashRunner.addOnChanged(this, updateDetails);
        m_debugRunner.addOnChanged(this, updateDetails);
        m_extraConfFiles.addOnChanged(this, updateDetails);
        m_extraOverlays.addOnChanged(this, updateDetails);
        m_extraArgs.addOnChanged(this, updateDetails);

        using namespace Layouting;
        return Form {
            noMargin,
            m_board, br,
            m_sysbuild, br,
            m_optimization, br,
            m_flashRunner, br,
            m_debugRunner, br,
            m_extraConfFiles, br,
            m_extraOverlays, br,
            m_extraArgs
        }.emerge();
    }

    void setupOutputFormatter(OutputFormatter *formatter) final
    {
        formatter->addLineParser(new WestOutputParser(westRunDirectory(buildConfiguration())));
        AbstractProcessStep::setupOutputFormatter(formatter);
    }

    QString board() const { return m_board(); }

    enum class WestStage { Build, ConfigureOnly };

    CommandLine westCommand(WestStage stage = WestStage::Build) const
    {
        const FilePath projectDir = project()->projectDirectory();

        CommandLine cmd{westExecutable(westRunDirectory(buildConfiguration()),
                                        buildConfiguration()->environment())};
        cmd.addArg("build");
        if (!m_board().isEmpty()) {
            cmd.addArg("-b");
            cmd.addArg(m_board());
        }
        cmd.addArg("-d");
        cmd.addArg(buildConfiguration()->buildDirectory().nativePath());
        if (westWorkingDirectory(project()) != projectDir) {
            cmd.addArg("--source-dir");
            cmd.addArg(onBuildDevice(kit(), projectDir).nativePath());
        }
        if (const QString sysbuild = m_sysbuild.itemValue().toString(); !sysbuild.isEmpty())
            cmd.addArg(sysbuild);
        const QStringList configure = configureArgs();
        if (needsPristine()) {
            cmd.addArg("--pristine=always");
        } else {
            // West refuses to build for another board or application than the cached one.
            cmd.addArg("--pristine=auto");
            cmd.addArgs(reconfigureArgs(configure, lastConfigureArgs()));
        }
        cmd.addArgs(configure);
        if (stage == WestStage::ConfigureOnly)
            cmd.addArg("--cmake-only");
        cmd.addArgs(m_extraArgs(), CommandLine::Raw);
        return cmd;
    }

    // Records the outcome of a westCommand(WestStage::ConfigureOnly) run that started now.
    std::function<void(bool)> configureRecorder() const
    {
        return Internal::configureRecorder(stampFile(), configureArgs());
    }

private:
    bool init() final
    {
        westExecutableCache().clear();
        m_appliedConfigureArgs = configureArgs();
        m_appliedStampFile = stampFile();
        m_reconfigures = needsPristine()
            || !reconfigureArgs(m_appliedConfigureArgs, lastConfigureArgs()).isEmpty();
        return AbstractProcessStep::init();
    }

    GroupItem runRecipe() final
    {
        const auto writeStamp = [this](const QStringList &applied) {
            if (const Result<> res = writeConfigureStamp(m_appliedStampFile, applied); !res)
                emit addOutput(res.error(), OutputFormat::ErrorMessage);
        };
        // Until the build succeeds, the CMake cache may hold the new arguments or the old.
        const QStringList incomplete = m_appliedConfigureArgs + QStringList{"<incomplete>"};
        const auto onSetup = [this, writeStamp, incomplete] {
            if (m_reconfigures)
                writeStamp(incomplete);
        };
        const auto onDone = [this, writeStamp, incomplete](DoneWith result) {
            if (result == DoneWith::Success)
                writeStamp(m_appliedConfigureArgs);
            else if (m_reconfigures)
                writeStamp(incomplete); // A pristine build removed the earlier one.
        };
        return Group { onGroupSetup(onSetup), onGroupDone(onDone), defaultProcessTask() };
    }

    FilePath stampFile() const
    {
        return buildConfiguration()->buildDirectory() / ".qtc_west_configure";
    }

    bool needsPristine() const
    {
        return sysbuildSwitched(buildConfiguration()->buildDirectory(),
                                m_sysbuild.itemValue().toString());
    }

    QStringList lastConfigureArgs() const
    {
        return readConfigureStamp(stampFile());
    }

    QStringList configureArgs() const
    {
        QStringList args;
        for (const FilePath &file : m_extraConfFiles())
            args.append("--extra-conf=" + onBuildDevice(kit(), file).nativePath());
        for (const FilePath &file : m_extraOverlays())
            args.append("--extra-dtc-overlay=" + onBuildDevice(kit(), file).nativePath());
        const QString optimization = m_optimization.itemValue().toString();
        if (!optimization.isEmpty())
            args.append("--cmake-opt=-D" + optimization + "=y");
        if (const QString runner = m_flashRunner().trimmed(); !runner.isEmpty())
            args.append("--cmake-opt=-DBOARD_FLASH_RUNNER=" + runner);
        if (const QString runner = m_debugRunner().trimmed(); !runner.isEmpty())
            args.append("--cmake-opt=-DBOARD_DEBUG_RUNNER=" + runner);
        return args;
    }

    QCompleter m_boardCompleter{&boardList().m_model};
    StringAspect m_board{this};
    SelectionAspect m_sysbuild{this};
    SelectionAspect m_optimization{this};
    StringAspect m_flashRunner{this};
    StringAspect m_debugRunner{this};
    FilePathListAspect m_extraConfFiles{this};
    FilePathListAspect m_extraOverlays{this};
    StringAspect m_extraArgs{this};

    QStringList m_appliedConfigureArgs;
    FilePath m_appliedStampFile;
    bool m_reconfigures = false;
};

class WestBuildStepFactory final : public BuildStepFactory
{
public:
    WestBuildStepFactory()
    {
        registerStep<WestBuildStep>(Constants::WEST_BUILD_STEP_ID);
        setDisplayName(Tr::tr("West Build"));
        setSupportedStepLists({ProjectExplorer::Constants::BUILDSTEPS_BUILD});
    }
};

QString westBoard(const BuildConfiguration *bc)
{
    if (BuildStep *step = bc->buildSteps()->firstStepWithId(Constants::WEST_BUILD_STEP_ID)) {
        if (const QString board = static_cast<WestBuildStep *>(step)->board(); !board.isEmpty())
            return board;
    }
    return boardFromWestConfig(westWorkingDirectory(bc->project()));
}

CommandLine westConfigureCommand(const BuildConfiguration *bc)
{
    if (BuildStep *step = bc->buildSteps()->firstStepWithId(Constants::WEST_BUILD_STEP_ID))
        return static_cast<WestBuildStep *>(step)->westCommand(WestBuildStep::WestStage::ConfigureOnly);
    return {};
}

std::function<void(bool)> westConfigureRecorder(const BuildConfiguration *bc)
{
    if (BuildStep *step = bc->buildSteps()->firstStepWithId(Constants::WEST_BUILD_STEP_ID))
        return static_cast<WestBuildStep *>(step)->configureRecorder();
    return [](bool) {};
}

static FilePath qmlProjectExporterFromKit(const Kit *kit)
{
    const QtSupport::QtVersion *qt = QtSupport::QtKitAspect::qtVersion(kit);
    if (!qt)
        return {};
    const FilePath candidate = qt->hostBinPath()
                                   .pathAppended("qmlprojectexporter")
                                   .withExecutableSuffix();
    return candidate.isExecutableFile() ? candidate : FilePath{};
}

class WestExportStep final : public AbstractProcessStep
{
public:
    WestExportStep(BuildStepList *bsl, Id id)
        : AbstractProcessStep(bsl, id)
    {
        m_qmlProjectFile.setSettingsKey("Zephyr.WestExportStep.QmlProjectFile");
        m_qmlProjectFile.setLabelText(Tr::tr("QML project file:"));
        m_qmlProjectFile.setExpectedKind(PathChooserKind::File);
        m_qmlProjectFile.setPromptDialogFilter("*.qmlproject");

        // Auto-detect a single .qmlproject at project root on first creation.
        if (m_qmlProjectFile().isEmpty()) {
            const FilePaths found = project()->projectDirectory()
                                        .dirEntries({{"*.qmlproject"}, DirFilterFlag::Files});
            if (found.size() == 1)
                m_qmlProjectFile.setValue(found.first());
        }

        setCommandLineProvider([this] { return exporterCommand(); });
        setWorkingDirectoryProvider([this]() -> FilePath {
            return project()->projectDirectory();
        });
        setUseEnglishOutput();
    }

    bool init() override
    {
        setEnabled(!exporterFilePath().isEmpty() && !m_qmlProjectFile().isEmpty());
        return AbstractProcessStep::init();
    }

    QWidget *createConfigWidget() final
    {
        auto updateDetails = [this] {
            ProcessParameters param;
            setupProcessParameters(&param);
            setSummaryText(param.summary(displayName()));
        };

        setDisplayName(Tr::tr("QML Project Export"));
        updateDetails();
        m_qmlProjectFile.addOnChanged(this, updateDetails);

        using namespace Layouting;
        return Form { noMargin, m_qmlProjectFile }.emerge();
    }

private:
    FilePath exporterFilePath() const
    {
        const FilePath fromSettings = settings().qmlProjectExporterFilePath();
        return fromSettings.isEmpty()
                   ? qmlProjectExporterFromKit(buildConfiguration()->kit())
                   : fromSettings;
    }

    CommandLine exporterCommand() const
    {
        CommandLine cmd{exporterFilePath()};
        cmd.addArg("--project-type=zephyr");
        cmd.addArg("--outdir");
        cmd.addArg(project()->projectDirectory().nativePath());
        cmd.addArg(m_qmlProjectFile().nativePath());
        return cmd;
    }

    FilePathAspect m_qmlProjectFile{this};
};

class WestExportStepFactory final : public BuildStepFactory
{
public:
    WestExportStepFactory()
    {
        registerStep<WestExportStep>(Constants::WEST_EXPORT_STEP_ID);
        setDisplayName(Tr::tr("QML Project Export"));
        setSupportedStepLists({ProjectExplorer::Constants::BUILDSTEPS_BUILD});
    }
};

class WestCleanStep final : public AbstractProcessStep
{
public:
    WestCleanStep(BuildStepList *bsl, Id id)
        : AbstractProcessStep(bsl, id)
    {
        m_pristine.setSettingsKey("Zephyr.WestCleanStep.Pristine");
        m_pristine.setLabelText(Tr::tr("Pristine:"));
        m_pristine.setLabelPlacement(BoolAspect::LabelPlacement::InExtraLabel);
        m_pristine.setToolTip(Tr::tr("Remove the whole build directory contents, including "
                                     "the CMake cache, instead of only the build products."));

        setCommandLineProvider([this] {
            CommandLine cmd{westExecutable(westRunDirectory(buildConfiguration()),
                                        buildConfiguration()->environment())};
            cmd.addArg("build");
            cmd.addArg("-d");
            cmd.addArg(buildConfiguration()->buildDirectory().nativePath());
            cmd.addArg("-t");
            cmd.addArg(m_pristine() ? QString("pristine") : QString("clean"));
            return cmd;
        });
        setWorkingDirectoryProvider([this] { return westRunDirectory(buildConfiguration()); });
        setUseEnglishOutput();
    }

    QWidget *createConfigWidget() final
    {
        auto updateDetails = [this] {
            ProcessParameters param;
            setupProcessParameters(&param);
            setSummaryText(param.summary(displayName()));
        };

        setDisplayName(Tr::tr("West Clean"));
        updateDetails();
        m_pristine.addOnChanged(this, updateDetails);

        using namespace Layouting;
        return Form { noMargin, m_pristine }.emerge();
    }

private:
    BoolAspect m_pristine{this};
};

class WestCleanStepFactory final : public BuildStepFactory
{
public:
    WestCleanStepFactory()
    {
        registerStep<WestCleanStep>(Constants::WEST_CLEAN_STEP_ID);
        setDisplayName(Tr::tr("West Clean"));
        setSupportedStepLists({ProjectExplorer::Constants::BUILDSTEPS_CLEAN});
    }
};

static bool isZephyrProject(Project *project)
{
    return project->projectDirectory().pathAppended("west.yml").isFile();
}

static void connectTarget(Target *target)
{
    auto addStepsIfMissing = [](BuildConfiguration *bc) {
        BuildStepList *bsl = bc->buildSteps();

        if (!bsl->contains(Constants::WEST_BUILD_STEP_ID))
            bsl->appendStep(Constants::WEST_BUILD_STEP_ID);

        BuildStepList *cleanBsl = bc->cleanSteps();
        if (!cleanBsl->contains(Constants::WEST_CLEAN_STEP_ID))
            cleanBsl->appendStep(Constants::WEST_CLEAN_STEP_ID);
    };

    for (BuildConfiguration *bc : target->buildConfigurations())
        addStepsIfMissing(bc);

    QObject::connect(target, &Target::addedBuildConfiguration,
                     target, addStepsIfMissing);
}

static void connectProject(Project *project)
{
    if (!isZephyrProject(project))
        return;

    for (Target *target : project->targets())
        connectTarget(target);

    QObject::connect(project, &Project::addedTarget, project, connectTarget);
}

class WestFlashStep final : public AbstractProcessStep
{
public:
    WestFlashStep(BuildStepList *bsl, Id id)
        : AbstractProcessStep(bsl, id)
    {
        m_extraArgs.setSettingsKey("Zephyr.WestFlashStep.ExtraArgs");
        m_extraArgs.setLabelText(Tr::tr("Extra arguments:"));
        m_extraArgs.setDisplayStyle(StringAspect::LineEditDisplay);

        setCommandLineProvider([this] {
            CommandLine cmd{westExecutable(westRunDirectory(buildConfiguration()),
                                        buildConfiguration()->environment())};
            cmd.addArg("flash");
            cmd.addArg("-d");
            cmd.addArg(buildConfiguration()->buildDirectory().nativePath());
            cmd.addArgs(m_extraArgs(), CommandLine::Raw);
            return cmd;
        });
        setWorkingDirectoryProvider([this] { return westRunDirectory(buildConfiguration()); });
        setUseEnglishOutput();
    }

    QWidget *createConfigWidget() final
    {
        auto updateDetails = [this] {
            ProcessParameters param;
            setupProcessParameters(&param);
            setSummaryText(param.summary(displayName()));
        };

        setDisplayName(Tr::tr("West Flash"));
        updateDetails();
        m_extraArgs.addOnChanged(this, updateDetails);

        using namespace Layouting;
        return Form { noMargin, m_extraArgs }.emerge();
    }

private:
    // For a board with an emulator, "west flash" runs the application in it and does
    // not return. Running starts the emulator instead.
    GroupItem runRecipe() final
    {
        const auto onSetup = [this] {
            const FilePath appDir = appBuildDirectory(buildConfiguration()->buildDirectory());
            if (zephyrTarget(appDir) != ZephyrTarget::Emulator)
                return SetupResult::Continue;
            emit addOutput(Tr::tr("The board runs in an emulator, there is nothing to flash."),
                           OutputFormat::NormalMessage);
            return SetupResult::StopWithSuccess;
        };
        return Group { onGroupSetup(onSetup), defaultProcessTask() };
    }

    StringAspect m_extraArgs{this};
};

class WestFlashStepFactory final : public BuildStepFactory
{
public:
    WestFlashStepFactory()
    {
        registerStep<WestFlashStep>(Constants::WEST_FLASH_STEP_ID);
        setDisplayName(Tr::tr("West Flash"));
        setSupportedStepLists({ProjectExplorer::Constants::BUILDSTEPS_DEPLOY});
    }
};

class ZephyrDeployConfigurationFactory final : public DeployConfigurationFactory
{
public:
    ZephyrDeployConfigurationFactory()
    {
        setConfigBaseId(Constants::ZEPHYR_DEPLOY_CONFIG_ID);
        setSupportedProjectType(Constants::ZEPHYR_PROJECT_ID);
        setDefaultDisplayName(Tr::tr("Flash with West"));
        addInitialStep(Constants::WEST_FLASH_STEP_ID);
    }
};

void setupWestBuildSteps()
{
    static WestExportStepFactory theExportStepFactory;
    static WestBuildStepFactory theBuildStepFactory;
    static WestCleanStepFactory theCleanStepFactory;
    static WestFlashStepFactory theFlashStepFactory;
    static ZephyrDeployConfigurationFactory theDeployConfigFactory;
    static WestSdkInstaller theSdkInstaller;
    static ZephyrActions theActions;

    for (Project *project : ProjectManager::projects())
        connectProject(project);

    QObject::connect(ProjectManager::instance(), &ProjectManager::projectAdded,
                     ProjectManager::instance(), connectProject);
}

#ifdef WITH_TESTS

class WestBuildStepTest final : public QObject
{
    Q_OBJECT

private slots:
    void testReconfigureArgs_data();
    void testReconfigureArgs();
    void testSysbuildSwitched();
    void testConfigureRecorder();
    void testSdkInstallUrl_data();
    void testSdkInstallUrl();
    void testBuildDevice();
    void testMappedPathStaysOnDevice();
};

void WestBuildStepTest::testReconfigureArgs_data()
{
    QTest::addColumn<QStringList>("configureArgs");
    QTest::addColumn<QStringList>("lastConfigureArgs");
    QTest::addColumn<QStringList>("expected");

    const QString force = "--cmake";
    const QString clearOptimization = "--cmake-opt=-UCLI_CONFIG_*_OPTIMIZATIONS";
    const QString clearConf = "--cmake-opt=-DEXTRA_CONF_FILE=";
    const QString clearOverlay = "--cmake-opt=-DEXTRA_DTC_OVERLAY_FILE=";
    const QString debug = "--cmake-opt=-DCONFIG_DEBUG_OPTIMIZATIONS=y";
    const QString size = "--cmake-opt=-DCONFIG_SIZE_OPTIMIZATIONS=y";
    const QString conf = "--extra-conf=/a.conf";
    const QString overlay = "--extra-dtc-overlay=/a.overlay";
    const QString clearFlashRunner = "--cmake-opt=-UBOARD_FLASH_RUNNER";
    const QString clearDebugRunner = "--cmake-opt=-UBOARD_DEBUG_RUNNER";
    const QString flashRunner = "--cmake-opt=-DBOARD_FLASH_RUNNER=jlink";
    const QString debugRunner = "--cmake-opt=-DBOARD_DEBUG_RUNNER=jlink";

    QTest::newRow("unchanged default") << QStringList() << QStringList() << QStringList();
    QTest::newRow("unchanged") << QStringList{conf, debug} << QStringList{conf, debug}
                               << QStringList();
    QTest::newRow("back to default") << QStringList() << QStringList{debug}
                                     << QStringList{force, clearOptimization, clearConf,
                                                    clearOverlay, clearFlashRunner,
                                                    clearDebugRunner};
    QTest::newRow("other optimization") << QStringList{size} << QStringList{debug}
                                        << QStringList{force, clearOptimization, clearConf,
                                                       clearOverlay, clearFlashRunner,
                                                       clearDebugRunner};
    QTest::newRow("last fragment removed") << QStringList{overlay} << QStringList{conf, overlay}
                                           << QStringList{force, clearOptimization, clearConf,
                                                          clearFlashRunner, clearDebugRunner};
    QTest::newRow("last overlay removed") << QStringList{conf} << QStringList{conf, overlay}
                                          << QStringList{force, clearOptimization,
                                                         clearOverlay, clearFlashRunner,
                                                         clearDebugRunner};
    QTest::newRow("runner chosen") << QStringList{flashRunner, debugRunner} << QStringList()
                                   << QStringList{force, clearOptimization, clearConf,
                                                  clearOverlay};
    QTest::newRow("flash runner only") << QStringList{flashRunner}
                                       << QStringList{flashRunner, debugRunner}
                                       << QStringList{force, clearOptimization, clearConf,
                                                      clearOverlay, clearDebugRunner};
    QTest::newRow("runner removed") << QStringList() << QStringList{flashRunner, debugRunner}
                                    << QStringList{force, clearOptimization, clearConf,
                                                   clearOverlay, clearFlashRunner,
                                                   clearDebugRunner};
}

void WestBuildStepTest::testReconfigureArgs()
{
    QFETCH(QStringList, configureArgs);
    QFETCH(QStringList, lastConfigureArgs);
    QFETCH(QStringList, expected);

    QCOMPARE(reconfigureArgs(configureArgs, lastConfigureArgs), expected);
}

void WestBuildStepTest::testSysbuildSwitched()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const FilePath buildDir = FilePath::fromString(tmp.path());
    const QString workspaceDefault;
    const QString on = "--sysbuild";
    const QString off = "--no-sysbuild";
    QVERIFY(!sysbuildSwitched(buildDir, off));
    QVERIFY(!sysbuildSwitched(buildDir, on));

    QVERIFY_RESULT((buildDir / "CMakeCache.txt").writeFileContents({}));
    QVERIFY(!sysbuildSwitched(buildDir, off));
    QVERIFY(sysbuildSwitched(buildDir, on));
    QVERIFY(!sysbuildSwitched(buildDir, workspaceDefault));

    QVERIFY_RESULT((buildDir / "domains.yaml").writeFileContents({}));
    QVERIFY(sysbuildSwitched(buildDir, off));
    QVERIFY(!sysbuildSwitched(buildDir, on));
    QVERIFY(!sysbuildSwitched(buildDir, workspaceDefault));
}

void WestBuildStepTest::testConfigureRecorder()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const FilePath stampFile = FilePath::fromString(tmp.path()) / ".qtc_west_configure";
    const QStringList applied{"--extra-conf=/a.conf"};

    configureRecorder(stampFile, applied)(true);
    QCOMPARE(reconfigureArgs(applied, readConfigureStamp(stampFile)), QStringList());

    configureRecorder(stampFile, applied)(false);
    QVERIFY(!reconfigureArgs(applied, readConfigureStamp(stampFile)).isEmpty());

    const FilePath missingDirStamp = FilePath::fromString(tmp.path()) / "build/.qtc_west_configure";
    configureRecorder(missingDirStamp, applied)(true);
    QVERIFY(!missingDirStamp.exists());
}

QObject *createWestBuildStepTest()
{
    return new WestBuildStepTest;
}

class WestBoardsTest final : public QObject
{
    Q_OBJECT

private slots:
    void testBoardTargets()
    {
        const QString output = "west: warning, something\n"
                               "qemu_cortex_m3;ti_lm3s6965\n"
                               "nrf5340dk;nrf5340/cpuapp,nrf5340/cpunet\n"
                               "board_without_qualifiers;\n";
        const QStringList expected = {"qemu_cortex_m3", "qemu_cortex_m3/ti_lm3s6965",
                                      "nrf5340dk", "nrf5340dk/nrf5340/cpuapp",
                                      "nrf5340dk/nrf5340/cpunet", "board_without_qualifiers"};
        QCOMPARE(boardTargetsFromWestOutput(output), expected);
    }
};

QObject *createWestBoardsTest()
{
    return new WestBoardsTest;
}

void WestBuildStepTest::testSdkInstallUrl_data()
{
    QTest::addColumn<FilePath>("dir");
    QTest::newRow("local") << FilePath::fromUserInput("/home/me/my ws&co/#1");
    QTest::newRow("percent") << FilePath::fromUserInput("/home/me/50%25 ws");
    QTest::newRow("device") << FilePath::fromUserInput("docker://1234/zephyr ws");
    QTest::newRow("none") << FilePath();
}

void WestBuildStepTest::testSdkInstallUrl()
{
    QFETCH(FilePath, dir);
    const QUrl url(sdkInstallUrl(dir));
    QCOMPARE(url.scheme(), QString(SDK_INSTALL_SCHEME));
    QCOMPARE(sdkInstallDirectory(url), dir);
}

// Runs on the host, with only binDir in PATH. A host path is at root + path on the device.
class WestTestFileAccess final : public UnixDeviceFileAccess
{
public:
    WestTestFileAccess(const FilePath &binDir, const QString &root)
        : m_binDir(binDir)
        , m_root(root)
    {}

private:
    QString mapToDevicePath(const FilePath &filePath) const final
    {
        return filePath.isLocal() ? m_root + filePath.path() : filePath.path();
    }

    Result<Environment> deviceEnvironment() const final
    {
        Environment env;
        env.set("PATH", m_binDir.path());
        return env;
    }

    Result<RunResult> runInShellImpl(const CommandLine &cmdLine,
                                     const QByteArray &stdInData) const final
    {
        Process proc;
        proc.setWriteData(stdInData);
        proc.setCommand({FilePath::fromString(cmdLine.executable().path()),
                         ProcessArgs::splitArgs(cmdLine.arguments(), OsTypeLinux)});
        proc.runBlocking();
        return RunResult{proc.resultData().m_exitCode,
                         proc.readAllRawStandardOutput(),
                         proc.readAllRawStandardError()};
    }

    const FilePath m_binDir;
    const QString m_root;
};

class WestTestDevice final : public IDevice
{
public:
    WestTestDevice(Id id, const FilePath &binDir, const QString &root)
    {
        setupId(AutoDetected, id);
        setType("Zephyr.TestDevice");
        setFileAccess(std::make_shared<WestTestFileAccess>(binDir, root), false);
    }

private:
    IDeviceWidget *createWidget() final { return nullptr; }
    Result<> supportsBuildingProject(const FilePath &) const final { return ResultOk; }
};

IDevicePtr createWestTestDevice(Id id, const FilePath &binDir, const QString &root)
{
    return std::make_shared<WestTestDevice>(id, binDir, root);
}

void WestBuildStepTest::testBuildDevice()
{
    const FilePath previousWest = settings().westFilePath();
    const auto restoreWest = qScopeGuard([previousWest] {
        settings().westFilePath.setValue(previousWest);
    });
    const FilePath hostWest = FilePath::fromUserInput("/opt/west/bin/west");
    settings().westFilePath.setValue(hostWest);
    const FilePath hostDir = FilePath::fromUserInput("/home/me/ws");

    Kit *kit = KitManager::registerKit([](Kit *k) { k->setUnexpandedDisplayName("West Test"); });
    QVERIFY(kit);
    const auto removeKit = qScopeGuard([kit] { KitManager::deregisterKit(kit); });
    QCOMPARE(onBuildDevice(kit, hostDir), hostDir);
    QCOMPARE(westExecutable(onBuildDevice(kit, hostDir), {}), hostWest);

    if (HostOsInfo::isWindowsHost())
        QSKIP("The test device runs Unix tools on the host.");

    // Removing a device spins an event loop while it is still listed. A settings save
    // queued by an earlier test would then persist it.
    QCoreApplication::sendPostedEvents();
    const Id deviceId("Zephyr.TestDevice.West");
    QTemporaryDir binDir;
    QVERIFY(binDir.isValid());
    const FilePath hostBin = FilePath::fromString(binDir.path());
    const IDevicePtr device = createWestTestDevice(deviceId, hostBin, {});
    DeviceManager::addDevice(device);
    const auto removeDevice = qScopeGuard([deviceId] { DeviceManager::removeDevice(deviceId); });
    BuildDeviceKitAspect::setDeviceId(kit, deviceId);

    const FilePath deviceDir = onBuildDevice(kit, hostDir);
    QCOMPARE(deviceDir, device->filePath("/home/me/ws"));
    QCOMPARE(onBuildDevice(kit, deviceDir), deviceDir);
    QCOMPARE(onBuildDevice(kit, FilePath()), FilePath());
    QCOMPARE(westExecutable(deviceDir, {}), device->filePath("west"));

    const FilePath hostBinWest = hostBin / "west";
    QVERIFY(hostBinWest.writeFileContents("#!/bin/sh\n"));
    QVERIFY(hostBinWest.setPermissions(QFile::ReadOwner | QFile::ExeOwner));
    QCOMPARE(westExecutable(deviceDir, {}), device->filePath("west"));
    DeviceManager::announceDeviceUpdate(deviceId);
    QCOMPARE(westExecutable(deviceDir, {}), device->filePath(hostBinWest.path()));

    QTemporaryDir venvDir;
    QVERIFY(venvDir.isValid());
    const FilePath venvWest = FilePath::fromString(venvDir.path()) / "west";
    QVERIFY(venvWest.writeFileContents("#!/bin/sh\n"));
    QVERIFY(venvWest.setPermissions(QFile::ReadOwner | QFile::ExeOwner));
    Environment env;
    env.set("PATH", venvDir.path());
    QCOMPARE(westExecutable(deviceDir, env), device->filePath(venvWest.path()));

    QVERIFY(hostBinWest.removeFile());
    QCOMPARE(westExecutable(deviceDir, {}), device->filePath(hostBinWest.path()));
    DeviceManager::announceDeviceUpdate(deviceId);
    QCOMPARE(westExecutable(deviceDir, {}), device->filePath("west"));
}

// A path on the device already is not mapped onto the device a second time.
void WestBuildStepTest::testMappedPathStaysOnDevice()
{
    // A settings save queued by an earlier test would persist the device.
    QCoreApplication::sendPostedEvents();
    const Id deviceId("Zephyr.TestDevice.Mapped");
    const IDevicePtr device = createWestTestDevice(deviceId, {}, "/device");
    DeviceManager::addDevice(device);
    const auto removeDevice = qScopeGuard([deviceId] { DeviceManager::removeDevice(deviceId); });

    const FilePath deviceDir
        = device->rootPath().withNewMappedPath(FilePath::fromUserInput("/home/me/ws"));
    QCOMPARE(deviceDir, device->filePath("/device/home/me/ws"));
    QCOMPARE(device->rootPath().withNewMappedPath(deviceDir), deviceDir);
}

#endif // WITH_TESTS

} // namespace Zephyr::Internal

#include "westbuildstep.moc"
