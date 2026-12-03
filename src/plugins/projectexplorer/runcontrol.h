// Copyright (C) 2019 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "devicesupport/idevicefwd.h"
#include "runconfiguration.h"

#include <QtTaskTree/QTaskTree>

#include <utils/commandline.h>
#include <utils/environment.h>
#include <utils/outputformatter.h>
#include <utils/processhandle.h>
#include <utils/qtcprocess.h>

#include <QHash>
#include <QVariant>

#include <functional>
#include <memory>
#include <optional>

namespace Utils {
class Icon;
class MacroExpander;
class OutputLineParser;
} // Utils

namespace ProjectExplorer {
class RunConfiguration;
class RunControl;
class Target;

namespace Internal {
class AppOutputPane;
class RunControlPrivate;
class RunWorkerConflictTest;
} // Internal

class PROJECTEXPLORER_EXPORT RunWorkerFactory
{
public:
    using RecipeCreator = std::function<QtTaskTree::Group(RunControl *)>;

    RunWorkerFactory();
    ~RunWorkerFactory();

    static void dumpAll(); // For debugging only.
    static QList<Utils::Id> allRunModes(); // Every run mode with a registered worker.
    Utils::Id id() const { return m_id; }

protected:
    void setId(Utils::Id id) { m_id = id; }
    void setRecipeProducer(const RecipeCreator &producer);
    void setSupportedRunConfigs(const QList<Utils::Id> &runConfigs);
    void setExecutionType(Utils::Id executionType);
    void addSupportedRunMode(Utils::Id runMode);
    void addSupportedRunConfig(Utils::Id runConfig);
    void addSupportedDeviceType(Utils::Id deviceType);
    void addSupportForLocalRunConfigs();
    void cloneProduct(Utils::Id existingStepId);

private:
    friend class RunControl;
    friend class Internal::RunWorkerConflictTest;
    bool canCreate(
        Utils::Id runMode,
        Utils::Id deviceType,
        Utils::Id runConfigId,
        Utils::Id executionType) const;
    QtTaskTree::Group createRecipe(RunControl *runControl) const;

    RecipeCreator m_recipeCreator;
    QList<Utils::Id> m_supportedRunModes;
    QList<Utils::Id> m_supportedRunConfigurations;
    QList<Utils::Id> m_supportedDeviceTypes;
    Utils::Id m_executionType;
    Utils::Id m_id;
};

using Canceler = std::function<QtTaskTree::ObjectSignal<void (RunControl::*)()>()>;

class ProcessSetupConfig
{
public:
    bool suppressDefaultStdOutHandling = false;
    bool setupCanceler = true;
    // False for a process that only follows the application, such as a log reader. Its end
    // says nothing about how the application ended.
    bool reportsExit = true;
};

/**
 * A RunControl controls the running of an application or tool
 * on a target device. It controls start and stop, and handles
 * application output.
 *
 * RunControls are created by RunControlFactories.
 */

class PROJECTEXPLORER_EXPORT RunControl final : public QObject
{
    Q_OBJECT

public:
    explicit RunControl(Utils::Id mode);
    ~RunControl() final;

    QtTaskTree::Group noRecipeTask();
    QtTaskTree::Group errorTask(const QString &message);

    // The returned recipe sends RunControl::started() signal.
    QtTaskTree::Group processRecipe(const Utils::ProcessTask &processTask);
    template <typename Modifier>
    QtTaskTree::Group processRecipe(const Modifier &startModifier = {},
                                 const ProcessSetupConfig &config = {})
    {
        return processRecipe(processTaskWithModifier(startModifier, config));
    }

    template <typename Modifier>
    Utils::ProcessTask processTaskWithModifier(const Modifier &startModifier,
                                               const ProcessSetupConfig &config = {})
    {
        // R, V stands for: Setup[R]esult, [V]oid
        static constexpr bool isR = isModifierInvocable<QtTaskTree::SetupResult, Modifier, Utils::Process &>();
        static constexpr bool isV = isModifierInvocable<void, Modifier, Utils::Process &>();
        static_assert(isR || isV,
                      "Process modifier needs to take (Process &) as an argument and has to return void or "
                      "SetupResult. The passed handler doesn't fulfill these requirements.");
        if constexpr (isR) {
            return processTask(startModifier, config);
        } else {
            const auto modifier = [startModifier](Utils::Process &process) {
                startModifier(process);
                return QtTaskTree::SetupResult::Continue;
            };
            return processTask(modifier, config);
        }
    }

