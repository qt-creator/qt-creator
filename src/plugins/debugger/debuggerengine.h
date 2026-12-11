// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "debugger_global.h"
#include "debuggerconstants.h"
#include "debuggerprotocol.h"
#include "breakhandler.h"
#include "dap/dapstartdata.h"
#include "debuggerengineinterface.h"
#include "threadshandler.h"

#include <coreplugin/icontext.h>

#include <projectexplorer/abi.h>
#include <projectexplorer/devicesupport/idevicefwd.h>

#include <texteditor/textmark.h>

#include <functional>
#include <memory>
#include <optional>

#include <utils/fileinprojectfinder.h>
#include <utils/filepath.h>
#include <utils/outputformat.h>
#include <utils/processhandle.h>
#include <utils/processinterface.h>
#include <utils/result.h>
#include <utils/temporaryfile.h>

QT_BEGIN_NAMESPACE
class QDebug;
class QPoint;
class QWidget;
QT_END_NAMESPACE

namespace Core {
class IOptionsPage;
class Perspective;
} // Core

namespace ProjectExplorer {
class Kit;
class RunControl;
} // ProjectExplorer

namespace Utils {
class MacroExpander;
class ProcessResultData;
class TemporaryFilePath;
} // Utils

namespace Debugger {

namespace Internal {
class DebuggerEngineInterface;
class DebuggerUnitTests;
} // namespace Internal

enum DebuggerState
{
    DebuggerNotReady,          // Debugger not started

    EngineSetupRequested,      // Engine starts
    EngineSetupFailed,

    EngineRunRequested,
    EngineRunFailed,

    InferiorUnrunnable,        // Used in the core dump adapter

    InferiorRunRequested,      // Debuggee requested to run
    InferiorRunOk,             // Debuggee running
    InferiorRunFailed,         // Debuggee not running

    InferiorStopRequested,     // Debuggee running, stop requested
    InferiorStopOk,            // Debuggee stopped
    InferiorStopFailed,        // Debuggee not stopped, will kill debugger

    InferiorShutdownRequested,
    InferiorShutdownFinished,

    EngineShutdownRequested,
    EngineShutdownFinished,

    DebuggerFinished
};

DEBUGGER_EXPORT QDebug operator<<(QDebug str, DebuggerState state);

DEBUGGER_EXPORT std::function<bool(const ProjectExplorer::Kit *)> &qmlCompiledToNativeCheck();

class DEBUGGER_EXPORT DebuggerRunParameters
{
public:
    static DebuggerRunParameters fromRunControl(ProjectExplorer::RunControl *runControl);

    static void setBreakOnMainNextTime(bool on = true);

    void setupPortsGatherer(ProjectExplorer::RunControl *runControl) const;

    Utils::Result<> fixupParameters(ProjectExplorer::RunControl *runControl);

    void setStartMode(DebuggerStartMode startMode);
    DebuggerStartMode startMode() const { return m_startMode; }
    bool isLocalAttachEngine() const { return m_startMode == AttachToLocalProcess; }

    void setCloseMode(DebuggerCloseMode closeMode) { m_closeMode = closeMode; }
    DebuggerCloseMode closeMode() const { return m_closeMode; }

    void setInferior(const Utils::ProcessRunData &runnable) { m_inferior = runnable; }
    void setInferiorExecutable(const Utils::FilePath &executable) {
        m_inferior.command.setExecutable(executable);
    }
    void setInferiorArguments(const QString &arguments) {
        m_inferior.command.setArguments(arguments);
    }
    void setInferiorUserArguments(const QString &arguments);
    void setInferiorEnvironment(const Utils::Environment &env) { m_inferior.environment = env; }
    Utils::ProcessRunData inferior() const { return m_inferior; }

    void setDisplayName(const QString &name) { m_displayName = name; }
    QString displayName() const { return m_displayName; }

    void setAttachPid(Utils::ProcessHandle pid) { m_attachPid = pid; }
    Utils::ProcessHandle attachPid() const { return m_attachPid; }

    void setSolibSearchPath(const Utils::FilePaths &list) { m_solibSearchPath = list; }
    void addSolibSearchDir(const QString &str);
    Utils::FilePaths solibSearchPath() const { return m_solibSearchPath; }

    void setQmlServer(const QUrl &qmlServer) { m_qmlServer = qmlServer; }
    QUrl qmlServer() const { return m_qmlServer; }

    bool isQmlDebugging() const { return m_isQmlDebugging; }
    void setQmlDebugging(bool on) { m_isQmlDebugging = on; }

    void setNativeMixedEnabled(bool on) { m_nativeMixedEnabled = on; }

    void setQmlCompiledToNative(bool on) { m_qmlCompiledToNative = on; }
    bool isQmlCompiledToNative() const { return m_qmlCompiledToNative; }

    void setRemoteChannel(const QString &channel) { m_remoteChannel = channel; }
    QString remoteChannel() const { return m_remoteChannel; }

    void setUseExtendedRemote(bool on) { m_useExtendedRemote = on; }
    bool useExtendedRemote() const { return m_useExtendedRemote; }

