// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <debugger/outputcollector.h>
#include "../debuggerengineinterface.h"

#include <utils/aspects.h>
#include <utils/environment.h>
#include <utils/filepath.h>
#include <utils/processinterface.h>
#include <utils/qtcprocess.h>

#include <chrono>
#include <memory>

#include <QHash>
#include <QMap>
#include <QSet>
#include <QStringDecoder>
#include <QTimer>

namespace Utils { class TemporaryFilePath; }

namespace Debugger::Internal {

struct GdbImplTracepointInfo
{
    QString message;
    QList<TracepointCapture> captures;
};

enum class GdbImplFlag {
    NativeMixedDebugging = 1 << 0,
    ElfTarget            = 1 << 1,
    LoadGdbInit          = 1 << 2,
    LoadSystemDumpers    = 1 << 3,
    UseIndexCache        = 1 << 4,
    MultiInferior        = 1 << 5,
    ForceTargetAsync     = 1 << 6,
    BreakOnAbort         = 1 << 7,
    BreakOnWarning       = 1 << 8,
    BreakOnFatal         = 1 << 9,
    BreakOnSanitizer     = 1 << 10,
    SkipKnownFrames      = 1 << 11,
    LogTimeStamps        = 1 << 12,
    BreakOnMain          = 1 << 13,
    ContinueAfterAttach  = 1 << 14,
    PseudoTracepoints    = 1 << 15,
    UseCtrlCStub         = 1 << 16,
    ExitMonitorAtClose   = 1 << 17,
    ContinueInsteadOfRun = 1 << 18,
    QmlCompiledToNative  = 1 << 19,
    TargetNonStop        = 1 << 20,
};
Q_DECLARE_FLAGS(GdbImplFlags, GdbImplFlag)

class DEBUGGER_EXPORT GdbImplSearchPaths
{
public:
    Utils::FilePath sysRoot;
    Utils::FilePath debugInfoLocation;
    Utils::FilePaths solibSearchPath;
    QStringList debugSourceLocation;
    QMap<QString, QString> sourcePathMap;
};

class DEBUGGER_EXPORT GdbImplStartData
{
public:
    Utils::ProcessRunData debuggerRunData;
    InferiorStartData inferiorStartData;
    Utils::FilePath dumperScriptsDir;
    bool pipeDumperScripts = false;
    // Why the scripts could not be copied to the debugger's device.
    QString dumperScriptsCopyError;
    // A copy of the scripts on the debugger's device, alive while the session is.
    std::shared_ptr<Utils::TemporaryFilePath> dumperScriptsCopy;
    QString mainFunctionName; // Empty: let gdb tell qMain from main in a plain run.
    QString mainFunctionGuess = "main"; // Stands where gdb is not asked or has no executable.
    GdbImplFlags flags;
    Utils::TriState useDebugInfoD;
    Utils::TriState enableHeapDebugging;
    int qtVersion = 0;
    QString qtNamespace;
    QString runAsUser;
    Utils::FilePath extraDumperFile;
    // The file the user configured, when extraDumperFile is a copy of it.
    Utils::FilePath extraDumperFileSource;
    QString extraDumperFileCopyError;
    QString extraDumperCommands;
    GdbImplSearchPaths searchPaths;
    DebuggerUserCommands userCommands;
    std::chrono::seconds watchdogTimeout{0};
    // The settings label of the non-stop option, named in the advice after a refusal.
    QString nonStopSettingLabel;

    bool isSet(GdbImplFlag flag) const { return flags.testFlag(flag); }
};

// Whether a console command resumes the inferior, and whether it runs it backwards.
bool isExecutionVerb(const QString &verb);
bool isReverseExecutionVerb(const QString &verb);

class DEBUGGER_EXPORT GdbImpl final : public DebuggerEngineInterface
{
    Q_OBJECT

public:
    explicit GdbImpl(const GdbImplStartData &startData);
    ~GdbImpl() override;

private:
    void start() final;
    void shutdownInferior(ShutdownMode mode) final;
    void shutdownEngine() final;

    void execute(const ExecutionRequest &request) final;
    void changeBreakpoint(const BreakpointChangeRequest &request) final;
    void refresh(const RefreshRequest &request) final;

