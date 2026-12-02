// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "bridgeengine.h"

#include "bridgeimpl.h"

#include <debugger/genericdebuggerengine.h>

#include <debugger/dap/dapclient.h>

#include <debugger/gdb/gdbengine.h>

#include <debugger/breakhandler.h>
#include <debugger/debuggeractions.h>
#include <debugger/debuggerconstants.h>
#include <debugger/debuggerinternalconstants.h>
#include <debugger/debuggerprotocol.h>
#include <debugger/debuggersourcepathmappingwidget.h>

#include <utils/algorithm.h>
#include <utils/macroexpander.h>
#include <debugger/debuggertr.h>
#include <debugger/disassembleragent.h>
#include <debugger/disassemblerlines.h>
#include <debugger/memoryagent.h>
#include <debugger/moduleshandler.h>
#include <debugger/registerhandler.h>
#include <debugger/stackhandler.h>
#include <debugger/threaddata.h>
#include <debugger/watchhandler.h>

#include <coreplugin/icore.h>

#include <projectexplorer/abi.h>

#include <utils/environment.h>
#include <utils/mimeconstants.h>
#include <utils/mimeutils.h>
#include <utils/qtcassert.h>
#include <utils/qtcprocess.h>
#include <utils/widgets.h>

#include <projectexplorer/abi.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/runcontrol.h>

#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringDecoder>

using namespace Core;
using namespace Utils;

namespace Debugger::Internal {

Q_LOGGING_CATEGORY(bridgeEngineLog, "qtc.dbg.bridgeengine", QtWarningMsg)

// Runs the debugger process (gdb hosting gdbbridge.py) and exposes its stdio
// to the DapClient. Kept separate from the dap/ ProcessDataProvider to avoid
// coupling the bridge engine to that translation unit.
class BridgeDataProvider : public IDataProvider
{
public:
    BridgeDataProvider(const DebuggerRunParameters &rp,
                       const CommandLine &cmd,
                       QObject *parent = nullptr)
        : IDataProvider(parent)
        , m_runParameters(rp)
        , m_cmd(cmd)
    {
        connect(&m_proc, &Process::started, this, &IDataProvider::started);
        connect(&m_proc, &Process::done, this, &IDataProvider::done);
        connect(&m_proc, &Process::readyReadStandardOutput,
                this, &IDataProvider::readyReadStandardOutput);
        connect(&m_proc, &Process::readyReadStandardError,
                this, &IDataProvider::readyReadStandardError);
    }

    ~BridgeDataProvider() override
    {
        m_proc.kill();
        m_proc.waitForFinished();
    }

    void start() override
    {
        m_proc.setProcessMode(ProcessMode::Writer);
        if (m_runParameters.debugger().workingDirectory.isDir())
            m_proc.setWorkingDirectory(m_runParameters.debugger().workingDirectory);
        Environment gdbEnv = m_runParameters.debugger().environment;
        gdbEnv.setupEnglishOutput();
        setupDebugInfoDEnvironment(gdbEnv);
        m_proc.setEnvironment(gdbEnv);
        m_proc.setCommand(m_cmd);
        m_proc.start();
    }

    bool isRunning() const override { return m_proc.isRunning(); }
    void writeRaw(const QByteArray &data) override
    {
        if (m_proc.state() == ProcessState::Running)
            m_proc.writeRaw(data);
    }
    void kill() override { m_proc.kill(); }
    void interrupt() override { m_proc.interrupt(); }
    QByteArray readAllStandardOutput() override { return m_proc.readAllStandardOutput().toUtf8(); }
    QString readAllStandardError() override { return m_proc.readAllStandardError(); }
    int exitCode() const override { return m_proc.exitCode(); }
    QString executable() const override { return m_proc.commandLine().executable().toUserOutput(); }