    void setSymbolFile(const Utils::FilePath &symbolFile) { m_symbolFile = symbolFile; }
    Utils::FilePath symbolFile() const { return m_symbolFile; }

    void insertSourcePath(const QString &key, const QString &value) {
        m_sourcePathMap.insert(key, value);
    }
    QMap<QString, QString> sourcePathMap() const { return m_sourcePathMap; }
    QMap<QString, QString> projectSourcePathMap() const { return m_projectSourcePathMap; }

    void setCommandsAfterConnect(const QString &commands) { m_commandsAfterConnect = commands; }
    QStringList commandsAfterConnect() const;

    void setCommandsForReset(const QString &commands) { m_commandsForReset = commands; }
    QStringList commandsForReset() const;

    void setUseContinueInsteadOfRun(bool on) { m_useContinueInsteadOfRun = on; }
    bool useContinueInsteadOfRun() const { return m_useContinueInsteadOfRun; }

    void setRestartByRerun(bool on) { m_restartByRerun = on; }
    bool restartByRerun() const { return m_restartByRerun; }

    void addExpectedSignal(const QString &signal) { m_expectedSignals.append(signal); }
    QStringList expectedSignals() const { return m_expectedSignals; }

    void setUseCtrlCStub(bool on) { m_useCtrlCStub = on; }
    bool useCtrlCStub() const { return m_useCtrlCStub; }

    void setUseTargetAsync(bool on) { m_useTargetAsync = on; }
    bool useTargetAsync() const { return m_useTargetAsync; }

    void setTargetSupportsNonStop(bool on) { m_targetSupportsNonStop = on; }
    bool targetSupportsNonStop() const { return m_targetSupportsNonStop; }

    void addSearchDirectory(const Utils::FilePath &dir) { m_additionalSearchDirectories.append(dir); }
    Utils::FilePaths additionalSearchDirectories() const { return m_additionalSearchDirectories; }

    void setLldbPlatform(const QString &platform) { m_lldbPlatform = platform; }
    QString lldbPlatform() const { return m_lldbPlatform; }

    void setDeviceSymbolsRoot(const QString &deviceSymbolsRoot) {
        m_deviceSymbolsRoot = deviceSymbolsRoot;
    }
    QString deviceSymbolsRoot() const { return m_deviceSymbolsRoot; }

    void setContinueAfterAttach(bool on) { m_continueAfterAttach = on; }
    bool continueAfterAttach() const { return m_continueAfterAttach; }

    void setSysRoot(const Utils::FilePath &sysRoot) { m_sysRoot = sysRoot; }
    Utils::FilePath sysRoot() const { return m_sysRoot; }

    void setDeviceUuid(const QString &uuid) { m_deviceUuid = uuid; }
    QString deviceUuid() const { return m_deviceUuid; }

    // Creates a view of the device the inferior runs on, such as the screen
    // of a simulator, which the debugger shows next to its own views.
    using DeviceViewFactory = std::function<QWidget *()>;
    void setDeviceViewFactory(const DeviceViewFactory &factory) { m_deviceViewFactory = factory; }
    DeviceViewFactory deviceViewFactory() const { return m_deviceViewFactory; }

    void setCoreFilePath(const Utils::FilePath &coreFile) { m_coreFile = coreFile; }
    Utils::FilePath coreFile() const { return m_coreFile; }

    void setSnapshot(bool isSnapshot) { m_isSnapshot = isSnapshot; }
    bool isSnapshot() const { return m_isSnapshot; }

    QString additionalStartupCommands() const { return m_additionalStartupCommands; }

    DebuggerEngineType cppEngineType() const { return m_cppEngineType; }
    // For callers that know better than the kit which engine they want, e.g. a
    // plugin driving an adapter of its own.
    void setCppEngineType(DebuggerEngineType engineType)
    {
        clearEngineInterface();
        m_cppEngineType = engineType;
    }

    // Set together with DapAdapterEngineType: the adapter to speak to, which
    // the engine type alone cannot name.
    void setDapAdapter(const Internal::DapStartData &adapter) { m_dapAdapter = adapter; }
    std::optional<Internal::DapStartData> dapAdapter() const { return m_dapAdapter; }

    using EngineInterfaceFactory = std::function<
        std::unique_ptr<Internal::DebuggerEngineInterface>(const DebuggerRunParameters &)>;
    void setEngineInterface(const QString &name, const EngineInterfaceFactory &create);
    void clearEngineInterface();
    QString engineInterfaceName() const { return m_engineInterfaceName; }
    EngineInterfaceFactory engineInterfaceFactory() const { return m_engineInterfaceFactory; }

    QString version() const { return m_version; }

    bool isPythonDebugging() const { return m_isPythonDebugging; }
    bool isJavaDebugging() const { return m_isJavaDebugging; }
    // Where the debug agent of a Java virtual machine that is running already
    // listens, as "host:port", when the native debugger has a channel of its own.
    void setJavaDebugChannel(const QString &channel) { m_javaDebugChannel = channel; }
    QString javaDebugChannel() const { return m_javaDebugChannel; }