    Utils::ProcessTask processTask(
        const std::function<QtTaskTree::SetupResult(Utils::Process &)> &startModifier = {},
        const ProcessSetupConfig &config = {});

    void start();
    void reportStarted();

    void setBuildConfiguration(BuildConfiguration *bc);
    void setKit(Kit *kit);

    void copyDataFromRunConfiguration(RunConfiguration *runConfig);
    void copyDataFromRunControl(RunControl *runControl);

    void setRunRecipe(const QtTaskTree::Group &group);

    void initiateStart();
    void initiateRestart();
    void initiateStop();
    void forceStop();

    bool promptToStop(bool *optionalPrompt = nullptr) const;
    bool promptToStopOnQuit() const;
    void setPromptToStop(const std::function<bool(bool *)> &promptToStop);

    QString displayName() const;
    void setDisplayName(const QString &displayName);

    QString toolTip() const;
    void setToolTip(const QString &toolTip);

    bool isRunning() const;
    bool isStopped() const;

    // Set by AppOutputPane: true while this run's output is the one the user
    // is actually looking at (its tab is current and the pane is visible).
    void setOutputVisible(bool visible);
    bool isOutputVisible() const;

    void setIcon(const Utils::Icon &icon);
    Utils::Icon icon() const;

    // Enables/disables the Application Output Re-run/Stop/Attach buttons
    // while this run control's output is shown.
    void setOutputPaneActionsEnabled(bool enabled);
    bool outputPaneActionsEnabled() const;

    Utils::ProcessHandle applicationProcessHandle() const;
    void setApplicationProcessHandle(const Utils::ProcessHandle &handle);
    IDeviceConstPtr device() const;

    // FIXME: Try to cut down to amount of functions.
    BuildConfiguration *buildConfiguration() const;
    Target *target() const; // FIXME: Eliminate callers and remove again.
    Project *project() const;
    Kit *kit() const;
    const Utils::MacroExpander *macroExpander() const;

    const Utils::BaseAspect::Data *aspectData(Utils::Id instanceId) const;
    const Utils::BaseAspect::Data *aspectData(Utils::BaseAspect::Data::ClassId classId) const;
    template <typename T> const typename T::Data *aspectData() const {
        return dynamic_cast<const typename T::Data *>(aspectData(&T::staticMetaObject));
    }

    QString buildKey() const;
    Utils::FilePath buildDirectory() const;
    Utils::Environment buildEnvironment() const;

    Utils::Store settingsData(Utils::Id id) const;

    Utils::FilePath targetFilePath() const;

    void setupFormatter(Utils::OutputFormatter *formatter) const;
    Utils::Id runMode() const;
    bool isPrintEnvironmentEnabled() const;

    // If set, run control does not use the application output pane and gets auto-deleted
    // on stop. Caller is responsible for the run control's lifetime and,
    // crucially, for stopping on shutdown: without an output pane tab it is unreachable
    // by the pane's shutdown stop. For DEBUG_RUN_MODE debugger engine shutdown stops it;
    // other run modes must arrange their own.
    void setSuppressApplicationOutput(bool suppress);
    bool suppressApplicationOutput() const;

    const Utils::ProcessRunData &runnable() const;

    const Utils::CommandLine &commandLine() const;
    void setCommandLine(const Utils::CommandLine &command);

    const Utils::FilePath &workingDirectory() const;
    void setWorkingDirectory(const Utils::FilePath &workingDirectory);

    const Utils::Environment &environment() const;
    void setEnvironment(const Utils::Environment &environment);

    const QVariantHash &extraData() const;
    void setExtraData(const QVariantHash &extraData);
    // std::nullopt if no process involved, crashed or never ran
    std::optional<int> lastExitCode() const;
    void setLastExitCode(int exitCode);

    static bool showPromptToStopDialog(const QString &title, const QString &text,
                                       const QString &stopButtonText = QString(),
                                       const QString &cancelButtonText = QString(),
                                       bool *prompt = nullptr);

    static void provideAskPassEntry(Utils::Environment &env);

    QtTaskTree::Group createRecipe(Utils::Id runMode);