    void selectThread(const QString &threadId) final;
    void activateFrame(int index) final;
    void setRegisterValue(const QString &name, const QString &value) final;
    std::optional<bool> registersFollowSelectedFrame() const override { return true; }
    void accessMemory(MemoryOp op, quint64 requestId, quint64 addr, quint64 lengthOrSize,
                      const QByteArray &data) final;
    void fetchDisassembly(quint64 requestId, quint64 address, const QString &functionName,
                          const QString &module, DisassemblyFlavor flavor) final;
    void fetchDisassemblyPointMixed(quint64 requestId, quint64 address,
                                    const QString &functionName);
    void fetchDisassemblyRangeMixed(quint64 requestId, quint64 address);
    void fetchDisassemblyRangePlain(quint64 requestId, quint64 address);
    bool reportDisassemblyIfUsable(quint64 requestId, quint64 address,
                                   const QString &consoleStreamOutput);
    QChar mixedDisasmFlag() const;

    void assignValueInDebugger(const WatchItemData &item, const QString &expr,
                               const QString &value) final;
    void setPeripheralRegisterValue(quint64 address, quint64 value) final;

    void watchPoint(quint64 requestId, const QPoint &pnt) final;

    void createSnapshot(quint64 requestId) final;

    void executeDebuggerCommand(const QString &command,
                                const WatchItemData &inspectorItem) final;

    bool isInterpreterBreakpoint(const BreakpointParameters &params) const;
    void insertBreakpointCommand(const BreakpointChangeRequest &request);
    void updateBreakpointCommand(const BreakpointChangeRequest &request);
    void setBreakpointCommands(const QString &bpnr, const QString &command);
    void handleWatchInsert(quint64 requestId, const DebuggerResponse &response);
    void handleInterpreterBreakpointChange(quint64 requestId, BreakpointOp op,
                                           const DebuggerResponse &response);
    void handleLocalAttach(const DebuggerResponse &response);
    void handleTerminalStubAttach(const DebuggerResponse &response, qint64 mainThreadId);
    void startRemoteSession();
    QString targetCoreCommand(const Utils::FilePath &coreFile) const;
    void connectToRemoteTarget();
    void handleTargetRemote(const DebuggerResponse &response);
    void handleRemoteConnectFailed(const DebuggerResponse &response);
    void reportRemoteSetupFailed(const QString &text);
    void handleExtendedRemoteAttach(const DebuggerResponse &response);
    void continueAfterAttach();
    void handleShowVersion(const DebuggerResponse &response);

    void runRunRequestCommand(const QString &function, int flags = 0,
                              const QString &instructionWise = {});

    void fetchRegisterValues(quint64 requestId);
    void handleModulesList(quint64 requestId, const DebuggerResponse &response);
    void handleModuleSymbols(quint64 requestId, const Utils::FilePath &modulePath,
                             const Utils::FilePath &tempFilePath, const DebuggerResponse &response);
    void requestModuleSections(quint64 requestId, const Utils::FilePath &modulePath,
                               bool useLegacyAllObjKeyword);
    void handleModuleSections(quint64 requestId, const Utils::FilePath &modulePath,
                              const DebuggerResponse &response,
                              bool isRetryWithLegacyKeyword);

    struct MemoryRequestCookie
    {
        std::shared_ptr<MemoryReadResult> result;
        std::shared_ptr<int> pendingRequests;
        quint64 requestId = 0;
        quint64 base = 0;
        quint64 offset = 0;
        quint64 length = 0;
    };
    void fetchMemoryHelper(const MemoryRequestCookie &cookie);
    void handleFetchMemory(const DebuggerResponse &response, const MemoryRequestCookie &cookie);

    void runCommand(const DebuggerCommand &command);
    void setTokenBarrier();
    void applySearchPaths();
    void loadExtraDumpers();
    Utils::Result<QStringList> pipeDumperScripts(DumperPipe mode);
    void createSpecialBreakpoints();
    void applyDebugInfoDSettings();
    void applyIndexCacheSetting();
    void runUserStartupCommands();
    void runPostAttachCommands();
    void checkTargetReverseSupport();
    void restartWatchdog();
    bool usesOutputCollector() const;
    bool usesTargetAsync() const;
    Utils::FilePath gdbExecutable() const;
    void setInferiorEnvironment(const Utils::Environment &base,
                                const Utils::Environment &environment, bool onHost);
    void setExecArguments(const Utils::CommandLine &command);
    void requestInferiorInterrupt();
    void interruptProcessAsUser(qint64 pid);
    void reportInterruptFailed(const QString &errorMessage);
    void runCommandNow(const DebuggerCommand &command);
    void handleOutputLine(const QString &line);
    void handleResultRecord(DebuggerResponse *response);
    void handleAbortedRun(const DebuggerResponse &response);
    void failOnStopCommands();
    void reportStartFailed(const QString &title, const QString &why, const Utils::Key &key);
    void reportEngineSetupOk();
    void reportEngineSetupFailed();

