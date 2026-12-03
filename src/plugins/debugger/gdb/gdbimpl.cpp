// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "gdbimpl.h"

#include "../breakpoint.h"
#include "../debuggerconstants.h"
#include "../debuggerinternalconstants.h"
#include "../debuggertr.h"
#include "../procinterrupt.h"
#include "../shared/hostutils.h"
#include "../watchutils.h"

#include <utils/algorithm.h>
#include <utils/commandline.h>
#include <utils/environment.h>
#include <utils/hostosinfo.h>
#include <utils/processinterface.h>
#include <utils/qtcassert.h>
#include <utils/temporaryfile.h>

#include <QFile>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QTextStream>
#include <QTime>

#include <utility>

using namespace Utils;

namespace Debugger::Internal {

bool isReverseExecutionVerb(const QString &verb)
{
    return verb.startsWith("reverse-")
           || QStringList{"rc", "rs", "rsi", "rn", "rni", "rf"}.contains(verb);
}

bool isExecutionVerb(const QString &verb)
{
    struct ExecutionCommand { const char *name; int minimumLength; };
    static const ExecutionCommand executionCommands[] = {
        {"continue", 1}, {"step", 1}, {"next", 1}, {"stepi", 5}, {"nexti", 5},
        {"finish", 3}, {"until", 1}, {"advance", 3}, {"jump", 1}, {"signal", 3},
        {"reverse-continue", 9}, {"reverse-step", 12}, {"reverse-stepi", 13},
        {"reverse-next", 12}, {"reverse-nexti", 13}, {"reverse-finish", 9}
    };
    return QStringList{"fg", "si", "ni", "rc", "rs", "rsi", "rn", "rni", "rf"}.contains(verb)
           || Utils::anyOf(executionCommands, [&verb](const ExecutionCommand &entry) {
                  return verb.size() >= entry.minimumLength
                         && QLatin1StringView(entry.name).startsWith(verb);
              });
}

// A Windows gdb does not match a non-ASCII path from the debug information.
static QString gdbSourcePath(const Utils::FilePath &file, const Utils::FilePath &gdb)
{
    if (gdb.osType() == Utils::OsTypeWindows)
        return asciiPathTail(file.path());
    return file.path();
}

static QString breakLocation(const ContextData &context, const Utils::FilePath &gdb)
{
    if (context.address)
        return "*0x" + QString::number(context.address, 16);
    return '"' + gdbSourcePath(context.fileName, gdb) + "\":"
           + QString::number(context.textPosition.line);
}

// The MI form of the same location: -break-insert cannot parse the quoted
// "file":line linespec that the CLI commands take.
static QString miBreakLocation(const ContextData &context, const Utils::FilePath &gdb)
{
    if (context.address)
        return "*0x" + QString::number(context.address, 16);
    return "--source \"" + gdbSourcePath(context.fileName, gdb) + "\" --line "
           + QString::number(context.textPosition.line);
}

static QString dotEscape(QString str)
{
    str.replace(' ', '.');
    str.replace('\\', '.');
    str.replace('/', '.');
    return str;
}

static QString breakpointFile(const BreakpointParameters &params, const Utils::FilePath &gdb)
{
    return gdbSourcePath(params.fileNameForDebugger(), gdb);
}

static QString quotedPath(const QString &path)
{
    QString quoted = path;
    quoted.replace('\\', "\\\\");
    quoted.replace('"', "\\\"");
    return '"' + quoted + '"';
}

static DebuggerEngineSetupData gdbImplSetupData()
{
    DebuggerEngineSetupData data;
    const unsigned coreCaps = AdditionalQmlStackCapability
                            | AddWatcherCapability
                            | AutoDerefPointersCapability
                            | CreateFullBacktraceCapability
                            | DisassemblerCapability
                            | OperateByInstructionCapability
                            | RegisterCapability
                            | ShowMemoryCapability
                            | ShowModuleSectionsCapability
                            | ShowModuleSymbolsCapability
                            | WatchComplexExpressionsCapability;
    data.attachToCoreCapabilities = coreCaps;
    data.capabilities = coreCaps
                      | AddWatcherWhileRunningCapability
                      | BreakConditionCapability
                      | BreakIndividualLocationsCapability
                      | BreakOnThrowAndCatchCapability | BreakModuleCapability
                      | JumpToLineCapability
                      | ReloadModuleCapability
                      | ReloadModuleSymbolsCapability
                      | ResetInferiorCapability
                      | ReturnFromFunctionCapability
                      | ReverseSteppingCapability
                      | RunToLineCapability
                      | RunToFunctionCapability
                      | SnapshotCapability
                      | TracePointCapability
                      | WatchWidgetsCapability
                      | WatchpointByAddressCapability
                      | WatchpointByExpressionCapability
                      | WatchpointAccessCapability
                      | HardwareBreakpointCapability;
    data.extraCapabilities = DebuggerExtraCapability::Detach
                           | DebuggerExtraCapability::LibraryEvent
                           | DebuggerExtraCapability::RunCommandDeferral
                           | DebuggerExtraCapability::SignalReceived
                           | DebuggerExtraCapability::SourceFiles
                           | DebuggerExtraCapability::Threads
                           | DebuggerExtraCapability::BreakOnMain
                           | DebuggerExtraCapability::SpecialBreakpoints
                           | DebuggerExtraCapability::SkipKnownFrames
                           | DebuggerExtraCapability::JumpTargetCheck
                           | DebuggerExtraCapability::PeripheralRegisters
                           | DebuggerExtraCapability::ContinueAfterAttach
                           | DebuggerExtraCapability::ThreadEvent
                           | DebuggerExtraCapability::ExitMonitorAtClose
                           | DebuggerExtraCapability::RunAsUser
                           | DebuggerExtraCapability::ContinueInsteadOfRun;
    data.startModes = DebuggerStartModeFlag::Launch
                    | DebuggerStartModeFlag::AttachToProcess
                    | DebuggerStartModeFlag::AttachToTerminalStub
                    | DebuggerStartModeFlag::AttachToRemoteServer
                    | DebuggerStartModeFlag::AttachToCore;
    data.toolTipHandling = ToolTipHandling::IfStoppedInferiorAndCppEditor;
    data.acceptsBreakpoint = [](const AcceptsBreakpointQuery &query) {
        if (query.startMode == AttachToCore)
            return false;
        if (query.isVirtualMachineBreakpoint())
            return false;
        if (query.isCppBreakpoint())
            return true;
        if (query.isQmlCompiledToNative && query.isQmlFileAndLineBreakpoint())
            return true;
        return query.isNativeMixedEnabled;
    };
    return data;
}

GdbImpl::GdbImpl(const GdbImplStartData &startData)
    : DebuggerEngineInterface(gdbImplSetupData())
    , m_startData(startData)
{
    m_gdbProc.setProcessMode(ProcessMode::Writer);
    // Only a remote target asks for this, and only QNX sets it: the stub is
    // what can deliver a Ctrl+C to the debugger there.
    if (m_startData.isSet(GdbImplFlag::UseCtrlCStub)
            && std::holds_alternative<AttachToRemoteServerData>(m_startData.inferiorStartData)) {
        m_gdbProc.setUseCtrlCStub(true);
    }

    m_watchdog.setSingleShot(true);
    m_watchdog.setInterval(m_startData.watchdogTimeout);
    connect(&m_watchdog, &QTimer::timeout, this, [this] {
        QStringList pending;
        for (const DebuggerCommand &cmd : std::as_const(m_commandForToken))
            pending << cmd.function;
        if (pending.isEmpty())
            return;
        m_watchdog.start();
        emit notResponding(m_startData.watchdogTimeout, pending,
                           m_debuginfodDownloadInProgress
                               ? NotRespondingCause::FetchingDebugInfo
                               : NotRespondingCause::Unknown);
    });

    CommandLine gdbCommand = m_startData.debuggerRunData.command;
    gdbCommand.addArgs({"-i", "mi", "-quiet"});
    if (!m_startData.isSet(GdbImplFlag::LoadGdbInit))
        gdbCommand.addArg("-nx");
    m_gdbProc.setCommand(gdbCommand);
    m_gdbProc.setEnvironment(m_startData.debuggerRunData.environment);
    m_gdbProc.setRunAsUser(m_startData.runAsUser);
    if (m_startData.debuggerRunData.workingDirectory.isDir())
        m_gdbProc.setWorkingDirectory(m_startData.debuggerRunData.workingDirectory);

    connect(&m_gdbProc, &Process::started, this, [this] {
        const bool isPlainRun = std::holds_alternative<ProcessRunData>(m_startData.inferiorStartData)
            && !std::get<ProcessRunData>(m_startData.inferiorStartData).command.executable().isEmpty();
        if (!isPlainRun)
            reportEngineSetupOk();

        runCommand({QString("-interpreter-exec console \"set mi-async %1\"")
                        .arg(QLatin1String(usesTargetAsync() ? "on" : "off"))});

        // What GdbEngine::handleGdbStarted() sets, minus the settings-driven ones:
        // pending breakpoints for libraries that are not loaded yet, untruncated
        // values, no paging of console command output, and enough completions for
        // a gdb-multiarch to answer "complete set arch".
        // Several decisions depend on the version.
        runCommand({"show version", [this](const DebuggerResponse &response) {
            handleShowVersion(response);
            applyDebugInfoDSettings();
            applyIndexCacheSetting();
        }});
        runCommand({"set breakpoint pending on"});
        runCommand({"set print elements 10000"});
        runCommand({"set unwindonsignal on"});
        runCommand({"set width 0"});
        runCommand({"set height 0"});
        runCommand({"set max-completions 1000"});
        if (m_startData.isSet(GdbImplFlag::MultiInferior))
            runCommand({"set detach-on-fork off"});
        applySearchPaths();

        // A gdb that was built but never installed carries its own python
        // modules beside the binary and does not find them by itself.
        const FilePath uninstalledData
            = m_startData.debuggerRunData.command.executable().parentDir()
              / "data-directory/python";
        if (uninstalledData.exists())
            runCommand({"python sys.path.append('" + uninstalledData.path() + "')"});
        QStringList pipedTypeModules;
        if (m_startData.pipeDumperScripts) {
            if (!m_startData.dumperScriptsCopyError.isEmpty()) {
                emit message(Tr::tr("Failed to setup remote debugger helper files: %1")
                                 .arg(m_startData.dumperScriptsCopyError),
                             LogWarning);
            }
            const Result<QStringList> typeModules = pipeDumperScripts(DumperPipe::Initial);
            if (!typeModules) {
                emit startFailed(Tr::tr("Cannot Set Up Debugger Helper Scripts"),
                                 typeModules.error(), Key("GdbDumperScripts"));
                // Setup was reported already unless this is a plain run.
                if (m_engineSetupReported)
                    emit inferiorEvent(InferiorEvent::EngineIll);
                else
                    reportEngineSetupFailed();
                return;
            }
            pipedTypeModules = *typeModules;
        } else {
            runCommand({"python sys.path.insert(1, '" + m_startData.dumperScriptsDir.path()
                        + "')"});
        }
        runCommand({"python from gdbbridge import *", [this](const DebuggerResponse &response) {
            if (response.resultClass != ResultDone
                    && response.logStreamOutput.contains("no attribute 'lru_cache'")) {
                reportStartFailed(Tr::tr("Cannot Execute Python Code"),
                                  Tr::tr("Python 3.2 or later is required, so update GDB to a "
                                         "version that uses it."),
                                  Key("GdbPythonTooOld"));
            }
        }});
        if (m_startData.pipeDumperScripts) {
            // The bridge looks for them beside itself, and there is no file there.
            runCommand({"python theDumper.dumpermodules = ["
                        + pipedTypeModules.join(',') + "]"});
        }
        loadExtraDumpers();
        runCommand({"loadDumpers", [this, isPlainRun](const DebuggerResponse &response) {
            if (m_startFailed)
                return;
            if (response.resultClass != ResultDone
                    && response.data["msg"].data().contains(
                        "Python scripting is not supported in this copy of GDB.")) {
                reportStartFailed(Tr::tr("Execution Error"),
                                  Tr::tr("The selected build of GDB does not support Python "
                                         "scripting. It cannot be used in %1.")
                                      .arg(QGuiApplication::applicationDisplayName()),
                                  Key("GdbWithoutPython"));
                return;
            }
            // Python 3.5.x is used in Ubuntu 16.04 and Qt 5.15.10 Boot2Qt BSPs.
            if (const int python = response.data["python"].toInt(); python && python < 30502) {
                emit startFailed(Tr::tr("Execution Error"),
                                 Tr::tr("The selected build of GDB supports Python scripting, "
                                        "but the used version %1.%2 is not sufficient for "
                                        "%3. Python %4 or later is required.")
                                     .arg(python / 10000)
                                     .arg((python / 100) % 100)
                                     .arg(QGuiApplication::applicationDisplayName())
                                     .arg("3.7"),
                                 Key("GdbPythonVersion"));
            }
            m_dumpersReady = true;
            emit refreshDataReceived(0, RefreshKind::DebuggingHelpers, response.data);
            runCommand({m_startData.isSet(GdbImplFlag::LoadSystemDumpers)
                            ? QLatin1String("importPlainDumpers on")
                            : QLatin1String("importPlainDumpers off")});
            runUserStartupCommands();
            createSpecialBreakpoints();
            if (m_startData.isSet(GdbImplFlag::NativeMixedDebugging))
                runCommand({"setupNativeMixed"});
            const QList<DebuggerCommand> buffered = m_bufferedDumperCommands;
            m_bufferedDumperCommands.clear();
            for (const DebuggerCommand &cmd : buffered)
                runCommandNow(cmd);

            if (m_remoteStartPending) {
                m_remoteStartPending = false;
                startRemoteSession();
            }
            if (!isPlainRun)
                return;

            const auto &inferiorRunData = std::get<ProcessRunData>(m_startData.inferiorStartData);
            Environment inferiorEnvironment = inferiorRunData.environment;
            if (m_startData.enableHeapDebugging != TriState::Default
                && !inferiorEnvironment.hasKey(Constants::NO_DEBUG_HEAP)) {
                inferiorEnvironment.set(
                    Constants::NO_DEBUG_HEAP,
                    m_startData.enableHeapDebugging == TriState::Enabled ? "0" : "1");
            }
            const bool onHost = true;
            setInferiorEnvironment(m_startData.debuggerRunData.environment, inferiorEnvironment,
                                   onHost);
            QString workingDirectory = inferiorRunData.workingDirectory.path();
            QString executable = inferiorRunData.command.executable().nativePath();
            if (HostOsInfo::isWindowsHost() && gdbExecutable().isLocal()) {
                workingDirectory = winShortPathName(workingDirectory);
                executable = winShortExecutablePath(executable);
            }
            if (!workingDirectory.isEmpty())
                runCommand({"cd " + workingDirectory});
            setExecArguments(inferiorRunData.command);

            runCommand({"-file-exec-and-symbols " + quotedPath(executable),
                       [this](const DebuggerResponse &response) {
                if (response.resultClass != ResultDone) {
                    QString why = response.data["msg"].data();
                    if (!why.endsWith("File format not recognized"))
                        why = Tr::tr("Starting executable failed:") + '\n' + why;
                    emit startFailed(Tr::tr("Failed to Start Application"), why, {});
                    reportEngineSetupFailed();
                    return;
                }

                DebuggerCommand cmd("breakOnMain");
                cmd.arg("tbreak", m_startData.isSet(GdbImplFlag::BreakOnMain));
                if (m_startData.mainFunctionName.isEmpty())
                    cmd.arg("fallback", m_startData.mainFunctionGuess);
                else
                    cmd.arg("name", m_startData.mainFunctionName);
                cmd.callback = [this](const DebuggerResponse &response) {
                    if (response.resultClass == ResultDone) {
                        const QString name = response.data["name"].data();
                        if (!name.isEmpty())
                            m_startData.mainFunctionName = name;
                    }
                    reportEngineSetupOk();

                    m_runCommandPending = true;
                    runCommand({"-exec-run", [this](const DebuggerResponse &response) {
                        m_runCommandPending = false;
                        if (response.resultClass == ResultRunning) {
                            m_inferiorRunning = true;
                            runPostAttachCommands();
                            emit inferiorEvent(InferiorEvent::RunAndInferiorRunOk);
                            if (m_interruptOnceRunning) {
                                m_interruptOnceRunning = false;
                                if (!m_interruptRequested) {
                                    m_interruptRequested = true;
                                    requestInferiorInterrupt();
                                }
                            }
                        } else {
                            emit message(response.data["msg"].data(), LogError);
                            if (m_interruptOnceRunning) {
                                m_interruptOnceRunning = false;
                                const QList<DebuggerCommand> commands = m_onStopCommands;
                                m_onStopCommands.clear();
                                m_onStopWantContinue = false;
                                for (const DebuggerCommand &queuedCommand : commands) {
                                    if (queuedCommand.callback) {
                                        DebuggerResponse failResponse;
                                        failResponse.resultClass = ResultFail;
                                        queuedCommand.callback(failResponse);
                                    }
                                }
                            }
                            emit inferiorEvent(InferiorEvent::EngineRunFailed);
                        }
                    }});
                };
                runCommand(cmd);
            }});
        }});

        if (const auto *attachData = std::get_if<AttachToProcessData>(&m_startData.inferiorStartData)) {
            m_attachPhase = AttachPhase::AwaitingConnect;
            const qint64 pid = attachData->pid.pid();
            if (m_startData.debuggerRunData.command.executable().osType() == OsTypeLinux) {
                // Without privileges, gdb cannot read the executable of a process in another
                // mount namespace through its "target:" sysroot, but /proc/<pid>/exe works.
                runCommand({"-file-exec-and-symbols \"/proc/" + QString::number(pid) + "/exe\""});
            }
            runCommand({"attach " + QString::number(pid),
                       [this](const DebuggerResponse &response) {
                handleLocalAttach(response);
            }});
            runCommand({"print 24"});
            return;
        }

        if (const auto *termData = std::get_if<AttachToTerminalStubData>(&m_startData.inferiorStartData)) {
            m_expectTerminalTrap = true;
            m_attachPhase = AttachPhase::AwaitingConnect;
            const qint64 pid = termData->pid.pid();
            const qint64 mainThreadId = termData->mainThreadId;
            const FilePath executable = termData->executable;
            auto sendAttach = [this, pid, mainThreadId] {
                runCommand({"attach " + QString::number(pid),
                           [this, mainThreadId](const DebuggerResponse &response) {
                    handleTerminalStubAttach(response, mainThreadId);
                }});
            };
            if (HostOsInfo::isWindowsHost()) {
                runCommand({"show version",
                           [this, executable, sendAttach](const DebuggerResponse &response) {
                    handleShowVersion(response);
                    if (m_gdbVersion < 100000) {
                        sendAttach();
                        return;
                    }
                    runCommand({"-file-exec-and-symbols " + quotedPath(executable.nativePath()),
                               [this, sendAttach](const DebuggerResponse &response) {
                        if (response.resultClass == ResultDone)
                            sendAttach();
                        else
                            reportEngineSetupFailed();
                    }});
                }});
            } else {
                sendAttach();
            }
            return;
        }

        if (const auto *remoteData = std::get_if<AttachToRemoteServerData>(&m_startData.inferiorStartData)) {
            if (HostOsInfo::isWindowsHost() && m_startData.isSet(GdbImplFlag::ElfTarget))
                runCommand({"set osabi GNU/Linux"});
            if (!remoteData->remoteExecutable.isEmpty()) {
                // The device's environment is unknown, so the whole run
                // configuration environment is passed on.
                const bool onHost = false;
                setInferiorEnvironment({}, remoteData->remoteEnvironment, onHost);
                setExecArguments(CommandLine(remoteData->remoteExecutable,
                                             remoteData->remoteArguments, CommandLine::Raw));
            }
            // The connect command depends on whether this is QNX's gdb, and a
            // non-stop target on the version. It follows the user's startup
            // commands, which may configure the connection.
            m_remoteStartPending = true;
            return;
        }

        if (const auto *coreData = std::get_if<AttachToCoreData>(&m_startData.inferiorStartData)) {
            if (HostOsInfo::isWindowsHost() && m_startData.isSet(GdbImplFlag::ElfTarget))
                runCommand({"set osabi GNU/Linux"});
            const FilePath coreFile = coreData->coreFile;
            if (coreData->executable.isEmpty()) {
                // Nothing to take the symbols from. Whether the file is a core at
                // all decides what to say.
                runCommand({"show version", [this, coreFile](const DebuggerResponse &response) {
                    handleShowVersion(response);
                    runCommand({targetCoreCommand(coreFile),
                               [this](const DebuggerResponse &response) {
                        if (m_startFailed)
                            return;
                        if (response.resultClass == ResultDone) {
                            reportStartFailed(Tr::tr("Error Loading Symbols"),
                                              Tr::tr("No executable to load symbols from "
                                                     "specified core."),
                                              Key("GdbCoreWithoutExecutable"));
                        } else {
                            reportStartFailed(Tr::tr("Error Loading Core File"),
                                              Tr::tr("The specified file does not appear to "
                                                     "be a core file."),
                                              Key("GdbNotACoreFile"));
                        }
                    }});
                }});
                return;
            }
            runCommand({"-file-exec-file " + quotedPath(coreData->executable.nativePath())});
            runCommand({"-file-symbol-file " + quotedPath(coreData->executable.nativePath()),
                       [this, coreFile](const DebuggerResponse &response) {
                if (m_startFailed)
                    return;
                if (response.resultClass != ResultDone) {
                    reportStartFailed(
                        Tr::tr("Failed to Start Application"),
                        Tr::tr("No symbols found in the core file \"%1\".")
                                .arg(coreFile.toUserOutput())
                            + ' '
                            + Tr::tr("This can be caused by a path length limitation "
                                     "in the core file.")
                            + ' '
                            + Tr::tr("Try to specify the binary in "
                                     "Debug > Start Debugging > Load Core File."),
                        Key("GdbCoreWithoutSymbols"));
                    return;
                }
                runCommand({targetCoreCommand(coreFile),
                           [this, coreFile](const DebuggerResponse &response) {
                    if (m_startFailed)
                        return;
                    emit inferiorEvent(InferiorEvent::RunOkAndInferiorUnrunnable);
                    // What can be read of the memory is still worth looking at.
                    if (response.resultClass != ResultDone) {
                        emit message(Tr::tr("Attach to core \"%1\" failed:")
                                             .arg(coreFile.toUserOutput())
                                         + '\n' + response.data["msg"].data() + '\n'
                                         + Tr::tr("Continuing nevertheless."),
                                     StatusBar);
                    }
                }});
            }});
            return;
        }
    });
    connect(&m_gdbProc, &Process::readyReadStandardOutput, this, [this] {
        restartWatchdog();
        m_debuginfodDownloadInProgress = false;
        m_inbuffer += m_gdbProc.readAllStandardOutput();
        int newline;
        while ((newline = m_inbuffer.indexOf('\n')) >= 0) {
            QString line = m_inbuffer.left(newline);
            m_inbuffer.remove(0, newline + 1);
            if (line.endsWith('\r'))
                line.chop(1);
            handleOutputLine(line);
        }
    });
    connect(&m_gdbProc, &Process::readyReadStandardError, this, [this] {
        emit message(m_gdbProc.readAllStandardError(), LogError);
    });
    connect(&m_gdbProc, &Process::done, this, [this] {
        m_watchdog.stop();
        m_outputCollector.shutdown();
        if (m_gdbProc.result() == ProcessResult::StartFailed) {
            const FilePath workingDirectory = m_gdbProc.workingDirectory();
            const QString why
                = !workingDirectory.isEmpty() && !workingDirectory.isReadableDir()
                      ? Tr::tr("The working directory \"%1\" is not usable.")
                            .arg(workingDirectory.toUserOutput())
                      : m_gdbProc.errorString();
            emit startFailed(Tr::tr("Adapter Start Failed"),
                             Tr::tr("Unable to start GDB \"%1\": %2")
                                 .arg(m_gdbProc.commandLine().executable().toUserOutput(), why),
                             {});
        }
        if (!m_engineSetupReported)
            reportEngineSetupFailed();
        // Before the process result: that one is what a caller deriving the
        // shutdown itself acts on, and it must not arrive first.
        if (m_shuttingDown)
            emit inferiorEvent(InferiorEvent::EngineShutdownFinished);
        emit engineProcessFinished(m_gdbProc.resultData());
    });
    connect(&m_outputCollector, &OutputCollector::byteDelivery, this, [this](const QByteArray &ba) {
        const QString text = m_outputDecoder.decode(ba);
        if (isTerminateMessage(text))
            m_sawTerminateMessage = true;
        emit message(text, AppStuff);
    });
    connect(&m_outputCollector, &OutputCollector::errorByteDelivery,
            this, [this](const QByteArray &ba) {
        emit message(m_errorDecoder.decode(ba), AppError);
    });
}

GdbImpl::~GdbImpl()
{
    if (m_gdbProc.isRunning())
        m_gdbProc.write("kill\r\n");
}

bool GdbImpl::usesOutputCollector() const
{
    return std::holds_alternative<ProcessRunData>(m_startData.inferiorStartData)
           && gdbExecutable().isLocal();
}

FilePath GdbImpl::gdbExecutable() const
{
    return m_startData.debuggerRunData.command.executable();
}

bool GdbImpl::usesTargetAsync() const
{
    return m_startData.isSet(GdbImplFlag::ForceTargetAsync)
           || std::holds_alternative<AttachToRemoteServerData>(m_startData.inferiorStartData);
}

void GdbImpl::setInferiorEnvironment(const Environment &base, const Environment &environment,
                                     bool onHost)
{
    const bool shortenPath = onHost && HostOsInfo::isWindowsHost();
    bool pathInDiff = false;
    for (const EnvironmentItem &item : base.diff(environment)) {
        // A Windows gdb spells the variable PATH, whatever the case it came in.
        const bool isWindowsPath = shortenPath
                                   && item.name.compare("path", Qt::CaseInsensitive) == 0;
        pathInDiff = pathInDiff || isWindowsPath;
        const QString name = isWindowsPath ? "PATH" : item.name;
        if (item.operation == EnvironmentItem::Unset
                || item.operation == EnvironmentItem::SetDisabled) {
            runCommand({"unset environment " + name});
        } else {
            if (name != item.name)
                runCommand({"unset environment " + item.name});
            const QString value = isWindowsPath ? winShortPathList(item.value) : item.value;
            runCommand({"-gdb-set environment " + name + '=' + value});
        }
    }
    // An unchanged PATH is not in the diff, and gdb would hand its own long one on.
    if (shortenPath && !pathInDiff && environment.hasKey("PATH")) {
        const QString path = environment.value("PATH");
        const QString shortPath = winShortPathList(path);
        if (shortPath != path)
            runCommand({"-gdb-set environment PATH=" + shortPath});
    }
}

void GdbImpl::setExecArguments(const CommandLine &command)
{
    if (command.executable().osType() == OsTypeWindows) {
        // windows-nat passes the string to CreateProcess, whose CRT does the quoting.
        if (!command.arguments().isEmpty())
            runCommand({"-exec-arguments " + command.arguments()});
        return;
    }
    const QString rawArguments = command.arguments();
    const QString errorChannel = usesOutputCollector() ? m_outputCollector.errorServerName()
                                                       : QString();
    runCommand({"-gdb-show startup-with-shell",
                [this, rawArguments, errorChannel](const DebuggerResponse &response) {
        const bool withShell = response.resultClass == ResultDone
                               && response.data["value"].data() == "on";
        // The startup shell takes the string as it is. Without one, gdb before
        // 17 splits the arguments at whitespace and keeps quotes and
        // backslashes as they are.
        QStringList allArguments;
        if (withShell) {
            allArguments = {rawArguments};
        } else {
            ProcessArgs::SplitError error = ProcessArgs::SplitOk;
            const QStringList arguments
                = ProcessArgs::splitArgs(rawArguments, OsTypeLinux, false, &error);
            if (error != ProcessArgs::SplitOk) {
                emit message(Tr::tr("Cannot split the arguments \"%1\".").arg(rawArguments),
                             LogWarning);
                allArguments = {rawArguments};
            } else {
                allArguments = m_gdbVersion >= 170000
                    ? Utils::transform(arguments, &GdbMi::quoteCString) : arguments;
            }
        }
        // Route the inferior's stderr to a separate channel so it can be shown
        // with error formatting (QTCREATORBUG-14675). Only gdb's startup shell
        // applies the redirection, without it the inferior would get it as
        // arguments.
        if (withShell && !errorChannel.isEmpty())
            allArguments += "2> " + GdbMi::quoteCString(errorChannel);
        allArguments.removeAll(QString());
        if (!allArguments.isEmpty())
            runCommand({"-exec-arguments " + allArguments.join(' ')});
    }});
}

void GdbImpl::start()
{
    if (usesOutputCollector()) {
        if (m_outputCollector.listen()) {
            CommandLine gdbCommand = m_gdbProc.commandLine();
            gdbCommand.addArg("--tty=" + m_outputCollector.serverName());
            m_gdbProc.setCommand(gdbCommand);
        } else {
            emit message(QString("GdbImpl: cannot set up communication with the child process: %1")
                             .arg(m_outputCollector.errorString()), LogError);
        }
    }
    m_gdbProc.start();
}

void GdbImpl::handleLocalAttach(const DebuggerResponse &response)
{
    if (m_startFailed) {
        m_attachPhase = AttachPhase::Idle;
        return;
    }
    const bool stoppedAlready = (m_attachPhase == AttachPhase::Stopped);
    m_attachPhase = AttachPhase::Idle;
    if (stoppedAlready)
        return;
    if (response.resultClass == ResultDone || response.resultClass == ResultRunning) {
        // gdb stops the inferior to attach to it, so that is what is reported;
        // resuming is what the run asked for, or the user's next command.
        m_inferiorRunning = false;
        runPostAttachCommands();
        const bool resume = m_startData.isSet(GdbImplFlag::ContinueAfterAttach);
        emit inferiorEvent(resume ? InferiorEvent::RunAndInferiorStopOkAndResuming
                                  : InferiorEvent::RunAndInferiorStopOk);
        if (resume)
            continueAfterAttach();
    } else {
        if (isPtraceRefusal(response.data["msg"].data())) {
            emit startFailed(Tr::tr("Debugger Error"), msgPtraceRefused(false),
                             Key("GdbPtraceRefusedAttach"));
        }
        emit inferiorEvent(InferiorEvent::EngineIll);
    }
}

void GdbImpl::handleTerminalStubAttach(const DebuggerResponse &response, qint64 mainThreadId)
{
    if (m_startFailed) {
        m_attachPhase = AttachPhase::Idle;
        return;
    }
    if (response.resultClass != ResultDone && response.resultClass != ResultRunning) {
        m_attachPhase = AttachPhase::Idle;
        if (isPtraceRefusal(response.data["msg"].data())) {
            emit startFailed(Tr::tr("Debugger Error"), msgPtraceRefused(true),
                             Key("GdbPtraceRefusedTerminalAttach"));
        }
        emit inferiorEvent(InferiorEvent::EngineIll);
        return;
    }
    if (HostOsInfo::isWindowsHost()) {
        m_attachPhase = AttachPhase::Idle;
        QString errorMessage;
        if (!winResumeThread(mainThreadId, &errorMessage)) {
            emit message("Inferior attached, unable to resume thread "
                         + QString::number(mainThreadId) + ": " + errorMessage, LogWarning);
        }
        emit inferiorEvent(InferiorEvent::RunAndInferiorStopOkAndResuming);
        runRunRequestCommand("-exec-continue");
        return;
    }
    if (m_attachPhase == AttachPhase::AwaitingConnect) {
        m_attachPhase = AttachPhase::Stopped;
        emit inferiorEvent(InferiorEvent::RunAndInferiorStopOkAndResuming);
        continueAfterAttach();
    }
}

void GdbImpl::handleShowVersion(const DebuggerResponse &response)
{
    if (response.resultClass != ResultDone)
        return;
    int gdbBuildVersion = -1;
    bool isMacGdb = false;
    extractGdbVersion(response.consoleStreamOutput,
                      &m_gdbVersion, &gdbBuildVersion, &isMacGdb, &m_isQnxGdb);
}

void GdbImpl::checkTargetReverseSupport()
{
    runCommand({"show remote reverse-continue-packet", [this](const DebuggerResponse &response) {
        if (response.consoleStreamOutput.contains("currently enabled"))
            emit targetHasReverseHistory();
    }});
}

void GdbImpl::startRemoteSession()
{
    // In all-stop mode gdb steps over a breakpoint with all other threads
    // stopped. If the stepped thread blocks, e.g. on a futex held by one of
    // them, the step never finishes and the inferior cannot be interrupted.
    // A non-stop target lets gdb use displaced stepping instead, while the
    // MI keeps presenting all-stop.
    m_targetNonStop = m_startData.isSet(GdbImplFlag::TargetNonStop) && m_gdbVersion >= 120000;
    if (m_targetNonStop)
        runCommand({"maint set target-non-stop on"});
    const auto &remoteData = std::get<AttachToRemoteServerData>(m_startData.inferiorStartData);
    if (remoteData.symbolFile.isEmpty()) {
        connectToRemoteTarget();
        return;
    }
    runCommand({"-file-exec-and-symbols " + quotedPath(remoteData.symbolFile.nativePath()),
                [this](const DebuggerResponse &response) {
        // The target can be debugged without symbols, if poorly.
        if (response.resultClass != ResultDone)
            emit message(response.data["msg"].data(), StatusBar);
        connectToRemoteTarget();
    }});
}

QString GdbImpl::targetCoreCommand(const FilePath &coreFile) const
{
    // Before gdb 16, the quotes become part of the file name.
    return "target core "
           + (m_gdbVersion >= 160000 ? quotedPath(coreFile.nativePath())
                                     : coreFile.nativePath());
}

void GdbImpl::connectToRemoteTarget()
{
    const auto &remoteData = std::get<AttachToRemoteServerData>(m_startData.inferiorStartData);
    const bool needsFollowUp = remoteData.attachPid.isValid()
                               || !remoteData.remoteExecutable.isEmpty();
    if (!needsFollowUp)
        m_attachPhase = AttachPhase::AwaitingConnect;
    const QLatin1String connectCommand = m_isQnxGdb ? QLatin1String("target qnx ")
                                         : needsFollowUp
                                             ? QLatin1String("target extended-remote ")
                                             : QLatin1String("target remote ");
    runCommand({connectCommand + remoteData.channel, [this](const DebuggerResponse &response) {
        handleTargetRemote(response);
    }});
}

void GdbImpl::handleRemoteConnectFailed(const DebuggerResponse &response)
{
    const QString why = response.data["msg"].data();
    if (m_targetNonStop && why.contains("does not support non-stop")) {
        m_targetNonStop = false;
        m_retriedWithoutTargetNonStop = true;
        emit message("REMOTE DOES NOT SUPPORT NON-STOP, RETRYING IN ALL-STOP MODE", LogMisc);
        runCommand({"maint set target-non-stop off"});
        connectToRemoteTarget();
        return;
    }
    if (!m_retriedWithoutTargetNonStop) {
        reportRemoteSetupFailed(Tr::tr("Connecting to remote server failed:\n%1").arg(why));
        return;
    }
    // Some servers, like qemu-user, do not take a second connection.
    reportRemoteSetupFailed(
        Tr::tr("Connecting to remote server failed:\n%1").arg(why) + "\n\n"
            + Tr::tr("The server does not support non-stop mode and did not accept "
                     "a second connection without it. Turn off \"%1\" in the GDB "
                     "settings to connect in all-stop mode right away.")
                  .arg(m_startData.nonStopSettingLabel));
}

void GdbImpl::reportRemoteSetupFailed(const QString &text)
{
    emit startFailed(Tr::tr("Failed to Start Application"), text, {});
    emit inferiorEvent(InferiorEvent::EngineIll);
}

void GdbImpl::handleTargetRemote(const DebuggerResponse &response)
{
    const auto &remoteData = std::get<AttachToRemoteServerData>(m_startData.inferiorStartData);
    if (!remoteData.attachPid.isValid() && remoteData.remoteExecutable.isEmpty()) {
        const bool stoppedAlready = (m_attachPhase == AttachPhase::Stopped);
        m_attachPhase = AttachPhase::Idle;
        if (response.resultClass != ResultDone) {
            if (!stoppedAlready)
                handleRemoteConnectFailed(response);
            return;
        }
        for (const QString &command : m_startData.userCommands.afterConnect)
            runCommand({command, DebuggerCommand::NativeCommand});
        runPostAttachCommands();
        checkTargetReverseSupport();
        // The server handed the inferior over stopped, and a target that is
        // loaded already is resumed rather than run.
        const bool resume = m_startData.isSet(GdbImplFlag::ContinueInsteadOfRun);
        if (!stoppedAlready) {
            emit inferiorEvent(resume ? InferiorEvent::RunAndInferiorStopOkAndResuming
                                      : InferiorEvent::RunAndInferiorStopOk);
        }
        if (resume)
            continueAfterAttach();
        return;
    }

    if (response.resultClass != ResultDone) {
        handleRemoteConnectFailed(response);
        return;
    }
    for (const QString &command : m_startData.userCommands.afterConnect)
        runCommand({command, DebuggerCommand::NativeCommand});
    runPostAttachCommands();
    checkTargetReverseSupport();
    if (remoteData.attachPid.isValid()) {
        m_attachPhase = AttachPhase::AwaitingConnect;
        runCommand({"attach " + QString::number(remoteData.attachPid.pid()),
                   [this](const DebuggerResponse &response) {
            handleExtendedRemoteAttach(response);
        }});
    } else {
        QString command;
        if (m_isQnxGdb)
            command = "set nto-executable " + remoteData.remoteExecutable.nativePath();
        else
            command = "-gdb-set remote exec-file " + remoteData.remoteExecutable.nativePath();
        runCommand({command, [this](const DebuggerResponse &response) {
            handleExtendedRemoteAttach(response);
        }});
    }
}

void GdbImpl::continueAfterAttach()
{
    if (m_attachPhase == AttachPhase::Continuing)
        return;
    m_attachPhase = AttachPhase::Continuing;
    // The stub holds the inferior in a job-control stop. Attaching to that
    // queues a SIGSTOP which gdb does not consume, so the inferior stops again
    // as soon as it runs, and every time gdb passes the signal on. A SIGCONT
    // discards pending stop signals, but only one generated before the resume.
    // The stub's own one would come too late, so gdb sends it while it still
    // holds the inferior.
    const auto *termData = std::get_if<AttachToTerminalStubData>(&m_startData.inferiorStartData);
    if (termData && !HostOsInfo::isWindowsHost()) {
        runCommand({QString("python import os, signal; os.kill(%1, signal.SIGCONT)")
                        .arg(termData->pid.pid())});
    }
    runCommand({"-exec-continue", [this](const DebuggerResponse &response) {
        m_attachPhase = AttachPhase::Idle;
        if (response.resultClass == ResultRunning) {
            m_inferiorRunning = true;
            emit inferiorEvent(InferiorEvent::RunOk);
        } else {
            emit inferiorEvent(InferiorEvent::RunFailed);
        }
    }});
}

void GdbImpl::handleExtendedRemoteAttach(const DebuggerResponse &response)
{
    const auto &remoteData = std::get<AttachToRemoteServerData>(m_startData.inferiorStartData);
    if (response.resultClass != ResultDone) {
        const QString why = response.data["msg"].data();
        reportRemoteSetupFailed(remoteData.attachPid.isValid()
                                    ? Tr::tr("Attaching to the remote process failed:\n%1").arg(why)
                                    : Tr::tr("Setting the remote executable failed:\n%1").arg(why));
        return;
    }
    if (remoteData.attachPid.isValid()) {
        if (m_attachPhase != AttachPhase::AwaitingConnect)
            return;
        m_attachPhase = AttachPhase::Stopped;
        emit inferiorEvent(InferiorEvent::RunAndInferiorStopOkAndResuming);
        continueAfterAttach();
    } else {
        m_runCommandPending = true;
        runCommand({"-exec-run", [this](const DebuggerResponse &response) {
            m_runCommandPending = false;
            if (response.resultClass == ResultRunning) {
                m_inferiorRunning = true;
                emit inferiorEvent(InferiorEvent::RunAndInferiorRunOk);
            } else {
                emit inferiorEvent(InferiorEvent::EngineRunFailed);
            }
        }});
    }
}

void GdbImpl::shutdownInferior(ShutdownMode mode)
{
    // NeedsFullStop, not NeedsTemporaryStop: gdb takes neither command while
    // the inferior runs, and there is nothing left to continue afterwards.
    runCommand({mode == ShutdownMode::Detach ? QLatin1String("detach") : QLatin1String("kill"),
               DebuggerCommand::NativeCommand | DebuggerCommand::NeedsFullStop,
               [this](const DebuggerResponse &) {
        emit inferiorEvent(InferiorEvent::ShutdownFinished);
    }});
}

void GdbImpl::shutdownEngine()
{
    if (!m_gdbProc.isRunning()) {
        emit inferiorEvent(InferiorEvent::EngineShutdownFinished);
        return;
    }
    if (m_startData.isSet(GdbImplFlag::ExitMonitorAtClose))
        runCommand({"monitor exit", DebuggerCommand::NativeCommand});
    m_shuttingDown = true;
    runCommand({"-gdb-exit", [this](const DebuggerResponse &response) {
        if (response.resultClass != ResultExit)
            m_gdbProc.kill();
    }});
}

static QString parseTemporaryBreakpointNumber(const QString &consoleStreamOutput)
{
    static const QRegularExpression re("Temporary breakpoint (\\d+) at ");
    QRegularExpressionMatchIterator it = re.globalMatch(consoleStreamOutput);
    QRegularExpressionMatch match;
    while (it.hasNext())
        match = it.next();
    return match.hasMatch() ? match.captured(1) : QString();
}

static bool resumesInferior(ExecutionCommand command)
{
    switch (command) {
    case ExecutionCommand::Continue:
    case ExecutionCommand::StepOver:
    case ExecutionCommand::StepIn:
    case ExecutionCommand::StepOut:
    case ExecutionCommand::Return:
    case ExecutionCommand::RunToLine:
    case ExecutionCommand::RunToFunction:
    case ExecutionCommand::JumpToLine:
    case ExecutionCommand::ResetInferior:
        return true;
    case ExecutionCommand::Interrupt:
    case ExecutionCommand::Detach:
    case ExecutionCommand::Abort:
    case ExecutionCommand::RecordReverse:
    case ExecutionCommand::RepeatLastCommand:
        break;
    }
    return false;
}

static QString withDirection(bool reverse, const char *command)
{
    QString result = QLatin1String(command);
    if (reverse)
        result += QLatin1String(" --reverse");
    return result;
}

void GdbImpl::execute(const ExecutionRequest &request)
{
    if (resumesInferior(request.command))
        setTokenBarrier();

    switch (request.command) {
    case ExecutionCommand::Continue:
        if (m_startData.isSet(GdbImplFlag::NativeMixedDebugging) && request.currentFrameIsQml)
            runRunRequestCommand("executeContinue");
        else
            runRunRequestCommand(withDirection(request.reverse, "-exec-continue"));
        break;
    case ExecutionCommand::Interrupt:
        if (!m_inferiorRunning && !m_runCommandPending) {
            emit inferiorEvent(InferiorEvent::StopOk);
            break;
        }
        // Whoever asked for a pending interrupt first, this stop is the
        // engine's and must not be undone behind its back.
        m_temporaryStopRequested = false;
        if (!m_inferiorRunning) {
            m_interruptOnceRunning = true;
            break;
        }
        m_interruptRequested = true;
        requestInferiorInterrupt();
        break;
    case ExecutionCommand::StepOver:
        if (m_startData.isSet(GdbImplFlag::NativeMixedDebugging) && !request.flag) {
            if (request.currentFrameIsQml) {
                runRunRequestCommand("executeNext");
                break;
            }
            // A step over in C++ goes through the dumpers: standing in the
            // metacall trampolines a C++ method was called from QML through,
            // the next line of the program is back in QML.
            if (!request.reverse) {
                runRunRequestCommand("executeNativeMixedNext");
                break;
            }
        }
        if (request.flag) {
            runRunRequestCommand(withDirection(request.reverse, "-exec-next-instruction"));
        } else {
            runRunRequestCommand(withDirection(request.reverse, "-exec-next"), 0,
                                 withDirection(request.reverse, "-exec-next-instruction"));
        }
        break;
    case ExecutionCommand::StepIn:
        if (m_startData.isSet(GdbImplFlag::NativeMixedDebugging) && request.currentFrameIsQml && !request.flag) {
            runRunRequestCommand("executeStep");
        } else if (!request.flag) {
            if (m_startData.isSet(GdbImplFlag::NativeMixedDebugging))
                runCommand({"armInterpreterStepIn"});
            runRunRequestCommand(withDirection(request.reverse, "-exec-step"), 0,
                                 withDirection(request.reverse, "-exec-step-instruction"));
        } else {
            runRunRequestCommand(withDirection(request.reverse, "-exec-step-instruction"));
        }
        break;
    case ExecutionCommand::StepOut:
        if (m_startData.isSet(GdbImplFlag::NativeMixedDebugging) && request.currentFrameIsQml)
            runRunRequestCommand("executeStepOut");
        else if (m_startData.isSet(GdbImplFlag::NativeMixedDebugging))
            runRunRequestCommand("executeNativeMixedStepOut");
        else
            runRunRequestCommand(withDirection(request.reverse, "-exec-finish"));
        break;
    case ExecutionCommand::Return:
        emit inferiorEvent(InferiorEvent::RunRequested);
        runCommand({"-exec-return", [this](const DebuggerResponse &response) {
            if (response.resultClass == ResultDone) {
                m_inferiorRunning = false;
                emit inferiorEvent(InferiorEvent::StopOk);
            } else {
                emit inferiorEvent(InferiorEvent::RunFailed);
            }
        }});
        break;
    case ExecutionCommand::Detach:
        runCommand({"detach", DebuggerCommand::NativeCommand,
                   [this](const DebuggerResponse &) {
            emit inferiorDone({0, InferiorExitStatus::Detached});
        }});
        break;
    case ExecutionCommand::ResetInferior:
        // The inferior that comes back has nothing to do with what the runtime
        // said about the one being killed, and it reports no stop of its own.
        m_sawTerminateMessage = false;
        for (const QString &command : m_startData.userCommands.forReset) {
            runCommand({command, DebuggerCommand::NativeCommand
                                     | DebuggerCommand::NeedsTemporaryStop});
        }
        runCommand({"kill", DebuggerCommand::NativeCommand});
        if (const auto *inferiorRunData = std::get_if<ProcessRunData>(&m_startData.inferiorStartData);
                inferiorRunData && !inferiorRunData->command.executable().isEmpty()) {
            runRunRequestCommand("-exec-run");
        }
        break;
    case ExecutionCommand::Abort:
        m_gdbProc.kill();
        break;
    case ExecutionCommand::RunToLine:
        runOwnBreakpointCommand("tbreak " + breakLocation(request.context, gdbExecutable()),
                                [this](const DebuggerResponse &response) {
            registerInternalBreakpointNumber(
                parseTemporaryBreakpointNumber(response.consoleStreamOutput));
        });
        runRunRequestCommand("continue", DebuggerCommand::NativeCommand);
        break;
    case ExecutionCommand::RunToFunction: {
        const bool qualified = request.exactName && m_gdbVersion >= 100000;
        runOwnBreakpointCommand(QString("-break-insert -t ")
                                    + (qualified ? "--qualified " : "")
                                    + request.functionName,
                                [this](const DebuggerResponse &response) {
            registerInternalBreakpointNumber(response.data["bkpt"]["number"].data());
        });
        runRunRequestCommand("-exec-continue");
        break;
    }
    case ExecutionCommand::JumpToLine: {
        // The two commands disagree about what the location may resolve to: the
        // temporary breakpoint takes one location per template instantiation,
        // while "jump" refuses that as ambiguous - and the breakpoint would stay
        // behind to fire as a stop nobody asked for. Insert it disabled, so that
        // a resume arriving before the reply cannot hit it either, and let the
        // reply decide: "<MULTIPLE>" is how every gdb that can be met here
        // spells more than one location.
        const QString location = breakLocation(request.context, gdbExecutable());
        runOwnBreakpointCommand("-break-insert -t -d "
                                    + miBreakLocation(request.context, gdbExecutable()),
                                [this, location](const DebuggerResponse &response) {
            const GdbMi bkpt = response.data["bkpt"];
            const QString number = bkpt["number"].data();
            if (bkpt["addr"].data() == "<MULTIPLE>") {
                runCommand({"-break-delete " + number});
                emit message("GdbImpl: cannot jump to " + location
                             + ", it resolves to several locations", LogError);
                return;
            }
            runCommand({"-break-enable " + number});
            registerInternalBreakpointNumber(number);
            runRunRequestCommand("jump " + location);
        });
        break;
    }
    case ExecutionCommand::RecordReverse:
        runCommand({request.flag ? QLatin1String("record full")
                                 : QLatin1String("record stop")});
        break;
    case ExecutionCommand::RepeatLastCommand:
        if (!m_lastDebuggableCommand.function.isEmpty())
            runCommand(m_lastDebuggableCommand);
        break;
    }
}

static QString reverseBacktrace(const QString &trace)
{
    static const QRegularExpression threadPattern(R"(Thread \d+ \(Thread )");
    QTC_CHECK(threadPattern.isValid());

    if (!trace.contains(threadPattern))
        return trace;

    const QStringView traceView{trace};
    QList<QStringView> threadTraces;
    const auto traceSize = traceView.size();
    for (qsizetype pos = 0; pos < traceSize; ) {
        auto nextThreadPos = traceView.indexOf(threadPattern, pos + 1);
        if (nextThreadPos == -1)
            nextThreadPos = traceSize;
        threadTraces.append(traceView.sliced(pos, nextThreadPos - pos));
        pos = nextThreadPos;
    }

    QString result;
    result.reserve(traceSize);
    for (auto it = threadTraces.crbegin(), end = threadTraces.crend(); it != end; ++it) {
        result += *it;
        if (result.endsWith('\n'))
            result += '\n';
    }
    return result;
}

// Adds the fields fetchThreadStops reports for a thread to what -thread-info
// says about it.
GdbMi withThreadStops(const GdbMi &threadInfo, const GdbMi &stops)
{
    if (stops.childCount() == 0)
        return threadInfo;
    QHash<QString, GdbMi> stopById;
    for (const GdbMi &stop : stops)
        stopById.insert(stop["id"].data(), stop);
    GdbMi result;
    result.m_type = threadInfo.type();
    result.m_name = threadInfo.name();
    for (const GdbMi &child : threadInfo) {
        if (child.name() != "threads") {
            result.addChild(child);
            continue;
        }
        GdbMi threads;
        threads.m_type = child.type();
        threads.m_name = child.name();
        for (const GdbMi &thread : child) {
            GdbMi merged = thread;
            if (const auto it = stopById.constFind(thread["id"].data()); it != stopById.cend()) {
                for (const GdbMi &field : *it) {
                    if (field.name() != "id")
                        merged.addChild(field);
                }
            }
            threads.addChild(merged);
        }
        result.addChild(threads);
    }
    return result;
}

void GdbImpl::refresh(const RefreshRequest &request)
{
    const quint64 requestId = request.requestId;
    switch (request.kind) {
    case RefreshKind::FullBacktrace: {
        DebuggerCommand cmd("thread apply all bt full",
                            DebuggerCommand::NeedsTemporaryStop | DebuggerCommand::ConsoleCommand);
        cmd.callback = [this, requestId](const DebuggerResponse &response) {
            if (response.resultClass != ResultDone)
                return;
            emit refreshDataReceived(requestId, RefreshKind::FullBacktrace,
                                     GdbMi::makeConst({},
                                                      reverseBacktrace(response.consoleStreamOutput)
                                                          + response.logStreamOutput));
        };
        runCommand(cmd);
        return;
    }
    case RefreshKind::Locals: {
        DebuggerCommand cmd("fetchVariables");
        const DumperOptions &options = request.dumperOptions;
        cmd.arg("fancy", options.useDebuggingHelpers);
        cmd.arg("autoderef", request.autoDerefPointers);
        cmd.arg("dyntype", options.useDynamicType);
        cmd.arg("qobjectnames", options.showQObjectNames);
        cmd.arg("allscopes", options.showVariablesFromAllScopes);
        cmd.arg("timestamps", options.logTimeStamps);
        cmd.arg("stringcutoff", options.maximalStringLength);
        cmd.arg("displaystringlimit", options.displayStringLimit);
        cmd.arg("qtversion", m_startData.qtVersion);
        cmd.arg("qtnamespace", m_startData.qtNamespace);
        cmd.arg("passexceptions", qtcEnvironmentVariableIsSet("QTC_DEBUGGER_PYTHON_VERBOSE"));
        cmd.arg("resultvarname", m_resultVarName);
        cmd.arg("partialvar", request.partialVariable);
        cmd.arg("uninitialized", request.uninitializedVariables);
        cmd.arg("context", request.context);
        cmd.arg("nativemixed", m_startData.isSet(GdbImplFlag::NativeMixedDebugging));
        cmd.arg("allowinferiorcalls", request.allowInferiorCalls);
        cmd.arg("expanded", request.expandedForDumpers());
        cmd.arg("typeformats", request.typeFormats);
        cmd.arg("formats", request.individualFormats);
        cmd.arg("formattypes", request.formatTypes);
        cmd.arg("watchers", request.watchers);

        m_lastDebuggableCommand = cmd;
        m_lastDebuggableCommand.arg("passexceptions", true);

        cmd.callback = [this, requestId](const DebuggerResponse &response) {
            emit refreshDataReceived(requestId, RefreshKind::Locals, response.data);
        };
        runCommand(cmd);
        return;
    }
    case RefreshKind::FullStack: {
        DebuggerCommand cmd("fetchStack");
        cmd.arg("limit", request.stackDepthLimit);
        cmd.arg("nativemixed", m_startData.isSet(GdbImplFlag::NativeMixedDebugging));
        cmd.callback = [this, requestId](const DebuggerResponse &response) {
            emit refreshDataReceived(requestId, RefreshKind::FullStack, response.data);
        };
        runCommand(cmd);
        return;
    }
    case RefreshKind::Threads: {
        // Asked first, so that the threads are reported as early as without it.
        // gdb answers in order, unless the dumpers hold the question back.
        const auto stops = std::make_shared<GdbMi>();
        DebuggerCommand cmd("fetchThreadStops");
        cmd.callback = [stops](const DebuggerResponse &response) {
            *stops = response.data["threads"];
        };
        runCommand(cmd);
        runCommand({"-thread-info", [this, requestId, stops](const DebuggerResponse &response) {
            emit refreshDataReceived(requestId, RefreshKind::Threads,
                                     response.resultClass == ResultDone
                                         ? withThreadStops(response.data, *stops)
                                         : response.data);
        }});
        return;
    }
    case RefreshKind::QmlStack: {
        DebuggerCommand cmd("fetchStack");
        cmd.arg("limit", request.stackDepthLimit);
        cmd.arg("nativemixed", m_startData.isSet(GdbImplFlag::NativeMixedDebugging));
        cmd.arg("extraqml", true);
        cmd.callback = [this, requestId](const DebuggerResponse &response) {
            emit refreshDataReceived(requestId, RefreshKind::FullStack, response.data);
        };
        runCommand(cmd);
        return;
    }
    case RefreshKind::Registers: {
        if (m_registerNamesListed) {
            fetchRegisterValues(requestId);
            return;
        }
        DebuggerCommand cmd("maintenance print register-groups");
        cmd.callback = [this, requestId](const DebuggerResponse &response) {
            if (response.resultClass == ResultDone) {
                m_registerNamesListed = true;
                const QStringList lines = response.consoleStreamOutput.split('\n');
                for (int i = 1; i < lines.size(); ++i) {
                    const QStringList parts = lines.at(i).split(' ', Qt::SkipEmptyParts);
                    if (parts.size() < 6)
                        continue;
                    RegisterInfo info;
                    info.name = parts.at(0);
                    info.size = parts.at(4).toInt();
                    info.reportedType = parts.at(5);
                    if (parts.size() > 6)
                        info.groups = parts.at(6).split(',', Qt::SkipEmptyParts);
                    m_registerInfoByNumber[parts.at(1).toInt()] = info;
                }
            }
            fetchRegisterValues(requestId);
        };
        runCommand(cmd);
        return;
    }
    case RefreshKind::Modules: {
        DebuggerCommand cmd("info shared", DebuggerCommand::NeedsTemporaryStop);
        cmd.callback = [this, requestId](const DebuggerResponse &response) {
            handleModulesList(requestId, response);
        };
        runCommand(cmd);
        return;
    }
    case RefreshKind::PeripheralRegisters: {
        for (const quint64 requestedAddress : request.addresses) {
            DebuggerCommand cmd("x/1u 0x" + QString::number(requestedAddress, 16));
            cmd.callback = [this, requestId](const DebuggerResponse &response) {
                if (response.resultClass != ResultDone)
                    return;
                static const QRegularExpression re(
                    "^(0x[0-9A-Fa-f]+)(?:\\s<[^>]*>)?:\\t(\\d+)\\n$");
                const QRegularExpressionMatch m = re.match(response.consoleStreamOutput);
                if (!m.hasMatch())
                    return;
                bool addressOk = false;
                bool valueOk = false;
                const quint64 address = m.captured(1).toULongLong(&addressOk, 16);
                const quint64 value = m.captured(2).toULongLong(&valueOk, 10);
                if (!addressOk || !valueOk)
                    return;
                GdbMi result;
                result.m_type = GdbMi::Tuple;
                result.addConst("address", QString::number(address));
                result.addConst("value", QString::number(value));
                emit refreshDataReceived(requestId, RefreshKind::PeripheralRegisters, result);
            };
            runCommand(cmd);
        }
        return;
    }
    case RefreshKind::SourceFiles: {
        DebuggerCommand cmd("-file-list-exec-source-files",
                            DebuggerCommand::NeedsTemporaryStop);
        cmd.callback = [this, requestId](const DebuggerResponse &response) {
            if (response.resultClass != ResultDone)
                return;
            GdbMi result;
            result.m_type = GdbMi::List;
            for (const GdbMi &item : response.data["files"]) {
                const QString file = item["file"].data();
                if (file.endsWith("<built-in>"))
                    continue;
                const GdbMi fullName = item["fullname"];
                GdbMi entry;
                entry.m_type = GdbMi::Tuple;
                entry.addConst("file", file);
                if (fullName.isValid())
                    entry.addConst("fullname", fullName.data());
                result.addChild(entry);
            }
            emit refreshDataReceived(requestId, RefreshKind::SourceFiles, result);
        };
        runCommand(cmd);
        return;
    }
    case RefreshKind::AllSymbols:
        runCommand({"sharedlibrary .*"});
        return;
    case RefreshKind::StackSymbols:
        runCommand({"sharedlibrary " + dotEscape(request.path.path())});
        return;
    case RefreshKind::DebuggingHelpers: {
        QString function = "reloadDumpers";
        if (m_startData.pipeDumperScripts) {
            const Result<QStringList> typeModules = pipeDumperScripts(DumperPipe::Reload);
            if (typeModules) {
                runCommand({"python theDumper.dumpermodules = [" + typeModules->join(',')
                            + "]"});
            } else {
                emit message(Tr::tr("Cannot send the dumpers to gdb: %1").arg(typeModules.error()),
                             LogError);
            }
            function = "loadDumpers";
        } else if (m_startData.dumperScriptsCopy
                   && m_startData.extraDumperFile != m_startData.extraDumperFileSource
                   && !m_startData.extraDumperFile.isEmpty()) {
            const Result<> copied = m_startData.extraDumperFileSource.copyFile(
                m_startData.extraDumperFile);
            if (!copied) {
                emit message(Tr::tr("Failed to setup remote debugger helper files: %1")
                                 .arg(copied.error()),
                             LogWarning);
            }
        }
        runCommand({function, [this, requestId](const DebuggerResponse &response) {
            emit refreshDataReceived(requestId, RefreshKind::DebuggingHelpers, response.data);
        }});
        return;
    }
    case RefreshKind::ModuleSymbols: {
        if (request.path.isEmpty()) {
            // gdb answers a fetch without an object file with every symbol it
            // has, which is not what the view asking would be showing.
            emit message("GdbImpl: cannot fetch the symbols of no module", LogError);
            return;
        }
        auto tempFile = std::make_shared<TemporaryFile>("gdbsymbols");
        if (!tempFile->open()) {
            emit message("GdbImpl: cannot create a temp file for module symbols", LogWarning);
            emit refreshFailed(requestId, RefreshKind::ModuleSymbols, request.path);
            return;
        }
        const FilePath tempFilePath = tempFile->filePath();
        tempFile->close();
        const FilePath modulePath = request.path;
        DebuggerCommand cmd("maint print msymbols -objfile " + quotedPath(modulePath.path())
                            + " -- " + quotedPath(tempFilePath.path()),
                            DebuggerCommand::NeedsTemporaryStop);
        cmd.callback = [this, requestId, modulePath, tempFilePath, tempFile]
                       (const DebuggerResponse &response) {
            handleModuleSymbols(requestId, modulePath, tempFilePath, response);
        };
        runCommand(cmd);
        return;
    }
    case RefreshKind::ModuleSections: {
        const FilePath modulePath = request.path;
        if (modulePath.isEmpty()) {
            // The listing gdb answers with is of every module it knows of,
            // and picking the one asked about out of it needs a name.
            emit message("GdbImpl: cannot fetch the sections of no module", LogError);
            return;
        }
        requestModuleSections(requestId, modulePath, false);
        return;
    }
    default:
        emit message("GdbImpl::refresh() does not support this kind yet", LogWarning);
        return;
    }
}

void GdbImpl::fetchRegisterValues(quint64 requestId)
{
    DebuggerCommand cmd("-data-list-register-values r", DebuggerCommand::Discardable);
    cmd.callback = [this, requestId](const DebuggerResponse &response) {
        GdbMi result;
        result.m_type = GdbMi::List;
        if (response.resultClass == ResultDone) {
            for (const GdbMi &item : response.data["register-values"]) {
                const auto it = m_registerInfoByNumber.constFind(item["number"].toInt());
                if (it == m_registerInfoByNumber.constEnd())
                    continue;
                GdbMi reg;
                reg.m_type = GdbMi::Tuple;
                reg.addConst("name", it->name);
                reg.addConst("size", QString::number(it->size));
                reg.addConst("type", it->reportedType);
                reg.addConst("groups", it->groups.join(','));

                reg.addConst("value", gdbRegisterValueAsHex(item["value"].data()));
                result.addChild(reg);
            }
        }
        emit refreshDataReceived(requestId, RefreshKind::Registers, result);
    };
    runCommand(cmd);
}

void GdbImpl::handleModulesList(quint64 requestId, const DebuggerResponse &response)
{
    if (response.resultClass != ResultDone)
        return;

    GdbMi result;
    result.m_type = GdbMi::List;
    QString data = response.consoleStreamOutput;
    QTextStream ts(&data, QIODevice::ReadOnly);
    while (!ts.atEnd()) {
        QString line = ts.readLine();
        QTextStream lineStream(&line, QIODevice::ReadOnly);
        QString symbolsRead;
        quint64 startAddress = 0;
        quint64 endAddress = 0;
        FilePath modulePath;
        if (line.startsWith("0x")) {
            lineStream >> startAddress >> endAddress >> symbolsRead;
            modulePath = FilePath::fromUserInput(lineStream.readLine().trimmed());
        } else if (line.trimmed().startsWith("No")) {
            lineStream >> symbolsRead;
            modulePath = FilePath::fromUserInput(lineStream.readLine().trimmed());
        } else {
            continue;
        }
        GdbMi module;
        module.m_type = GdbMi::Tuple;
        module.addConst("modulepath", modulePath.toUrlishString());
        module.addConst("startaddress", QString::number(startAddress));
        module.addConst("endaddress", QString::number(endAddress));
        module.addConst("symbolsread", symbolsRead);
        result.addChild(module);
    }
    emit refreshDataReceived(requestId, RefreshKind::Modules, result);
}

void GdbImpl::handleModuleSymbols(quint64 requestId, const FilePath &modulePath,
                                 const FilePath &tempFilePath, const DebuggerResponse &response)
{
    if (response.resultClass != ResultDone) {
        emit message("GdbImpl: cannot read symbols for module " + modulePath.toUserOutput(),
                     LogWarning);
        emit refreshFailed(requestId, RefreshKind::ModuleSymbols, modulePath);
        return;
    }

    QFile file(tempFilePath.toFSPathString());
    if (!file.open(QIODevice::ReadOnly)) {
        emit message("GdbImpl: cannot open module symbols temp file", LogWarning);
        emit refreshFailed(requestId, RefreshKind::ModuleSymbols, modulePath);
        return;
    }
    const QString listing = QString::fromLocal8Bit(file.readAll());
    file.close();
    file.remove();

    emit refreshDataReceived(requestId, RefreshKind::ModuleSymbols,
                             parseGdbModuleSymbols(listing, modulePath));
}

void GdbImpl::requestModuleSections(quint64 requestId, const FilePath &modulePath,
                                    bool useLegacyAllObjKeyword)
{
    DebuggerCommand cmd;
    if (useLegacyAllObjKeyword)
        cmd = DebuggerCommand("maint info sections ALLOBJ", DebuggerCommand::NeedsTemporaryStop);
    else
        cmd = DebuggerCommand("maint info sections -all-objects",
                              DebuggerCommand::NeedsTemporaryStop);
    cmd.callback = [this, requestId, modulePath, useLegacyAllObjKeyword]
                   (const DebuggerResponse &response) {
        handleModuleSections(requestId, modulePath, response, useLegacyAllObjKeyword);
    };
    runCommand(cmd);
}

void GdbImpl::handleModuleSections(quint64 requestId, const FilePath &modulePath,
                                   const DebuggerResponse &response,
                                   bool isRetryWithLegacyKeyword)
{
    if (response.resultClass != ResultDone)
        return;

    bool moduleFound = false;
    const GdbMi result = parseGdbModuleSections(response.consoleStreamOutput, modulePath,
                                                &moduleFound);
    if (moduleFound && result["sections"].childCount() == 0 && !isRetryWithLegacyKeyword) {
        requestModuleSections(requestId, modulePath, true);
        return;
    }

    emit refreshDataReceived(requestId, RefreshKind::ModuleSections, result);
}

void GdbImpl::changeBreakpoint(const BreakpointChangeRequest &request)
{
    const quint64 requestId = request.requestId;
    switch (request.op) {
    case BreakpointOp::Insert:
        insertBreakpointCommand(request);
        break;
    case BreakpointOp::Remove:
        // A breakpoint without a number of its own is one gdb never got to see,
        // and a delete without one takes every breakpoint there is.
        if (request.responseId.isEmpty()) {
            emit breakpointEvent(requestId, BreakpointOp::Remove, false);
            break;
        }
        if (isInterpreterBreakpoint(request.params)) {
            DebuggerCommand cmd("removeInterpreterBreakpoint");
            cmd.arg("id", request.responseId);
            runCommand(cmd);
        } else {
            for (const QString &number : catchpointNumbers(request.responseId))
                runCommand({"-break-delete " + number, DebuggerCommand::NeedsTemporaryStop});
            for (const QString &companion : m_catchpointCompanions.keys(request.responseId))
                m_catchpointCompanions.remove(companion);
        }
        m_tracepointsByNumber.remove(request.responseId);
        emit breakpointEvent(requestId, BreakpointOp::Remove, true);
        break;
    case BreakpointOp::Update:
        updateBreakpointCommand(request);
        break;
    case BreakpointOp::EnableSub:
        runCommand({(request.enabled ? "-break-enable " : "-break-disable ") + request.subResponseId,
                    [this, requestId](const DebuggerResponse &response) {
            emit breakpointEvent(requestId, BreakpointOp::EnableSub,
                                 response.resultClass == ResultDone);
        }});
        break;
    }
}

static QString gdbBreakpointLocation(const BreakpointParameters &params,
                                     const QString &mainFunction, const Utils::FilePath &gdb)
{
    switch (params.type) {
    case BreakpointAtThrow:
        return "__cxa_throw";
    case BreakpointAtCatch:
        return "__cxa_begin_catch";
    case BreakpointAtMain:
        return mainFunction.isEmpty() ? QString("main") : mainFunction;
    case BreakpointByFunction:
        return "--function \"" + params.functionName + '"';
    case BreakpointByAddress:
        return "*0x" + QString::number(params.address, 16);
    default:
        return "\"\\\"" + GdbMi::escapeCString(breakpointFile(params, gdb)) + "\\\":"
               + QString::number(params.textPosition.line) + '"';
    }
}

bool GdbImpl::isInterpreterBreakpoint(const BreakpointParameters &params) const
{
    if (params.isCppBreakpoint())
        return false;
    return !m_startData.isSet(GdbImplFlag::QmlCompiledToNative)
           || !params.isQmlFileAndLineBreakpoint();
}

static DebuggerCommand interpreterBreakpointInsertion(const BreakpointChangeRequest &request)
{
    const BreakpointParameters &params = request.params;
    DebuggerCommand cmd("insertInterpreterBreakpoint", DebuggerCommand::NeedsTemporaryStop);
    cmd.arg("modelid", request.modelId);
    cmd.arg("file", params.fileName.path());
    cmd.arg("line", params.textPosition.line);
    cmd.arg("enabled", params.enabled);
    cmd.arg("condition", toHex(params.condition));
    cmd.arg("ignorecount", params.ignoreCount);
    return cmd;
}

void GdbImpl::insertBreakpointCommand(const BreakpointChangeRequest &request)
{
    const BreakpointParameters &params = request.params;
    const quint64 requestId = request.requestId;

    if (params.type == WatchpointAtAddress || params.type == WatchpointAtExpression) {
        const QString function = gdbWatchCommand(params.access) + ' '
                                 + (params.type == WatchpointAtAddress
                                        ? "*0x" + QString::number(params.address, 16)
                                        : params.expression);
        runCommand({function, [this, requestId](const DebuggerResponse &response) {
            handleWatchInsert(requestId, response);
        }});
        return;
    }

    if (params.type == BreakpointAtFork || params.type == BreakpointAtExec
        || params.type == BreakpointAtSysCall) {
        QString catchpoint;
        if (params.type == BreakpointAtFork)
            catchpoint = "fork";
        else if (params.type == BreakpointAtExec)
            catchpoint = "exec";
        else
            catchpoint = "syscall";
        const bool isFork = params.type == BreakpointAtFork;
        runCatchCommand(catchpoint, [this, requestId, isFork](const GdbMi &bkpt) {
            if (!bkpt.isValid()) {
                emit breakpointEvent(requestId, BreakpointOp::Insert, false);
                return;
            }
            GdbMi all;
            all.m_type = GdbMi::List;
            all.addChild(bkpt);
            emit breakpointEvent(requestId, BreakpointOp::Insert, true, all);
            // vfork is an event of its own for gdb, and a fork catchpoint is
            // asked for once and expected to take both flavours of the call.
            if (!isFork)
                return;
            const QString number = bkpt["number"].data();
            runCatchCommand("vfork", [this, number](const GdbMi &companion) {
                if (companion.isValid())
                    m_catchpointCompanions.insert(companion["number"].data(), number);
            });
        });
        return;
    }

    if (isInterpreterBreakpoint(params)) {
        DebuggerCommand cmd = interpreterBreakpointInsertion(request);
        cmd.callback = [this, requestId](const DebuggerResponse &response) {
            handleInterpreterBreakpointChange(requestId, BreakpointOp::Insert, response);
        };
        runCommand(cmd);
        return;
    }

    // Without pseudo tracepoints the request falls through to gdb's own
    // tracepoint, which the plain insert below spells with "-a".
    if (params.isTracepoint() && params.type == BreakpointByFileAndLine
            && m_startData.isSet(GdbImplFlag::PseudoTracepoints)) {
        DebuggerCommand cmd("createTracepoint");
        if (params.oneShot)
            cmd.arg("temporary", true);
        if (params.ignoreCount)
            cmd.arg("ignore_count", params.ignoreCount);
        if (!params.condition.isEmpty()) {
            QString condition = params.condition;
            cmd.arg("condition", condition.replace('"', "\\\""));
        }
        if (params.threadSpec >= 0)
            cmd.arg("thread", params.threadSpec);

        const QList<TracepointCapture> captures = parseTracepointCaptures(params.message);
        if (!captures.isEmpty()) {
            QJsonArray caps;
            for (const TracepointCapture &cap : captures) {
                QJsonArray capJson;
                capJson.append(static_cast<int>(cap.type));
                capJson.append(cap.expression.isEmpty() ? QJsonValue(QJsonValue::Null)
                                                        : QJsonValue(cap.expression));
                caps.append(capJson);
            }
            cmd.arg("caps", caps);
        }

        cmd.arg("passexceptions", false);
        cmd.arg("fancy", true);
        cmd.arg("allowinferiorcalls", true);
        cmd.arg("autoderef", true);
        cmd.arg("dyntype", true);
        cmd.arg("qobjectnames", true);
        cmd.arg("nativemixed", m_startData.isSet(GdbImplFlag::NativeMixedDebugging));
        cmd.arg("stringcutoff", 10000);
        cmd.arg("displaystringlimit", 100);

        cmd.arg("spec", QString(GdbMi::escapeCString(breakpointFile(params, gdbExecutable()))
                                + ':' + QString::number(params.textPosition.line)));
        cmd.flags = DebuggerCommand::NeedsTemporaryStop;
        const QString message = params.message;
        const QString command = params.command;
        cmd.callback = [this, requestId, message, captures, command](
                           const DebuggerResponse &response) {
            if (!command.isEmpty() && response.resultClass == ResultDone) {
                const GdbMi tracepoint = response.data["tracepoint"];
                if (tracepoint.childCount() > 0)
                    setBreakpointCommands(tracepoint.childAt(0)["number"].data(), command);
            }
            handleTracepointInsert(requestId, response, message, captures);
        };
        runCommand(cmd);
        return;
    }

    QString function = "-break-insert ";
    if (params.threadSpec >= 0)
        function += "-p " + QString::number(params.threadSpec) + ' ';
    function += "-f ";
    if (params.isTracepoint())
        function += "-a ";
    else if (params.hardware)
        function += "-h ";
    if (params.oneShot)
        function += "-t ";
    if (!params.enabled)
        function += "-d ";
    if (params.ignoreCount)
        function += "-i " + QString::number(params.ignoreCount) + ' ';
    if (!params.condition.isEmpty()) {
        QString condition = params.condition;
        function += " -c \"" + condition.replace('"', "\\\"") + "\" ";
    }
    function += gdbBreakpointLocation(params, m_startData.mainFunctionName.isEmpty()
                                                  ? m_startData.mainFunctionGuess
                                                  : m_startData.mainFunctionName,
                                      gdbExecutable());

    const bool restrictToModule = params.type == BreakpointByFunction
                                  && !params.module.isEmpty();
    if (restrictToModule) {
        runCommand({"python qtcBreakpointNumberBefore = lastBreakpointNumber()",
                    DebuggerCommand::NeedsTemporaryStop});
    }
    const QString command = params.command;
    runCommand({function, DebuggerCommand::NeedsTemporaryStop,
               [this, requestId, command](const DebuggerResponse &response) {
        const bool ok = response.resultClass == ResultDone;
        if (ok && !command.isEmpty())
            setBreakpointCommands(response.data["bkpt"]["number"].data(), command);
        emit breakpointEvent(requestId, BreakpointOp::Insert, ok, response.data);
    }});
    // Right behind the insertion, so gdb's $bpnum is still its number.
    if (restrictToModule) {
        runCommand({"python restrictNewBreakpointToModule(qtcBreakpointNumberBefore, "
                    "bytes.fromhex('" + toHex(params.module) + "').decode())",
                    DebuggerCommand::NeedsTemporaryStop});
    }
}

void GdbImpl::setBreakpointCommands(const QString &bpnr, const QString &command)
{
    QString function = "-break-commands " + bpnr;
    const QStringList lines = command.split('\n');
    for (QString line : lines) {
        if (line.isEmpty())
            continue;
        line.replace('\\', "\\\\");
        line.replace('"', "\\\"");
        function += " \"" + line + '"';
    }
    runCommand({function, DebuggerCommand::NeedsTemporaryStop});
}

void GdbImpl::handleInterpreterBreakpointChange(quint64 requestId, BreakpointOp op,
                                                const DebuggerResponse &response)
{
    if (response.resultClass != ResultDone) {
        emit breakpointEvent(requestId, op, false);
        return;
    }
    if (response.data["pending"].toInt()) {
        // Retried from the object-availability hook, which the dumpers armed.
        m_interpreterBreakpointsPending = true;
        emit breakpointEvent(requestId, op, true);
        return;
    }
    GdbMi data;
    data.m_type = GdbMi::List;
    data.addChild(response.data);
    emit breakpointEvent(requestId, op, true, data);
}

void GdbImpl::handleTracepointInsert(quint64 requestId, const DebuggerResponse &response,
                                     const QString &message,
                                     const QList<TracepointCapture> &captures)
{
    const GdbMi tracepoint = response.data["tracepoint"];
    if (response.resultClass != ResultDone || tracepoint.childCount() == 0) {
        emit breakpointEvent(requestId, BreakpointOp::Insert, false);
        return;
    }
    const QString number = tracepoint.childAt(0)["number"].data();
    if (!number.isEmpty())
        m_tracepointsByNumber[number] = {message, captures};
    emit breakpointEvent(requestId, BreakpointOp::Insert, true, tracepoint);
}

void GdbImpl::handleWatchInsert(quint64 requestId, const DebuggerResponse &response)
{
    if (response.resultClass != ResultDone) {
        emit breakpointEvent(requestId, BreakpointOp::Insert, false);
        return;
    }

    QString numberStr;
    quint64 address = 0;
    const GdbMi wpt = response.data["wpt"];
    if (wpt.isValid()) {
        numberStr = wpt["number"].data();
        const QString exp = wpt["exp"].data();
        if (exp.startsWith('*'))
            address = exp.mid(1).toULongLong(nullptr, 0);
    } else {
        const QString consoleOutput = response.consoleStreamOutput;
        // "Hardware watchpoint 2: ...", "Hardware read watchpoint 2: ..." or
        // "Hardware access (read/write) watchpoint 2: ..."
        if (consoleOutput.startsWith("Hardware ") || consoleOutput.startsWith("Watchpoint ")) {
            const int end = consoleOutput.indexOf(':');
            const int begin = consoleOutput.lastIndexOf(' ', end) + 1;
            const QString addressStr = consoleOutput.mid(end + 2).trimmed();
            numberStr = consoleOutput.mid(begin, end - begin);
            if (addressStr.startsWith('*'))
                address = addressStr.mid(1).toULongLong(nullptr, 0);
        }
    }
    if (numberStr.isEmpty()) {
        emit message("GdbImpl: cannot parse watchpoint from " + response.consoleStreamOutput,
                     LogWarning);
        emit breakpointEvent(requestId, BreakpointOp::Insert, false);
        return;
    }

    GdbMi bkpt;
    bkpt.m_type = GdbMi::Tuple;
    bkpt.addConst("number", numberStr);
    if (address)
        bkpt.addConst("addr", "0x" + QString::number(address, 16));
    GdbMi data;
    data.m_type = GdbMi::List;
    data.addChild(bkpt);
    emit breakpointEvent(requestId, BreakpointOp::Insert, true, data);
}

void GdbImpl::registerInternalBreakpointNumber(const QString &number)
{
    if (!number.isEmpty())
        m_internalBreakpointNumbers.insert(number);
}

// A breakpoint behind a run to a location is ours, and gdb announces it before
// the reply that carries its number: what the announcement is about is told by
// the count of the ones in flight.
void GdbImpl::runOwnBreakpointCommand(const QString &function,
                                      const DebuggerCommand::Callback &handler)
{
    ++m_ownBreakpointsInFlight;
    runCommand({function, [this, handler](const DebuggerResponse &response) {
        --m_ownBreakpointsInFlight;
        handler(response);
    }});
}

// What a breakpoint number stands for: a fork catchpoint also owns the
// companion gdb needs for vfork, and the two are set, taken away and switched
// together.
QStringList GdbImpl::catchpointNumbers(const QString &number) const
{
    return QStringList(number) + m_catchpointCompanions.keys(number);
}

// A catchpoint is announced before the reply that confirms the catch command,
// and the reply carries no number of its own: what the announcement is about is
// told by the count of the ones in flight.
void GdbImpl::runCatchCommand(const QString &kind,
                              const std::function<void(const GdbMi &)> &handler)
{
    ++m_catchpointsInFlight;
    runCommand({"catch " + kind, [this, handler](const DebuggerResponse &response) {
        --m_catchpointsInFlight;
        const GdbMi announced = std::exchange(m_lastAnnouncedCatchpoint, {});
        handler(response.resultClass == ResultDone ? announced : GdbMi());
    }});
}

void GdbImpl::handleTracepointHit(const GdbMi &data)
{
    const GdbMi result = data["result"];
    const QString number = result["number"].data();
    const auto it = m_tracepointsByNumber.constFind(number);
    if (it == m_tracepointsByNumber.constEnd())
        return;

    emit message(formatTracepointMessage(it->message, it->captures, result["caps"],
                                         data["expressions"]),
                 LogMisc);

    const QString output = tracepointCommandOutput(result);
    if (!output.isEmpty())
        emit message(output, LogMisc);
}

void GdbImpl::updateBreakpointCommand(const BreakpointChangeRequest &request)
{
    const quint64 requestId = request.requestId;
    if (request.responseId.isEmpty()) {
        emit breakpointEvent(requestId, BreakpointOp::Update, false);
        return;
    }

    const BreakpointParameters &params = request.params;
    const QString bpnr = request.responseId;
    // The service knows no change command, and the numbers it hands out are
    // not gdb's: taking the breakpoint away and setting it anew is what a
    // change is there. Handing gdb the interpreter's number instead rewrites
    // whatever breakpoint of its own carries it, the hook into the service
    // included.
    if (isInterpreterBreakpoint(params)) {
        DebuggerCommand removal("removeInterpreterBreakpoint",
                                DebuggerCommand::NeedsTemporaryStop);
        removal.arg("id", bpnr);
        runCommand(removal);

        DebuggerCommand cmd = interpreterBreakpointInsertion(request);
        cmd.callback = [this, requestId](const DebuggerResponse &response) {
            handleInterpreterBreakpointChange(requestId, BreakpointOp::Update, response);
        };
        runCommand(cmd);
        return;
    }
    for (const QString &number : catchpointNumbers(bpnr)) {
        runCommand({(params.enabled ? "-break-enable " : "-break-disable ") + number,
                    DebuggerCommand::NeedsTemporaryStop});
        // An empty condition clears a previously set one.
        runCommand({"condition " + number + ' ' + params.condition,
                    DebuggerCommand::NeedsTemporaryStop});
        runCommand({"ignore " + number + ' ' + QString::number(params.ignoreCount),
                    DebuggerCommand::NeedsTemporaryStop});
    }
    // Without arguments the command list is cleared, which is what an update
    // that took the command away asks for.
    setBreakpointCommands(bpnr, params.command);

    emit breakpointEvent(requestId, BreakpointOp::Update, true);
}

void GdbImpl::selectThread(const QString &threadId)
{
    runCommand({"-thread-select " + threadId, DebuggerCommand::Discardable});
}

void GdbImpl::activateFrame(int index)
{
    runCommand({"-stack-select-frame " + QString::number(index), DebuggerCommand::Discardable});
}

void GdbImpl::setRegisterValue(const QString &name, const QString &value)
{
    QString fullName = name;
    if (name.startsWith("xmm"))
        fullName += ".uint128";
    runCommand({"set $" + fullName + "=" + value, DebuggerCommand::Discardable});
}

void GdbImpl::accessMemory(MemoryOp op, quint64 requestId, quint64 addr, quint64 lengthOrSize,
                           const QByteArray &data)
{
    if (op == MemoryOp::Change) {
        for (int i = 0; i < data.size(); ++i) {
            runCommand({"-data-write-memory 0x" + QString::number(addr + i, 16) + " d 1 "
                        + QString::number(uint(static_cast<unsigned char>(data.at(i)))),
                        DebuggerCommand::NeedsTemporaryStop});
        }
        return;
    }

    MemoryRequestCookie cookie;
    cookie.result = std::make_shared<MemoryReadResult>(addr, lengthOrSize);
    cookie.pendingRequests = std::make_shared<int>(1);
    cookie.requestId = requestId;
    cookie.base = addr;
    cookie.length = lengthOrSize;
    fetchMemoryHelper(cookie);
}

void GdbImpl::fetchMemoryHelper(const MemoryRequestCookie &cookie)
{
    DebuggerCommand cmd("-data-read-memory 0x" + QString::number(cookie.base + cookie.offset, 16)
                        + " x 1 1 " + QString::number(cookie.length),
                        DebuggerCommand::NeedsTemporaryStop);
    cmd.callback = [this, cookie](const DebuggerResponse &response) {
        handleFetchMemory(response, cookie);
    };
    runCommand(cmd);
}

void GdbImpl::handleFetchMemory(const DebuggerResponse &response, const MemoryRequestCookie &cookie)
{
    --*cookie.pendingRequests;
    if (response.resultClass == ResultDone) {
        const GdbMi memory = response.data["memory"];
        if (memory.childCount() != 0) {
            int i = 0;
            for (const GdbMi &byte : memory.childAt(0)["data"]) {
                // GDB answers N/A for the bytes after the first it cannot read.
                bool ok = false;
                const uint value = byte.data().toUInt(&ok, 0);
                if (ok)
                    cookie.result->data[cookie.offset + i] = char(value);
                else
                    cookie.result->setUnreadable(cookie.offset + i, 1, "GDB returned " + byte.data());
                ++i;
            }
        } else {
            cookie.result->setUnreadable(cookie.offset, cookie.length, "GDB returned no data.");
        }
    } else if (const auto parts = memoryRetryParts(cookie.base, cookie.offset, cookie.length);
               !parts.isEmpty()) {
        *cookie.pendingRequests += int(parts.size());
        for (const auto &[offset, length] : parts) {
            MemoryRequestCookie part = cookie;
            part.offset = offset;
            part.length = length;
            fetchMemoryHelper(part);
        }
    } else {
        cookie.result->setUnreadable(cookie.offset, cookie.length,
                                     memoryErrorWithoutAddress(response.data["msg"].data()));
    }

    if (*cookie.pendingRequests <= 0) {
        cookie.result->normalize();
        emit memoryRead(cookie.requestId, *cookie.result);
    }
}

QChar GdbImpl::mixedDisasmFlag() const
{
    return m_gdbVersion >= 71100 ? 's' : 'm';
}

bool GdbImpl::reportDisassemblyIfUsable(quint64 requestId, quint64 address,
                                       const QString &consoleStreamOutput)
{
    const DisassemblerLines lines = parseCliDisassembly(consoleStreamOutput);
    const bool usable = address ? lines.coversAddress(address) : !lines.data().isEmpty();
    if (usable)
        emit disassemblyReceived(requestId, lines);
    return usable;
}

void GdbImpl::fetchDisassembly(quint64 requestId, quint64 address, const QString &functionName,
                               const QString &, DisassemblyFlavor flavor)
{
    if (address == 0 && functionName.isEmpty()) {
        emit message("GdbImpl::fetchDisassembly() needs an address or a function name",
                     LogWarning);
        return;
    }
    runCommand({flavor == DisassemblyFlavor::Intel
                    ? QLatin1String("set disassembly-flavor intel")
                    : QLatin1String("set disassembly-flavor att")});
    fetchDisassemblyPointMixed(requestId, address, functionName);
}

void GdbImpl::fetchDisassemblyPointMixed(quint64 requestId, quint64 address,
                                         const QString &functionName)
{
    const QString target = address ? "0x" + QString::number(address, 16) : functionName;
    DebuggerCommand cmd("disassemble /r" + QString(mixedDisasmFlag()) + ' ' + target,
                        DebuggerCommand::Discardable | DebuggerCommand::ConsoleCommand);
    cmd.callback = [this, requestId, address](const DebuggerResponse &response) {
        if (response.resultClass == ResultDone
            && reportDisassemblyIfUsable(requestId, address, response.consoleStreamOutput)) {
            return;
        }
        if (address == 0) {
            emit message("GdbImpl: disassembly by function name failed: "
                         + response.data["msg"].data(), LogWarning);
            return;
        }
        fetchDisassemblyRangeMixed(requestId, address);
    };
    runCommand(cmd);
}

void GdbImpl::fetchDisassemblyRangeMixed(quint64 requestId, quint64 address)
{
    const QString start = QString::number(address - 20, 16);
    const QString end = QString::number(address + 100, 16);
    DebuggerCommand cmd("disassemble /r" + QString(mixedDisasmFlag())
                            + " 0x" + start + ",0x" + end,
                        DebuggerCommand::Discardable | DebuggerCommand::ConsoleCommand);
    cmd.callback = [this, requestId, address](const DebuggerResponse &response) {
        if (response.resultClass == ResultDone
            && reportDisassemblyIfUsable(requestId, address, response.consoleStreamOutput)) {
            return;
        }
        fetchDisassemblyRangePlain(requestId, address);
    };
    runCommand(cmd);
}

void GdbImpl::fetchDisassemblyRangePlain(quint64 requestId, quint64 address)
{
    const QString start = QString::number(address - 20, 16);
    const QString end = QString::number(address + 100, 16);
    DebuggerCommand cmd("disassemble /r 0x" + start + ",0x" + end,
                        DebuggerCommand::Discardable);
    cmd.callback = [this, requestId, address](const DebuggerResponse &response) {
        if (response.resultClass == ResultDone
            && reportDisassemblyIfUsable(requestId, address, response.consoleStreamOutput)) {
            return;
        }
        emit message("GdbImpl: disassembly failed: " + response.data["msg"].data(), LogWarning);
    };
    runCommand(cmd);
}

void GdbImpl::assignValueInDebugger(const WatchItemData &item, const QString &expr,
                                    const QString &value)
{
    DebuggerCommand cmd("assignValue");
    cmd.arg("type", toHex(item.type));
    cmd.arg("expr", toHex(expr));
    cmd.arg("value", toHex(value));
    cmd.arg("simpleType", isIntOrFloatType(item.type));
    runCommand(cmd);
}

void GdbImpl::setPeripheralRegisterValue(quint64 address, quint64 value)
{
    runCommand({"set {int}0x" + QString::number(address, 16) + '=' + QString::number(value)});
}

void GdbImpl::watchPoint(quint64 requestId, const QPoint &pnt)
{
    DebuggerCommand cmd("watchPoint", DebuggerCommand::NeedsFullStop);
    cmd.arg("x", pnt.x());
    cmd.arg("y", pnt.y());
    cmd.callback = [this, requestId](const DebuggerResponse &response) {
        emit watchPointResolved(requestId, response.data["selected"].toAddress(),
                                response.data["expr"].data());
    };
    runCommand(cmd);
}

void GdbImpl::createSnapshot(quint64 requestId)
{
    FilePath filePath;
    TemporaryFile tf("gdbsnapshot");
    if (!tf.open()) {
        emit snapshotCreated(requestId, false, {});
        return;
    }
    filePath = tf.filePath();
    tf.close();
    DebuggerCommand cmd("gcore " + filePath.path(),
                        DebuggerCommand::NeedsTemporaryStop | DebuggerCommand::ConsoleCommand);
    cmd.callback = [this, requestId, filePath](const DebuggerResponse &response) {
        emit snapshotCreated(requestId, response.resultClass == ResultDone, filePath);
    };
    runCommand(cmd);
}

void GdbImpl::executeDebuggerCommand(const QString &command,
                               const WatchItemData &inspectorItem)
{
    Q_UNUSED(inspectorItem)
    const QString verb = command.simplified().section(' ', 0, 0).toLower();
    if (isExecutionVerb(verb))
        m_runningReverse = isReverseExecutionVerb(verb);
    DebuggerCommand cmd(command, DebuggerCommand::NativeCommand
                                     | DebuggerCommand::NeedsTemporaryStop);
    cmd.callback = [this](const DebuggerResponse &response) {
        if (response.resultClass != ResultRunning)
            emit debuggerCommandDone();
    };
    runCommand(cmd);
}

// Where gdb cannot tell the bounds of the line, as in a PLT stub, stepping by
// instruction still gets the user out of it.
static bool isLineStepRefusal(const QString &msg)
{
    return msg.startsWith("Cannot find bounds of current function")
           || msg.contains("Error accessing memory address")
           || msg.startsWith("Cannot access memory at address");
}

void GdbImpl::runRunRequestCommand(const QString &function, int flags,
                                   const QString &instructionWise)
{
    const bool silent = std::exchange(m_resumingFromTemporaryStop, false);
    m_runningReverse = function.endsWith(" --reverse");
    if (!silent)
        emit inferiorEvent(InferiorEvent::RunRequested);
    m_runCommandPending = true;
    runCommand({function, flags, [this, silent, instructionWise](const DebuggerResponse &response) {
        m_runCommandPending = false;
        if (response.resultClass == ResultRunning) {
            m_inferiorRunning = true;
            if (!silent)
                emit inferiorEvent(InferiorEvent::RunOk);
            if (m_interruptOnceRunning) {
                m_interruptOnceRunning = false;
                if (!m_interruptRequested) {
                    m_interruptRequested = true;
                    requestInferiorInterrupt();
                }
            }
            return;
        }
        if (m_interruptOnceRunning) {
            m_interruptOnceRunning = false;
            failOnStopCommands();
        }
        const bool inferiorGone = response.data["msg"].data() == "The program is not being run.";
        if (silent && !inferiorGone) {
            // The inferior stays where the interrupt left it, so the stop that
            // was kept from the engine is now the truth and has to be reported.
            emit inferiorEvent(InferiorEvent::SpontaneousStop);
            return;
        }
        if (!inferiorGone && !instructionWise.isEmpty()
                && isLineStepRefusal(response.data["msg"].data())) {
            emit inferiorEvent(InferiorEvent::RunFailed);
            runRunRequestCommand(instructionWise);
            return;
        }
        emit inferiorEvent(inferiorGone ? InferiorEvent::InferiorIll : InferiorEvent::RunFailed);
    }});
}

void GdbImpl::runCommand(const DebuggerCommand &command)
{
    if (command.flags & (DebuggerCommand::NeedsTemporaryStop | DebuggerCommand::NeedsFullStop)) {
        DebuggerCommand cmd = command;
        const bool wantContinue = bool(cmd.flags & DebuggerCommand::NeedsTemporaryStop);
        cmd.flags &= ~(DebuggerCommand::NeedsTemporaryStop | DebuggerCommand::NeedsFullStop);
        if (m_inferiorRunning) {
            m_onStopCommands.append(cmd);
            m_onStopWantContinue = wantContinue;
            if (!m_interruptRequested) {
                m_interruptRequested = true;
                m_temporaryStopRequested = true;
                requestInferiorInterrupt();
            }
            return;
        }
        if (m_runCommandPending) {
            m_onStopCommands.append(cmd);
            m_onStopWantContinue = wantContinue;
            if (!m_interruptRequested && !m_interruptOnceRunning)
                m_temporaryStopRequested = true;
            m_interruptOnceRunning = true;
            return;
        }
        runCommandNow(cmd);
        return;
    }
    runCommandNow(command);
}

// A debugger running as another user cannot signal the inferior itself: the
// signal has to be sent with the same rights the inferior was started with.
void GdbImpl::interruptProcessAsUser(qint64 pid)
{
    Process process;
    process.setCommand({"kill", {"-s", "SIGINT", QString::number(pid)}});
    process.setRunAsUser(m_startData.runAsUser);
    process.setEnvironment(m_startData.debuggerRunData.environment);
    process.runBlocking();
    if (process.result() != ProcessResult::FinishedWithSuccess) {
        reportInterruptFailed(QString("Interrupting the inferior as %1 failed: %2")
                                  .arg(m_startData.runAsUser, process.cleanedStdErr().trimmed()));
    }
}

void GdbImpl::reportInterruptFailed(const QString &errorMessage)
{
    m_interruptRequested = false;
    emit message(errorMessage, LogError);
    emit inferiorEvent(InferiorEvent::StopFailed);
}

void GdbImpl::requestInferiorInterrupt()
{
    const auto interrupt = [this](qint64 pid) {
        if (!m_startData.runAsUser.isEmpty()) {
            interruptProcessAsUser(pid);
            return;
        }
        QString errorMessage;
        if (!interruptProcess(pid, &errorMessage))
            reportInterruptFailed(errorMessage);
    };
    const bool gdbOnHost = m_startData.debuggerRunData.command.executable().isLocal();
    const auto *attachData = std::get_if<AttachToProcessData>(&m_startData.inferiorStartData);
    const bool isRun = std::holds_alternative<ProcessRunData>(m_startData.inferiorStartData);
    if (gdbOnHost && attachData) {
        interrupt(attachData->pid.pid());
    } else if (gdbOnHost && isRun) {
        interrupt(m_inferiorPid);
    } else if (std::holds_alternative<AttachToTerminalStubData>(m_startData.inferiorStartData)) {
        emit interruptTerminalRequested();
    } else if ((attachData || isRun) && !usesTargetAsync()) {
        m_gdbProc.interrupt();
    } else {
        runCommandNow({"-exec-interrupt", [this](const DebuggerResponse &response) {
            if (response.resultClass != ResultFail || !m_inferiorRunning)
                return;
            // Some gdb versions report a stop they did not announce this way.
            const QString msg = response.data["msg"].data();
            const bool notExecuting = msg.contains("Inferior not executing");
            if (m_temporaryStopRequested) {
                // The engine never asked for this stop and still thinks it runs.
                m_interruptRequested = false;
                if (notExecuting) {
                    handleAbortedRun(response);
                    return;
                }
                emit message(msg, LogError);
                failOnStopCommands();
            } else if (notExecuting) {
                handleAbortedRun(response);
            } else if (m_interruptRequested) {
                reportInterruptFailed(msg);
            }
        }});
    }
}

void GdbImpl::runCommandNow(const DebuggerCommand &command)
{
    bool isPythonCommand = true;
    if ((command.flags & DebuggerCommand::NativeCommand) || command.function.contains('-')
        || command.function.contains(' '))
        isPythonCommand = false;

    if (isPythonCommand && !m_dumpersReady && command.function != "loadDumpers"
        && command.function != "addDumperModule") {
        m_bufferedDumperCommands.append(command);
        return;
    }

    const int token = ++m_lastToken;
    DebuggerCommand cmd = command;

    if (!m_gdbProc.isRunning()) {
        emit message(
            QString("GdbImpl: no gdb process running, command ignored: %1").arg(cmd.function),
            LogError);
        if (cmd.callback) {
            DebuggerResponse response;
            response.resultClass = ResultFail;
            cmd.callback(response);
        }
        return;
    }

    if (isPythonCommand) {
        cmd.arg("token", token);
        cmd.function = "python theDumper." + cmd.function + "(" + cmd.argsToPython() + ")";
    }

    cmd.postTime = QTime::currentTime().msecsSinceStartOfDay();
    m_commandForToken[token] = cmd;
    const QString line = QString::number(token) + cmd.function;
    emit message(line, LogInput);
    m_gdbProc.write(line + "\r\n");
    if (!cmd.function.endsWith("-gdb-exit"))
        restartWatchdog();
}

void GdbImpl::applyDebugInfoDSettings()
{
    // The commands exist from gdb 10.1 on, and only in a build with debuginfod
    // support - an older or plainer gdb answers with an error we leave alone.
    if (m_gdbVersion < 100100)
        return;
    switch (m_startData.useDebugInfoD.toInt()) {
    case Utils::TriState::EnabledValue:
        runCommand({"set debuginfod verbose 1"});
        runCommand({"set debuginfod enabled on"});
        break;
    case Utils::TriState::DisabledValue:
        runCommand({"set debuginfod enabled off"});
        break;
    default:
        break;
    }
}

void GdbImpl::applyIndexCacheSetting()
{
    if (!m_startData.isSet(GdbImplFlag::UseIndexCache))
        return;
    // gdb 12 made "index-cache" a prefix command, and the plain form an alias
    // that warns.
    runCommand({m_gdbVersion >= 120000 ? QString("set index-cache enabled on")
                                       : QString("set index-cache on")});
}

void GdbImpl::createSpecialBreakpoints()
{
    // A core file has nothing to break in.
    if (std::holds_alternative<AttachToCoreData>(m_startData.inferiorStartData))
        return;
    const bool onAbort = m_startData.isSet(GdbImplFlag::BreakOnAbort);
    const bool onWarning = m_startData.isSet(GdbImplFlag::BreakOnWarning);
    const bool onFatal = m_startData.isSet(GdbImplFlag::BreakOnFatal);
    const bool onSanitizer = m_startData.isSet(GdbImplFlag::BreakOnSanitizer);
    if (!onAbort && !onWarning && !onFatal && !onSanitizer)
        return;
    DebuggerCommand cmd("createSpecialBreakpoints");
    cmd.arg("breakonabort", onAbort);
    cmd.arg("breakonwarning", onWarning);
    cmd.arg("breakonfatal", onFatal);
    cmd.arg("breakonsanitizer", onSanitizer);
    runCommand(cmd);
}

void GdbImpl::loadExtraDumpers()
{
    if (!m_startData.extraDumperFileCopyError.isEmpty()) {
        emit message(Tr::tr("Failed to setup remote debugger helper files: %1")
                         .arg(m_startData.extraDumperFileCopyError),
                     LogWarning);
    }
    if (!m_startData.pipeDumperScripts && m_startData.extraDumperFile.isReadableFile()) {
        DebuggerCommand cmd("addDumperModule");
        cmd.arg("path", m_startData.extraDumperFile.path());
        runCommand(cmd);
    }
    if (!m_startData.extraDumperCommands.isEmpty())
        runCommand({m_startData.extraDumperCommands, DebuggerCommand::NativeCommand});
}

// A gdb on another device that the scripts could not be copied to gets them
// through the pipe.
Result<QStringList> GdbImpl::pipeDumperScripts(DumperPipe mode)
{
    const Result<PipedDumperScripts> scripts = pipedDumperScripts(
        m_startData.dumperScriptsDir, "gdbbridge", m_startData.extraDumperFile, mode);
    if (!scripts)
        return ResultError(scripts.error());
    if (!scripts->extraDumperFileError.isEmpty())
        emit message(scripts->extraDumperFileError, LogWarning);
    runCommand({"python import sys, types"});
    QStringList typeModules;
    for (const PipedDumperModule &module : scripts->modules) {
        emit message("Reading " + module.file.toUserOutput(), LogInput);
        for (const QString &statement : pipedDumperStatements(module, "gdbbridge", mode))
            runCommand({"python " + statement});
        if (module.isTypes)
            typeModules.append(pythonStringLiteral(module.name));
    }
    return typeModules;
}

// 'set substitute-path' and 'directory' split their arguments the way a shell
// would, so a path with spaces has to arrive quoted, with the backslashes of a
// Windows path escaped for the same reason.
void GdbImpl::applySearchPaths()
{
    const GdbImplSearchPaths &paths = m_startData.searchPaths;
    if (!paths.sysRoot.isEmpty()) {
        // 'set sysroot' takes the rest of the line and would keep the quotes.
        runCommand({"set sysroot " + paths.sysRoot.path()});
        // sysroot alone does not locate the sources, so relocate the most likely
        // place for the debug source as well.
        runCommand({"set substitute-path /usr/src "
                    + quotedPath(paths.sysRoot.path() + "/usr/src")});
    }
    for (auto it = paths.sourcePathMap.cbegin(), end = paths.sourcePathMap.cend(); it != end; ++it)
        runCommand({"set substitute-path " + quotedPath(it.key()) + " " + quotedPath(it.value())});
    for (const QString &directory : paths.debugSourceLocation) {
        if (Utils::FilePath::fromUserInput(directory).isDir())
            runCommand({"directory " + quotedPath(directory)});
        else
            emit message("# directory does not exist: " + directory, LogInput);
    }
    if (!paths.debugInfoLocation.isEmpty() && paths.debugInfoLocation.exists()) {
        runCommand({"show debug-file-directory", [this](const DebuggerResponse &response) {
            if (response.resultClass != ResultDone)
                return;
            const QString current = response.consoleStreamOutput.split('"').value(1);
            QString command = "set debug-file-directory "
                              + m_startData.searchPaths.debugInfoLocation.path();
            if (!current.isEmpty())
                command += Utils::HostOsInfo::pathListSeparator() + current;
            runCommand({command});
        }});
    }
    if (!paths.solibSearchPath.isEmpty()) {
        DebuggerCommand cmd("appendSolibSearchPath");
        cmd.arg("path", Utils::transform(paths.solibSearchPath, &Utils::FilePath::path));
        cmd.arg("separator", Utils::HostOsInfo::pathListSeparator());
        runCommand(cmd);
    }
}

void GdbImpl::runPostAttachCommands()
{
    if (!m_startData.userCommands.afterAttach.isEmpty())
        runCommand({m_startData.userCommands.afterAttach, DebuggerCommand::NativeCommand});
}

void GdbImpl::runUserStartupCommands()
{
    const DebuggerUserCommands &commands = m_startData.userCommands;
    if (!commands.startScript.isEmpty()) {
        if (commands.startScript.isReadableFile()) {
            runCommand({"source " + commands.startScript.path()});
        } else {
            emit message("The debugger start script is not accessible: "
                             + commands.startScript.toUserOutput(), LogWarning);
        }
        return;
    }
    if (!commands.atStartup.isEmpty())
        runCommand({commands.atStartup, DebuggerCommand::NativeCommand});
}

void GdbImpl::restartWatchdog()
{
    if (m_startData.watchdogTimeout == std::chrono::seconds::zero())
        return;
    if (m_commandForToken.isEmpty())
        m_watchdog.stop();
    else
        m_watchdog.start();
}

void GdbImpl::setTokenBarrier()
{
    emit message("--- token barrier ---", LogMiscInput);
    m_oldestAcceptableToken = m_lastToken;
}

void GdbImpl::reportStartFailed(const QString &title, const QString &why, const Key &key)
{
    m_startFailed = true;
    emit startFailed(title, why, key);
    if (m_engineSetupReported)
        emit inferiorEvent(InferiorEvent::EngineRunFailed);
    else
        reportEngineSetupFailed();
}

void GdbImpl::reportEngineSetupOk()
{
    m_engineSetupReported = true;
    emit inferiorEvent(InferiorEvent::EngineSetupOk);
}

void GdbImpl::reportEngineSetupFailed()
{
    m_engineSetupReported = true;
    emit inferiorEvent(InferiorEvent::EngineSetupFailed);
}

// The interpreter announces a QML event by calling a hook in Qt, so the frame
// a QML breakpoint stops in is Qt's own. The place to go is the QML frame the
// dumpers splice in, which arrives with the stack refresh, not this record.
// The prefixes are the ones DumperBase.isInterpreterMachineryFrame() marks the
// same frames by, so a hook the bridge breaks at needs no entry of its own.
// QV4::CallMethod is not one of those hooks: it is where gdbbridge.py's
// QmlToCppStepInBreakpoint breaks to catch a QML-to-C++ step-in when the
// running Qt lacks qt_v4AboutToCallNativeMethodHook, so this record is that
// breakpoint's own hit rather than the method it steps into afterwards.
static bool isInterpreterHookFrame(const GdbMi &frame)
{
    const QString function = frame["func"].data();
    return function.startsWith("qt_qmlDebug") || function.startsWith("qt_v4")
            || function == "QV4::CallMethod";
}

void GdbImpl::handleOutputLine(const QString &line)
{
    if (line.isEmpty() || line == "(gdb) ")
        return;

    emit message(line, LogOutput);

    DebuggerOutputParser parser(line, m_outputDecoder);
    const int token = parser.readInt();

    switch (parser.readChar().unicode()) {
    case '^': {
        DebuggerResponse response;
        response.token = token;

        const QStringView resultClass = parser.readString([](char c) {
            return (c >= 'a' && c <= 'z') || c == '-';
        });
        if (resultClass == u"done")
            response.resultClass = ResultDone;
        else if (resultClass == u"running")
            response.resultClass = ResultRunning;
        else if (resultClass == u"connected")
            response.resultClass = ResultConnected;
        else if (resultClass == u"error")
            response.resultClass = ResultFail;
        else if (resultClass == u"exit")
            response.resultClass = ResultExit;
        else
            response.resultClass = ResultUnknown;

        if (!parser.isAtEnd() && parser.isCurrent(',')) {
            parser.advance();
            response.data.parseTuple_helper(parser);
            response.data.m_type = GdbMi::Tuple;
        }

        response.consoleStreamOutput = m_pendingConsoleStreamOutput;
        response.logStreamOutput = m_pendingLogStreamOutput;

        if (response.data.data().isEmpty()) {
            const int pos = m_pendingConsoleStreamOutput.indexOf("result={");
            response.data.fromString(
                pos >= 0 ? m_pendingConsoleStreamOutput.mid(pos) : m_pendingConsoleStreamOutput,
                m_outputDecoder);
        }
        m_pendingConsoleStreamOutput.clear();
        m_pendingLogStreamOutput.clear();

        handleResultRecord(&response);
        break;
    }
    case '*': {
        const QStringView asyncClass = parser.readString([](char c) {
            return (c >= 'a' && c <= 'z') || c == '-';
        });

        GdbMi result;
        if (!parser.isAtEnd() && parser.isCurrent(',')) {
            parser.advance();
            result.parseTuple_helper(parser);
            result.m_type = GdbMi::Tuple;
        }

        if (asyncClass == u"stopped") {
            if (m_inNativeMixedStep) {
                // The dumper steps from QML into a C++ method internally. Only the
                // final landing, reported after the 'left' marker, should surface.
                emit message("INTERMEDIATE *stopped NOTIFICATION IGNORED", LogWarning);
                break;
            }

            m_inferiorRunning = false;
            GdbMi stoppedThread;
            stoppedThread.m_type = GdbMi::Tuple;
            stoppedThread.addConst("id",
                                   result["stopped-threads"].data() == u"all"
                                       ? QString("all")
                                       : result["thread-id"].data());
            emit threadEvent(ThreadEvent::Stopped, stoppedThread);
            // gdb stops a recording that meets an instruction it cannot record
            // by a "signal 0", which is not one the user wants to hear about.
            const bool cannotRecord = m_pendingLogStreamOutput.contains(
                "Process record: failed to record execution log.");
            m_pendingConsoleStreamOutput.clear();
            m_pendingLogStreamOutput.clear();

            // A finished function leaves its value in a convenience variable, which
            // the dumpers report as the return value of the frame just left.
            const GdbMi resultVar = result["gdb-result-var"];
            m_resultVarName = resultVar.isValid() ? resultVar.data() : QString();

            const QString reason = result["reason"].data();

            // A stop names its reason and has a location to show it at, so
            // whatever the runtime said before it needs no explaining any more.
            // Several of the arms below resume and never reach the end of the
            // dispatch, so the clearing cannot wait until there.
            const bool isInferiorExit = reason == u"exited" || reason == u"exited-normally"
                                        || reason == u"exited-signalled";
            if (!isInferiorExit)
                m_sawTerminateMessage = false;

            // A watchpoint stop looks like any other one in the views, so the
            // value the debugger saw change is only in this record. gdb keeps
            // one record per watchpoint kind, and a read watchpoint has no
            // change to report: its record carries the value that was read.
            if (reason == u"watchpoint-trigger" || reason == u"read-watchpoint-trigger"
                    || reason == u"access-watchpoint-trigger") {
                const char *record = "wpt";
                if (reason == u"read-watchpoint-trigger")
                    record = "hw-rwpt";
                else if (reason == u"access-watchpoint-trigger")
                    record = "hw-awpt";
                const GdbMi wpt = result[record];
                const GdbMi value = result["value"];
                emit watchpointTriggered(wpt["number"].data(), wpt["exp"].data(),
                                         value["old"].data(), value["new"].data());
            }

            // Which breakpoint a stop belongs to is in this record only, and a
            // stop the user cannot place is one they have to go looking for. A
            // catchpoint stop comes under the name of the event it caught
            // rather than as a breakpoint hit, while it names its own number
            // the same way.
            if (reason == u"breakpoint-hit" || reason == u"fork" || reason == u"vfork"
                    || reason == u"exec" || reason == u"syscall-entry"
                    || reason == u"syscall-return") {
                const GdbMi number = result["bkptno"].isValid() ? result["bkptno"]
                                                                : result["number"];
                // A stop on the companion of a fork catchpoint belongs to the
                // catchpoint that was asked for.
                emit breakpointTriggered(m_catchpointCompanions.value(number.data(),
                                                                      number.data()),
                                         result["thread-id"].data());
            }

            // The interpreter is reachable from here on, so the debug service it
            // needs is enabled and a breakpoint it refused earlier inserted now. The dumpers stay out of it: an inferior
            // call from inside this frame suspends the inferior's other threads.
            // Only the hook's own stop is swallowed - the dumpers announce it,
            // since an internal breakpoint carries no number to recognize - and a
            // queued command or a requested interrupt is served first: the hook
            // stays until the queue is empty, so it comes back.
            const bool fromInterpreterHook = std::exchange(m_interpreterHookStop, false);
            if (fromInterpreterHook
                    && m_onStopCommands.isEmpty() && !m_interruptRequested
                    && result["frame"]["func"].data() == u"qt_qmlDebugObjectAvailable") {
                runCommand({"resolveInterpreterBreakpoints",
                            DebuggerCommand::NeedsTemporaryStop,
                           [this](const DebuggerResponse &response) {
                    m_interpreterBreakpointsPending = response.data["pending"].toInt() > 0;
                    runCommand({withDirection(m_runningReverse, "-exec-continue"),
                                [this](const DebuggerResponse &reply) {
                        m_inferiorRunning = reply.resultClass == ResultRunning;
                    }});
                }});
                break;
            }

            // A step that ended in a frame the user did not ask to see is
            // continued rather than reported: out of a function that only
            // forwards, into one that only wraps.
            if (m_startData.isSet(GdbImplFlag::SkipKnownFrames)
                    && (reason == u"end-stepping-range" || reason == u"function-finished")) {
                const GdbMi frame = result["frame"];
                // "func" in gdb's own records, "function" in a V4 frame.
                const QString function = frame["func"].isValid() ? frame["func"].data()
                                                                : frame["function"].data();
                const QString file = frame["file"].data();
                if (isLeavableFunction(function, file)) {
                    execute({ExecutionCommand::StepOut});
                    break;
                }
                if (isSkippableFunction(function, file)) {
                    execute({ExecutionCommand::StepIn});
                    break;
                }
            }

            if (m_expectTerminalTrap) {
                if (HostOsInfo::isWindowsHost() && reason.isEmpty()) {
                    m_expectTerminalTrap = false;
                    break;
                }
                if (!HostOsInfo::isWindowsHost() && reason == u"signal-received"
                        && result["signal-name"].data() == u"SIGCONT") {
                    m_expectTerminalTrap = false;
                    runRunRequestCommand("-exec-continue");
                    break;
                }
            }

            if (isInferiorExit) {
                if (!m_onStopCommands.isEmpty()) {
                    m_interruptRequested = false;
                    failOnStopCommands();
                }
                const bool byRuntime = std::exchange(m_sawTerminateMessage, false);
                if (reason == u"exited") {
                    emit inferiorDone({result["exit-code"].toInt(), InferiorExitStatus::Normal,
                                       {}, byRuntime});
                } else if (reason == u"exited-normally") {
                    emit inferiorDone({0, InferiorExitStatus::Normal, {}, byRuntime});
                } else {
                    emit inferiorDone({0, InferiorExitStatus::Crash,
                                       result["signal-name"].data(), byRuntime});
                }
                break;
            }

            if (m_startFailed) {
                m_attachPhase = AttachPhase::Idle;
                break;
            }

            if (m_attachPhase == AttachPhase::AwaitingConnect) {
                const auto *remoteData = std::get_if<AttachToRemoteServerData>(&m_startData.inferiorStartData);
                const bool isRemoteAttachPid = remoteData && remoteData->attachPid.isValid();
                const bool isTerminalStub
                    = std::holds_alternative<AttachToTerminalStubData>(m_startData.inferiorStartData);
                m_attachPhase = AttachPhase::Stopped;
                // The stop of the connect can arrive before its answer, which
                // then only resumes it: who does that is said here, where the
                // stop is reported, rather than where the resume is sent.
                const bool resume = isTerminalStub
                                    || (remoteData
                                        && m_startData.isSet(GdbImplFlag::ContinueInsteadOfRun));
                if (!isRemoteAttachPid) {
                    emit inferiorEvent(resume ? InferiorEvent::RunAndInferiorStopOkAndResuming
                                              : InferiorEvent::RunAndInferiorStopOk);
                }
                if (isRemoteAttachPid || isTerminalStub)
                    continueAfterAttach();
            } else if (m_attachPhase == AttachPhase::Continuing) {
            } else if (!m_onStopCommands.isEmpty()) {
                const bool wasInterruptRequested = m_interruptRequested;
                // Only the interrupt this queue asked for, and only while it
                // means to undo it again, is a stop the engine did not do.
                // Telling it would have it reload a stack from an inferior that
                // is about to run again, and re-sync the breakpoints - which
                // queues another command of the same kind, so the interrupt
                // repeats for as long as the engine answers. A breakpoint, a
                // signal or the engine's own interrupt is a stop it has to see,
                // whatever the queue wanted.
                const bool ours = std::exchange(m_temporaryStopRequested, false)
                                  && m_onStopWantContinue;
                m_interruptRequested = false;
                const QList<DebuggerCommand> commands = m_onStopCommands;
                m_onStopCommands.clear();
                m_onStopWantContinue = false;
                if (!ours) {
                    emit inferiorEvent(wasInterruptRequested ? InferiorEvent::StopOk
                                                             : InferiorEvent::SpontaneousStop);
                }
                for (const DebuggerCommand &queuedCommand : commands)
                    runCommandNow(queuedCommand);
                if (ours) {
                    m_resumingFromTemporaryStop = true;
                    runRunRequestCommand(withDirection(m_runningReverse, "-exec-continue"));
                }
                break;
            } else {
                const bool wasInterruptRequested = m_interruptRequested;
                m_interruptRequested = false;
                emit inferiorEvent(wasInterruptRequested ? InferiorEvent::StopOk
                                                         : InferiorEvent::SpontaneousStop);
                if (cannotRecord) {
                    emit recordingFailed();
                } else if (reason == u"signal-received") {
                    emit signalReceived(result["signal-name"].data(),
                                        result["signal-meaning"].data());
                } else {
                    emit stopReasonReported(reason);
                }
            }

            const GdbMi frame = result["frame"];
            const int lineNumber = frame["line"].toInt();
            if (lineNumber != 0 && !isInterpreterHookFrame(frame)) {
                FilePath fileName = FilePath::fromUserInput(frame["fullname"].data());
                if (fileName.isEmpty())
                    fileName = FilePath::fromUserInput(frame["file"].data());
                if (fileName.exists())
                    emit locationChanged(fileName, lineNumber);
            }
        } else if (asyncClass == u"running") {
            // A console command of the user's resumes the inferior without the
            // engine asking, and this record is the only word of it. The stop that
            // ends the command can only be reported from a running state. A resume
            // the engine did ask for has set the flag from the result record
            // already, which is what keeps an internal one silent.
            if (!m_inNativeMixedStep && !m_inferiorRunning) {
                m_inferiorRunning = true;
                emit threadEvent(ThreadEvent::Running, result);
                emit inferiorEvent(InferiorEvent::RunRequested);
                emit inferiorEvent(InferiorEvent::RunOk);
            }
        }
        break;
    }
    case '=': {
        const QStringView asyncClass = parser.readString([](char c) {
            return (c >= 'a' && c <= 'z') || c == '-';
        });

        GdbMi result;
        if (!parser.isAtEnd() && parser.isCurrent(',')) {
            parser.advance();
            result.parseTuple_helper(parser);
            result.m_type = GdbMi::Tuple;
        }

        if (asyncClass == u"library-loaded")
            emit libraryEvent(LibraryEvent::Loaded, result);
        else if (asyncClass == u"library-unloaded")
            emit libraryEvent(LibraryEvent::Unloaded, result);
        else if (asyncClass == u"thread-group-started") {
            m_inferiorPid = result["pid"].data().toLongLong();
            emit inferiorPidKnown(ProcessHandle(m_inferiorPid));
            emit threadEvent(ThreadEvent::GroupCreated, result);
        }
        else if (asyncClass == u"thread-group-exited")
            emit threadEvent(ThreadEvent::GroupExited, result);
        else if (asyncClass == u"thread-created")
            emit threadEvent(ThreadEvent::Created, result);
        else if (asyncClass == u"thread-exited")
            emit threadEvent(ThreadEvent::Exited, result);
        else if (asyncClass == u"thread-selected")
            emit threadEvent(ThreadEvent::Selected, result);
        else if (asyncClass == u"breakpoint-created") {
            const GdbMi bkpt = result["bkpt"];
            const QString number = bkpt["number"].data();
            if (m_catchpointsInFlight > 0)
                m_lastAnnouncedCatchpoint = bkpt;
            else if (m_ownBreakpointsInFlight > 0)
                registerInternalBreakpointNumber(number);
            else if (!m_internalBreakpointNumbers.contains(number))
                emit breakpointEvent(0, BreakpointOp::Insert, true, bkpt);
        }
        else if (asyncClass == u"breakpoint-deleted") {
            const QString number = result["id"].data();
            if (!m_internalBreakpointNumbers.contains(number)) {
                GdbMi deleted;
                deleted.m_type = GdbMi::Tuple;
                deleted.addConst("number", number);
                emit breakpointEvent(0, BreakpointOp::Remove, true, deleted);
            }
        }
        else if (asyncClass == u"breakpoint-modified") {
            const QString number = result["bkpt"]["number"].data();
            if (!m_internalBreakpointNumbers.contains(number)) {
                GdbMi list;
                list.m_type = GdbMi::List;
                list.addChild(result["bkpt"]);
                emit breakpointModified(list);
            }
        }
        break;
    }
    case '~': {
        const QString data = parser.readCString();
        emit message(data, LogOutput);
        if (data.startsWith("interpreteravailable={")) {
            m_interpreterHookStop = true;
            break;
        }
        if (data.startsWith("nativemixedstep={")) {
            GdbMi allData;
            allData.fromStringMultiple(data, m_outputDecoder);
            m_inNativeMixedStep = allData["nativemixedstep"]["state"].data() == "entered";
            break;
        }
        if (data.startsWith("tracepointhit={")) {
            GdbMi allData;
            allData.fromStringMultiple(data, m_outputDecoder);
            handleTracepointHit(allData["tracepointhit"]);
            break;
        }
        if (data.startsWith("tracepointmodified=")) {
            GdbMi allData;
            allData.fromStringMultiple(data, m_outputDecoder);
            emit breakpointModified(allData["tracepointmodified"]);
            break;
        }
        if (data.startsWith("interpreterasync={")) {
            GdbMi allData;
            allData.fromStringMultiple(data, m_outputDecoder);
            if (allData["asyncclass"].data() == "breakpointmodified") {
                GdbMi list;
                list.m_type = GdbMi::List;
                list.addChild(allData["interpreterasync"]);
                emit breakpointModified(list);
            }
            break;
        }
        if (data.startsWith("interpreterresult={")) {
            GdbMi allData;
            allData.fromStringMultiple(data, m_outputDecoder);
            DebuggerResponse response;
            response.resultClass = ResultDone;
            response.data = allData["interpreterresult"];
            response.token = allData["token"].toInt();
            handleResultRecord(&response);
            break;
        }
        // gdb announces a debuginfod download with one line and then fetches
        // silently, which looks exactly like a debugger that stopped answering.
        if (data.startsWith("Downloading") && data.contains("separate debug info"))
            m_debuginfodDownloadInProgress = true;
        // Reading symbols, downloading them, and attaching to the threads are
        // the slow parts of a start, and gdb says so as it goes.
        if (data.startsWith("Reading symbols from ") || data.startsWith("Downloading")
            || data.startsWith("[New ") || data.startsWith("[Thread ")) {
            emit progressMessage(data.trimmed());
        }
        m_pendingConsoleStreamOutput += data;
        break;
    }
    case '&': {
        const QString data = parser.readCString();
        emit message(data, LogOutput);
        m_pendingLogStreamOutput += data;
        break;
    }
    case '@': {
        const QString data = parser.readCString();
        if (isTerminateMessage(data))
            m_sawTerminateMessage = true;
        emit message(data, AppOutput);
        break;
    }
    default:
        if (isTerminateMessage(line))
            m_sawTerminateMessage = true;
        emit message(line, AppOutput);
        break;
    }
}

void GdbImpl::handleResultRecord(DebuggerResponse *response)
{
    const int token = response->token;
    if (token <= 0)
        return;

    if (!m_commandForToken.contains(token)) {
        // A resume gdb cannot insert the breakpoints for gets a second answer
        // after the ^running, and no *stopped.
        if (response->resultClass == ResultFail && m_inferiorRunning
                && response->data["msg"].data() == "Command aborted.") {
            handleAbortedRun(*response);
            return;
        }
        emit message(QString("GdbImpl: no command found for token %1").arg(token), LogError);
        return;
    }
    const DebuggerCommand cmd = m_commandForToken.take(token);
    if (m_startData.isSet(GdbImplFlag::LogTimeStamps)) {
        const int elapsed = QTime::fromMSecsSinceStartOfDay(cmd.postTime)
                                .msecsTo(QTime::currentTime());
        emit message(QString("Response time: %1: %2 s").arg(cmd.function).arg(elapsed / 1000.),
                     LogTime);
    }
    if (token < m_oldestAcceptableToken && (cmd.flags & DebuggerCommand::Discardable)) {
        emit message(QString("GdbImpl: skipping stale result for token %1").arg(token),
                     LogMiscInput);
        return;
    }
    if (cmd.callback)
        cmd.callback(*response);
}

void GdbImpl::failOnStopCommands()
{
    m_onStopWantContinue = false;
    m_temporaryStopRequested = false;
    const QList<DebuggerCommand> commands = std::exchange(m_onStopCommands, {});
    for (const DebuggerCommand &queuedCommand : commands) {
        if (queuedCommand.callback) {
            DebuggerResponse failResponse;
            failResponse.resultClass = ResultFail;
            queuedCommand.callback(failResponse);
        }
    }
}

void GdbImpl::handleAbortedRun(const DebuggerResponse &response)
{
    m_inferiorRunning = false;
    const bool wasInterruptRequested = std::exchange(m_interruptRequested, false);
    m_temporaryStopRequested = false;
    m_onStopWantContinue = false;
    const QList<DebuggerCommand> commands = std::exchange(m_onStopCommands, {});
    emit inferiorEvent(wasInterruptRequested ? InferiorEvent::StopOk
                                             : InferiorEvent::SpontaneousStop);
    QString reason = response.logStreamOutput.trimmed();
    if (reason.contains("Cannot insert "))
        reason += '\n' + breakpointInsertionHint(reason);
    if (!reason.isEmpty())
        emit message(reason, StatusBar);
    for (const DebuggerCommand &queuedCommand : commands)
        runCommandNow(queuedCommand);
}
} // namespace Debugger::Internal