    void setBreakOnMain(bool on) { m_breakOnMain = on; }
    bool breakOnMain() const { return m_breakOnMain; }

    bool multiProcess() const { return m_multiProcess; }

    void setUseTerminal(bool on) { m_useTerminal = on; }
    bool useTerminal() const { return m_useTerminal; }
    bool pdbOwnsTerminal() const
    {
        return m_useTerminal && m_isPythonDebugging && !isCppDebugging()
               && m_interpreter.isLocal();
    }

    QString runAsUser() const { return m_runAsUser; }

    void modifyDebuggerEnvironment(const Utils::EnvironmentItems &items) {
        m_debugger.environment.modify(items);
    }
    void setDebugger(const Utils::ProcessRunData &runnable) { m_debugger = runnable; }
    Utils::ProcessRunData debugger() const { return m_debugger; }
    void overrideKitDebugger(const Utils::FilePath &command, DebuggerEngineType engineType);

    // Directory of the qtcreatorcdbext.dll arch subdirs on a remote Windows device. Empty for
    // local CDB, where the extension shipped next to Qt Creator is used instead.
    void setCdbExtensionPath(const Utils::FilePath &path) { m_cdbExtensionPath = path; }
    Utils::FilePath cdbExtensionPath() const { return m_cdbExtensionPath; }

    void setOverrideStartScript(const Utils::FilePath &script) { m_overrideStartScript = script; }
    Utils::FilePath overrideStartScript() const { return m_overrideStartScript; }

    void setStartMessage(const QString &msg) { m_startMessage = msg; }
    // FIXME: Add a startMessage() getter and use it.

    void setDebugInfoLocation(const Utils::FilePath &location) { m_debugInfoLocation = location; }
    Utils::FilePath debugInfoLocation() const { return m_debugInfoLocation; }

    QStringList debugSourceLocation() const { return m_debugSourceLocation; }

    Utils::FilePath qtSourceLocation() const { return m_qtSourceLocation; }
    QStringList qtBuildSourceRoots() const { return m_qtBuildSourceRoots; }

    void setToolChainAbi(const ProjectExplorer::Abi &abi) { m_toolChainAbi = abi; }
    ProjectExplorer::Abi toolChainAbi() const { return m_toolChainAbi; }

    Utils::FilePath buildDirectory() const { return m_buildDirectory; }
    Utils::FilePath projectSourceDirectory() const { return m_projectSourceDirectory; }
    Utils::FilePaths projectSourceFiles() const { return m_projectSourceFiles; }

    void setApplicationPid(qint64 pid) { m_applicationPid = pid; }
    qint64 applicationPid() const { return m_applicationPid; }

    void setApplicationMainThreadId(qint64 threadId) { m_applicationMainThreadId = threadId; }
    qint64 applicationMainThreadId() const { return m_applicationMainThreadId; }

    void setInterpreter(const Utils::FilePath &path) { m_interpreter = path; }
    Utils::FilePath interpreter() const { return m_interpreter; }

    void setMainScript(const Utils::FilePath &path) { m_mainScript = path; }
    Utils::FilePath mainScript() const { return m_mainScript; }
    // The arguments the run configuration gives the main script: the inferior's, without -u and the script
    QStringList mainScriptArguments() const;

    void setCrashParameter(const QString &event) { m_crashParameter = event; }
    QString crashParameter() const { return m_crashParameter; }

    bool isCppDebugging() const;
    bool isNativeMixedDebugging() const;
    bool needsQmlChannel() const;
    bool isElfTarget() const;

    const Utils::MacroExpander *macroExpander() const { return m_macroExpander; }

    void setExitCode(int code) { m_exitCode = code; }
    std::optional<int> exitCode() const { return m_exitCode; }

    void setTestCase(int testCase) { m_testCase = testCase; }
    int testCase() const { return m_testCase; }

    int qtVersion() const { return m_qtVersion; }
    QString configuredQtNamespace() const { return m_qtNamespace; }

    void setPeripheralDescriptionFile(const Utils::FilePath &path) { m_peripheralDescriptionFile = path; }
    Utils::FilePath peripheralDescriptionFile() const { return m_peripheralDescriptionFile; }

    void setUVisionProjectFilePath(const Utils::FilePath &path) { m_uVisionProjectFilePath = path; }
    Utils::FilePath uVisionProjectFilePath() const { return m_uVisionProjectFilePath; }

    void setUVisionOptionsFilePath(const Utils::FilePath &path) { m_uVisionOptionsFilePath = path; }
    Utils::FilePath uVisionOptionsFilePath() const { return m_uVisionOptionsFilePath; }

    void setUVisionSimulator(bool on) { m_uVisionSimulator = on; }
    bool uVisionSimulator() const { return m_uVisionSimulator; }

    void setServerAttachPid(const Utils::ProcessHandle &handle) { m_serverAttachPid = handle; }
    Utils::ProcessHandle serverAttachPid() const { return m_serverAttachPid; }