    QProcess::ExitStatus exitStatus() const override { return toQProcess(m_proc.exitStatus()); }
    QProcess::ProcessError error() const override { return toQProcess(m_proc.error()); }
    Utils::ProcessResult result() const override { return m_proc.result(); }
    QString exitMessage() const override { return m_proc.exitMessage(); }

private:
    Utils::Process m_proc;
    const DebuggerRunParameters m_runParameters;
    const CommandLine m_cmd;
};

class BridgeClient : public DapClient
{
public:
    BridgeClient(IDataProvider *provider, QObject *parent = nullptr)
        : DapClient(provider, parent)
    {}

private:
    const QLoggingCategory &logCategory() override { return bridgeEngineLog(); }
};

BridgeEngine::BridgeEngine()
{
    setObjectName("BridgeEngine");
    setDebuggerName("Gdb");
    setDebuggerType("Bridge");
    setToolTipHandling(ToolTipHandling::IfStoppedInferior);
}

void BridgeEngine::setupEngine()
{
    QTC_ASSERT(state() == EngineSetupRequested, qCDebug(bridgeEngineLog) << state());

    const DebuggerRunParameters &rp = runParameters();
    const FilePath dumperDir = ICore::resourcePath("debugger");

    CommandLine cmd{rp.debugger().command.executable(), {"--nw", "-q"}};
    if (!settings().loadGdbInit())
        cmd.addArg("--nx");
    cmd.addArgs({"-iex", "python sys.path.insert(1, '" + dumperDir.path() + "')"});
    cmd.addArgs({"-iex", "python from gdbbridge import *"});
    cmd.addArgs({"-ex", "python theDumper.runDapServer()"});

    IDataProvider *dataProvider = new BridgeDataProvider(rp, cmd, this);
    m_dapClient = new BridgeClient(dataProvider, this);

    connectDataGeneratorSignals();
    m_dapClient->dataProvider()->start();
}

void BridgeEngine::connectDataGeneratorSignals()
{
    if (!m_dapClient)
        return;

    connect(m_dapClient, &DapClient::started, this, &BridgeEngine::handleDapStarted);
    connect(m_dapClient, &DapClient::done, this, &BridgeEngine::handleDapDone);
    connect(m_dapClient, &DapClient::readyReadStandardError,
            this, &BridgeEngine::readDapStandardError);
    connect(m_dapClient, &DapClient::unframedOutput,
            this, [this](const QString &text) { showMessage(text, LogOutput); });

    connect(m_dapClient, &DapClient::responseReady, this, &BridgeEngine::handleResponse);
    connect(m_dapClient, &DapClient::eventReady, this, &BridgeEngine::handleEvent);
}

void BridgeEngine::handleDapStarted()
{
    notifyEngineSetupOk();
    QTC_ASSERT(state() == EngineRunRequested, qCDebug(bridgeEngineLog) << state());

    // Not sendInitialize(): the user's extra dumpers have to travel with it.
    // The bridge sets the dumpers up while answering, so a later request would
    // be too late.
    QJsonObject args{{"clientID", "QtCreator"}, {"clientName", "QtCreator"}};
    const FilePath extraDumperFile = settings().extraDumperFile();
    if (extraDumperFile.isReadableFile())
        args.insert("qtcDumperFiles", QJsonArray{extraDumperFile.path()});
    const QString extraDumperCommands = settings().extraDumperCommands();
    if (!extraDumperCommands.isEmpty())
        args.insert("qtcDumperCommands", extraDumperCommands);
    m_dapClient->postRequest("initialize", args);
}

// The environment the inferior should run in, as the difference against the
// debugger's own: only what the run configuration actually changes travels, so
// nothing the inferior legitimately inherits is stripped. Mirrors what
// GdbEngine::setEnvironmentVariables() sends.
static QJsonArray inferiorEnvironment(const DebuggerRunParameters &rp)
{
    QJsonArray items;
    // Diff against the environment gdb actually runs with, English forcing
    // included, so the inferior does not silently keep the debugger's locale
    // either. (GdbEngine diffs against the plain debugger environment and
    // leaks it.)
    Environment gdbEnv = rp.debugger().environment;
    gdbEnv.setupEnglishOutput();
    setupDebugInfoDEnvironment(gdbEnv);
    const EnvironmentItems diff = gdbEnv.diff(rp.inferior().environment);
    for (const EnvironmentItem &item : diff) {
        // gdb on Windows spells the path variable in all uppercase.
        const bool isWindowsPath = HostOsInfo::isWindowsHost()
                                   && item.name.compare("path", Qt::CaseInsensitive) == 0;
        const bool unset = item.operation == EnvironmentItem::Unset
                           || item.operation == EnvironmentItem::SetDisabled;
        const QString name = isWindowsPath ? QString("PATH") : item.name;
        if (!unset && name != item.name) {
            // Drop the differently cased one, or the inferior gets both.
            items.append(QJsonObject{{"name", item.name}, {"value", QString()},
                                     {"unset", true}});
        }
        items.append(QJsonObject{{"name", name},
                                 {"value", unset ? QString() : item.value},
                                 {"unset", unset}});
    }
    return items;
}

// Where the target's sources and libraries are: without this, gdb looks for
// them at the paths recorded in the debug info, which are the build machine's.
void BridgeEngine::configureTarget()
{
    const DebuggerRunParameters &rp = runParameters();
    QJsonArray mappings;
    const SourcePathMap sourcePathMap =
        mergeStartParametersSourcePathMap(rp, mergePlatformQtPath(rp, userSourcePathMap(rp)));
    for (auto it = sourcePathMap.cbegin(), end = sourcePathMap.cend(); it != end; ++it)
        mappings.append(QJsonObject{{"from", it.key()}, {"to", expand(it.value())}});

    QJsonArray sourceDirectories;
    for (const QString &location : rp.debugSourceLocation()) {
        if (QDir(location).exists())
            sourceDirectories.append(location);
        else
            showMessage("# directory does not exist: " + location, LogInput);
    }

    QJsonObject args;
    if (!mappings.isEmpty())
        args.insert("sourcePathMap", mappings);
    if (!sourceDirectories.isEmpty())
        args.insert("sourceDirectories", sourceDirectories);
    if (!rp.sysRoot().isEmpty())
        args.insert("sysroot", rp.sysRoot().path());
    if (!args.isEmpty())
        m_dapClient->postRequest("qtc/configureTarget", args);
}

void BridgeEngine::runStartupCommands()
{
    // Where GdbEngine::loadInitScript() runs them: the dumpers are up, the
    // target is not set up yet, so these can still influence it.
    const FilePath script = runParameters().overrideStartScript();
    if (!script.isEmpty()) {
        if (script.isReadableFile()) {
            m_dapClient->postRequest("qtc/runUserCommands",
                                     QJsonObject{{"script", script.path()}});
        } else {
            AsynchronousMessageBox::warning(
                Tr::tr("Cannot Find Debugger Initialization Script"),
                Tr::tr("The debugger settings point to a script file at \"%1\", "
                       "which is not accessible. If a script file is not needed, "
                       "consider clearing that entry to avoid this warning.")
                    .arg(script.toUserOutput()));
        }
        return;
    }

    const QString commands = nativeStartupCommands().trimmed();
    if (!commands.isEmpty())
        m_dapClient->postRequest("qtc/runUserCommands",
                                 QJsonObject{{"commands", commands}});
}

void BridgeEngine::handleDapInitialize()
{
    QTC_ASSERT(state() == EngineRunRequested, qCDebug(bridgeEngineLog) << state());

    runStartupCommands();

    // Before the program is loaded: a sysroot has to be known by then.
    configureTarget();

    const DebuggerRunParameters &rp = runParameters();
    if (rp.isLocalAttachEngine()) {
        m_dapClient->postRequest("attach",
                                 QJsonObject{{"pid", qint64(rp.attachPid().pid())}});
        return;
    }

    // Not sendLaunch(): the inferior would inherit gdb's working directory and
    // environment, which are the debugger's, not the debuggee's - a Qt
    // application then typically fails to start at all.
    const CommandLine &command = rp.inferior().command;
    // One entry per argument, not the joined string: the bridge quotes them
    // individually, so an argument containing spaces stays one argument.
    // CommandLine::splitArguments() drops the error, and unbalanced quoting
    // has no sensible reading - running something else instead is worse than
    // saying so.
    ProcessArgs::SplitError splitError = ProcessArgs::SplitOk;
    const QStringList arguments = ProcessArgs::splitArgs(command.arguments(),
                                                        command.executable().osType(),
                                                        false, &splitError);
    if (splitError != ProcessArgs::SplitOk) {
        notifyEngineRunFailed();
        AsynchronousMessageBox::critical(
            Tr::tr("Cannot Start Application"),
            Tr::tr("The arguments \"%1\" cannot be split: the quoting is unbalanced.")
                .arg(command.arguments()));
        return;
    }
    QJsonArray inferiorArgs;
    for (const QString &argument : arguments)
        inferiorArgs.append(argument);
    QJsonObject args{{"noDebug", false},
                     {"program", command.executable().path()},
                     {"args", inferiorArgs}};
    if (!rp.inferior().workingDirectory.isEmpty())
        args.insert("cwd", rp.inferior().workingDirectory.path());
    const QJsonArray environment = inferiorEnvironment(rp);
    if (!environment.isEmpty())
        args.insert("env", environment);
    m_dapClient->postRequest("launch", args);
}

void BridgeEngine::handleDapEventInitialized()
{
    QTC_ASSERT(state() == EngineRunRequested, qCDebug(bridgeEngineLog) << state());

    m_dapClient->sendConfigurationDone();
}

void BridgeEngine::handleDapConfigurationDone()
{
    // A failed launch has taken the engine out of this state already, and the
    // configurationDone that went out with it is still answered.
    QTC_ASSERT(state() == EngineRunRequested, qCDebug(bridgeEngineLog) << state(); return);

    // For both launch and attach the bridge reports the initial stop via a
    // 'stopped' event (attach stops the target immediately), so the inferior
    // starts out nominally running and the stopped event drives the rest.
    notifyEngineRunAndInferiorRunOk();
}

void BridgeEngine::executeDebuggerCommand(const QString &command)
{
    if (state() != InferiorStopOk) {
        // The bridge sits in gdb while the inferior runs, so the request would
        // be read at the next stop and run then - long after it was typed.
        showMessage(Tr::tr("The debugger console needs the program to be stopped."),
                    LogError);
        return;
    }

    m_dapClient->postRequest("qtc/executeCommand", QJsonObject{{"command", command}});
}

void BridgeEngine::handleExecuteCommandResponse(const QJsonObject &response)
{
    // gdb prints to its stdout, which is the protocol stream, so the bridge
    // captures the output and reports it here instead.
    const QJsonObject body = response.value("body").toObject();
    const QString output = body.value("output").toString();
    if (!output.isEmpty())
        showMessage(output, LogOutput);
    const QString error = body.value("error").toString();
    if (!error.isEmpty())
        showMessage(error, LogError);
}

void BridgeEngine::shutdownInferior()
{
    QTC_ASSERT(state() == InferiorShutdownRequested, qCDebug(bridgeEngineLog) << state());

    m_dapClient->sendDisconnect();
    notifyInferiorShutdownFinished();
}

void BridgeEngine::shutdownEngine()
{
    QTC_ASSERT(state() == EngineShutdownRequested, qCDebug(bridgeEngineLog) << state());

    m_dapClient->sendTerminate();
    m_dapClient->dataProvider()->kill();
}

void BridgeEngine::abortDebuggerProcess()
{
    // shutdownEngine() already kills, so this is the way out of a shutdown
    // that did not finish: the process is gone, nothing will report it.
    IDataProvider *provider = m_dapClient->dataProvider();
    if (provider->isRunning())
        provider->kill();
    else
        notifyEngineShutdownFinished();
}

void BridgeEngine::interruptInferior()
{
    // The bridge server is synchronous - while the inferior runs it is blocked
    // in gdb.execute() and cannot service a DAP 'pause' request. Interrupt gdb
    // with a signal instead (as interactive Ctrl-C does); gdb stops the
    // inferior and the resulting 'stopped' event drives the transition.
    m_dapClient->dataProvider()->interrupt();
}

// 'Operate by instruction' is a step granularity in DAP.
QJsonObject BridgeEngine::stepArguments(bool byInstruction) const
{
    QJsonObject args{{"threadId", m_currentThreadId}};
    if (byInstruction)
        args.insert("granularity", "instruction");
    return args;
}

void BridgeEngine::executeStepIn(bool byInstruction)
{
    if (m_currentThreadId == -1)
        return;

    notifyInferiorRunRequested();
    m_dapClient->postRequest("stepIn", stepArguments(byInstruction));
}

void BridgeEngine::executeStepOut()
{
    if (m_currentThreadId == -1)
        return;

    notifyInferiorRunRequested();
    m_dapClient->sendStepOut(m_currentThreadId);
}

void BridgeEngine::executeStepOver(bool byInstruction)
{
    if (m_currentThreadId == -1)
        return;

    notifyInferiorRunRequested();
    m_dapClient->postRequest("next", stepArguments(byInstruction));
}

void BridgeEngine::continueInferior()
{
    notifyInferiorRunRequested();
    m_dapClient->sendContinue(m_currentThreadId);
}

void BridgeEngine::executeRunToLine(const ContextData &data)
{
    // Temporary breakpoint at the location, then continue until it is hit.
    // Same response-then-execute shape as continueInferior().
    notifyInferiorRunRequested();
    QJsonObject args;
    if (data.address) {
        args.insert("address", QString("0x%1").arg(data.address, 0, 16));
    } else {
        args.insert("file", data.fileName.path());
        args.insert("line", data.textPosition.line);
    }
    m_dapClient->postRequest("qtc/runToLine", args);
}

void BridgeEngine::executeRunToFunction(const QString &functionName)
{
    // Temporary breakpoint at the function, then continue until it is hit.
    // Same response-then-execute shape as continueInferior().
    notifyInferiorRunRequested();
    m_dapClient->postRequest("qtc/runToFunction", QJsonObject{{"function", functionName}});
}

void BridgeEngine::executeJumpToLine(const ContextData &data)
{
    // The bridge lands on the target through gdb's own jump, so the move
    // arrives as an ordinary stop.
    QJsonObject args;
    if (data.address)
        args.insert("address", QString("0x%1").arg(data.address, 0, 16));
    else {
        args.insert("file", data.fileName.path());
        args.insert("line", data.textPosition.line);
    }
    m_dapClient->postRequest("qtc/jumpToLine", args);
}

void BridgeEngine::activateFrame(int frameIndex)
{
    if (state() != InferiorStopOk && state() != InferiorUnrunnable)
        return;

    StackHandler *handler = stackHandler();
    QTC_ASSERT(frameIndex < handler->stackSize(), return);
    handler->setCurrentIndex(frameIndex);
    const StackFrame frame = handler->currentFrame();
    if (frame.ofCompanion) {
        // It belongs to the debugger of the other language, which is the one
        // that can stand in it. Showing its source is all this one can do,
        // and without one there is nothing to disassemble either.
        if (frame.isUsable())
            gotoLocation(frame);
        watchHandler()->removeLocals();
        return;
    }
    gotoLocation(frame);

    m_currentStackFrameId = handler->currentFrame().debuggerId;
    updateLocals();
}

void BridgeEngine::selectThread(const Thread &thread)
{
    m_currentThreadId = thread->id().toInt();
    threadsHandler()->setCurrentThread(thread);
    // Not just the locals: the frame id they are fetched for belongs to the
    // thread we are leaving.
    updateAll();
}

bool BridgeEngine::acceptsBreakpoint(const BreakpointParameters &bp) const
{
    switch (bp.type) {
    case BreakpointByFunction:
    case BreakpointByAddress:
    case BreakpointAtThrow:
    case BreakpointAtCatch:
    case BreakpointAtMain:
    case BreakpointAtFork:
    case BreakpointAtExec:
    case BreakpointAtSysCall:
    case WatchpointAtAddress:
    case WatchpointAtExpression:
        return true;
    default:
        // By file and line, which needs a file the bridge can break in.
        break;
    }
    const auto mimeType = Utils::mimeTypeForFile(bp.fileName);
    return mimeType.matchesName(Utils::Constants::C_HEADER_MIMETYPE)
           || mimeType.matchesName(Utils::Constants::C_SOURCE_MIMETYPE)
           || mimeType.matchesName(Utils::Constants::CPP_HEADER_MIMETYPE)
           || mimeType.matchesName(Utils::Constants::CPP_SOURCE_MIMETYPE);
}

void BridgeEngine::insertBreakpoint(const Breakpoint &bp)
{
    // Native incremental insert: serialize the requested parameters with the
    // shared addToCommand() and let the bridge create one gdb breakpoint.
    // Correlation back is by the stable modelid, not file:line.
    QTC_ASSERT(bp, return);
    QTC_CHECK(bp->state() == BreakpointInsertionRequested);
    notifyBreakpointInsertProceeding(bp);

    DebuggerCommand cmd("insertBreakpoint");
    bp->addToCommand(runParameters().buildDirectory(), &cmd);
    if (bp->requestedParameters().type == BreakpointAtMain) {
        // Which symbol main() is depends on the toolchain, as in GdbEngine.
        const bool windowsEntryPoint = runParameters().toolChainAbi().os() == ProjectExplorer::Abi::WindowsOS
                                       && !usesTerminal();
        cmd.arg("function", windowsEntryPoint ? "qMain" : "main");
    }
    m_dapClient->postRequest("qtc/insertBreakpoint", cmd.args.toObject());
}

void BridgeEngine::updateBreakpoint(const Breakpoint &bp)
{
    QTC_ASSERT(bp, return);
    notifyBreakpointChangeProceeding(bp);

    DebuggerCommand cmd("updateBreakpoint");
    bp->addToCommand(runParameters().buildDirectory(), &cmd);
    m_dapClient->postRequest("qtc/updateBreakpoint", cmd.args.toObject());
}

void BridgeEngine::removeBreakpoint(const Breakpoint &bp)
{
    QTC_ASSERT(bp, return);
    QTC_CHECK(bp->state() == BreakpointRemoveRequested);
    notifyBreakpointRemoveProceeding(bp);

    DebuggerCommand cmd("removeBreakpoint");
    cmd.arg("modelid", bp->modelId());
    cmd.arg("id", bp->responseId());
    m_dapClient->postRequest("qtc/removeBreakpoint", cmd.args.toObject());
}

void BridgeEngine::handleBkpt(const GdbMi &bkpt, const Breakpoint &bp)
{
    // Mirrors GdbEngine::handleBkpt: populate the primary breakpoint and any
    // sub-locations from the MI 'bkpt' shape via the shared updateFromGdbOutput.
    const GdbMi locations = bkpt["locations"];
    if (locations.isValid()) {
        for (const GdbMi &location : locations) {
            const QString subnr = location["number"].data();
            SubBreakpoint sub = bp->findOrCreateSubBreakpoint(subnr);
            QTC_ASSERT(sub, return);
            sub->params.updateFromGdbOutput(location, runParameters());
            sub->params.type = bp->type();
        }
    }

    bp->setResponseId(bkpt["number"].data());
    bp->updateFromGdbOutput(bkpt, runParameters());
}

void BridgeEngine::loadSymbols(const Utils::FilePath &moduleName)
{
    m_dapClient->postRequest("qtc/loadSymbols",
                             QJsonObject{{"module", moduleName.path()}});
}

void BridgeEngine::requestModuleSymbols(const Utils::FilePath &moduleName)
{
    m_dapClient->postRequest("qtc/fetchSymbols",
                             QJsonObject{{"module", moduleName.path()}});
}

void BridgeEngine::handleFetchSymbolsResponse(const QJsonObject &response)
{
    const QJsonObject body = response.value("body").toObject();
    Symbols symbols;
    for (const QJsonValue &value : body.value("symbols").toArray()) {
        const QJsonObject item = value.toObject();
        Symbol symbol;
        symbol.state = item.value("state").toString();
        symbol.address = item.value("address").toString();
        symbol.name = item.value("name").toString();
        symbol.section = item.value("section").toString();
        symbol.demangled = item.value("demangled").toString();
        symbols.append(symbol);
    }
    showModuleSymbols(FilePath::fromUserInput(body.value("module").toString()), symbols);
}


void BridgeEngine::loadAllSymbols()
{
    m_dapClient->postRequest("qtc/loadSymbols", QJsonObject{{"all", true}});
}

void BridgeEngine::reloadModules()
{
    if (state() == InferiorRunOk || state() == InferiorStopOk)
        m_dapClient->postRequest("qtc/fetchModules", {});
}

// One library, as it is loaded or unloaded: the full list is only fetched when
// someone asks for it, so without these the view lags behind the session.
void BridgeEngine::handleLibraryEvent(const QJsonObject &body)
{
    const QString reported = body.value("path").toString();
    const FilePath path = runParameters().inferior().command.executable().withNewPath(reported);
    if (body.value("reason").toString() == "unloaded") {
        modulesHandler()->removeModule(path);
        showStatusMessage(Tr::tr("Library %1 unloaded.").arg(reported), 1000);
        return;
    }

    Module module;
    module.modulePath = path;
    module.hostPath = FilePath::fromUserInput(reported);
    module.moduleName = module.hostPath.baseName();
    modulesHandler()->updateModule(module);
    showStatusMessage(Tr::tr("Library %1 loaded.").arg(reported), 1000);
}

void BridgeEngine::handleFetchModulesResponse(const QJsonObject &response)
{
    ModulesHandler *handler = modulesHandler();
    handler->beginUpdateAll();
    const FilePath inferior = runParameters().inferior().command.executable();
    for (const QJsonValue &value : response.value("body").toObject().value("modules").toArray()) {
        const QJsonObject item = value.toObject();
        Module module;
        // withNewPath(): the paths are the target's, which is not the host for
        // a remote inferior.
        module.modulePath = inferior.withNewPath(item.value("path").toString());
        module.moduleName = module.modulePath.baseName();
        module.startAddress = quint64(item.value("startAddress").toInteger());
        module.endAddress = quint64(item.value("endAddress").toInteger());
        module.symbolsRead = item.value("symbolsRead").toBool() ? Module::ReadOk
                                                               : Module::ReadFailed;
        handler->updateModule(module);
    }
    handler->endUpdateAll();
}

void BridgeEngine::doUpdateLocals(const UpdateParameters &params)
{
    // Drive the real Qt dumpers over the native qtc/fetchVariables request.
    // The response payload is the dumper's structured output, consumed by the
    // shared updateLocalsView() - the same path GdbEngine uses. Lazy expansion
    // and watchers ride along via WatchHandler's format/watcher requests
    // (the 'expanded' set among them).
    watchHandler()->notifyUpdateStarted(params);

    DebuggerCommand cmd("fetchVariables");
    watchHandler()->appendFormatRequests(&cmd);
    watchHandler()->appendWatchersAndTooltipRequests(&cmd);

    const DebuggerSettings &s = settings();
    cmd.arg("passexceptions", qtcEnvironmentVariableIsSet("QTC_DEBUGGER_PYTHON_VERBOSE"));
    cmd.arg("fancy", s.useDebuggingHelpers());
    cmd.arg("allowinferiorcalls", s.allowInferiorCalls());
    cmd.arg("autoderef", s.autoDerefPointers());
    cmd.arg("dyntype", s.useDynamicType());
    cmd.arg("qobjectnames", s.showQObjectNames());
    cmd.arg("qtversion", runParameters().qtVersion());
    cmd.arg("qtnamespace", runParameters().configuredQtNamespace());

    const StackFrame frame = stackHandler()->currentFrame();
    cmd.arg("context", frame.context);
    cmd.arg("nativemixed", isNativeMixedActive());

    cmd.arg("stringcutoff", s.maximalStringLength());
    cmd.arg("displaystringlimit", s.displayStringLimit());

    cmd.arg("resultvarname", QString());
    cmd.arg("partialvar", params.partialVariable);
    cmd.arg("frameid", m_currentStackFrameId);

    m_dapClient->postRequest("qtc/fetchVariables", cmd.args.toObject());
}

QString BridgeEngine::errorMessage(QProcess::ProcessError error) const
{
    switch (error) {
    case QProcess::FailedToStart:
        return Tr::tr("The debugger process failed to start. Either the "
            "invoked program \"%1\" is missing, or you may have insufficient "
            "permissions to invoke the program.")
            .arg(m_dapClient->dataProvider()->executable());
    case QProcess::Crashed:
        return Tr::tr("The debugger process crashed some time after starting "
            "successfully.");
    case QProcess::Timedout:
        return Tr::tr("The last waitFor...() function timed out. "
            "The state of QProcess is unchanged, and you can try calling "
            "waitFor...() again.");
    case QProcess::WriteError:
        return Tr::tr("An error occurred when attempting to write "
            "to the debugger process. For example, the process may not be running, "
            "or it may have closed its input channel.");
    case QProcess::ReadError:
        return Tr::tr("An error occurred when attempting to read from "
            "the debugger process. For example, the process may not be running.");
    default:
        return Tr::tr("An unknown error in the debugger process occurred.") + ' ';
    }
}

void BridgeEngine::handleDapDone()
{
    if (state() == DebuggerFinished)
        return;

    if (m_dapClient->dataProvider()->result() == ProcessResult::StartFailed) {
        notifyEngineSetupFailed();
        showMessage("ADAPTER START FAILED");
        ICore::showWarningWithOptions(Tr::tr("Adapter start failed"),
                                      m_dapClient->dataProvider()->exitMessage());
        return;
    }

    const QProcess::ProcessError error = m_dapClient->dataProvider()->error();
    if (error != QProcess::UnknownError) {
        showMessage("HANDLE DAP ERROR");
        if (error != QProcess::Crashed)
            AsynchronousMessageBox::critical(Tr::tr("Bridge I/O Error"), errorMessage(error));
        if (error == QProcess::FailedToStart)
            return;
    }
    showMessage(QString("BRIDGE PROCESS FINISHED, status %1, code %2")
                    .arg(m_dapClient->dataProvider()->exitStatus())
                    .arg(m_dapClient->dataProvider()->exitCode()));
    notifyEngineSpontaneousShutdown();
}

void BridgeEngine::readDapStandardError()
{
    // gdb's console output and the bridge's diagnostics both arrive here now.
    const QString err = m_dapClient->dataProvider()->readAllStandardError();
    qCDebug(bridgeEngineLog) << "BRIDGE STDERR:" << err;
    showMessage(err, LogOutput);
}

void BridgeEngine::handleResponse(DapResponseType type, const QJsonObject &response)
{
    const QString command = response.value("command").toString();
    const bool success = response.value("success").toBool();

    switch (type) {
    case DapResponseType::Initialize: {
        // setupDumpers() reports which types the dumpers know and which
        // display formats they offer, in the same shape the loadDumpers reply
        // had; without it the format menus lose the dumper-provided entries.
        const QString dumpers = response.value("body").toObject()
                                    .value("qtcDumpers").toString();
        if (!dumpers.isEmpty()) {
            QStringDecoder decoder(QStringDecoder::Utf8);
            GdbMi reported;
            reported.fromString('{' + dumpers + '}', decoder);
            watchHandler()->addDumpers(reported["dumpers"]);
        }
        handleDapInitialize();
        break;
    }
    case DapResponseType::ConfigurationDone:
        showMessage("configurationDone", LogDebug);
        handleDapConfigurationDone();
        break;
    case DapResponseType::Continue:
        showMessage("continue", LogDebug);
        // The bridge rejects a resume the inferior is gone for.
        if (success)
            notifyInferiorRunOk();
        else
            notifyInferiorRunFailed();
        break;
    case DapResponseType::StackTrace:
        handleStackTraceResponse(response);
        break;
    case DapResponseType::StepIn:
    case DapResponseType::StepOut:
    case DapResponseType::StepOver:
        if (success) {
            showMessage(command, LogDebug);
            notifyInferiorRunOk();
        } else {
            notifyInferiorRunFailed();
        }
        break;
    case DapResponseType::DapThreads:
        handleThreadsResponse(response);
        break;
    case DapResponseType::Pause:
        // A refused pause must not leave the engine waiting in
        // InferiorStopRequested for a stop that will never be reported.
        if (!success)
            notifyInferiorStopFailed();
        break;
    case DapResponseType::Attach:
        if (!success) {
            notifyEngineRunFailed();
            AsynchronousMessageBox::critical(
                Tr::tr("Failed to Attach to Process"),
                Tr::tr("Attaching to process %1 failed. Error message: %2")
                    .arg(runParameters().attachPid().pid())
                    .arg(response.value("message").toString()));
        }
        break;
    case DapResponseType::Launch:
        if (!success) {
            notifyEngineRunFailed();
            AsynchronousMessageBox::critical(
                Tr::tr("Failed to Start Application"),
                Tr::tr("\"%1\" could not be started. Error message: %2")
                    .arg(runParameters().inferior().command.toUserOutput())
                    .arg(response.value("message").toString()));
        }
        break;
    default: {
        // Run control reacts to a failure itself; the other handlers consume a
        // response body, and handing them an empty one would wipe the view each
        // fills.
        const bool isRunControl = command == "qtc/runToFunction"
                                  || command == "qtc/runToLine"
                                  || command == "qtc/jumpToLine";
        if (!success && !isRunControl) {
            // The model must not be left waiting for an answer either: a
            // breakpoint that stays in its change-proceeding state cannot even
            // be removed afterwards.
            const Breakpoint bp = breakHandler()->findBreakpointByModelId(
                response.value("body").toObject().value("modelid").toInt());
            if (bp) {
                if (command == "qtc/insertBreakpoint")
                    notifyBreakpointInsertFailed(bp);
                else if (command == "qtc/updateBreakpoint")
                    notifyBreakpointChangeFailed(bp);
                else if (command == "qtc/removeBreakpoint")
                    notifyBreakpointRemoveFailed(bp);
            }
            // A token-correlated request has an agent waiting for it; drop the
            // entry, or the map grows for every failure.
            const QJsonObject body = response.value("body").toObject();
            if (body.contains("token")) {
                // Memory reads and disassembly requests count their tokens
                // separately, so only the command says whose token it is.
                const int token = body.value("token").toInt();
                if (command == "qtc/readMemory") {
                    if (const MemoryRead read = m_memoryReads.take(token); read.callback) {
                        MemoryReadResult result(read.address, read.length);
                        result.setUnreadable(0, read.length,
                                             response.value("message").toString());
                        read.callback(result);
                    }
                } else if (command == "qtc/disassemble") {
                    m_disassemblerAgents.remove(token);
                }
            }
            // And the locals view has to be released, or it stays in its
            // updating state - with stale, unexpandable items - until the next
            // successful fetch.
            if (command == "qtc/fetchVariables") {
                showMessage("FETCHING VARIABLES FAILED: "
                            + response.value("message").toString());
                watchHandler()->notifyUpdateFinished();
            }
            break;
        }
        if (command == "qtc/configureTarget") {
            // Only an acknowledgement, there is no body to consume.
        }
        else if (command == "qtc/fetchVariables")
            handleFetchVariablesResponse(response);
        else if (command == "qtc/fetchModules")
            handleFetchModulesResponse(response);
        else if (command == "qtc/fetchSymbols")
            handleFetchSymbolsResponse(response);
        else if (command == "qtc/loadSymbols") {
            // What the newly read symbols change: the module list, and every
            // view that resolves an address through them.
            reloadModules();
            updateAll();
        }
        else if (command == "qtc/executeCommand")
            handleExecuteCommandResponse(response);
        else if (command == "qtc/fetchRegisters")
            handleFetchRegistersResponse(response);
        else if (command == "qtc/readMemory")
            handleReadMemoryResponse(response);
        else if (command == "qtc/writeMemory")
            handleWriteMemoryResponse(response);
        else if (command == "qtc/disassemble")
            handleDisassembleResponse(response);
        else if (command == "qtc/runToFunction" || command == "qtc/runToLine")
            success ? notifyInferiorRunOk() : notifyInferiorRunFailed();
        else if (command == "qtc/jumpToLine") {
            // The jump lands on a temporary breakpoint, and that stop refreshes
            // the stack, the locals and the threads. The registers are this
            // handler's part, $pc having moved.
            if (success)
                reloadRegisters();
        }
        else if (command == "qtc/insertBreakpoint")
            handleInsertBreakpointResponse(response);
        else if (command == "qtc/updateBreakpoint")
            handleUpdateBreakpointResponse(response);
        else if (command == "qtc/removeBreakpoint")
            handleRemoveBreakpointResponse(response);
        else
            showMessage("UNKNOWN RESPONSE:" + command);
        break;
    }
    }

    if (!success) {
        showMessage(QString("BRIDGE COMMAND FAILED: %1").arg(command));
        return;
    }
}

void BridgeEngine::handleStackTraceResponse(const QJsonObject &response)
{
    QJsonArray stackFrames = response.value("body").toObject().value("stackFrames").toArray();
    if (stackFrames.isEmpty())
        return;

    // Do not navigate to frame 0 here: it is often a frame without readable
    // source (libc after an interrupt), and opening it pops a modal "file does
    // not exist" dialog. refreshStack() goes to the first usable frame.
    refreshStack(stackFrames);

    // Locals must come from the frame the views ended up showing, which is not
    // necessarily frame 0.
    const uint frameId = stackHandler()->currentFrame().debuggerId;
    m_currentStackFrameId = frameId ? int(frameId)
                                    : stackFrames.first().toObject().value("id").toInt();
    updateLocals();
}

void BridgeEngine::handleThreadsResponse(const QJsonObject &response)
{
    const QJsonArray threads = response.value("body").toObject().value("threads").toArray();
    ThreadsHandler *handler = threadsHandler();
    for (const QJsonValueConstRef &thread : threads) {
        ThreadData threadData;
        threadData.id = QString::number(thread.toObject().value("id").toInt());
        threadData.name = thread.toObject().value("name").toString();
        handler->updateThread(threadData);
    }

    if (m_currentThreadId) {
        Thread thread = threadsHandler()->threadForId(QString::number(m_currentThreadId));
        if (thread && thread != threadsHandler()->currentThread())
            handler->setCurrentThread(thread);
    }
    handler->notifyThreadsReported();
}

void BridgeEngine::handleFetchVariablesResponse(const QJsonObject &response)
{
    // The body carries the dumper's structured output verbatim; parse it with
    // the existing GdbMi reader and feed the shared updateLocalsView().
    const QString payload = response.value("body").toObject().value("dumperResult").toString();
    QStringDecoder decoder(QStringDecoder::Utf8);
    GdbMi all;
    all.fromString('{' + payload + '}', decoder);
    updateLocalsView(all);
    watchHandler()->notifyUpdateFinished();
    updateToolTips();
}

void BridgeEngine::reloadRegisters()
{
    if (!isRegistersWindowVisible())
        return;

    if (state() != InferiorStopOk && state() != InferiorUnrunnable)
        return;

    QJsonObject args;
    args.insert("frameId", m_currentStackFrameId);
    m_dapClient->postRequest("qtc/fetchRegisters", args);
}

void BridgeEngine::handleFetchRegistersResponse(const QJsonObject &response)
{
    RegisterHandler *handler = registerHandler();
    const QJsonArray registers = response.value("body").toObject().value("registers").toArray();
    for (const QJsonValue &item : registers) {
        const QJsonObject obj = item.toObject();
        Register reg;
        reg.name = obj.value("name").toString();
        reg.size = obj.value("size").toInt();
        const QString value = obj.value("value").toString();
        if (value.startsWith("0x"))
            reg.value.fromString(value, HexadecimalFormat);
        handler->updateRegister(reg);
    }
    handler->commitUpdates();
}

void BridgeEngine::readMemory(quint64 addr, quint64 length, const MemoryReadCallback &callback)
{
    // Async read; the response is correlated back to the request via the token.
    const int token = m_nextMemoryToken++;
    m_memoryReads.insert(token, {addr, length, callback});

    QJsonObject args;
    args.insert("token", token);
    args.insert("address", QString("0x%1").arg(addr, 0, 16));
    args.insert("length", int(length));
    m_dapClient->postRequest("qtc/readMemory", args);
}

void BridgeEngine::changeMemory(MemoryAgent *agent, quint64 addr, const QByteArray &data)
{
    Q_UNUSED(agent)
    QJsonObject args;
    args.insert("address", QString("0x%1").arg(addr, 0, 16));
    args.insert("data", QString::fromLatin1(data.toBase64()));
    m_dapClient->postRequest("qtc/writeMemory", args);
}

void BridgeEngine::handleReadMemoryResponse(const QJsonObject &response)
{
    const QJsonObject body = response.value("body").toObject();
    const MemoryRead read = m_memoryReads.take(body.value("token").toInt());
    if (!read.callback)
        return;
    const QByteArray data = QByteArray::fromBase64(body.value("data").toString().toLatin1());
    MemoryReadResult result(read.address, read.length);
    const quint64 copied = std::min(quint64(data.size()), read.length);
    memcpy(result.data.data(), data.constData(), copied);
    if (copied < read.length)
        result.setUnreadable(copied, read.length - copied, "The bridge returned fewer bytes.");
    read.callback(result);
}

void BridgeEngine::handleWriteMemoryResponse(const QJsonObject &response)
{
    // Values elsewhere may have changed; refresh the views (as the var-assign
    // path does in GdbEngine).
    if (response.value("success").toBool())
        updateAll();
}

void BridgeEngine::fetchDisassembler(DisassemblerAgent *agent)
{
    const int token = m_nextDisassemblerToken++;
    m_disassemblerAgents.insert(token, agent);

    QJsonObject args;
    args.insert("token", token);
    args.insert("target", QString("0x%1").arg(agent->address(), 0, 16));
    m_dapClient->postRequest("qtc/disassemble", args);
}

void BridgeEngine::handleDisassembleResponse(const QJsonObject &response)
{
    const QJsonObject body = response.value("body").toObject();
    const QPointer<DisassemblerAgent> agent
        = m_disassemblerAgents.take(body.value("token").toInt());
    if (!agent)
        return;

    agent->setContents(parseCliDisassembly(body.value("text").toString()));
}

static GdbMi parseBkpt(const QJsonObject &body)
{
    QStringDecoder decoder(QStringDecoder::Utf8);
    GdbMi bkpt;
    bkpt.fromString(body.value("bkpt").toString(), decoder);
    return bkpt;
}

void BridgeEngine::handleInsertBreakpointResponse(const QJsonObject &response)
{
    const QJsonObject body = response.value("body").toObject();
    const Breakpoint bp = breakHandler()->findBreakpointByModelId(body.value("modelid").toInt());
    if (!bp)
        return;

    if (body.value("bkpt").toString().isEmpty()) {
        notifyBreakpointInsertFailed(bp);
        return;
    }

    handleBkpt(parseBkpt(body), bp);
    notifyBreakpointInsertOk(bp);
}

void BridgeEngine::handleUpdateBreakpointResponse(const QJsonObject &response)
{
    const QJsonObject body = response.value("body").toObject();
    const Breakpoint bp = breakHandler()->findBreakpointByModelId(body.value("modelid").toInt());
    if (!bp)
        return;

    if (!body.value("bkpt").toString().isEmpty())
        handleBkpt(parseBkpt(body), bp);
    notifyBreakpointChangeOk(bp);
}

void BridgeEngine::handleRemoveBreakpointResponse(const QJsonObject &response)
{
    const QJsonObject body = response.value("body").toObject();
    const Breakpoint bp = breakHandler()->findBreakpointByModelId(body.value("modelid").toInt());
    if (bp)
        notifyBreakpointRemoveOk(bp);
}

void BridgeEngine::handleEvent(DapEventType type, const QJsonObject &event)
{
    const QString eventType = event.value("event").toString();
    const QJsonObject body = event.value("body").toObject();
    showMessage(eventType, LogDebug);

    if (eventType == "continued") {
        // The console resumed the inferior behind the engine's back; the stop
        // that follows can only be reported from a running state.
        if (state() == InferiorStopOk) {
            notifyInferiorRunRequested();
            notifyInferiorRunOk();
        }
        return;
    }
    if (eventType == "qtc/library") {
        handleLibraryEvent(body);
        return;
    }

    switch (type) {
    case DapEventType::Initialized:
        claimInitialBreakpoints();
        handleDapEventInitialized();
        break;
    case DapEventType::Stopped:
        handleStoppedEvent(event);
        break;
    case DapEventType::Exited:
        notifyInferiorExited();
        break;
    case DapEventType::DapThread:
        m_dapClient->threads();
        if (body.value("reason").toString() == "started" && body.value("threadId").toInt() == 1)
            claimInitialBreakpoints();
        break;
    case DapEventType::Output: {
        const QString category = body.value("category").toString();
        const QString output = body.value("output").toString();
        if (category == "stdout")
            showMessage(output, AppOutput);
        else if (category == "stderr")
            showMessage(output, AppError);
        else
            showMessage(output, LogDebug);
        break;
    }
    default:
        if (eventType == "qtc/breakpointModified") {
            const GdbMi bkpt = parseBkpt(body);
            const Breakpoint bp
                = breakHandler()->findBreakpointByResponseId(bkpt["number"].data());
            if (bp)
                handleBkpt(bkpt, bp);
            break;
        }
        showMessage("UNKNOWN EVENT:" + eventType);
    }
}

void BridgeEngine::handleStoppedEvent(const QJsonObject &event)
{
    const QJsonObject body = event.value("body").toObject();
    m_currentThreadId = body.value("threadId").toInt();

    if (body.value("reason").toString() == "breakpoint") {
        QString id = QString::number(body.value("hitBreakpointIds").toArray().first().toInteger());

        Breakpoint bp = breakHandler()->findBreakpointByResponseId(id);
        if (bp) {
            const BreakpointParameters &params = bp->requestedParameters();
            gotoLocation(Location(params.fileName, params.textPosition));
            if (params.oneShot)
                bp->globalBreakpoint()->deleteBreakpoint();
        }
    }

    if (state() == InferiorStopRequested)
        notifyInferiorStopOk();
    else if (state() == InferiorRunOk)
        notifyInferiorSpontaneousStop();

    m_dapClient->stackTrace(m_currentThreadId, 0);
    m_dapClient->threads();
}

void BridgeEngine::refreshStack(const QJsonArray &stackFrames)
{
    StackHandler *handler = stackHandler();
    StackFrames frames;
    for (const auto &value : stackFrames) {
        StackFrame frame;
        QJsonObject item = value.toObject();
        // The "id" is an opaque DAP frame id kept in debuggerId below for
        // frame selection; it is not a sequential level, so leave
        // frame.level empty and let the view show the row number.
        frame.function = item.value("name").toString();
        frame.line = item.value("line").toInt();
        QJsonObject source = item.value("source").toObject();
        frame.file = FilePath::fromUserInput(source.value("path").toString());
        frame.address = quint64(item.value("instructionPointerReference").toInteger());
        frame.usable = frame.file.isReadableFile();
        frame.debuggerId = item.value("id").toInt();
        frames.append(frame);
    }
    handler->setFrames(frames, false);

    int index = stackHandler()->firstUsableIndex();
    handler->setCurrentIndex(index);
    if (index >= 0 && index < handler->stackSize())
        gotoLocation(handler->frameAt(index));
}

void BridgeEngine::reloadFullStack()
{
    updateAll();
}

void BridgeEngine::updateAll()
{
    // Refresh the stack; its response chains into the base updateLocals(),
    // which drives doUpdateLocals() -> qtc/fetchVariables.
    if (m_currentThreadId != -1)
        m_dapClient->stackTrace(m_currentThreadId, 0);

    reloadRegisters();
}

bool BridgeEngine::hasCapability(unsigned cap) const
{
    return cap & (ReloadModuleCapability | BreakConditionCapability | ShowModuleSymbolsCapability
                  | RunToLineCapability | RunToFunctionCapability | AddWatcherCapability
                  | RegisterCapability
                  | ShowMemoryCapability | DisassemblerCapability
                  | OperateByInstructionCapability | JumpToLineCapability
                  | WatchpointByAddressCapability | WatchpointByExpressionCapability
                  | WatchpointAccessCapability | HardwareBreakpointCapability);
}

void BridgeEngine::claimInitialBreakpoints()
{
    BreakpointManager::claimBreakpointsForEngine(this);
}

// Blank lines and comments are not commands.
static TriState bridgeHeapDebugging(const DebuggerRunParameters &rp)
{
    if (rp.inferior().command.executable().osType() != OsTypeWindows)
        return TriState::Default;
    return settings().enableHeapDebugging() ? TriState::Enabled : TriState::Disabled;
}

static QStringList commandLines(const QString &text)
{
    return Utils::filtered(text.split('\n'), [](const QString &line) {
        const QString trimmed = line.trimmed();
        return !trimmed.isEmpty() && !trimmed.startsWith('#');
    });
}

DebuggerEngine *createBridgeEngine(const DebuggerRunParameters &rp)
{
    if (DebuggerEngine::isUsingGenericDebugger()) {
        QList<QPair<QString, QString>> sourcePathMap;
        const SourcePathMap mergedMap = mergeStartParametersSourcePathMap(
            rp, mergePlatformQtPath(rp, userSourcePathMap(rp)));
        for (auto it = mergedMap.cbegin(), end = mergedMap.cend(); it != end; ++it)
            sourcePathMap.append(qMakePair(it.key(),
                                           rp.macroExpander()->expand(it.value())));
        Utils::FilePaths sourceDirectories;
        for (const QString &directory : rp.debugSourceLocation())
            sourceDirectories.append(FilePath::fromUserInput(directory));
        Utils::FilePaths extraDumperFiles;
        if (settings().extraDumperFile().isReadableFile())
            extraDumperFiles.append(settings().extraDumperFile());
        const QStringList extraDumperCommands
            = commandLines(settings().extraDumperCommands());
        const DebuggerUserCommands userCommands{
            .startScript = rp.overrideStartScript(),
            .atStartup = commandLines(settings().gdbStartupCommands() + '\n'
                                      + rp.additionalStartupCommands()).join('\n'),
            .afterAttach = commandLines(settings().gdbPostAttachCommands()).join('\n'),
            .afterConnect = rp.commandsAfterConnect(),
            .forReset = rp.commandsForReset()};
        ProcessRunData debuggerRunData = rp.debugger();
        setupDebugInfoDEnvironment(debuggerRunData.environment);
        if (!rp.runAsUser().isEmpty())
            ProjectExplorer::RunControl::provideAskPassEntry(debuggerRunData.environment);
        return new GenericDebuggerEngine("Bridge (BridgeImpl)", new BridgeImpl({
            .debuggerRunData = debuggerRunData,
            .inferiorStartData = inferiorStartData(rp),
            .dumperScriptsDir = ICore::resourcePath("debugger"),
            .bridgeStartData = dapHostRecipe(settings().loadGdbInit()),
            .extraDumperFiles = extraDumperFiles,
            .extraDumperCommands = extraDumperCommands,
            .userCommands = userCommands,
            .sysroot = rp.sysRoot(),
            .runAsUser = rp.runAsUser(),
            .sourcePathMap = sourcePathMap,
            .sourceDirectories = sourceDirectories,
            .debugInfoLocation = rp.debugInfoLocation(),
            .solibSearchPath = rp.solibSearchPath(),
            .useDebugInfoD = isDebugInfoDEnabled(),
            .enableHeapDebugging = bridgeHeapDebugging(rp),
            .breakOnMain = rp.breakOnMain(),
            .mainFunctionName = QLatin1String(
                rp.toolChainAbi().os() == ProjectExplorer::Abi::WindowsOS && !rp.useTerminal()
                    ? "qMain" : "main"),
            .breakOnAbort = settings().breakOnAbort(),
            .breakOnWarning = settings().breakOnWarning(),
            .breakOnFatal = settings().breakOnFatal(),
            .breakOnSanitizer = settings().breakOnSanitizer(),
            .continueAfterAttach = rp.continueAfterAttach(),
            .continueInsteadOfRun = rp.useContinueInsteadOfRun(),
            .exitMonitorAtClose = rp.closeMode() == KillAndExitMonitorAtClose,
            .loadSystemDumpers = settings().loadGdbDumpers(),
            .useIndexCache = settings().useIndexCache(),
            .multiInferior = settings().multiInferior() || rp.multiProcess(),
            .logTimeStamps = settings().logTimeStamps(),
            .nativeMixedDebugging = rp.isNativeMixedDebugging(),
            .pseudoTracepoints = settings().usePseudoTracepoints(),
            .skipKnownFrames = settings().skipKnownFrames(),
            .watchdogTimeout = std::chrono::seconds(settings().gdbWatchdogTimeout()),
            .qtVersion = rp.qtVersion(),
            .qtNamespace = rp.configuredQtNamespace()}));
    }
    return new BridgeEngine;
}

} // namespace Debugger::Internal
