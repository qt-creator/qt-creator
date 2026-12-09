// Copyright (C) 2019 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "runcontrol.h"

#include "appoutputpane.h"
#include "buildconfiguration.h"
#include "buildsystem.h"
#include "customparser.h"
#include "devicesupport/devicekitaspects.h"
#include "devicesupport/devicemanager.h"
#include "devicesupport/idevice.h"
#include "devicesupport/idevicefactory.h"
#include "devicesupport/sshsettings.h"
#include "outputparsers.h"
#include "project.h"
#include "projectexplorer.h"
#include "projectexplorerconstants.h"
#include "projectexplorersettings.h"
#include "projectexplorertr.h"
#include "runconfigurationaspects.h"
#include "target.h"
#include "windebuginterface.h"

#include <coreplugin/icore.h>

#include <QtTaskTree/QBarrier>
#include <QtTaskTree/QConditional>
#include <QtTaskTree/QSingleTaskTreeRunner>

#include <utils/algorithm.h>
#include <utils/checkablemessagebox.h>
#include <utils/fileinprojectfinder.h>
#include <utils/outputformatter.h>
#include <utils/qtcassert.h>
#include <utils/terminalinterface.h>
#include <utils/textcodec.h>
#include <utils/url.h>
#include <utils/utilsicons.h>

#include <QGuiApplication>
#include <QLoggingCategory>
#include <QTimer>

#include <utility>

#if defined (WITH_JOURNALD)
#include "journaldwatcher.h"
#endif

using namespace ProjectExplorer::Internal;
using namespace QtTaskTree;
using namespace Utils;

namespace ProjectExplorer {

static Q_LOGGING_CATEGORY(statesLog, "qtc.projectmanager.states", QtWarningMsg)

static QList<RunWorkerFactory *> g_runWorkerFactories;

static QSet<Id> g_runModes;
static QSet<Id> g_runConfigs;

// RunWorkerFactory

RunWorkerFactory::RunWorkerFactory()
{
    g_runWorkerFactories.append(this);
}

RunWorkerFactory::~RunWorkerFactory()
{
    g_runWorkerFactories.removeOne(this);
}

void RunWorkerFactory::setRecipeProducer(const RecipeCreator &producer)
{
    m_recipeCreator = producer;
}

void RunWorkerFactory::setSupportedRunConfigs(const QList<Id> &runConfigs)
{
    for (Id runConfig : runConfigs)
        g_runConfigs.insert(runConfig); // Debugging only.
    m_supportedRunConfigurations = runConfigs;
}

void RunWorkerFactory::setExecutionType(Id executionType)
{
    m_executionType = executionType;
}

void RunWorkerFactory::addSupportedRunMode(Id runMode)
{
    g_runModes.insert(runMode); // Debugging only.
    m_supportedRunModes.append(runMode);
}

void RunWorkerFactory::addSupportedRunConfig(Id runConfig)
{
    g_runConfigs.insert(runConfig); // Debugging only.
    m_supportedRunConfigurations.append(runConfig);
}

void RunWorkerFactory::addSupportedDeviceType(Id deviceType)
{
    m_supportedDeviceTypes.append(deviceType);
}

void RunWorkerFactory::addSupportForLocalRunConfigs()
{
    addSupportedRunConfig(ProjectExplorer::Constants::QMAKE_RUNCONFIG_ID);
    addSupportedRunConfig(ProjectExplorer::Constants::QBS_RUNCONFIG_ID);
    addSupportedRunConfig(ProjectExplorer::Constants::CMAKE_RUNCONFIG_ID);
    addSupportedRunConfig(ProjectExplorer::Constants::GN_RUNCONFIG_ID);
    addSupportedRunConfig(ProjectExplorer::Constants::CUSTOM_EXECUTABLE_RUNCONFIG_ID);
    addSupportedRunConfig(ProjectExplorer::Constants::WORKSPACE_RUNCONFIG_ID);
}

void RunWorkerFactory::cloneProduct(Id existingStepId)
{
    for (RunWorkerFactory *factory : std::as_const(g_runWorkerFactories)) {
        if (factory->m_id == existingStepId) {
            m_recipeCreator = factory->m_recipeCreator;
            // Other bits are intentionally not copied as they are unlikely to be
            // useful in the cloner's context. The cloner can/has to finish the
            // setup on its own.
            return;
        }
    }
    // Existence should be guaranteed by plugin dependencies. In case it fails, bark.
    QTC_ASSERT(false, qDebug() << existingStepId);
}

bool RunWorkerFactory::canCreate(
    Id runMode, Id deviceType, Id runConfigId, Utils::Id executionType) const
{
    if (executionType.isValid() && m_executionType.isValid() && executionType != m_executionType)
        return false;

    if (!m_supportedRunModes.contains(runMode))
        return false;

    if (!m_supportedRunConfigurations.isEmpty() && !m_supportedRunConfigurations.contains(runConfigId))
        return false;

    if (!m_supportedDeviceTypes.isEmpty())
        return m_supportedDeviceTypes.contains(deviceType);

    return true;
}

Group RunWorkerFactory::createRecipe(RunControl *runControl) const
{
    return m_recipeCreator ? m_recipeCreator(runControl) : runControl->noRecipeTask();
}

void RunWorkerFactory::dumpAll()
{
    const QList<Id> devices =
            transform(IDeviceFactory::allDeviceFactories(), &IDeviceFactory::deviceType);

    for (Id runMode : std::as_const(g_runModes)) {
        qDebug() << "";
        for (Id device : devices) {
            for (Id runConfig : std::as_const(g_runConfigs)) {
                const auto check = [&](const RunWorkerFactory *f) {
                    return f->canCreate(runMode, device, runConfig, Utils::Id{});
                }; // TODO: !!!
                const auto factory = findOrDefault(g_runWorkerFactories, check);
                qDebug() << "MODE:" << runMode << device << runConfig << factory;
            }
        }
    }
}

QList<Id> RunWorkerFactory::allRunModes()
{
    return g_runModes.values();
}

/*!
    \class ProjectExplorer::RunControl
    \brief The RunControl class instances represent one item that is run.
*/

/*!
    \fn QIcon ProjectExplorer::RunControl::icon() const
    Returns the icon to be shown in the Outputwindow.

    TODO the icon differs currently only per "mode", so this is more flexible
    than it needs to be.
*/


namespace Internal {

class RunControlPrivateData
{
public:
    bool isPortsGatherer() const
    { return useDebugChannel || useQmlChannel || usePerfChannel || useWorkerChannel; }

    QString displayName;
    QString toolTip;
    ProcessRunData runnable;
    QVariantHash extraData;
    std::optional<int> exitCode;
    IDevice::ConstPtr device;
    Icon icon;
    QString outputFilterText;
    bool filtersOutputAtSource = false;
    const MacroExpander *macroExpander = nullptr;
    AspectContainerData aspectData;
    QString buildKey;
    QMap<Id, Store> settingsData;
    Id runConfigId;
    Id executionType;
    BuildTargetInfo buildTargetInfo;
    FilePath buildDirectory;
    Environment buildEnvironment;
    Kit *kit = nullptr; // Not owned.
    QPointer<BuildConfiguration> buildConfiguration; // Not owned.
    QPointer<Project> project; // Not owned.
    std::function<bool(bool*)> promptToStop;

    // A handle to the actual application process.
    ProcessHandle applicationProcessHandle;

    bool printEnvironment = false;
    bool suppressApplicationOutput = false;
    bool outputVisible = false;
    bool outputPaneActionsEnabled = true;
    bool useDebugChannel = false;
    bool useQmlChannel = false;
    bool usePerfChannel = false;
    bool useWorkerChannel = false;
    QUrl debugChannel;
    QUrl qmlChannel;
    QUrl perfChannel;
    QUrl workerChannel;
    ProcessHandle m_attachPid;
};

class RunControlPrivate
{
public:
    RunControlPrivate(RunControl *parent, Id mode)
        : q(parent), runMode(mode)
    {
        data.icon = Icons::RUN_SMALL_TOOLBAR;
    }