    void setServerUseMulti(bool on) { m_serverUseMulti = on; }
    bool serverUseMulti() const { return m_serverUseMulti; }

    void setServerEssential(bool on) { m_serverEssential = on; }
    bool serverEssential() const { return m_serverEssential; }

    void setSkipDebugServer(bool on) { m_skipDebugServer = on; }
    bool skipDebugServer() const { return m_skipDebugServer; }

    void setAddQmlServerInferiorCmdArgIfNeeded(bool on) { m_addQmlServerInferiorCmdArgIfNeeded = on; }
    bool isAddQmlServerInferiorCmdArgIfNeeded() const { return m_addQmlServerInferiorCmdArgIfNeeded; }

    Utils::FilePaths findQmlFile(const QUrl &url, bool *success = nullptr) const;
    void populateQmlFileFinder(const ProjectExplorer::RunControl *runControl);

    Utils::FilePath mapToProjectPath(const QString &debuggerOutput) const;
    Utils::FilePath findOnDebuggerDevice(const QString &debuggerOutput) const;

private:
    friend class Internal::DebuggerUnitTests;

    Utils::FilePath mapToDebuggerDevice(const QString &debuggerOutput) const;

    // Looking a file up costs a stat, on the debugger's device even a round
    // trip, and the stack view and the breakpoint handler ask for the same
    // names again at every stop. Nothing invalidates these: they live and die
    // with the run parameters, and a stale miss only answers what the mapping
    // alone would have.
    mutable QHash<QString, Utils::FilePath> m_mappedPaths;
    mutable QHash<QString, Utils::FilePath> m_debuggerDeviceSources;

    Utils::ProcessHandle m_attachPid;
    Utils::ProcessHandle m_serverAttachPid;
    QUrl m_qmlServer; // Used by Qml debugging.
    QMap<QString, QString> m_sourcePathMap; // Used by Mer plugin (3rd party)
    QMap<QString, QString> m_projectSourcePathMap;
    qint64 m_applicationPid = 0; // Terminal
    qint64 m_applicationMainThreadId = 0; // Terminal
    const Utils::MacroExpander *m_macroExpander = nullptr;

    QString m_displayName; // Used in the Snapshots view.
    QString m_remoteChannel; // Used by general remote debugging.
    QString m_commandsForReset; // Used by baremetal plugin. Commands used for resetting the inferior
    QString m_commandsAfterConnect; // Additional commands to post after connection to debug target
    QString m_lldbPlatform;
    QString m_deviceSymbolsRoot;
    QString m_deviceUuid; // iOS 17+
    DeviceViewFactory m_deviceViewFactory;
    QString m_additionalStartupCommands; // Macro-expanded and passed to debugger startup
    QString m_version;
    QString m_runAsUser;
    QString m_startMessage; // First status message shown.
    QString m_crashParameter; // Used by AttachCrashedExternal.
    QString m_qtNamespace;

    QStringList m_expectedSignals; // Used by Valgrind
    QStringList m_debugSourceLocation; // Gdb "directory"
    QStringList m_validationErrors;

    Utils::FilePath m_symbolFile;
    Utils::FilePath m_sysRoot;
    Utils::FilePath m_coreFile;
    Utils::FilePath m_overrideStartScript; // Used in attach to core and remote debugging
    Utils::FilePath m_debugInfoLocation; // Gdb "set-debug-file-directory".
    Utils::FilePath m_qtSourceLocation;
    QStringList m_qtBuildSourceRoots;
    Utils::FilePath m_projectSourceDirectory;
    Utils::FilePath m_buildDirectory;
    Utils::FilePath m_interpreter; // Used by Script debugging
    Utils::FilePath m_mainScript; // Used by Script debugging
    Utils::FilePath m_peripheralDescriptionFile; // Common debugger constant.
    Utils::FilePath m_uVisionProjectFilePath; // UVSC-specific debugger constant.
    Utils::FilePath m_uVisionOptionsFilePath; // UVSC-specific debugger constant.
    Utils::FilePath m_cdbExtensionPath; // Directory holding the CDB extension on a remote device.

    Utils::FilePaths m_solibSearchPath;
    Utils::FilePaths m_additionalSearchDirectories;
    Utils::FilePaths m_projectSourceFiles;

    ProjectExplorer::Abi m_toolChainAbi;
    Utils::ProcessRunData m_inferior;
    QString m_qmlDebugArgument;
    Utils::ProcessRunData m_debugger;
    Utils::FileInProjectFinder m_qmlFileFinder;
    DebuggerStartMode m_startMode = NoStartMode;
    DebuggerCloseMode m_closeMode = KillAtClose;
    DebuggerEngineType m_cppEngineType = NoEngineType;
    bool m_cppDebuggingRequested = true;
    std::optional<Internal::DapStartData> m_dapAdapter;
    QString m_engineInterfaceName;
    EngineInterfaceFactory m_engineInterfaceFactory;
    int m_testCase = 0; // For Debugger testing.
    int m_qtVersion = 0;
    std::optional<int> m_exitCode = {};

