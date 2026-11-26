// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "debugger_global.h"
#include "breakpoint.h"
#include "debuggerconstants.h"
#include "debuggerprotocol.h"
#include "disassemblerlines.h"

#include <utils/filepath.h>
#include <utils/processhandle.h>
#include <utils/processinterface.h>
#include <utils/storekey.h>

#include <chrono>
#include <functional>
#include <optional>
#include <variant>

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QSet>
#include <QString>
#include <QUrl>

namespace Utils { class ProcessResultData; }

class tst_backends;
class DebuggerBackend;

namespace Debugger::Internal {

Q_NAMESPACE_EXPORT(DEBUGGER_EXPORT)

enum class ExecutionCommand {
    Continue, Interrupt, StepOver, StepIn, StepOut, Return,
    RunToLine, RunToFunction, JumpToLine,
    Detach, ResetInferior, Abort, RecordReverse, RepeatLastCommand,
};

class DEBUGGER_EXPORT ExecutionRequest
{
public:
    ExecutionCommand command = ExecutionCommand::Continue;
    bool flag = false;
    ContextData context = {};
    QString functionName = {};
    bool currentFrameIsQml = false;
    bool reverse = false;
    bool exactName = false; // RunToFunction: do not match same-named functions in other scopes
};

enum class RefreshKind {
    Modules, ModuleSymbols, ModuleSections,
    Registers, PeripheralRegisters,
    SourceFiles, FullStack, StackSymbols, AllSymbols, QmlStack,
    DebuggingHelpers, Threads,
    Locals,
    FullBacktrace,
    InspectorTree,
    ModuleSymbolState,
    ConsoleItem,
};

// What the dumpers need to know about the user's display preferences. All of it
// can change while a session runs, so it travels with the request.
class DEBUGGER_EXPORT DumperOptions
{
public:
    bool useDebuggingHelpers = true;
    bool useDynamicType = true;
    bool showQObjectNames = true;
    bool logTimeStamps = false;
    bool sortStructMembers = false;
    bool showVariablesFromAllScopes = false;
    int maximalStringLength = 10000;
    int displayStringLimit = 100;
};

class DEBUGGER_EXPORT RefreshRequest
{
public:
    quint64 requestId = 0;
    RefreshKind kind = RefreshKind::Modules;
    Utils::FilePath path = {};
    QString partialVariable = {};
    QStringList uninitializedVariables = {};
    QString context = {};
    QList<quint64> addresses = {};
    // Of the peripheral registers at the addresses, in bits, or 0 if unknown.
    QList<int> sizes = {};
    QJsonArray watchers = {};
    QSet<QString> expandedINames = {};
    // What WatchHandler::appendFormatRequests() produces. expandedItems is
    // expandedINames plus each item's array count, which the dumpers index by
    // name, so a plain list of names makes them fail on the first container.
    QJsonObject expandedItems = {};
    QJsonObject typeFormats = {};
    QJsonObject individualFormats = {};
    QJsonObject formatTypes = {};
    DumperOptions dumperOptions = {};

    // The dumpers index the expanded items by name to find each one's array count,
    // so a caller that only knows the names gets the default count for all of them.
    QJsonObject expandedForDumpers() const
    {
        if (!expandedItems.isEmpty() || expandedINames.isEmpty())
            return expandedItems;
        QJsonObject result;
        for (const QString &iname : expandedINames)
            result.insert(iname, defaultArrayCount);
        return result;
    }

