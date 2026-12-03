// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "../debuggerengineinterface.h"

#include <utils/aspects.h>
#include <utils/filepath.h>
#include <utils/processinterface.h>
#include <utils/qtcprocess.h>

#include <QHash>
#include <QTimer>

#include <chrono>
#include <memory>
#include <optional>

namespace Utils { class TemporaryFilePath; }

namespace Debugger::Internal {

class DEBUGGER_EXPORT LldbImplStartData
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
    // Whether the debugger reads the init file in the user's home directory.
    bool loadInitFile = false;
    bool nativeMixedDebugging = false;
    bool breakOnMain = false;
    // Which symbol main() is: a Windows Qt application without a terminal
    // enters through qMain(), the C runtime's main() being Qt's own.
    QString mainFunctionName = "main";
    bool continueAfterAttach = false;
    // Whether a target that is loaded and stopped already is resumed rather
    // than run, which is the only thing a hardware probe can be asked for.
    bool continueInsteadOfRun = false;
    // Whether the debugger breaks before the inferior aborts or logs.
    bool breakOnAbort = false;
    bool breakOnWarning = false;
    bool breakOnFatal = false;
    // Whether the inferior keeps the Windows debug heap. Unset where there is
    // no such heap to keep, which is anywhere but Windows.
    Utils::TriState enableHeapDebugging;
    // Whether a step ending in a frame the user did not ask to see is continued.
    bool skipKnownFrames = false;
    // Whether every command's turnaround goes into the log.
    bool logTimeStamps = false;
    // Where an attached device's symbols live, and the platform to select.
    QString deviceSymbolsRoot;
    QString deviceUuid;
    QString platform;
    // Whether the debugger picks up the code a runtime registers through gdb's
    // JIT interface. The Android runtime registers enough of it to slow the
    // session down and leave it stopped in disassembly.
    bool useJitLoader = true;
    // Where the target's own libraries are, for an inferior built for another
    // system. A device's symbols take precedence where there are any.
    Utils::FilePath sysroot;
    // The binary with the debug information, empty for the launched executable.
    Utils::FilePath symbolFile;
    // Whom the debugger itself runs as, empty for the current user.
    QString runAsUser;
    // A script to run instead of the startup commands.
    Utils::FilePath startScript;
    QStringList startupCommands;
    QStringList postAttachCommands;
    // What to run once the target is there, which is where telling the
    // debugger about a remotely loaded library first works.
    QStringList afterConnectCommands;
    // What to run before the inferior is put back to where it started.
    QStringList forResetCommands;
    // Where the sources are now, against what the debug information calls them.
    QList<QPair<QString, QString>> sourcePathMap;
    // Where to look for the shared libraries the inferior loads.
    Utils::FilePaths solibSearchPath;
    // Where the debug information separated out of the binaries is.
    Utils::FilePath debugInfoLocation;
    // Whether the debugger keeps the symbol index it built for the next run.
    bool useIndexCache = false;
    // Whether the debug information daemon is asked for what is missing.
    // Unset leaves what the debugger makes of its own environment in place.
    Utils::TriState useDebugInfoD;
    int qtVersion = 0;
    QString qtNamespace;
    Utils::FilePath extraDumperFile;
    QString extraDumperCommands;
    std::chrono::seconds watchdogTimeout{0};
};

class DEBUGGER_EXPORT LldbImpl final : public DebuggerEngineInterface
{
    Q_OBJECT

public:
    explicit LldbImpl(const LldbImplStartData &startData);
    ~LldbImpl() override;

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
    void assignValueInDebugger(const WatchItemData &item, const QString &expr,
                               const QString &value) final;
    void setPeripheralRegisterValue(quint64 address, quint64 value) final;
    void watchPoint(quint64 requestId, const QPoint &pnt) final;
    void createSnapshot(quint64 requestId) final;

    void executeDebuggerCommand(const QString &command,
                                const WatchItemData &inspectorItem) final;

    void handleLldbOutput(const QString &output);
    void handleStateReport(const GdbMi &item);
    void handleTracepointHit(const GdbMi &item);
    void fetchLocationAfterStop(InferiorEvent event);

    void runCommand(const DebuggerCommand &command);
    void addLaunchArguments(DebuggerCommand &command, const QString &arguments,
                            const Utils::Environment &environment, Utils::OsType osType) const;
    bool serveTemporaryStop();
    void failTemporaryStopQueue();
    void reportResponseTime(const DebuggerCommand &command);
    void restartWatchdog();
    void reportInferiorExitIfComplete();
    void reportEngineSetupOk();
    void reportEngineSetupFailed();
    Utils::Result<QStringList> pipeDumperScripts(DumperPipe mode);

    LldbImplStartData m_startData;
    bool m_continueAtNextSpontaneousStop = false;
    Utils::Process m_lldbProc;
    QTimer m_watchdog;
    QString m_inbuffer;
    QHash<int, DebuggerCommand> m_commandForToken;
    int m_lastToken = 0;
    DebuggerCommand m_lastDebuggableCommand;
    bool m_inferiorExited = false;
    std::optional<int> m_inferiorExitCode;
    bool m_inferiorExitReported = false;
    // Whether the inferior died of the signal it was resumed into, which is
    // all that tells such an exit from one the inferior made of its own.
    bool m_inferiorExitSignalled = false;
    QString m_inferiorExitSignalName;
    void interruptInferior();

    bool m_engineSetupReported = false;
    bool m_debuginfodDownloadInProgress = false;
    // Whether the debugger process going away is the shutdown this was asked
    // for rather than one of its own.
    bool m_shuttingDown = false;
    bool m_inferiorRunning = false;
    bool m_interruptOnceRunning = false;
    bool m_interruptRequested = false;
    bool m_resumeAfterAttachPending = false;

    // Commands that only run with the inferior stopped, and whether it was
    // running when they were asked for and so has to be resumed afterwards.
    QList<DebuggerCommand> m_onStopCommands;
    bool m_onStopWantContinue = false;
    // Widget picks asked for while the inferior runs, made once it has stopped.
    QList<DebuggerCommand> m_watchPointsNeedingAStop;
    QList<DebuggerCommand> m_localsNeedingAStop;
    bool m_temporaryStopRequested = false;
    bool m_resumingFromTemporaryStop = false;
    bool m_resumeRequested = false;

    bool m_detached = false;
    qint64 m_inferiorPid = -1;
};
} // namespace Debugger::Internal