    ~RunControlPrivate()
    {
        QTC_CHECK(!m_taskTreeRunner.isRunning());
    }

    void debugMessage(const QString &msg) const;

    void startTaskTree();
    void emitStopped();

    QUrl getNextChannel(PortList *portList, const QList<Port> &usedPorts) const;

    Group portsGathererRecipe();

    RunControl *q;
    RunControlPrivateData data;
    Id runMode;
    Group m_runRecipe {};
    QSingleTaskTreeRunner m_taskTreeRunner;
    enum class PendingStop { None, Stop, Restart };
    PendingStop pendingStop = PendingStop::None;

    // The application process, as long as it is writable, i.e. does not run in a terminal.
    QPointer<Process> stdInProcess;
    bool stdInClosed = false;

    struct StandardInputHandler
    {
        std::function<void(const QString &)> write;
        std::function<void()> close;
    };
    std::optional<StandardInputHandler> stdInHandler;
};

} // Internal

using namespace Internal;

RunControl::RunControl(Id mode)
    : d(std::make_unique<RunControlPrivate>(this,  mode))
{}

void RunControl::copyDataFromRunControl(RunControl *runControl)
{
    QTC_ASSERT(runControl, return);
    d->data = runControl->d->data;
}

Group RunControl::noRecipeTask()
{
    return errorTask(Tr::tr("No recipe producer."));
}

Group RunControl::errorTask(const QString &message)
{
    return {
        QSyncTask([this, message] {
           postMessage(message, ErrorMessageFormat);
           return false;
        })
    };
}

Group RunControl::processRecipe(const ProcessTask &processTask)
{
    return {
        When (processTask, &Process::started) >> Do {
            QSyncTask([this] { reportStarted(); })
        }
    };
}

void RunControl::start()
{
    ProjectExplorerPlugin::startRunControl(this);
}

void RunControl::reportStarted()
{
    d->debugMessage("Started");
    emit started();
}

void RunControl::copyDataFromRunConfiguration(RunConfiguration *runConfig)
{
    QTC_ASSERT(runConfig, return);
    d->data.runConfigId = runConfig->id();

    // The device env fetch is async, warm the cache.
    if (const IDevice::ConstPtr device = RunDeviceKitAspect::device(runConfig->kit()))
        device->systemEnvironmentWithError();

    d->data.runnable = runConfig->runnable();
    d->data.extraData = runConfig->extraData();
    d->data.displayName = runConfig->expandedDisplayName();
    d->data.buildKey = runConfig->buildKey();
    d->data.settingsData = runConfig->settingsData();
    d->data.aspectData = runConfig->aspectData();
    d->data.printEnvironment = runConfig->isPrintEnvironmentEnabled();
    d->data.executionType = runConfig->executionType();

    setBuildConfiguration(runConfig->buildConfiguration());

    d->data.macroExpander = runConfig->macroExpander();
}

void RunControl::setBuildConfiguration(BuildConfiguration *bc)
{
    QTC_ASSERT(bc, return);
    QTC_CHECK(!d->data.buildConfiguration);
    d->data.buildConfiguration = bc;

    if (!d->data.buildKey.isEmpty())
        d->data.buildTargetInfo = bc->buildSystem()->buildTarget(d->data.buildKey);

    d->data.buildDirectory = bc->buildDirectory();
    d->data.buildEnvironment = bc->environment();

    setKit(bc->kit());
    d->data.macroExpander = bc->macroExpander();
    d->data.project = bc->project();
}

void RunControl::setKit(Kit *kit)
{
    QTC_ASSERT(kit, return);
    QTC_CHECK(!d->data.kit);
    d->data.kit = kit;
    d->data.macroExpander = kit->macroExpander();

    if (!d->data.runnable.command.isEmpty()) {
        setDevice(DeviceManager::deviceForPath(d->data.runnable.command.executable()));
        QTC_ASSERT(device(), setDevice(RunDeviceKitAspect::device(kit)));
    } else {
        setDevice(RunDeviceKitAspect::device(kit));
    }
}

void RunControl::setDevice(const IDevice::ConstPtr &device)
{
    QTC_CHECK(!d->data.device);
    d->data.device = device;
#ifdef WITH_JOURNALD
    if (device && device->type() == ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE) {
        JournaldWatcher::instance()->subscribe(this, [this](const JournaldWatcher::LogEntry &entry) {

            if (entry.value("_MACHINE_ID") != JournaldWatcher::instance()->machineId())
                return;

            const QByteArray pid = entry.value("_PID");
            if (pid.isEmpty())
                return;

            const qint64 pidNum = static_cast<qint64>(QString::fromLatin1(pid).toInt());
            if (pidNum != d->data.applicationProcessHandle.pid())
                return;

            const QString message = QString::fromUtf8(entry.value("MESSAGE")) + "\n";
            appendMessage(message, OutputFormat::LogMessageFormat);
        });
    }
#endif
}

RunControl::~RunControl()
{
#ifdef WITH_JOURNALD
    JournaldWatcher::instance()->unsubscribe(this);
#endif
}

void RunControl::setRunRecipe(const Group &group)
{
    d->m_runRecipe = group;
}

void RunControl::initiateStart()
{
    d->pendingStop = RunControlPrivate::PendingStop::None;
    emit aboutToStart();
    d->startTaskTree();
}

/*!
    Stops the running application and starts it again once it has stopped,
    emitting restarting() before the new start.
    A stop requested before it has stopped, by initiateStop() or forceStop(),
    wins, whether it came before or after the restart.

    A run that suppresses its application output is deleted when it stops,
    so it is only stopped.
*/

void RunControl::initiateRestart()
{
    QTC_ASSERT(isRunning(), return);
    using PendingStop = RunControlPrivate::PendingStop;
    if (d->pendingStop == PendingStop::Stop)
        return;
    d->pendingStop = suppressApplicationOutput() ? PendingStop::Stop : PendingStop::Restart;
    emit canceled();
}

void RunControl::initiateStop()
{
    d->pendingStop = RunControlPrivate::PendingStop::Stop;
    emit canceled();
}

void RunControl::forceStop()
{
    d->pendingStop = RunControlPrivate::PendingStop::Stop;
    d->m_taskTreeRunner.reset();
    d->emitStopped();
}

Group RunControl::createRecipe(Id runMode)
{
    const Id deviceType = RunDeviceTypeKitAspect::deviceTypeId(d->data.kit);
    for (RunWorkerFactory *factory : std::as_const(g_runWorkerFactories)) {
        if (factory->canCreate(runMode, deviceType, d->data.runConfigId, d->data.executionType))
            return factory->createRecipe(this);
    }
    return noRecipeTask();
}

bool RunControl::createMainRecipe()
{
    const QList<RunWorkerFactory *> candidates
        = filtered(g_runWorkerFactories, [this](RunWorkerFactory *factory) {
              return factory->canCreate(
                  d->runMode,
                  RunDeviceTypeKitAspect::deviceTypeId(d->data.kit),
                  d->data.runConfigId,
                  d->data.executionType);
          });

    // There might be combinations that cannot run. But that should have been checked
    // with canRun below.
    QTC_ASSERT(!candidates.empty(), return false);

    // There should be at most one top-level producer feeling responsible per combination.
    // Breaking a tie should be done by tightening the restrictions on one of them.
    QTC_CHECK(candidates.size() == 1);
    setRunRecipe(candidates.front()->createRecipe(this));
    return true;
}

bool RunControl::canRun(Id runMode, Id deviceType, Id runConfigId, Id executionType)
{
    for (const RunWorkerFactory *factory : std::as_const(g_runWorkerFactories)) {
        if (factory->canCreate(runMode, deviceType, runConfigId, executionType))
            return true;
    }
    return false;
}

void RunControl::postMessage(const QString &msg, OutputFormat format, bool appendNewLine)
{
    emit appendMessage((appendNewLine && !msg.endsWith('\n')) ? msg + '\n': msg, format);
}

void RunControl::clearOutput()
{
    appOutputPane().clearForRunControl(this);
}

void RunControl::setFiltersOutputAtSource(bool enabled)
{
    d->data.filtersOutputAtSource = enabled;
}

bool RunControl::filtersOutputAtSource() const
{
    return d->data.filtersOutputAtSource;
}

void RunControl::setOutputFilterText(const QString &text)
{
    d->data.outputFilterText = text;
    appOutputPane().setFilterTextForRunControl(this, text);
}

QString RunControl::outputFilterText() const
{
    return d->data.outputFilterText;
}

void RunControl::reportOutputFilterChanged(const QString &text)
{
    d->data.outputFilterText = text;
    emit outputFilterChanged(text);
}

void RunControl::reportOutputCleared()
{
    emit outputCleared();
}

QUrl RunControlPrivate::getNextChannel(PortList *portList, const QList<Port> &usedPorts) const
{
    QUrl result;
    if (q->device()->sshForwardDebugServerPort()) {
        result.setScheme(urlTcpScheme());
        result.setHost("localhost");
    } else {
        result = q->device()->toolControlChannel(IDevice::ControlChannelHint());
    }
    for (;;) {
        const Port port = portList->getNextFreePort(usedPorts);
        if (!port.isValid())
            break;
        QUrl channel = result;
        channel.setPort(port.number());
        if (const std::optional<QUrl> reachable = q->device()->makeToolPortReachable(channel))
            return *reachable;
    }
    return result;
}

Group RunControlPrivate::portsGathererRecipe()
{
    const Storage<PortsOutputData> portsStorage;

    const auto onSetup = [this] {
        if (!data.device) {
            q->postMessage(Tr::tr("Cannot use ports gatherer. No device is set."), ErrorMessageFormat);
            return SetupResult::StopWithError;
        }
        q->postMessage(Tr::tr("Checking available ports..."), NormalMessageFormat);
        return SetupResult::Continue;
    };

    const auto onDone = [this, portsStorage] {
        const auto ports = *portsStorage;
        if (!ports) {
            q->postMessage(Tr::tr("No free ports found."), ErrorMessageFormat);
            return DoneResult::Error;
        }
        PortList portList = data.device->freePorts();
        const QList<Port> usedPorts = *ports;
        q->postMessage(Tr::tr("Found %n free ports.", nullptr, portList.count()), NormalMessageFormat);
        if (data.useDebugChannel)
            data.debugChannel = getNextChannel(&portList, usedPorts);
        if (data.useQmlChannel)
            data.qmlChannel = getNextChannel(&portList, usedPorts);
        if (data.usePerfChannel)
            data.perfChannel = getNextChannel(&portList, usedPorts);
        if (data.useWorkerChannel)
            data.workerChannel = getNextChannel(&portList, usedPorts);

        const auto lacksPort = [](bool used, const QUrl &channel) {
            return used && channel.port() <= 0;
        };
        if (lacksPort(data.useDebugChannel, data.debugChannel)
            || lacksPort(data.useQmlChannel, data.qmlChannel)
            || lacksPort(data.usePerfChannel, data.perfChannel)
            || lacksPort(data.useWorkerChannel, data.workerChannel)) {
            q->postMessage(Tr::tr("Not enough free ports on the device."), ErrorMessageFormat);
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    QTC_ASSERT(data.device, return {});

    return {
        portsStorage,
        onGroupSetup(onSetup),
        data.device->portsGatheringRecipe(portsStorage),
        onGroupDone(onDone)
    };
}

void RunControl::requestDebugChannel()
{
    d->data.useDebugChannel = true;
}

bool RunControl::usesDebugChannel() const
{
    return d->data.useDebugChannel;
}

QUrl RunControl::debugChannel() const
{
    return d->data.debugChannel;
}

void RunControl::setDebugChannel(const QUrl &channel)
{
    d->data.debugChannel = channel;
}

void RunControl::requestQmlChannel()
{
    d->data.useQmlChannel = true;
}

bool RunControl::usesQmlChannel() const
{
    return d->data.useQmlChannel;
}

QUrl RunControl::qmlChannel() const
{
    return d->data.qmlChannel;
}

void RunControl::setQmlChannel(const QUrl &channel)
{
    d->data.qmlChannel = channel;
}

#ifdef WITH_TESTS
void RunControl::setAspectDataForTest(AspectContainerData data)
{
    d->data.aspectData = std::move(data);
}

void RunControl::setDeviceForTest(const IDeviceConstPtr &device)
{
    d->data.device = device;
}

void RunControl::setRunConfigIdForTest(Id id)
{
    d->data.runConfigId = id;
}
#endif

void RunControl::requestPerfChannel()
{
    d->data.usePerfChannel = true;
}

bool RunControl::usesPerfChannel() const
{
    return d->data.usePerfChannel;
}

QUrl RunControl::perfChannel() const
{
    return d->data.perfChannel;
}

void RunControl::requestWorkerChannel()
{
    d->data.useWorkerChannel = true;
}

QUrl RunControl::workerChannel() const
{
    return d->data.workerChannel;
}

void RunControl::setAttachPid(ProcessHandle pid)
{
    d->data.m_attachPid = pid;
}

ProcessHandle RunControl::attachPid() const
{
    return d->data.m_attachPid;
}

void RunControl::showOutputPane()
{
    appOutputPane().showOutputPaneForRunControl(this);
}

void RunControl::detachOutputPaneTab()
{
    appOutputPane().detachTabForRunControl(this);
}

bool RunControl::hasOutputPaneTab()
{
    return appOutputPane().allRunControls().contains(this);
}

void RunControl::setupFormatter(OutputFormatter *formatter) const
{
    QList<OutputLineParser *> parsers = createOutputParsers(buildConfiguration());
    if (const auto customParsersAspect = aspectData<CustomParsersAspect>()) {
        for (const Id id : std::as_const(customParsersAspect->parsers)) {
            if (auto parser = createCustomParserFromId(id))
                parsers << parser;
        }
    }
    formatter->setLineParsers(parsers);
    if (project()) {
        FileInProjectFinder fileFinder;
        fileFinder.setProjectDirectory(project()->projectDirectory());
        fileFinder.setProjectFiles(project()->files(Project::AllFiles));
        formatter->setFileFinder(fileFinder);
    }
}

Id RunControl::runMode() const
{
    return d->runMode;
}

bool RunControl::isPrintEnvironmentEnabled() const
{
    return d->data.printEnvironment;
}

void RunControl::setSuppressApplicationOutput(bool suppress)
{
    d->data.suppressApplicationOutput = suppress;
}

bool RunControl::suppressApplicationOutput() const
{
    return d->data.suppressApplicationOutput;
}

const ProcessRunData &RunControl::runnable() const
{
    return d->data.runnable;
}

const CommandLine &RunControl::commandLine() const
{
    return d->data.runnable.command;
}

void RunControl::setCommandLine(const CommandLine &command)
{
    d->data.runnable.command = command;
}

const FilePath &RunControl::workingDirectory() const
{
    return d->data.runnable.workingDirectory;
}

void RunControl::setWorkingDirectory(const FilePath &workingDirectory)
{
    d->data.runnable.workingDirectory = workingDirectory;
}

const Environment &RunControl::environment() const
{
    return d->data.runnable.environment;
}

void RunControl::setEnvironment(const Environment &environment)
{
    d->data.runnable.environment = environment;
}

const QVariantHash &RunControl::extraData() const
{
    return d->data.extraData;
}

void RunControl::setExtraData(const QVariantHash &extraData)
{
    d->data.extraData = extraData;
}

std::optional<int> RunControl::lastExitCode() const
{
    return d->data.exitCode;
}

void RunControl::setLastExitCode(int exitCode)
{
    d->data.exitCode = exitCode;
}

QString RunControl::displayName() const
{
    if (d->data.displayName.isEmpty())
        return d->data.runnable.command.executable().toUserOutput();
    return d->data.displayName;
}

void RunControl::setDisplayName(const QString &displayName)
{
    d->data.displayName = displayName;
}

QString RunControl::toolTip() const
{
    return d->data.toolTip;
}

void RunControl::setToolTip(const QString &toolTip)
{
    if (d->data.toolTip == toolTip)
        return;
    d->data.toolTip = toolTip;
    emit toolTipChanged();
}

void RunControl::setIcon(const Icon &icon)
{
    d->data.icon = icon;
}

Icon RunControl::icon() const
{
    return d->data.icon;
}

void RunControl::setOutputPaneActionsEnabled(bool enabled)
{
    if (d->data.outputPaneActionsEnabled == enabled)
        return;
    d->data.outputPaneActionsEnabled = enabled;
    emit outputPaneActionsEnabledChanged();
}

bool RunControl::outputPaneActionsEnabled() const
{
    return d->data.outputPaneActionsEnabled;
}

IDevice::ConstPtr RunControl::device() const
{
   return d->data.device;
}

BuildConfiguration *RunControl::buildConfiguration() const
{
    return d->data.buildConfiguration;
}

Target *RunControl::target() const
{
    return buildConfiguration() ? buildConfiguration()->target() : nullptr;
}

Project *RunControl::project() const
{
    return d->data.project;
}

Kit *RunControl::kit() const
{
    return d->data.kit;
}

const MacroExpander *RunControl::macroExpander() const
{
    return d->data.macroExpander;
}

const BaseAspect::Data *RunControl::aspectData(Id instanceId) const
{
    return d->data.aspectData.aspect(instanceId);
}

const BaseAspect::Data *RunControl::aspectData(BaseAspect::Data::ClassId classId) const
{
    return d->data.aspectData.aspect(classId);
}

Store RunControl::settingsData(Id id) const
{
    return d->data.settingsData.value(id);
}

QString RunControl::buildKey() const
{
    return d->data.buildKey;
}

FilePath RunControl::buildDirectory() const
{
    return d->data.buildDirectory;
}

Environment RunControl::buildEnvironment() const
{
    return d->data.buildEnvironment;
}

FilePath RunControl::targetFilePath() const
{
    return d->data.buildTargetInfo.targetFilePath;
}

/*!
    A handle to the application process.

    This is typically a process id, but should be treated as
    opaque handle to the process controled by this \c RunControl.
*/

ProcessHandle RunControl::applicationProcessHandle() const
{
    return d->data.applicationProcessHandle;
}

void RunControl::setApplicationProcessHandle(const ProcessHandle &handle)
{
    if (d->data.applicationProcessHandle != handle) {
        d->data.applicationProcessHandle = handle;
        emit applicationProcessHandleChanged(QPrivateSignal());
    }
}

/*!
    Prompts to stop. If \a optionalPrompt is passed, a \gui {Do not ask again}
    checkbox is displayed and the result is returned in \a *optionalPrompt.
*/

bool RunControl::promptToStop(bool *optionalPrompt) const
{
    QTC_ASSERT(isRunning(), return true);
    if (optionalPrompt && !*optionalPrompt)
        return true;

    // Overridden.
    if (d->data.promptToStop)
        return d->data.promptToStop(optionalPrompt);

    const QString msg = "<center>"
                        + Tr::tr(
                              "\"%1\" is still running.<br/>"
                              "Force it to quit?")
                              .arg(displayName())
                        + "</center>";

    return showPromptToStopDialog(Tr::tr("Application Still Running"), msg,
                                  Tr::tr("Force &Quit"), Tr::tr("&Keep Running"),
                                  optionalPrompt);
}

/*!
    Prompts to stop the application when \QC quits. Unlike promptToStop(),
    the alternative to stopping it is to cancel quitting, because the
    application cannot outlive \QC.
*/

bool RunControl::promptToStopOnQuit() const
{
    QTC_ASSERT(isRunning(), return true);

    if (d->data.promptToStop)
        return d->data.promptToStop(nullptr);

    const QString appName = QGuiApplication::applicationDisplayName();
    const QString msg = "<center>"
                        + Tr::tr(
                              "\"%1\" is still running.<br/>"
                              "Quitting %2 stops it.")
                              .arg(displayName(), appName)
                        + "</center>";

    return showPromptToStopDialog(Tr::tr("Application Still Running"), msg,
                                  Tr::tr("Stop %1 and &Quit %2").arg(displayName(), appName),
                                  Tr::tr("&Cancel"));
}

void RunControl::setPromptToStop(const std::function<bool (bool *)> &promptToStop)
{
    d->data.promptToStop = promptToStop;
}

void RunControlPrivate::startTaskTree()
{
    debugMessage("Starting...");
    QTC_CHECK(!m_taskTreeRunner.isRunning());

    const auto needPortsGatherer = [this] { return data.isPortsGatherer(); };

    const Group recipe {
        If (needPortsGatherer) >> Then {
            portsGathererRecipe().withCancel(q->canceler())
        },
        m_runRecipe
    };

    m_taskTreeRunner.start(recipe, {}, [this] {
        debugMessage("Done");
        emitStopped();
    });
}

void RunControlPrivate::emitStopped()
{
    q->setApplicationProcessHandle(ProcessHandle());
    if (stdInHandler)
        q->setStandardInputHandler({});
    const QPointer<RunControl> guard(q);
    emit q->stopped();
    if (!guard || std::exchange(pendingStop, PendingStop::None) != PendingStop::Restart
        || q->isRunning()) {
        return;
    }
    emit q->restarting();
    q->initiateStart();
}

bool RunControl::isRunning() const
{
    return d->m_taskTreeRunner.isRunning();
}

bool RunControl::isStopped() const
{
    return !d->m_taskTreeRunner.isRunning();
}

void RunControl::setOutputVisible(bool visible)
{
    if (d->data.outputVisible == visible)
        return;
    d->data.outputVisible = visible;
    emit outputVisibilityChanged(visible);
}

bool RunControl::isOutputVisible() const
{
    return d->data.outputVisible;
}

/*!
    Prompts to terminate the application with the \gui {Do not ask again}
    checkbox.
*/

bool RunControl::showPromptToStopDialog(const QString &title,
                                        const QString &text,
                                        const QString &stopButtonText,
                                        const QString &cancelButtonText,
                                        bool *prompt)
{
    // Show a question message box where user can uncheck this
    // question for this class.
    QMap<QMessageBox::StandardButton, QString> buttonTexts;
    if (!stopButtonText.isEmpty())
        buttonTexts[QMessageBox::Yes] = stopButtonText;
    if (!cancelButtonText.isEmpty())
        buttonTexts[QMessageBox::Cancel] = cancelButtonText;

    CheckableDecider decider;
    if (prompt) {
        decider = CheckableDecider(
            [prompt] { return *prompt; }, /*should it ask?*/
            [prompt] { *prompt = false; } /*update after user clicked Do Not Ask Again*/
        );
    }

    auto selected = CheckableMessageBox::question(title,
                                                  text,
                                                  decider,
                                                  QMessageBox::Yes | QMessageBox::Cancel,
                                                  QMessageBox::Yes,
                                                  QMessageBox::Yes,
                                                  buttonTexts);

    return selected == QMessageBox::Yes;
}

void RunControl::provideAskPassEntry(Environment &env)
{
    const FilePath askpass = sshSettings().askpassFilePath();
    if (askpass.exists())
        env.setFallback("SUDO_ASKPASS", askpass.nativePath());
}

void RunControlPrivate::debugMessage(const QString &msg) const
{
    qCDebug(statesLog()) << msg;
}

bool RunControl::acceptsStandardInput() const
{
    if (d->stdInHandler)
        return !d->stdInClosed;
    return d->stdInProcess && !d->stdInClosed && d->stdInProcess->isRunning();
}

void RunControl::writeStandardInput(const QString &data)
{
    QTC_ASSERT(acceptsStandardInput(), return);
    if (d->stdInHandler)
        d->stdInHandler->write(data);
    else
        d->stdInProcess->write(data);
}

void RunControl::closeStandardInput()
{
    QTC_ASSERT(acceptsStandardInput(), return);
    d->stdInClosed = true;
    if (d->stdInHandler) {
        if (d->stdInHandler->close)
            d->stdInHandler->close();
    } else {
        d->stdInProcess->closeWriteChannel();
    }
    emit acceptsStandardInputChanged(QPrivateSignal());
}

// For a run that does not start the application as a process of its own.
// Without a function to write, the run does not take input this way.
void RunControl::setStandardInputHandler(const std::function<void(const QString &)> &write,
                                         const std::function<void()> &close)
{
    if (write) {
        d->stdInHandler = {write, close};
        d->stdInClosed = false;
    } else {
        d->stdInHandler.reset();
    }
    emit acceptsStandardInputChanged(QPrivateSignal());
}

ProcessTask RunControl::processTask(const std::function<SetupResult(Process &)> &startModifier,
                                    const ProcessSetupConfig &config)
{
    const auto onSetup = [this, startModifier, config](Process &process) {
        process.setProcessChannelMode(appOutputPane().settings().mergeChannels()
                                          ? ProcessChannelMode::MergedChannels : ProcessChannelMode::SeparateChannels);
        process.setCommand(commandLine());
        process.setWorkingDirectory(workingDirectory());
        process.setEnvironment(environment());
        process.setExtraData(extraData());
        process.setExtraData(Constants::IS_APPLICATION_RUN, true);

        if (startModifier) {
            const SetupResult result = startModifier(process);
            if (result != SetupResult::Continue)
                return result;
        }

        const CommandLine command = process.commandLine();
        const bool isDesktop = command.executable().isLocal();
        if (isDesktop && command.isEmpty()) {
            postMessage(Tr::tr("No executable specified."), ErrorMessageFormat);
            return SetupResult::StopWithError;
        }

        bool useTerminal = false;
        if (auto terminalAspect = aspectData<TerminalAspect>())
            useTerminal = terminalAspect->useTerminal;

        // Without a controlling terminal, a Qt built with journald support logs to the
        // journal instead of stderr, and the application output stays empty.
        if (isDesktop && !useTerminal && command.executable().osType() == OsTypeLinux
            && appOutputPane().settings().forceStderrLogging()) {
            // Process starts the application with the system environment if env is empty.
            // Setting the variable alone would remove all others.
            Environment env = process.environment();
            if (!env.hasChanges())
                env = Environment::systemEnvironment();
            if (!env.hasKey("QT_FORCE_STDERR_LOGGING")) {
                env.set("QT_FORCE_STDERR_LOGGING", "1");
                process.setEnvironment(env);
            }
        }

        const Environment environment = process.environment();
        process.setTerminalMode(useTerminal ? Utils::TerminalMode::Run : Utils::TerminalMode::Off);
        const IDeviceConstPtr dev = device();
        if (!useTerminal && (!dev || dev->supportsStandardInput())) {
            // Keep the write channel open, so that the application output pane can feed stdin.
            process.setProcessMode(ProcessMode::Writer);
            d->stdInProcess = &process;
            d->stdInClosed = false;
            QObject::connect(&process, &Process::started, this, [this] {
                emit acceptsStandardInputChanged(QPrivateSignal());
            });
        }
        process.setReaperTimeout(
            std::chrono::seconds(ProjectExplorerSettings::get(this).reaperTimeoutInSeconds()));

        postMessage(Tr::tr("Starting %1...").arg(command.displayName()), NormalMessageFormat);
        if (isPrintEnvironmentEnabled()) {
            postMessage(Tr::tr("Environment:"), NormalMessageFormat);
            environment.forEachEntry([this](const QString &key, const QString &value, bool enabled) {
                if (enabled)
                    postMessage(key + '=' + value, StdOutFormat);
            });
            postMessage({}, StdOutFormat);
        }

        CommandLine cmdLine = process.commandLine();
        Environment env = process.environment();

        QString runAsUser;
        if (auto runAsAspect = aspectData<RunAsAspect>())
            runAsUser = runAsAspect->value.toString();

        process.setRunAsUser(runAsUser);

        if (cmdLine.executable().isLocal()) {
            // Running locally.

            if (!runAsUser.isEmpty())
                RunControl::provideAskPassEntry(env);

            WinDebugInterface::startIfNeeded();

            if (HostOsInfo::isMacHost()) {
                CommandLine disclaim(Core::ICore::libexecPath("disclaim"));
                disclaim.addCommandLineAsArgs(cmdLine);
                cmdLine = disclaim;
            }

        }

        const IDevice::ConstPtr device = DeviceManager::deviceForPath(cmdLine.executable());
        if (device && !device->allowEmptyCommand() && cmdLine.isEmpty()) {
            postMessage(Tr::tr("Cannot run: No command given."), NormalMessageFormat);
            return SetupResult::StopWithError;
        }

        QString shellName = displayName();
        if (buildConfiguration()) {
            if (BuildConfiguration *buildConfig = buildConfiguration())
                shellName += " - " + buildConfig->displayName();
        }

        process.setCommand(cmdLine);
        process.setEnvironment(env);
        process.setExtraData(TERMINAL_SHELL_NAME, shellName);
        process.setForceDefaultErrorModeOnWindows(true);
        if (auto encodingAspect = aspectData<OutputEncodingAspect>();
            encodingAspect && !encodingAspect->value.isEmpty()) {
            const QByteArray name = encodingAspect->value.toUtf8();
            if (QStringDecoder(name.constData()).isValid()) {
                process.setEncoding(TextEncoding(name));
            } else {
                postMessage(Tr::tr("Unknown output encoding \"%1\". Using the default encoding.")
                                .arg(encodingAspect->value),
                            ErrorMessageFormat);
            }
        }

        QObject::connect(&process, &Process::started, this, [this, process = &process] {
            const bool isDesktop = process->commandLine().executable().isLocal();
            if (isDesktop) {
                // Console processes only know their pid after being started
                ProcessHandle pid{process->processId()};
                setApplicationProcessHandle(pid);
                pid.activate();
            }
        });
        QObject::connect(&process, &Process::readyReadStandardError, this, [this, process = &process] {
            postMessage(process->readAllStandardError(), StdErrFormat, false);
        });
        QObject::connect(&process, &Process::readyReadStandardOutput, this, [this, config, process = &process] {
            if (config.suppressDefaultStdOutHandling)
                emit stdOutData(process->readAllRawStandardOutput());
            else
                postMessage(process->readAllStandardOutput(), StdOutFormat, false);
        });
        QObject::connect(&process, &Process::stoppingForcefully, this, [this] {
            postMessage(Tr::tr("Stopping process forcefully..."), NormalMessageFormat);
        });

        if (WinDebugInterface::instance()) {
            QObject::connect(WinDebugInterface::instance(), &WinDebugInterface::cannotRetrieveDebugOutput,
                             &process, [this, process = &process] {
                QObject::disconnect(WinDebugInterface::instance(), nullptr, process, nullptr);
                postMessage(Tr::tr("Cannot retrieve debugging output.")
                                            + QLatin1Char('\n'), ErrorMessageFormat);
            });

            QObject::connect(WinDebugInterface::instance(), &WinDebugInterface::debugOutput,
                             &process, [this, process = &process](qint64 pid, const QStringList &messages) {
                if (process->processId() != pid)
                    return;
                for (const QString &message : messages)
                    postMessage(message, DebugFormat);
            });
        }
        if (config.setupCanceler) {
            QObject::connect(this, &RunControl::canceled, &process, [this, process = &process] {
                handleProcessCancellation(process);
            });
        }
        return SetupResult::Continue;
    };

    const auto onDone = [this, config](const Process &process) {
        if (d->stdInProcess.data() == &process) {
            d->stdInProcess = nullptr;
            emit acceptsStandardInputChanged(QPrivateSignal());
        }
        if (config.reportsExit) {
            postMessage(process.exitMessage(), NormalMessageFormat);
            // Expose the exit code to interested consumers (e.g. AutoTest::TestRunner).
            // Leave it unset on crash so a crash is not mistaken for a clean exit(0).
            if (process.exitStatus() == ProcessExitStatus::NormalExit)
                d->data.exitCode = process.exitCode();
        }
        if (process.usesTerminal()) {
            Process &mutableProcess = const_cast<Process &>(process);
            auto processInterface = mutableProcess.takeProcessInterface();
            if (processInterface)
                processInterface->setParent(this);
        }
    };

    return ProcessTask(onSetup, onDone);
}

// Output parser factories

static QList<std::function<OutputLineParser *(BuildConfiguration *)>> g_outputParserFactories;

QList<OutputLineParser *> createOutputParsers(BuildConfiguration *bc)
{
    QList<OutputLineParser *> formatters;
    for (auto factory : std::as_const(g_outputParserFactories)) {
        if (OutputLineParser *parser = factory(bc))
            formatters << parser;
    }
    formatters << createGenericOutputParser();
    return formatters;
}

void addOutputParserFactory(const std::function<OutputLineParser *(Target *)> &factory)
{
    g_outputParserFactories.append(
        [factory](BuildConfiguration *bc) { return factory(bc ? bc->target() : nullptr); });
}

void addOutputParserFactory(const std::function<OutputLineParser *(BuildConfiguration *)> &factory)
{
    g_outputParserFactories.append(factory);
}

// ProcessRunnerFactory

ProcessRunnerFactory::ProcessRunnerFactory(const QList<Id> &runConfigs)
{
    setId("ProcessRunnerFactory");
    setRecipeProducer([](RunControl *runControl) { return runControl->processRecipe(runControl->processTask()); });
    addSupportedRunMode(ProjectExplorer::Constants::NORMAL_RUN_MODE);
    setSupportedRunConfigs(runConfigs);
    setExecutionType(ProjectExplorer::Constants::STDPROCESS_EXECUTION_TYPE_ID);
}

Canceler RunControl::canceler()
{
    return [this] { return makeObjectSignal(this, &RunControl::canceled); };
}

void RunControl::handleProcessCancellation(Process *process)
{
    postMessage(Tr::tr("Requesting process to stop..."), NormalMessageFormat);
    process->stop();
    QTimer::singleShot(
        2 * std::chrono::seconds(ProjectExplorerSettings::get(this).reaperTimeoutInSeconds()),
        process,
        [this, process] {
            postMessage(Tr::tr("Process unexpectedly did not finish."), ErrorMessageFormat);
            if (!process->commandLine().executable().isLocal())
                postMessage(Tr::tr("Connectivity lost?"), ErrorMessageFormat);
            process->kill();
            emit process->done();
        });
}

} // namespace ProjectExplorer


#ifdef WITH_TESTS

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/command.h>

#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

namespace ProjectExplorer::Internal {

class RunWorkerConflictTest : public QObject
{
    Q_OBJECT

private slots:

    /*
      This needs to be run with all potentially conflicting factories loaded, i.e.
      something like

      bin/qtcreator -load RemoteLinux -load Qnx -load QmlProfiler -load Debugger -load Android \
        -load Docker -load PerfProfiler -load QtApplicationManagerIntegration -load Boot2Qt \
        -load McuSupport -load QmlPreview \
        -test ProjectExplorer,testConflict
    */

    void testConflict()
    {
        QSKIP("There are still conflicting run worker factories when all plugins are loaded.");
        bool ok = true;
        const QList<Id> devices =
            transform(IDeviceFactory::allDeviceFactories(), &IDeviceFactory::deviceType);

        int supported = 0;
        int conflicts = 0;
        for (Id runMode : std::as_const(g_runModes)) {
            for (Id device : devices) {
                for (Id runConfig : std::as_const(g_runConfigs)) {
                    QList<Id> creators;
                    for (RunWorkerFactory *factory : std::as_const(g_runWorkerFactories)) {
                        // TODO: !!
                        if (factory->canCreate(runMode, device, runConfig, Id()))
                            creators.append(factory->id());
                    }
                    if (!creators.isEmpty())
                        ++supported;
                    if (creators.size() > 1) {
                        qDebug() << "CONFLICT FOR" << runMode << device << runConfig
                                 << " FACTORIES " << creators;
                        ok = false;
                        ++conflicts;
                    }
                }
            }
        }
        qDebug() << "SUPPORTED COMBINATIONS: " << supported;
        qDebug() << "CONFLICTING COMBINATIONS: " << conflicts;
        QVERIFY(ok);
    }
};

QObject *createRunWorkerConflictTest()
{
    return new RunWorkerConflictTest;
}

static Group stopsOnCancelRecipe(RunControl *runControl)
{
    const auto onSetup = [runControl](QBarrier &barrier) {
        QObject::connect(runControl, &RunControl::canceled, &barrier, [&barrier] {
            barrier.stopWithResult(DoneResult::Error);
        });
    };
    return Group{QBarrierTask(onSetup)};
}

static Group stopsLaterOnCancelRecipe(RunControl *runControl)
{
    const auto onSetup = [](std::chrono::milliseconds &timeout) {
        timeout = std::chrono::hours(1);
    };
    return Group{QTimeoutTask(onSetup)}.withCancel(runControl->canceler());
}

class RunControlOutputPaneTest : public QObject
{
    Q_OBJECT

private slots:

    void testStopEnabledBeforeStarted()
    {
        auto runControl = new RunControl(Constants::NORMAL_RUN_MODE);
        runControl->setDeviceForTest(DeviceManager::defaultDesktopDevice());
        const auto onSetup = [](std::chrono::milliseconds &timeout) {
            timeout = std::chrono::hours(1);
        };
        runControl->setRunRecipe(
            Group{QTimeoutTask(onSetup)}.withCancel(runControl->canceler()));

        QAction *stop = Core::ActionManager::command(Constants::STOP)->action();
        QSignalSpy stoppedSpy(runControl, &RunControl::stopped);
        appOutputPane().prepareRunControlStart(runControl);
        const auto cleanup = qScopeGuard([] { appOutputPane().closeTabsWithoutPrompt(); });
        runControl->initiateStart();
        QTRY_VERIFY(stop->isEnabled());

        runControl->initiateStop();
        QTRY_VERIFY(!stoppedSpy.isEmpty());
        QTRY_VERIFY(!stop->isEnabled());
    }

    void testRestartWithSynchronousStop()
    {
        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setRunRecipe(stopsOnCancelRecipe(&runControl));
        QSignalSpy aboutToStartSpy(&runControl, &RunControl::aboutToStart);
        QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
        QSignalSpy restartingSpy(&runControl, &RunControl::restarting);
        runControl.initiateStart();
        QVERIFY(runControl.isRunning());

        runControl.initiateRestart();
        QCOMPARE(stoppedSpy.count(), 1);
        QCOMPARE(restartingSpy.count(), 1);
        QCOMPARE(aboutToStartSpy.count(), 2);
        QVERIFY(runControl.isRunning());

        runControl.initiateStop();
        QCOMPARE(stoppedSpy.count(), 2);
        QCOMPARE(restartingSpy.count(), 1);
        QCOMPARE(aboutToStartSpy.count(), 2);
        QVERIFY(!runControl.isRunning());
    }

    void testRestartWithAsynchronousStop()
    {
        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setRunRecipe(stopsLaterOnCancelRecipe(&runControl));
        QSignalSpy aboutToStartSpy(&runControl, &RunControl::aboutToStart);
        QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
        QSignalSpy restartingSpy(&runControl, &RunControl::restarting);
        runControl.initiateStart();

        runControl.initiateRestart();
        QVERIFY(runControl.isRunning());
        QVERIFY(stoppedSpy.isEmpty());
        QTRY_COMPARE(aboutToStartSpy.count(), 2);
        QCOMPARE(stoppedSpy.count(), 1);
        QCOMPARE(restartingSpy.count(), 1);
        QVERIFY(runControl.isRunning());

        runControl.initiateStop();
        QTRY_COMPARE(stoppedSpy.count(), 2);
        QCOMPARE(aboutToStartSpy.count(), 2);
        QVERIFY(!runControl.isRunning());
    }

    void testStopWinsOverRestart()
    {
        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setRunRecipe(stopsLaterOnCancelRecipe(&runControl));
        QSignalSpy aboutToStartSpy(&runControl, &RunControl::aboutToStart);
        QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
        QSignalSpy restartingSpy(&runControl, &RunControl::restarting);
        runControl.initiateStart();

        runControl.initiateRestart();
        runControl.initiateStop();
        QTRY_COMPARE(stoppedSpy.count(), 1);
        QCOMPARE(restartingSpy.count(), 0);
        QCOMPARE(aboutToStartSpy.count(), 1);
        QVERIFY(!runControl.isRunning());
    }

    void testStopBeforeRestartWins()
    {
        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setRunRecipe(stopsLaterOnCancelRecipe(&runControl));
        QSignalSpy aboutToStartSpy(&runControl, &RunControl::aboutToStart);
        QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
        QSignalSpy restartingSpy(&runControl, &RunControl::restarting);
        runControl.initiateStart();

        runControl.initiateStop();
        QVERIFY(runControl.isRunning());
        runControl.initiateRestart();
        QTRY_COMPARE(stoppedSpy.count(), 1);
        QCOMPARE(restartingSpy.count(), 0);
        QCOMPARE(aboutToStartSpy.count(), 1);
        QVERIFY(!runControl.isRunning());
    }

    void testRestartPreparesOutputLikeReRun()
    {
        auto runControl = new RunControl(Constants::NORMAL_RUN_MODE);
        runControl->setDeviceForTest(DeviceManager::defaultDesktopDevice());
        runControl->setRunRecipe(stopsLaterOnCancelRecipe(runControl));
        BoolAspect &cleanOldOutput = appOutputPane().settings().cleanOldOutput;
        const bool cleaned = cleanOldOutput();
        cleanOldOutput.setValue(true);
        QAction *stop = Core::ActionManager::command(Constants::STOP)->action();
        QSignalSpy clearedSpy(runControl, &RunControl::outputCleared);
        QSignalSpy aboutToStartSpy(runControl, &RunControl::aboutToStart);
        appOutputPane().prepareRunControlStart(runControl);
        const auto cleanup = qScopeGuard([&cleanOldOutput, cleaned] {
            cleanOldOutput.setValue(cleaned);
            appOutputPane().closeTabsWithoutPrompt();
        });
        runControl->initiateStart();
        QTRY_VERIFY(stop->isEnabled());

        runControl->initiateRestart();
        QTRY_COMPARE(aboutToStartSpy.count(), 2);
        QCOMPARE(clearedSpy.count(), 1);
        QVERIFY(runControl->isRunning());
        // The pane handles the end of the old run queued, so wait for an event behind it.
        bool queuedAfterStop = false;
        QTimer::singleShot(0, runControl, [&queuedAfterStop] { queuedAfterStop = true; });
        QTRY_VERIFY(queuedAfterStop);
        QVERIFY(stop->isEnabled());

        QSignalSpy stoppedSpy(runControl, &RunControl::stopped);
        runControl->initiateStop();
        QTRY_VERIFY(!stoppedSpy.isEmpty());
        QTRY_VERIFY(!stop->isEnabled());
    }

    void testForceStopWinsOverRestart()
    {
        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setRunRecipe(stopsLaterOnCancelRecipe(&runControl));
        QSignalSpy aboutToStartSpy(&runControl, &RunControl::aboutToStart);
        QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
        QSignalSpy restartingSpy(&runControl, &RunControl::restarting);
        runControl.initiateStart();

        runControl.initiateRestart();
        runControl.forceStop();
        QCOMPARE(stoppedSpy.count(), 1);
        QCOMPARE(restartingSpy.count(), 0);
        QCOMPARE(aboutToStartSpy.count(), 1);
        QVERIFY(!runControl.isRunning());
    }

    void testStoppedListenerWinsOverRestart()
    {
        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setRunRecipe(stopsOnCancelRecipe(&runControl));
        QSignalSpy aboutToStartSpy(&runControl, &RunControl::aboutToStart);
        QSignalSpy restartingSpy(&runControl, &RunControl::restarting);
        runControl.initiateStart();

        connect(&runControl, &RunControl::stopped, &runControl, &RunControl::initiateStop,
                Qt::SingleShotConnection);
        runControl.initiateRestart();
        QCOMPARE(restartingSpy.count(), 0);
        QCOMPARE(aboutToStartSpy.count(), 1);
        QVERIFY(!runControl.isRunning());

        runControl.initiateStart();
        connect(&runControl, &RunControl::stopped, &runControl, &RunControl::initiateStart,
                Qt::SingleShotConnection);
        runControl.initiateRestart();
        QCOMPARE(restartingSpy.count(), 0);
        QCOMPARE(aboutToStartSpy.count(), 3);
        QVERIFY(runControl.isRunning());

        runControl.initiateStop();
        QVERIFY(!runControl.isRunning());
    }

    void testRestartWithSuppressedOutputOnlyStops()
    {
        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setSuppressApplicationOutput(true);
        runControl.setRunRecipe(stopsLaterOnCancelRecipe(&runControl));
        QSignalSpy aboutToStartSpy(&runControl, &RunControl::aboutToStart);
        QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
        QSignalSpy restartingSpy(&runControl, &RunControl::restarting);
        runControl.initiateStart();

        runControl.initiateRestart();
        QTRY_COMPARE(stoppedSpy.count(), 1);
        QCOMPARE(restartingSpy.count(), 0);
        QCOMPARE(aboutToStartSpy.count(), 1);
        QVERIFY(!runControl.isRunning());
    }
};

QObject *createRunControlOutputPaneTest()
{
    return new RunControlOutputPaneTest;
}

class RunControlStandardInputTest : public QObject
{
    Q_OBJECT

private slots:

    void testStandardInput()
    {
        const QString echoerName = HostOsInfo::isWindowsHost() ? QString("findstr")
                                                                : QString("cat");
        const FilePath echoer = Environment::systemEnvironment().searchInPath(echoerName);
        if (echoer.isEmpty())
            QSKIP("The test needs a command echoing its standard input.");
        const QStringList args = HostOsInfo::isWindowsHost() ? QStringList{"/r", ".*"}
                                                             : QStringList();

        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setDeviceForTest(DeviceManager::defaultDesktopDevice());
        runControl.setCommandLine({echoer, args});
        runControl.setRunRecipe(runControl.processRecipe(runControl.processTask()));

        QString output;
        QString messages;
        connect(&runControl, &RunControl::appendMessage,
                [&output, &messages](const QString &msg, OutputFormat format) {
            messages += msg;
            if (format == StdOutFormat)
                output += msg;
        });

        QSignalSpy startedSpy(&runControl, &RunControl::started);
        QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
        QSignalSpy changedSpy(&runControl, &RunControl::acceptsStandardInputChanged);
        runControl.initiateStart();
        QTRY_VERIFY2(!startedSpy.isEmpty(), qPrintable(messages));
        QVERIFY(runControl.acceptsStandardInput());
        QCOMPARE(changedSpy.count(), 1);

        runControl.writeStandardInput("hello\n");
        runControl.closeStandardInput();
        QVERIFY(!runControl.acceptsStandardInput());
        QCOMPARE(changedSpy.count(), 2);
        QTRY_VERIFY2(!stoppedSpy.isEmpty(), qPrintable(messages));
        QVERIFY2(output.contains("hello"), qPrintable(messages));
    }

    void testStandardInputHandler()
    {
        RunControl runControl(Constants::NORMAL_RUN_MODE);
        QVERIFY(!runControl.acceptsStandardInput());

        QString input;
        bool closed = false;
        QSignalSpy changedSpy(&runControl, &RunControl::acceptsStandardInputChanged);
        runControl.setStandardInputHandler([&input](const QString &data) { input += data; },
                                           [&closed] { closed = true; });
        QVERIFY(runControl.acceptsStandardInput());
        QCOMPARE(changedSpy.count(), 1);

        runControl.writeStandardInput("hello\n");
        QCOMPARE(input, "hello\n");
        runControl.closeStandardInput();
        QVERIFY(closed);
        QVERIFY(!runControl.acceptsStandardInput());
        QCOMPARE(changedSpy.count(), 2);

        runControl.setStandardInputHandler({});
        QVERIFY(!runControl.acceptsStandardInput());
    }

    void testStandardInputHandlerStops()
    {
        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setStandardInputHandler([](const QString &) {});
        QVERIFY(runControl.acceptsStandardInput());

        QSignalSpy changedSpy(&runControl, &RunControl::acceptsStandardInputChanged);
        runControl.forceStop();
        QVERIFY(!runControl.acceptsStandardInput());
        QCOMPARE(changedSpy.count(), 1);
    }
};

QObject *createRunControlStandardInputTest()
{
    return new RunControlStandardInputTest;
}

class RunControlOutputEncodingTest : public QObject
{
    Q_OBJECT

private slots:

    void testOutputEncoding()
    {
        const FilePath printer = Environment::systemEnvironment().searchInPath("printf");
        if (printer.isEmpty() || HostOsInfo::isWindowsHost())
            QSKIP("The test needs a printf command that understands octal escapes.");
        if (!QStringDecoder("GBK").isValid())
            QSKIP("The test needs the GBK encoding.");
        const TextEncoding gbk("GBK");

        OutputEncodingAspect encodingAspect;
        encodingAspect.setValue(QString::fromUtf8(gbk.name()));
        AspectContainerData aspectData;
        aspectData.append(encodingAspect.extractData());

        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setDeviceForTest(DeviceManager::defaultDesktopDevice());
        runControl.setAspectDataForTest(aspectData);
        // "Ni hao" in GBK.
        runControl.setCommandLine({printer, {"\\304\\343\\272\\303\\n"}});
        runControl.setRunRecipe(runControl.processRecipe(runControl.processTask()));

        QString output;
        QString messages;
        connect(&runControl, &RunControl::appendMessage,
                [&output, &messages](const QString &msg, OutputFormat format) {
            messages += msg;
            if (format == StdOutFormat)
                output += msg;
        });

        QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
        runControl.initiateStart();
        QTRY_VERIFY2(!stoppedSpy.isEmpty(), qPrintable(messages));
        QVERIFY2(output.contains(QString::fromUtf8("\xe4\xbd\xa0\xe5\xa5\xbd")),
                 qPrintable(messages));
    }

    void testUnknownOutputEncoding()
    {
        const FilePath echo = Environment::systemEnvironment().searchInPath("echo");
        if (echo.isEmpty() || HostOsInfo::isWindowsHost())
            QSKIP("The test needs an echo command.");

        OutputEncodingAspect encodingAspect;
        encodingAspect.setValue("NoSuchEncoding");
        AspectContainerData aspectData;
        aspectData.append(encodingAspect.extractData());

        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setDeviceForTest(DeviceManager::defaultDesktopDevice());
        runControl.setAspectDataForTest(aspectData);
        runControl.setCommandLine({echo, {"hello"}});
        runControl.setRunRecipe(runControl.processRecipe(runControl.processTask()));

        QString output;
        QString errors;
        connect(&runControl, &RunControl::appendMessage,
                [&output, &errors](const QString &msg, OutputFormat format) {
            if (format == StdOutFormat)
                output += msg;
            else if (format == ErrorMessageFormat)
                errors += msg;
        });

        QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
        runControl.initiateStart();
        QTRY_VERIFY(!stoppedSpy.isEmpty());
        QVERIFY2(output.contains("hello"), qPrintable(errors));
        QVERIFY2(errors.contains("NoSuchEncoding"), qPrintable(errors));
    }
};

QObject *createRunControlOutputEncodingTest()
{
    return new RunControlOutputEncodingTest;
}

class RunControlStderrLoggingTest : public QObject
{
    Q_OBJECT

private slots:

    void testForceStderrLogging_data()
    {
        QTest::addColumn<bool>("enabled");
        QTest::addColumn<bool>("emptyEnvironment");
        QTest::addColumn<QString>("expected");
        QTest::newRow("enabled") << true << false << "force:[1]";
        QTest::newRow("disabled") << false << false << "force:[]";
        QTest::newRow("empty-environment") << true << true << "home:[/";
    }

    void testForceStderrLogging()
    {
        QFETCH(bool, enabled);
        QFETCH(bool, emptyEnvironment);
        QFETCH(QString, expected);

        const FilePath sh = Environment::systemEnvironment().searchInPath("sh");
        if (sh.isEmpty() || !HostOsInfo::isLinuxHost())
            QSKIP("The variable is only set for applications on Linux.");

        BoolAspect &setting = appOutputPane().settings().forceStderrLogging;
        const bool oldValue = setting();
        const auto restore = qScopeGuard([&setting, oldValue] { setting.setValue(oldValue); });
        setting.setValue(enabled);

        RunControl runControl(Constants::NORMAL_RUN_MODE);
        runControl.setDeviceForTest(DeviceManager::defaultDesktopDevice());
        Environment env = Environment::systemEnvironment();
        env.unset("QT_FORCE_STDERR_LOGGING");
        runControl.setEnvironment(emptyEnvironment ? Environment() : env);
        runControl.setCommandLine(
            {sh, {"-c", "echo force:[$QT_FORCE_STDERR_LOGGING] home:[$HOME]"}});
        runControl.setRunRecipe(runControl.processRecipe(runControl.processTask()));

        QString output;
        QString messages;
        connect(&runControl, &RunControl::appendMessage,
                [&output, &messages](const QString &msg, OutputFormat format) {
            messages += msg;
            if (format == StdOutFormat)
                output += msg;
        });

        QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
        runControl.initiateStart();
        QTRY_VERIFY2(!stoppedSpy.isEmpty(), qPrintable(messages));
        QVERIFY2(output.contains(expected), qPrintable(messages));
    }
};

QObject *createRunControlStderrLoggingTest()
{
    return new RunControlStderrLoggingTest;
}

} // ProjectExplorer::Internal

#include "runcontrol.moc"

#endif // WITH_TESTS