    static constexpr int defaultArrayCount = 100;
    bool allowInferiorCalls = true;
    bool autoDerefPointers = true;
    // How many frames a stack refresh may report. -1 asks for all of them, which
    // is what the user's "Reload Full Stack" means.
    int stackDepthLimit = -1;
    // The console entry a ConsoleItem refresh expands, by the "handle" the
    // backend put on it.
    qint64 handle = -1;
};

enum class HandoffOutcome { NotArmed, Armed };

enum class BreakpointOp { Insert, Remove, Update, EnableSub };

enum class LibraryEvent { Loaded, Unloaded };

// Selected is somebody else choosing a thread behind our back, a console
// command of the debugger's own for instance.
// GroupCreated and GroupExited are about the process a thread belongs to,
// which a backend may or may not report separately from the threads.
enum class ThreadEvent { Created, Exited, Running, Stopped, Selected, GroupCreated,
                         GroupExited };

// Why a backend stopped answering, as far as it can tell. Fetching debug info
// can take minutes on a slow server, and blaming the debugger misleads the user.
enum class NotRespondingCause { Unknown, FetchingDebugInfo };

class DEBUGGER_EXPORT BreakpointChangeRequest
{
public:
    BreakpointOp op = BreakpointOp::Insert;
    quint64 requestId = 0;
    BreakpointParameters params;
    QString responseId;
    QString subResponseId;
    bool enabled = true;
    int modelId = 0;
};

class DEBUGGER_EXPORT ExceptionReport
{
public:
    QString description;
    QString withoutLocation;
    Utils::FilePath file;
    int line = 0;
    bool fatal = false;
    bool isCppException = false;
};

// The native method a step in a managed language is about to enter, and the
// frames that stand behind it. The virtual machine cannot stop inside a method
// it did not compile, so a combined session hands the step over to the
// debugger of the native code there. The backend holds the program at the
// entry until it is told whether the handover came about.
class DEBUGGER_EXPORT NativeMethodEntry
{
public:
    // "com.example.Main", "greetingFromCpp", "(I)Ljava/lang/String;".
    QString className;
    QString methodName;
    QString signature;
    // Whether the class declares the name more than once, which is when the
    // entry point of the native code carries the signature as well.
    bool overloaded = false;
    // The name of the thread that made the call. The native debugger knows
    // the thread by it as well, if cut short.
    QString threadName;
    // The frames behind the call, nearest first, as a stack refresh has them.
    GdbMi frames;
};

enum class MemoryOp { Fetch, Change };

enum class DisassemblyFlavor { Att, Intel };

enum class ShutdownMode { Kill, Detach };

class DEBUGGER_EXPORT AttachToProcessData
{
public:
    Utils::ProcessHandle pid;
    QString crashParameter = {};
};

class DEBUGGER_EXPORT AttachToTerminalStubData
{
public:
    Utils::ProcessHandle pid;
    qint64 mainThreadId = -1;
    Utils::FilePath executable;
};

class DEBUGGER_EXPORT AttachToRemoteServerData
{
public:
    QString channel;
    Utils::FilePath symbolFile;
    Utils::ProcessHandle attachPid = {};
    Utils::FilePath remoteExecutable = {};
    QString remoteArguments = {};
    Utils::Environment remoteEnvironment = {};
};

class DEBUGGER_EXPORT AttachToCoreData
{
public:
    Utils::FilePath coreFile;
    Utils::FilePath executable;
};

class DEBUGGER_EXPORT AttachToQmlServerData
{
public:
    QUrl server;
};

using InferiorStartData = std::variant<
    Utils::ProcessRunData,
    AttachToProcessData,
    AttachToTerminalStubData,
    AttachToRemoteServerData,
    AttachToCoreData,
    AttachToQmlServerData
>;

// The commands the user configured, each run on the occasion it names.
class DEBUGGER_EXPORT DebuggerUserCommands
{
public:
    Utils::FilePath startScript;
    QString atStartup;
    QString afterAttach;
    QStringList afterConnect;
    QStringList forReset;
};

enum class DebuggerStartModeFlag
{
    Launch = 1 << 0,
    AttachToProcess = 1 << 1,
    AttachToTerminalStub = 1 << 2,
    AttachToRemoteServer = 1 << 3,
    AttachToCore = 1 << 4,
    AttachToQmlServer = 1 << 5,
    AttachToCrashedProcess = 1 << 6,
};
Q_DECLARE_FLAGS(DebuggerStartModes, DebuggerStartModeFlag)
Q_DECLARE_OPERATORS_FOR_FLAGS(DebuggerStartModes)
Q_FLAG_NS(DebuggerStartModes)

class DEBUGGER_EXPORT WatchItemData
{
public:
    qint64 id = -1;
    QString iname;
    QString type;
    bool isLocal = false;
    bool isWatcher = false;
    bool isInspect = false;
};

enum class InferiorEvent {
    RunOk, RunFailed, RunRequested,
    StopOk, StopFailed, SpontaneousStop,
    InferiorIll, ShutdownFinished,
    EngineSetupOk, EngineSetupFailed, EngineRunFailed, EngineIll,
    EngineShutdownFinished, EngineSpontaneousShutdown,
    RunAndInferiorStopOk, RunAndInferiorRunOk, RunOkAndInferiorUnrunnable,
    // Like RunAndInferiorStopOk, but the backend resumes the inferior itself
    // right away: the stop is an artefact of attaching and never the user's,
    // so the views are not worth filling from it.
    RunAndInferiorStopOkAndResuming,
};

enum class InferiorExitStatus {
    Normal,
    Crash,
    Detached,
};

class DEBUGGER_EXPORT InferiorResultData
{
public:
    int exitCode = 0;
    InferiorExitStatus exitStatus = InferiorExitStatus::Normal;
    // What the signal that took the inferior down is called, for a backend that
    // has a name for it rather than just a number.
    QString signalName;
    // Whether the C++ runtime said it was terminating the inferior. Such an
    // exit has no location and no signal, so nothing else would explain it.
    bool terminatedByRuntime = false;
};

class DEBUGGER_EXPORT AcceptsBreakpointQuery
{
public:
    bool isCppBreakpoint() const;
    bool isVirtualMachineBreakpoint() const;
    bool isQmlFileAndLineBreakpoint() const;