    bool m_isQmlDebugging = false;
    bool m_useExtendedRemote = false; // Whether to use GDB's target extended-remote or not.
    bool m_useContinueInsteadOfRun = false; // If connected to a hw debugger run is not possible but continue is used
    bool m_restartByRerun = false; // Reset restarts the whole run instead of the inferior
    bool m_useCtrlCStub = false; // For QNX debugging.
    bool m_useTargetAsync = false;
    bool m_targetSupportsNonStop = true;
    bool m_continueAfterAttach = false;
    bool m_isSnapshot = false; // Set if created internally.
    QString m_javaDebugChannel;
    bool m_isPythonDebugging = false;
    bool m_isJavaDebugging = false;
    // Whether nobody named the languages to debug, so that the run may tell.
    bool m_languagesAutomatic = true;
    bool m_breakOnMain = false;
    bool m_multiProcess = false; // Whether to set detach-on-fork off.
    bool m_useTerminal = false;
    bool m_nativeMixedEnabled = false;
    bool m_qmlCompiledToNative = false;
    bool m_uVisionSimulator = false;
    bool m_serverUseMulti = true;
    bool m_serverEssential = true;
    bool m_skipDebugServer = false;
    bool m_addQmlServerInferiorCmdArgIfNeeded = false;
};

namespace Internal {

QString namespaceFromQObjectRtti(const QByteArray &sym);

class DebuggerEnginePrivate;
class DebuggerPluginPrivate;
class DisassemblerAgent;
class MemoryAgent;
class RunToTarget;
class WatchItem;
class BreakHandler;
class BreakpointParameters;
class LocationMark;
class LogWindow;
class ModulesHandler;
class RegisterHandler;
class PeripheralRegisterHandler;
class Section;
class SourceFilesHandler;
class StackFrame;
class StackHandler;
class Symbol;
class WatchHandler;
class WatchTreeView;
class DebuggerToolTipContext;
class DebuggerToolTipManager;
class MemoryViewSetupData;

class UpdateParameters
{
public:
    UpdateParameters(const QString &partialVariable = QString()) :
        partialVariable(partialVariable) {}

    QStringList partialVariables() const
    {
        QStringList result;
        if (!partialVariable.isEmpty())
            result.append(partialVariable);
        return result;
    }

    QString partialVariable;
    bool qmlFocusOnFrame = true; // QTCREATORBUG-29874
};

class Location
{
public:
    Location() = default;
    Location(quint64 address) { m_address = address; }
    Location(const Utils::FilePath &file) { m_fileName = file; }
    Location(const Utils::FilePath &file, int line, bool marker = true)
        { m_textPosition = {line, -1}; m_fileName = file; m_needsMarker = marker; }
    Location(const Utils::FilePath &file, const Utils::Text::Position &pos, bool marker = true)
        { m_textPosition = pos; m_fileName = file; m_needsMarker = marker; }
    Location(const StackFrame &frame, bool marker = true);
    Utils::FilePath fileName() const { return m_fileName; }
    QString functionName() const { return m_functionName; }
    QString from() const { return m_from; }
    Utils::Text::Position textPosition() const { return m_textPosition; }
    void setNeedsRaise(bool on) { m_needsRaise = on; }
    void setNeedsMarker(bool on) { m_needsMarker = on; }
    void setFileName(const Utils::FilePath &fileName) { m_fileName = fileName; }
    void setUseAssembler(bool on) { m_hasDebugInfo = !on; }
    bool needsRaise() const { return m_needsRaise; }
    bool needsMarker() const { return m_needsMarker; }
    bool hasDebugInfo() const { return m_hasDebugInfo; }
    // Only machine code can be, and only where there is some: a frame of the
    // QML interpreter or a Java method runs none of its own, and a location
    // carrying neither an address nor a function names none.
    bool canBeDisassembled() const
        { return m_isMachineCode && (m_address != 0 || !m_functionName.isEmpty()); }
    quint64 address() const { return m_address; }

private:
    bool m_needsMarker = false;
    bool m_needsRaise = true;
    bool m_hasDebugInfo = true;
    bool m_isMachineCode = true;
    Utils::Text::Position m_textPosition;
    Utils::FilePath m_fileName;
    QString m_functionName;
    QString m_from;
    quint64 m_address = 0;
};

enum class DebuggerConsoleOutputKind { Normal, Error };
using DebuggerConsoleOutputHandler
    = std::function<void(const QString &, DebuggerConsoleOutputKind)>;

class DEBUGGER_EXPORT DebuggerConsoleCommandAdapter
{
public:
    virtual ~DebuggerConsoleCommandAdapter();

    virtual QString commandModeName() const = 0;
    // Implementations must return promptly; output may be delivered asynchronously.
    virtual void executeCommand(const QString &command,
                                const DebuggerConsoleOutputHandler &outputHandler) = 0;
};

class DEBUGGER_EXPORT DebuggerEngine : public QObject
{
    Q_OBJECT

public:
    DebuggerEngine();
    ~DebuggerEngine() override;