    bool createMainRecipe();
    static bool canRun(
        Utils::Id runMode, Utils::Id deviceType, Utils::Id runConfigId, Utils::Id executionType);
    void postMessage(const QString &msg, Utils::OutputFormat format, bool appendNewLine = true);
    void clearOutput();
    // Kept per tab and shown while this tab is current.
    void setOutputFilterText(const QString &text);
    QString outputFilterText() const;
    void setFiltersOutputAtSource(bool enabled);
    bool filtersOutputAtSource() const;

    void requestDebugChannel();
    bool usesDebugChannel() const;
    QUrl debugChannel() const;
    // FIXME: Don't use. Convert existing users to portsgatherer.
    void setDebugChannel(const QUrl &channel);

    void requestQmlChannel();
    bool usesQmlChannel() const;
    QUrl qmlChannel() const;
    // FIXME: Don't use. Convert existing users to portsgatherer.
    void setQmlChannel(const QUrl &channel);

    void requestPerfChannel();
    bool usesPerfChannel() const;
    QUrl perfChannel() const;

    void requestWorkerChannel();
    QUrl workerChannel() const;

    void setAttachPid(Utils::ProcessHandle pid);
    Utils::ProcessHandle attachPid() const;

    void showOutputPane();
    // Removes and deletes this run control's pane tab; later output is dropped.
    void detachOutputPaneTab();
    // Whether the pane still lists a tab; a closing tab is unlisted before it stops.
    bool hasOutputPaneTab();

    Canceler canceler();
    void handleProcessCancellation(Utils::Process *process);

    // Standard input of the application, writable while it runs outside a terminal
    // and its write channel has not been closed.
    bool acceptsStandardInput() const;
    void writeStandardInput(const QString &data);
    void closeStandardInput();
    void setStandardInputHandler(const std::function<void(const QString &)> &write,
                                 const std::function<void()> &close = {});

#ifdef WITH_TESTS
    void setAspectDataForTest(Utils::AspectContainerData data);
    void setDeviceForTest(const IDeviceConstPtr &device);
    void setRunConfigIdForTest(Utils::Id id);
#endif

signals:
    void appendMessage(const QString &msg, Utils::OutputFormat format);
    void outputFilterChanged(const QString &text);
    void outputCleared();
    void aboutToStart();
    void started();
    void canceled();
    void stopped();
    void restarting();
    void applicationProcessHandleChanged(QPrivateSignal);
    void acceptsStandardInputChanged(QPrivateSignal);
    void outputPaneActionsEnabledChanged();
    void stdOutData(const QByteArray &data);
    void outputVisibilityChanged(bool visible);
    void toolTipChanged();

private:
    friend class Internal::AppOutputPane;

    void setDevice(const IDeviceConstPtr &device);
    void reportOutputFilterChanged(const QString &text);
    void reportOutputCleared();

    // Just a helper
    template <typename Result, typename Function, typename ...Args,
             typename DecayedFunction = std::decay_t<Function>>
    static constexpr bool isModifierInvocable()
    {
        // Note, that std::is_invocable_r_v doesn't check Result type properly.
        if constexpr (std::is_invocable_r_v<Result, DecayedFunction, Args...>)
            return std::is_same_v<Result, std::invoke_result_t<DecayedFunction, Args...>>;
        return false;
    }

    const std::unique_ptr<Internal::RunControlPrivate> d;
};

class PROJECTEXPLORER_EXPORT ProcessRunnerFactory : public RunWorkerFactory
{
public:
    explicit ProcessRunnerFactory(const QList<Utils::Id> &runConfig);
};

PROJECTEXPLORER_EXPORT
void addOutputParserFactory(const std::function<Utils::OutputLineParser *(Target *)> &);
PROJECTEXPLORER_EXPORT
void addOutputParserFactory(const std::function<Utils::OutputLineParser *(BuildConfiguration *)> &);

PROJECTEXPLORER_EXPORT QList<Utils::OutputLineParser *> createOutputParsers(BuildConfiguration *bc);

#ifdef WITH_TESTS
namespace Internal {
QObject *createRunWorkerConflictTest();
QObject *createRunControlOutputPaneTest();
QObject *createRunControlStandardInputTest();
QObject *createRunControlOutputEncodingTest();
QObject *createRunControlStderrLoggingTest();
} // Internal
#endif

} // namespace ProjectExplorer