    BreakpointType type = UnknownBreakpointType;
    Utils::FilePath fileName;
    QString functionName;
    QString expression;
    DebuggerStartMode startMode = NoStartMode;
    bool isNativeMixedEnabled = false;
    bool isQmlCompiledToNative = false;
    bool isJavaDebugging = false;
};

class DEBUGGER_EXPORT DebuggerEngineSetupData
{
public:
    std::function<bool(const AcceptsBreakpointQuery &)> acceptsBreakpoint;
    unsigned capabilities = 0;
    unsigned attachToCoreCapabilities = 0;
    DebuggerExtraCapabilities extraCapabilities;
    DebuggerStartModes startModes;
    ToolTipHandling toolTipHandling = ToolTipHandling::IfStoppedInferiorAndCppEditor;
    bool validatesRunParameters = true;
    // The debuggee is run by a companion engine and does not answer while
    // that one has it stopped.
    bool needsRunningCompanion = false;
};

class DEBUGGER_EXPORT DebuggerEngineInterface : public QObject
{
    Q_OBJECT

public:
    const DebuggerEngineSetupData &setupData() const { return m_setupData; }
    bool hasCapability(unsigned cap, DebuggerStartMode startMode = NoStartMode) const;
    bool hasExtraCapability(DebuggerExtraCapability cap) const;

signals:
    void message(const QString &text, int channel, int timeout = -1);

    // Something slow the debugger says it is doing, in its own words, so the
    // status bar and the progress bar have something to show while it lasts.
    void progressMessage(const QString &text);

    void inferiorEvent(InferiorEvent event);

    void breakpointEvent(quint64 requestId, BreakpointOp op, bool ok, const GdbMi &data = {});

    void locationChanged(const Utils::FilePath &fileName, int lineNumber);

    void inferiorDone(const InferiorResultData &resultData);

    void inferiorPidKnown(const Utils::ProcessHandle &pid);

    void engineProcessFinished(const Utils::ProcessResultData &resultData);

    void memoryRead(quint64 requestId, const MemoryReadResult &result);

    void disassemblyReceived(quint64 requestId, const DisassemblerLines &lines);

    void snapshotCreated(quint64 requestId, bool ok, const Utils::FilePath &coreFile);

    void watchPointResolved(quint64 requestId, quint64 address, const QString &expr);

    void refreshDataReceived(quint64 requestId, RefreshKind kind, const GdbMi &data);

    // The inspected objects changed in a way only fetching the inspector tree
    // again shows. The front end knows what is expanded, so it fetches it.
    void inspectorTreeOutdated();

    // A refresh the backend could not answer, with the path the request named.
    void refreshFailed(quint64 requestId, RefreshKind kind, const Utils::FilePath &path);

    void libraryEvent(LibraryEvent event, const GdbMi &data);

    void threadEvent(ThreadEvent event, const GdbMi &data);

    void exceptionReported(const ExceptionReport &report);

    void breakpointModified(const GdbMi &data);

    void signalReceived(const QString &name, const QString &meaning);

    // The bare reason a stop came with, for a stop none of the reports above
    // covers. Empty where the backend named none.
    void stopReasonReported(const QString &reason);

    // An entry for the script console: "type" is "debug", "warning", "error"
    // or empty for a plain result, "text" is what the line shows, "file" and
    // "line" are optional, and "children" holds entries of the same shape.
    // An entry with a "handle" has children that a ConsoleItem refresh for
    // that handle fetches. The answer is an entry whose children are those.
    void consoleItemReported(const GdbMi &item);

    // Whether console input given while the inferior runs is evaluated in the
    // object selected in the inspector. Until this is reported, it is not.
    void consoleObjectContextReported(bool inSelectedObject);

    // A console command is through and left the inferior stopped, with
    // whatever it changed there for the views to read again.
    void debuggerCommandDone();

    // Recording for reverse execution stopped the inferior because it could not go on.
    void recordingFailed();

    // The target keeps the execution history itself, like rr's replay server.
    void targetHasReverseHistory();

    void watchpointTriggered(const QString &responseId, const QString &expression,
                             const QString &oldValue, const QString &newValue);

    void breakpointTriggered(const QString &responseId, const QString &threadId);