    GdbImplStartData m_startData;
    qint64 m_inferiorPid = -1;
    Utils::Process m_gdbProc;
    QTimer m_watchdog;
    OutputCollector m_outputCollector;
    QString m_inbuffer;
    QString m_resultVarName;
    bool m_debuginfodDownloadInProgress = false;
    // Whether the debuggee said the C++ runtime was taking it down. An exit
    // that follows has no location and no signal to explain itself by.
    bool m_sawTerminateMessage = false;
    enum class AttachPhase { Idle, AwaitingConnect, Stopped, Continuing };
    AttachPhase m_attachPhase = AttachPhase::Idle;
    QString m_pendingConsoleStreamOutput;
    QString m_pendingLogStreamOutput;
    bool m_inNativeMixedStep = false;
    bool m_interpreterBreakpointsPending = false;
    bool m_interpreterHookStop = false;
    QStringDecoder m_outputDecoder{"UTF-8"};
    QStringDecoder m_errorDecoder{"UTF-8"};
    QHash<int, DebuggerCommand> m_commandForToken;
    bool m_engineSetupReported = false;
    bool m_startFailed = false;
    // Whether the debugger process going away is the shutdown this was asked
    // for rather than one of its own.
    bool m_shuttingDown = false;
    bool m_interruptRequested = false;
    bool m_expectTerminalTrap = false;
    int m_gdbVersion = 0;
    bool m_isQnxGdb = false;
    bool m_targetNonStop = false;
    bool m_retriedWithoutTargetNonStop = false;
    bool m_remoteStartPending = false;
    bool m_inferiorRunning = false;
    bool m_runCommandPending = false;
    bool m_interruptOnceRunning = false;
    bool m_resumingFromTemporaryStop = false;
    bool m_runningReverse = false;
    QList<DebuggerCommand> m_onStopCommands;
    bool m_onStopWantContinue = false;
    bool m_temporaryStopRequested = false;
    int m_lastToken = 0;
    int m_oldestAcceptableToken = -1;

    bool m_dumpersReady = false;
    QList<DebuggerCommand> m_bufferedDumperCommands;

    DebuggerCommand m_lastDebuggableCommand;

    struct RegisterInfo
    {
        QString name;
        int size = 0;
        QString reportedType;
        QStringList groups;
    };
    QHash<int, RegisterInfo> m_registerInfoByNumber;
    bool m_registerNamesListed = false;

    void handleTracepointInsert(quint64 requestId, const DebuggerResponse &response,
                                const QString &message,
                                const QList<TracepointCapture> &captures);
    void handleTracepointHit(const GdbMi &data);
    QHash<QString, GdbImplTracepointInfo> m_tracepointsByNumber;

    void registerInternalBreakpointNumber(const QString &number);
    void runOwnBreakpointCommand(const QString &function, const DebuggerCommand::Callback &handler);
    QSet<QString> m_internalBreakpointNumbers;
    // How many breakpoints of our own gdb is installing: what it announces
    // while one is in flight is that one, whose number is not known yet.
    int m_ownBreakpointsInFlight = 0;

    void runCatchCommand(const QString &kind, const std::function<void(const GdbMi &)> &handler);
    QStringList catchpointNumbers(const QString &number) const;
    int m_catchpointsInFlight = 0;
    GdbMi m_lastAnnouncedCatchpoint;
    // The companion a fork catchpoint needs for vfork, by its own number.
    QHash<QString, QString> m_catchpointCompanions;
};
GdbMi withThreadStops(const GdbMi &threadInfo, const GdbMi &stops);

} // namespace Debugger::Internal

Q_DECLARE_OPERATORS_FOR_FLAGS(Debugger::Internal::GdbImplFlags)