    void destroyPerspective();

    void setDevice(const ProjectExplorer::IDeviceConstPtr &device);
    void setRunParameters(const DebuggerRunParameters &runParameters);

    void setRunId(const QString &id);
    QString runId() const;

    const DebuggerRunParameters &runParameters() const;
    void addCompanionEngine(DebuggerEngine *engine);
    void setSecondaryEngine();

    // The language this engine debugs, which is what tells the engines of a
    // combined session apart. Native code unless the engine says otherwise.
    void setEngineLanguage(DebuggerLanguage language);
    DebuggerLanguage engineLanguage() const;

    // Handing a step over to the engine of the other language of a combined
    // session. See languagehandoff.h for what drives these.
    virtual void setHandoffPossible(bool possible);
    virtual void resumeAfterHandoff(HandoffOutcome outcome);
    // A step out of a frame that belongs to the other language is that
    // engine's to take. The handover answers whether it took it.
    using StepOutHandover = std::function<bool()>;
    void setStepOutHandover(const StepOutHandover &handover);

    void start();

    static bool isUsingGenericDebugger();

    enum {
        // Remove need to qualify each use.
        NeedsTemporaryStop = DebuggerCommand::NeedsTemporaryStop,
        NeedsFullStop = DebuggerCommand::NeedsFullStop,
        Discardable = DebuggerCommand::Discardable,
        ConsoleCommand = DebuggerCommand::ConsoleCommand,
        NeedsFlush = DebuggerCommand::NeedsFlush,
        ExitRequest = DebuggerCommand::ExitRequest,
        RunRequest = DebuggerCommand::RunRequest,
        LosesChild = DebuggerCommand::LosesChild,
        InUpdateLocals = DebuggerCommand::InUpdateLocals,
        NativeCommand = DebuggerCommand::NativeCommand,
        Silent = DebuggerCommand::Silent
    };

    bool canHandleToolTip(bool isCppEditor) const;
    virtual void expandItem(const QString &iname); // Called when item in tree gets expanded.
    virtual void reexpandItems(
        const QSet<QString> &inames); // Called when items in tree need to be reexpanded.
    virtual void updateItem(const QString &iname); // Called for fresh watch items.
    void updateWatchData(const QString &iname); // FIXME: Merge with above.
    virtual void selectWatchData(const QString &iname);

    virtual void watchPoint(const QPoint &pnt);
    void openMemoryView(const MemoryViewSetupData &data);
    void fetchMemory(MemoryAgent *agent, quint64 addr, quint64 length);
    using MemoryReadCallback = std::function<void(const MemoryReadResult &)>;
    virtual bool canReadMemory() const;
    virtual void readMemory(quint64 addr, quint64 length, const MemoryReadCallback &callback);
    virtual void changeMemory(MemoryAgent *, quint64 addr, const QByteArray &data);
    void updateMemoryViews();
    void openDisassemblerView(const Internal::Location &location);
    virtual void fetchDisassembler(Internal::DisassemblerAgent *);
    virtual void activateFrame(int index);

    virtual void reloadModules();
    bool isExamineModulesEnabled() const;
    virtual void loadSymbols(const Utils::FilePath &moduleName);
    virtual void loadSymbolsForStack();
    virtual void loadAllSymbols();
    virtual void requestModuleSymbols(const Utils::FilePath &moduleName);
    virtual void requestModuleSections(const Utils::FilePath &moduleName);

    virtual void reloadRegisters();
    void reloadRegistersEvenIfHidden();
    virtual void reloadPeripheralRegisters();
    virtual void reloadSourceFiles();
    virtual void reloadFullStack();
    virtual void loadAdditionalQmlStack();

    virtual void setRegisterValue(const QString &name, const QString &value);
    virtual std::optional<bool> registersFollowSelectedFrame() const { return {}; }
    virtual void setPeripheralRegisterValue(quint64 address, quint64 value);
    virtual bool hasCapability(unsigned cap) const = 0;
    virtual void debugLastCommand() {}

    QString detectedQtNamespace() const;

    virtual void createSnapshot();
    virtual void updateAll();
    virtual void updateLocals();

    Core::Context debuggerContext() const;
    QString displayName() const;
    QString logContents() const;

    virtual bool acceptsBreakpoint(const BreakpointParameters &bp) const = 0;
    bool canTakeBreakpoint(const BreakpointParameters &bp) const;
    virtual void insertBreakpoint(const Breakpoint &bp) = 0;
    virtual void removeBreakpoint(const Breakpoint &bp) = 0;
    virtual void updateBreakpoint(const Breakpoint &bp) = 0;
    virtual void enableSubBreakpoint(const SubBreakpoint &sbp, bool enabled);

    virtual void executeDebuggerCommand(const QString &command);
    virtual DebuggerConsoleCommandAdapter *consoleCommandAdapter() { return nullptr; }

    virtual void assignValueInDebugger(WatchItem *item,
        const QString &expr, const QVariant &value);
    virtual void selectThread(const Internal::Thread &thread) = 0;