    void notResponding(std::chrono::seconds waited, const QStringList &pendingCommands,
                       NotRespondingCause cause = NotRespondingCause::Unknown);

    // Something the user can act on kept the session from starting, or from
    // starting in full. Shown once per settingsKey, so a key of its own per distinct cause. An empty key
    // is for a cause that changes from run to run: it is always shown.
    void startFailed(const QString &title, const QString &message,
                     const Utils::Key &settingsKey);

    // The backend gave up connecting to the debugger it talks to. The setup
    // stays open until retryConnection() is called or the setup fails.
    void connectionFailed(const QString &message);

    void interruptTerminalRequested();
    void kickoffTerminalProcessRequested();

    // Whether the tools that act on the running application from the
    // inspector, like selecting the object under a click, can be used.
    void inspectorToolsAvailable(bool available);
    // An object the inspector selected, in the application or in answer to
    // selectInspectorItem(). The iname is empty for an object the inspector
    // tree does not show, the file is empty when its source is not known.
    void inspectorObjectSelected(const QString &iname, const Utils::FilePath &file, int line);
    // The program stands at the entry of a native method and waits for
    // resumeAfterHandoff().
    void nativeMethodEntered(const NativeMethodEntry &entry);

protected:
    explicit DebuggerEngineInterface(const DebuggerEngineSetupData &setupData)
        : m_setupData(setupData)
    {}

private:
    virtual void start() = 0;

    // Tries the connection again after connectionFailed().
    virtual void retryConnection() {}

    virtual void shutdownInferior(ShutdownMode mode) = 0;

    virtual void shutdownEngine() = 0;

    virtual void execute(const ExecutionRequest &request) = 0;

    virtual void refresh(const RefreshRequest &request) = 0;
    // Whether the registers it reports are those of the selected frame, as
    // the debugger reconstructs them, rather than the current CPU state.
    virtual std::optional<bool> registersFollowSelectedFrame() const { return {}; }

    // What the debuggee printed, for a backend whose debuggee a companion
    // engine runs.
    virtual void companionOutput(const QString &output) { Q_UNUSED(output) }

    // Whether the inspector tree is shown. A backend that has one keeps it
    // up to date by itself only while it is.
    virtual void showInspectorTree(bool shown) { Q_UNUSED(shown) }

    // The inspector tools, for a backend that reports them available.
    virtual void selectInspectorItem(const QString &iname) { Q_UNUSED(iname) }
    virtual void setSelectTool(bool active) { Q_UNUSED(active) }
    virtual void setShowAppOnTop(bool onTop) { Q_UNUSED(onTop) }

    virtual void changeBreakpoint(const BreakpointChangeRequest &request) = 0;

    virtual void accessMemory(MemoryOp op, quint64 requestId,
                              quint64 addr, quint64 lengthOrSize, const QByteArray &data = {}) = 0;

    virtual void selectThread(const QString &threadId) = 0;

    virtual void activateFrame(int index) = 0;

    virtual void fetchDisassembly(quint64 requestId, quint64 address, const QString &functionName,
                                  const QString &module, DisassemblyFlavor flavor) = 0;

    virtual void executeDebuggerCommand(const QString &command,
                                        const WatchItemData &inspectorItem) = 0;

    virtual void assignValueInDebugger(const WatchItemData &item, const QString &expr, const QString &value) = 0;

    virtual void setRegisterValue(const QString &name, const QString &value) = 0;

    virtual void setPeripheralRegisterValue(quint64 address, quint64 value) = 0;

    virtual void watchPoint(quint64 requestId, const QPoint &pnt) = 0;

    virtual void createSnapshot(quint64 requestId) = 0;

    // Whether a debugger of the native code runs beside this one, which is
    // what makes watching for a native method worth its cost at all.
    virtual void setHandoffPossible(bool possible) { Q_UNUSED(possible) }

    // Lets the program into the native method it was held before. Nothing is
    // armed when the other debugger found no way to stop in it, and the step
    // then runs past the method as it would without a companion.
    virtual void resumeAfterHandoff(HandoffOutcome outcome) { Q_UNUSED(outcome) }

    friend class DebuggerEngine;
    friend class GenericDebuggerEngine;
    friend class ::tst_backends;
    friend class ::DebuggerBackend;

    DebuggerEngineSetupData m_setupData;
};

// Where a source file the debugger names is now, or the other way round: what
// the debugger knows is where the sources were when the inferior was built.
// Backends whose debugger cannot be told about the mapping itself do it here.
QString mappedSourcePath(const QList<QPair<QString, QString>> &sourcePathMap,
                         const QString &path, bool toLocal);

} // namespace Debugger::Internal