    virtual void executeRecordReverse(bool) {}

    RegisterHandler *registerHandler() const;
    StackHandler *stackHandler() const;
    ThreadsHandler *threadsHandler() const;
    WatchHandler *watchHandler() const;
    BreakHandler *breakHandler() const;
    ModulesHandler *modulesHandler() const;
    LogWindow *logWindow() const;
    DisassemblerAgent *disassemblerAgent() const;

    bool debuggerActionsEnabled() const;
    virtual bool companionPreventsActions() const;

    bool operatesByInstruction() const;
    void operateByInstructionTriggered(bool on);

    DebuggerState state() const;
    bool isDying() const;

    static QString stateName(int s);

    void notifyExitCode(int code);
    void notifyInferiorPid(const Utils::ProcessHandle &pid);
    qint64 inferiorPid() const;

    bool isReverseDebugging() const;
    void setTargetHasReverseHistory(bool hasHistory);
    void handleBeginOfRecordingReached();
    void handleRecordingFailed();
    void handleRecordReverse(bool);
    void handleReverseDirection(bool);

    // Convenience
    void showMessage(const QString &msg, int channel = LogDebug, int timeout = -1) const;
    void showStatusMessage(const QString &msg, int timeout = -1) const;
    void showMissingSourceMessage(const QString &msg) const;

    virtual void resetLocation();
    virtual void gotoLocation(const Internal::Location &location);
    void gotoCurrentLocation();
    virtual void quitDebugger(); // called when pressing the stop button
    void abortDebugger();
    void updateUi(bool isCurrentEngine);

    bool isPrimaryEngine() const;

    virtual bool canDisplayTooltip() const;

    QString expand(const QString &string) const;
    QString nativeStartupCommands() const;
    Core::Perspective *perspective() const;
    void updateMarkers();

    void updateToolTips();
    DebuggerToolTipManager *toolTipManager();

signals:
    void engineStarted();
    void engineFinished();
    void consoleOutputRequested(const QString &message);
    void locationNavigationStarted();
    void locationNavigationFinished();
    void requestRunControlStop();
    void requestRunControlRestart();
    void attachToCoreRequested(const Utils::FilePath &coreFile);
    void postMessageRequested(const QString &msg, Utils::OutputFormat format, bool appendNewLine) const;
    void interruptTerminalRequested();
    void kickoffTerminalProcessRequested();
    void nativeMethodEntered(const NativeMethodEntry &entry);

protected:
    void setRunParametersValidationEnabled(bool enabled);
    void setToolTipHandling(ToolTipHandling handling);
    void setExamineModulesEnabled(bool on);
    PeripheralRegisterHandler *peripheralRegisterHandler() const;
    SourceFilesHandler *sourceFilesHandler() const;

    DebuggerCommand watchPointCommand(const QPoint &pnt);

    void progressPing();

    void notifyEngineSetupOk();
    void notifyEngineSetupFailed();
    void notifyEngineRunFailed();

    void notifyEngineRunAndInferiorRunOk();
    void notifyEngineRunAndInferiorStopOk();
    void notifyEngineRunOkAndInferiorUnrunnable(); // Called by CoreAdapter.

    // Use notifyInferiorRunRequested() plus notifyInferiorRunOk() instead.
    // void notifyInferiorSpontaneousRun();

    void notifyInferiorRunRequested();
    void notifyInferiorRunOk();
    void notifyInferiorRunFailed();

    void notifyInferiorIll();
    void notifyInferiorExited();

    void notifyInferiorStopOk();
    void notifyInferiorSpontaneousStop();
    void notifyInferiorStopFailed();

public:
    void updateState();
    QString formatStartParameters() const;
    WatchTreeView *inspectorView();
    void updateLocalsWindow(bool showReturn);
    void raiseWatchersWindow();
    QString debuggerName() const;
    QString debuggerType() const;

    bool isRegistersWindowVisible() const;
    bool isPeripheralRegistersWindowVisible() const;
    bool isModulesWindowVisible() const;

    void openMemoryEditor();

    static void showModuleSymbols(const Utils::FilePath &moduleName, const QList<Symbol> &symbols);
    static void showModuleSections(const Utils::FilePath &moduleName, const QList<Section> &sections);

    void handleExecDetach();
    void handleExecContinue();
    void handleExecInterrupt();
    void handleUserStop();
    void handleAbort();
    void handleReset();
    void handleExecStepIn();
    void handleExecStepOver();
    void handleExecStepOut();
    void handleExecReturn();
    void handleExecJumpToLine();
    void handleExecRunToLine();
    void runToLine(const Internal::ContextData &location);
    void handleExecRunToSelectedFunction();
    void handleAddToWatchWindow();
    void handleFrameDown();
    void handleFrameUp();

    // Breakpoint state transitions
    void notifyBreakpointInsertProceeding(const Breakpoint &bp);
    void notifyBreakpointInsertOk(const Breakpoint &bp);
    void notifyBreakpointInsertFailed(const Breakpoint &bp);
    void notifyBreakpointChangeOk(const Breakpoint &bp);
    void notifyBreakpointChangeProceeding(const Breakpoint &bp);
    void notifyBreakpointChangeFailed(const Breakpoint &bp);
    void notifyBreakpointPending(const Breakpoint &bp);
    void notifyBreakpointRemoveProceeding(const Breakpoint &bp);
    void notifyBreakpointRemoveOk(const Breakpoint &bp);
    void notifyBreakpointRemoveFailed(const Breakpoint &bp);
    void notifyBreakpointNeedsReinsertion(const Breakpoint &bp);

protected:
    void setDebuggerName(const QString &name);
    void setDebuggerType(const QString &type);
    void notifyDebuggerProcessFinished(const Utils::ProcessResultData &resultData);

    virtual void setState(DebuggerState state, bool forced = false);

    void notifyInferiorShutdownFinished();

    void notifyEngineSpontaneousShutdown();
    void notifyEngineShutdownFinished();

    void notifyEngineIll();

    virtual void setupEngine() = 0;
    virtual void shutdownInferior() = 0;
    virtual void shutdownEngine() = 0;
    virtual void resetInferior() {}

    virtual void detachDebugger() {}
    virtual void executeStepOver(bool /*byInstruction*/ = false) {}
    virtual void executeStepIn(bool /*byInstruction*/ = false) {}
    virtual void executeStepOut() {}
    virtual void executeReturn() {}

    virtual void continueInferior() {}
    virtual void interruptInferior() {}

    virtual void executeRunToLine(const Internal::ContextData &) {}
    virtual void executeRunToFunction(const QString &) {}
    virtual void executeRunToCallTarget(const Internal::RunToTarget &target);
    virtual void executeJumpToLine(const Internal::ContextData &) {}

    virtual void doUpdateLocals(const UpdateParameters &params);

    void requestInterruptInferior();
    void frameUp();
    void frameDown();

    bool usesTerminal() const;
    qint64 applicationPid() const;
    qint64 applicationMainThreadId() const;

    static QString msgStopped(const QString &reason = QString());
    static QString msgStoppedBySignal(const QString &meaning, const QString &name);
    static QString msgStoppedByException(const QString &description,
        const QString &threadId);
    static QString msgInterrupted();
    bool showStoppedBySignalMessageBox(const QString meaning, QString name);
    void showStoppedByExceptionMessageBox(const QString &description);

    void updateLocalsView(const GdbMi &all);
    void checkState(DebuggerState state, const char *file, int line);
    bool isNativeMixedEnabled() const;
    bool isNativeMixedActive() const;
    bool isNativeMixedActiveFrame() const;
    void startDying() const;

    ProjectExplorer::IDeviceConstPtr device() const;
    QList<DebuggerEngine *> companionEngines() const;

    using SetupDumper = std::function<void(const Utils::FilePath &)>;
    using RunPythonCommand = std::function<void(DebuggerCommand)>;
    using ImportResponse = std::function<void(const DebuggerResponse &)>;

    Utils::Result<> initDebugHelper(
        const QString &bridgeBaseName,
        const SetupDumper &setupDumper,
        const RunPythonCommand &runPythonCommand,
        const ImportResponse &callback = {});

private:
    void validateRunParameters(DebuggerRunParameters &rp);
    virtual void abortDebuggerProcess() {} // second attempt
    virtual void reloadDebuggingHelpers();

    Utils::Result<Utils::FilePath> copyDebuggerHelpers();
    Utils::Result<> pipeInDebuggerHelpers(
        const QString &bridgeModuleName,
        const RunPythonCommand &runPythonCommand,
        const ImportResponse &callback);

    friend class DebuggerPluginPrivate;
    friend class DebuggerEnginePrivate;
    friend class LocationMark;
    friend class PeripheralRegisterHandler;
    DebuggerEnginePrivate *d;
};

class LocationMark : public TextEditor::TextMark
{
public:
    LocationMark(DebuggerEngine *engine, const Utils::FilePath &file, int line);
    void removedFromEditor() override { updateLineNumber(0); }

    void updateIcon();

private:
    bool isDraggable() const override;
    void dragToLine(int line) override;

    QPointer<DebuggerEngine> m_engine;
};

// apply editor font size to \a widget
void adaptDebuggerFontSize(QWidget *widget);

Utils::Result<std::unique_ptr<Utils::TemporaryFilePath>> copyDumperScripts(
    const Utils::FilePath &debugger);

class DumperScriptsLocation
{
public:
    Utils::FilePath dir;
    bool pipe = false;
    // Why the scripts could not be copied to the debugger's device.
    QString copyError;
    // A copy of the scripts on the debugger's device, alive while the session is.
    std::shared_ptr<Utils::TemporaryFilePath> copy;
};

DumperScriptsLocation dumperScriptsLocation(const Utils::FilePath &debugger);

} // namespace Internal
} // namespace Debugger

Q_DECLARE_METATYPE(Debugger::Internal::UpdateParameters)
Q_DECLARE_METATYPE(Debugger::Internal::ContextData)
