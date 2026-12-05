// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "cdbimpl.h"

#include "cdbparsehelpers.h"

#include "../breakpoint.h"
#include "../debuggerconstants.h"
#include "../debuggerinternalconstants.h"
#include "../debuggertr.h"
#include "../shared/hostutils.h"

#include <utils/algorithm.h>
#include <utils/fileutils.h>
#include <utils/qtcassert.h>

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUuid>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace Utils;

namespace Debugger::Internal {

// Above DebuggerCommand's own flags.
enum CommandFlags {
    NoFlags = 0,
    BuiltinCommand = DebuggerCommand::Silent << 1,
    ExtensionCommand = DebuggerCommand::Silent << 2,
    ScriptCommand = DebuggerCommand::Silent << 3
};

// How long cdb gets to end a session it was told to quit.
constexpr std::chrono::seconds quitTimeout{2};

// What a pdb records is where the sources were when the inferior was built; the
// mapping says where they are now.
static QString mappedFromDebugger(const QString &file,
                                  const QList<QPair<QString, QString>> &sourcePathMap)
{
    if (file.isEmpty() || sourcePathMap.isEmpty())
        return file;
    return cdbSourcePathMapping(file, sourcePathMap, DebuggerToSource);
}

// The name the editor gets for a source file: the spelling the file system has
// for it, and at least an upper case drive letter where there is no file to ask.
// Normalizing goes to the file system, so the answers are kept.
QString normalizedSourceFileName(const QString &file, QHash<QString, QString> *cache,
                                 const std::function<bool(const QString &)> &isFile)
{
    if (file.isEmpty())
        return file;
    if (cache) {
        const auto it = cache->constFind(file);
        if (it != cache->constEnd())
            return it.value();
    }
    QString normalized = QDir::cleanPath(FileUtils::normalizedPathName(file));
    const bool exists = isFile ? isFile(normalized)
                               : FilePath::fromUserInput(normalized).isReadableFile();
    if (!exists && normalized.size() > 2 && normalized.at(1) == ':')
        normalized[0] = normalized.at(0).toUpper();
    if (cache)
        cache->insert(file, normalized);
    return normalized;
}

enum { CdbPromptLength = 7 };

// The frames the extension serializes into every stop event. The QML boundary
// scan is the only thing that looks past the top one, so it says how deep that
// has to be, and the extension's own default of 1000 is paid for at every step.
enum { StopStackDepth = 25 };


// Same for a register: cdb names the type by its width, and what the register
// view needs is the kind Register::guessMissingData() can read off the name.
QString registerTypeName(const QString &reportedType)
{
    if (reportedType.startsWith('I'))
        return "int";
    if (reportedType.startsWith('F'))
        return "float";
    if (reportedType.startsWith('V'))
        return "vec";
    return reportedType;
}

// The group cdb's register width stands for, in the vocabulary the Registers
// view sorts by. The pointer-wide integers the view reinterprets are the
// general ones, and the wider float and vector registers stay out of them.
static QString registerGroupName(const QString &reportedType)
{
    if (reportedType.startsWith('F'))
        return "float";
    if (reportedType.startsWith('V'))
        return "vector";
    return "general";
}

GdbMi registersTree(const GdbMi &reply)
{
    GdbMi registers;
    registers.m_type = GdbMi::List;
    for (const GdbMi &reported : reply) {
        GdbMi reg;
        reg.m_type = GdbMi::Tuple;
        for (const GdbMi &child : reported) {
            if (child.m_name == "type")
                reg.addConst("type", registerTypeName(child.data()));
            else
                reg.addChild(child);
        }
        reg.addConst("groups", registerGroupName(reported["type"].data()));
        registers.addChild(reg);
    }
    return registers;
}


static QString decimalNumber(const GdbMi &number)
{
    bool ok = false;
    const quint64 value = number.data().toULongLong(&ok, 0);
    return ok ? QString::number(value) : QString();
}

// The extension reports a module the way cdb spells one, the modules view reads
// the way gdb does.
GdbMi modulesTree(const GdbMi &reply)
{
    GdbMi modules;
    modules.m_type = GdbMi::List;
    if (reply.type() != GdbMi::List)
        return modules;
    for (const GdbMi &reported : reply) {
        GdbMi module;
        module.m_type = GdbMi::Tuple;
        module.addConst("modulename", reported["name"].data());
        module.addConst("modulepath", reported["image"].data());
        module.addConst("startaddress", decimalNumber(reported["start"]));
        module.addConst("endaddress", decimalNumber(reported["end"]));
        module.addConst("symbolsread",
                        reported["deferred"].isValid() ? QString("No") : QString("Yes"));
        modules.addChild(module);
    }
    return modules;
}


static QList<quint64> ambiguousMatchAddresses(const QStringList &reply)
{
    bool ambiguous = false;
    for (int i = qMax(0, reply.size() - 2); i < reply.size(); ++i)
        ambiguous |= reply.at(i).startsWith("Ambiguous symbol error");
    QList<quint64> addresses;
    if (!ambiguous)
        return addresses;
    for (const QString &replyLine : reply) {
        if (!replyLine.startsWith("Matched: "))
            continue;
        const int addressStart = replyLine.lastIndexOf('(') + 1;
        const int addressEnd = replyLine.indexOf(')', addressStart);
        if (addressStart == 0 || addressEnd == -1)
            continue;
        QString addressString = replyLine.mid(addressStart, addressEnd - addressStart);
        addressString.remove('`');
        bool ok = false;
        const quint64 address = addressString.toULongLong(&ok, 16);
        if (ok)
            addresses.append(address);
    }
    return addresses;
}

// The addresses of the members called name in an "x" listing, whose lines
// look like "00007ff6`12341230 app!Derived::paint (void)".
static QList<quint64> memberAddresses(const QStringList &reply, const QString &name)
{
    QList<quint64> addresses;
    for (const QString &replyLine : reply) {
        const QString trimmed = replyLine.trimmed();
        const int space = trimmed.indexOf(' ');
        if (space <= 0)
            continue;
        QString symbol = trimmed.mid(space).trimmed();
        const int signature = symbol.lastIndexOf(" (");
        if (signature > 0)
            symbol.truncate(signature);
        if (!symbol.endsWith("::" + name))
            continue;
        QString addressString = trimmed.left(space);
        addressString.remove('`');
        bool ok = false;
        const quint64 address = addressString.toULongLong(&ok, 16);
        if (ok && !addresses.contains(address))
            addresses.append(address);
    }
    return addresses;
}

// "ModLoad: 00007ffb`842b0000 00007ffb`843ee000   C:\Windows\system32\KERNEL32.DLL",
// with a bare address pair on 32 bit.
static std::optional<QString> loadedModule(const QString &line)
{
    static const QLatin1String prefix("ModLoad: ");
    if (!line.startsWith(prefix))
        return {};
    static const QRegularExpression addresses(
        "^[0-9a-fA-F]+(`[0-9a-fA-F]+)? [0-9a-fA-F]+(`[0-9a-fA-F]+)? +(.*)$");
    const QRegularExpressionMatch match = addresses.match(line.mid(prefix.size()));
    if (!match.hasMatch())
        return {};
    const QString module = match.captured(3).trimmed();
    return module.isEmpty() ? std::optional<QString>() : module;
}

// "Unload module C:\Windows\System32\wininet.dll at 00007ffa`0b670000", which
// cdb reports only while the unload event is on.
static std::optional<QString> unloadedModule(const QString &line)
{
    static const QLatin1String prefix("Unload module ");
    if (!line.startsWith(prefix))
        return {};
    const int at = line.lastIndexOf(" at ");
    if (at <= int(prefix.size()))
        return {};
    const QString module = line.mid(prefix.size(), at - prefix.size()).trimmed();
    return module.isEmpty() ? std::optional<QString>() : module;
}

static GdbMi libraryEventData(const QString &module)
{
    GdbMi data;
    data.m_type = GdbMi::Tuple;
    data.addConst("id", FilePath::fromUserInput(module).fileName());
    data.addConst("target-name", module);
    data.addConst("host-name", module);
    return data;
}

QString setParameterArguments(bool reportFirstChance, bool reportSecondChance)
{
    return QString("setparameter firstChance=%1 secondChance=%2 maxStackDepth=%3")
        .arg(reportFirstChance ? 1 : 0)
        .arg(reportSecondChance ? 1 : 0)
        .arg(int(StopStackDepth));
}

static QString hexAddress(quint64 address)
{
    return "0x" + QString::number(address, 16);
}

static bool isCdbPrompt(const QString &line)
{
    return line.size() >= CdbPromptLength && line.at(6) == ' ' && line.at(5) == '>'
           && line.at(1) == ':' && line.at(0).isDigit() && line.at(2).isDigit()
           && line.at(3).isDigit() && line.at(4).isDigit();
}

static bool checkCommandToken(const QString &tokenPrefix, const QString &line,
                              int *token, bool *isStart)
{
    *token = 0;
    *isStart = false;
    const int prefixSize = tokenPrefix.size();
    if (line.size() < prefixSize + 2 || !line.at(prefixSize).isDigit())
        return false;
    if (line.back() == '>')
        *isStart = false;
    else if (line.back() == '<')
        *isStart = true;
    else
        return false;
    if (!line.startsWith(tokenPrefix))
        return false;
    bool ok = false;
    *token = line.mid(prefixSize, line.size() - prefixSize - 1).toInt(&ok);
    return ok;
}

static DebuggerEngineSetupData cdbImplSetupData()
{
    DebuggerEngineSetupData data;
    // A dump has no thread to run, so only what can be read off it is left.
    const unsigned coreCaps = AdditionalQmlStackCapability
                            | AddWatcherCapability
                            | CreateFullBacktraceCapability
                            | DisassemblerCapability
                            | OperateByInstructionCapability
                            | RegisterCapability
                            | ShowMemoryCapability;
    data.attachToCoreCapabilities = coreCaps;
    data.capabilities = coreCaps
                      | BreakConditionCapability
                      | BreakIndividualLocationsCapability
                      | BreakModuleCapability
                      | BreakOnThrowAndCatchCapability
                      | JumpToLineCapability
                      | ReloadModuleCapability
                      | ResetInferiorCapability
                      | RunToLineCapability
                      | RunToFunctionCapability
                      | TracePointCapability
                      | WatchpointByAddressCapability;
    data.acceptsBreakpoint = [](const AcceptsBreakpointQuery &query) {
        if (query.startMode == AttachToCore)
            return false;
        if (query.isVirtualMachineBreakpoint())
            return false;
        if (!query.isCppBreakpoint())
            return query.isNativeMixedEnabled;
        switch (query.type) {
        case BreakpointAtCatch:
        case BreakpointAtFork:
        case BreakpointAtSysCall:
        case WatchpointAtExpression:
        case UnknownBreakpointType:
        case LastBreakpointType:
            return false;
        default:
            break;
        }
        return true;
    };
    data.extraCapabilities = DebuggerExtraCapability::Detach
                           | DebuggerExtraCapability::LibraryEvent
                           | DebuggerExtraCapability::RunCommandDeferral
                           | DebuggerExtraCapability::Threads
                           | DebuggerExtraCapability::BreakOnMain
                           | DebuggerExtraCapability::ModuleSymbolState;
    data.startModes = DebuggerStartModeFlag::Launch
                    | DebuggerStartModeFlag::AttachToProcess
                    | DebuggerStartModeFlag::AttachToCore
                    | DebuggerStartModeFlag::AttachToCrashedProcess
                    | DebuggerStartModeFlag::AttachToTerminalStub
                    | DebuggerStartModeFlag::AttachToRemoteServer;
    return data;
}

CdbImpl::CdbImpl(const CdbImplStartData &startData)
    : DebuggerEngineInterface(cdbImplSetupData())
    , m_startData(startData)
{
    m_cdbProc.setProcessMode(ProcessMode::Writer);
    m_cdbProc.setUseCtrlCStub(m_startData.useCtrlCStub);

    m_watchdog.setSingleShot(true);
    m_watchdog.setInterval(m_startData.watchdogTimeout);
    connect(&m_watchdog, &QTimer::timeout, this, [this] {
        QStringList pending;
        for (const DebuggerCommand &cmd : std::as_const(m_commandForToken))
            pending << cmd.function;
        for (const DebuggerCommand &cmd : std::as_const(m_deferredCommands))
            pending << cmd.function;
        if (pending.isEmpty())
            return;
        m_watchdog.start();
        emit notResponding(m_startData.watchdogTimeout, pending);
    });

    m_cdbProc.setStdOutLineCallback([this](const QString &line) {
        restartWatchdog();
        handleCdbOutputLine(line);
    });
    m_cdbProc.setStdErrLineCallback([this](const QString &line) {
        emit message(line.endsWith('\n') ? line.chopped(1) : line, LogError);
    });
    connect(&m_cdbProc, &Process::started, this, [this] {
        if (!std::holds_alternative<AttachToRemoteServerData>(m_startData.inferiorStartData))
            return;
        // A remote session reports no idle, but takes commands from the start.
        m_accessible = true;
        runCommand({".load " + m_startData.extensionFileName, NoFlags});
        handleInitialSessionIdle({});
    });
    connect(&m_cdbProc, &Process::done, this, [this] {
        m_watchdog.stop();
        // A session that ends before it ever opened never came up, whatever the
        // process made of it: a debugger that cannot be run at all and one that
        // runs and gives up are the same failure from here.
        if (m_cdbProc.result() == ProcessResult::StartFailed || !m_initialSessionIdleHandled) {
            m_isResetRestart = false;
            removeStagedScripts();
            emit inferiorEvent(InferiorEvent::EngineSetupFailed);
            emit engineProcessFinished(m_cdbProc.resultData());
            return;
        }
        if (m_isResetRestart) {
            // Process::start() must not be called from one of its own signal handlers.
            // The restart reuses the command line, and with it the staged scripts.
            QMetaObject::invokeMethod(this, [this] { restartSession(); }, Qt::QueuedConnection);
            return;
        }
        if (std::exchange(m_engineShutdownPending, false))
            emit inferiorEvent(InferiorEvent::EngineShutdownFinished);
        removeStagedScripts();
        emit engineProcessFinished(m_cdbProc.resultData());
    });
}

CdbImpl::~CdbImpl()
{
    m_shuttingDown = true;
    if (m_cdbProc.isRunning())
        m_cdbProc.kill();
    removeStagedScripts();
}

// A batch file setting the environment and the working directory of a cdb on a device. It is
// UTF-8, which cmd.exe reads in the console code page, so that is 65001 while it runs. The
// restoring chcp is located before the run environment can change PATH or SystemRoot.
// Only keys whose value differs from the one on the device are written, compared in the case
// rules of the device, as cmd.exe ignores the case of a key.
// The script ends by running cdb, from a variable set while the code page is still 65001.
Result<QByteArray> cdbEnvironmentScript(const Environment &env,
                                        const Environment &deviceEnvironment,
                                        const FilePath &workingDirectory,
                                        const CommandLine &cdb,
                                        QStringList *skippedKeys)
{
    // In an unquoted line, a '^' makes the next character literal, including a '"', which then
    // does not start quoting. A '%' is expanded before that and needs doubling instead.
    const qsizetype maxLineLength = 8191; // The limit of cmd.exe.
    const auto escaped = [](const QString &text) {
        QString result;
        for (const QChar c : text) {
            if (c == '%') {
                result += "%%";
                continue;
            }
            if (QStringView(u"^&|<>\"()").contains(c))
                result += '^';
            result += c;
        }
        return result;
    };
    QString script = "@echo off\r\n"
                     "for /f \"tokens=2 delims=:.\" %%c in ('chcp') do set /a QTC_OLD_CP=%%c\r\n"
                     "set \"QTC_CHCP=%SystemRoot%\\System32\\chcp.com\"\r\n"
                     "chcp 65001 > nul\r\n";
    const auto set = [&](const QString &key, const QString &value) {
        if (key.trimmed().isEmpty() || key.contains('=') || key.contains('\n')
            || key.contains('\r') || value.contains('\n') || value.contains('\r')) {
            if (skippedKeys && !value.isEmpty())
                skippedKeys->append(key);
            return;
        }
        const QString line = "set " + escaped(key) + '=' + escaped(value);
        if (line.size() > maxLineLength) {
            if (skippedKeys)
                skippedKeys->append(key);
            return;
        }
        script += line + "\r\n";
    };
    // A run environment without SystemRoot was not built on the one of the device, which
    // may not have been known yet. Its changes then apply to the environment of the device,
    // so that prepending to PATH keeps what the device has there.
    bool hasBase = false;
    env.forEachEntry([&](const QString &key, const QString &, bool enabled) {
        if (enabled && key.compare("SystemRoot", Qt::CaseInsensitive) == 0)
            hasBase = true;
    });
    const Environment effective = hasBase ? env : env.appliedToEnvironment(deviceEnvironment);
    Environment target(deviceEnvironment.osType());
    effective.forEachEntry([&](const QString &key, const QString &value, bool enabled) {
        if (enabled)
            target.set(key, effective.expandVariables(value));
    });
    for (const EnvironmentItem &item : deviceEnvironment.diff(target))
        set(item.name, item.operation == EnvironmentItem::Unset ? QString() : item.value);
    if (!workingDirectory.isEmpty())
        script += "cd /d \"" + workingDirectory.nativePath().replace('%', "%%") + "\"\r\n";
    if (!cdb.isEmpty()) {
        const QString launch = '"' + cdb.executable().nativePath() + "\" " + cdb.arguments();
        const QString runLine = "set \"QTC_CDB=\" & " + launch;
        const QString line = "set QTC_CDB=" + escaped(launch);
        if (launch.contains('\n') || launch.contains('\r') || line.size() > maxLineLength
            || runLine.size() > maxLineLength) {
            return ResultError(Tr::tr("The debugger command line cannot be run by cmd.exe on "
                                      "the device: it is too long or spans several lines."));
        }
        script += line + "\r\n";
    }
    script += "\"%QTC_CHCP%\" %QTC_OLD_CP% > nul\r\n"
              "set QTC_CHCP=\r\n"
              "set QTC_OLD_CP=\r\n";
    if (!cdb.isEmpty())
        script += "set \"QTC_CDB=\" & %QTC_CDB%\r\n";
    return script.toUtf8();
}

// The device's default shell (cmd.exe or PowerShell) parses the command line before cmd.exe
// does, so it holds nothing but a path that needs no escaping in any of them.
static bool hasShellSpecialCharacters(const FilePath &path)
{
    const QString nativePath = path.nativePath();
    return std::any_of(nativePath.cbegin(), nativePath.cend(), [](QChar c) {
        return QStringView(u"&|<>^()@%!\"$`").contains(c);
    });
}

// The device's temporary directory, where a path is less likely to need escaping than next
// to the inferior. Empty when it is not known or does need escaping.
FilePath cdbScriptDir(const FilePath &cdb, const Environment &deviceEnvironment)
{
    const QString tempDir = deviceEnvironment.value("TEMP");
    if (tempDir.isEmpty())
        return {};
    const FilePath dir = cdb.withNewPath(FilePath::fromUserInput(tempDir).path());
    return hasShellSpecialCharacters(dir) ? FilePath() : dir;
}

// cmd.exe runs the script from cdbEnvironmentScript(), "/v:off" keeps a '!' in it literal.
Result<CommandLine> cdbDeviceCommandLine(const FilePath &script, const FilePath &cmdExe)
{
    if (hasShellSpecialCharacters(script)) {
        return ResultError(Tr::tr("The debugger startup script \"%1\" cannot be run from a path "
                                  "with special characters of the shell.")
                               .arg(script.toUserOutput()));
    }
    return CommandLine{cmdExe, "/d /v:off /c \"" + script.nativePath() + '"', CommandLine::Raw};
}

// The device process interface does not inject an environment into a process in
// ProcessMode::Writer. Set it from a batch file in a cmd.exe running cdb, which
// leaves the command stream alone.
Result<CdbDeviceStart> cdbDeviceStart(const CommandLine &cdb, const Environment &env,
                                      const Result<Environment> &deviceEnvironmentResult,
                                      const FilePath &workingDirectory,
                                      const CdbScriptStager &stageScript)
{
    const Environment deviceEnvironment = deviceEnvironmentResult.value_or(Environment());
    CdbDeviceStart start;
    if (!deviceEnvironmentResult) {
        start.warnings.append("Cannot get the environment of the device, variables unset in "
                              "the run environment stay set: " + deviceEnvironmentResult.error());
    }
    QStringList skippedKeys;
    const Result<QByteArray> script
        = cdbEnvironmentScript(env, deviceEnvironment, workingDirectory, cdb, &skippedKeys);
    if (!script)
        return ResultError(script.error());
    if (!skippedKeys.isEmpty()) {
        start.warnings.append("Cannot pass these environment variables to the debugger on the "
                              "device: " + skippedKeys.join(", "));
    }
    const Result<FilePath> scriptFile
        = stageScript(*script, cdbScriptDir(cdb.executable(), deviceEnvironment));
    if (!scriptFile)
        return ResultError(scriptFile.error());
    const FilePath cmdExe = deviceEnvironmentResult
                                ? cdb.executable().findCmdExe(deviceEnvironment)
                                : cdb.executable().withNewPath("cmd.exe");
    const Result<CommandLine> command = cdbDeviceCommandLine(*scriptFile, cmdExe);
    if (!command) {
        scriptFile->removeFile();
        return ResultError(command.error());
    }
    start.command = *command;
    start.scriptFile = *scriptFile;
    return start;
}

// cdb reads its startup scripts where it runs itself, so they are staged
// next to the inferior unless dir says otherwise.
Result<Utils::FilePath> CdbImpl::stageScript(const QByteArray &contents, const FilePath &givenDir)
{
    FilePath dir = givenDir;
    if (dir.isEmpty() && std::holds_alternative<ProcessRunData>(m_startData.inferiorStartData)) {
        const auto &runData = std::get<ProcessRunData>(m_startData.inferiorStartData);
        dir = runData.workingDirectory.isEmpty() ? runData.command.executable().parentDir()
                                                 : runData.workingDirectory;
    }
    if (dir.isEmpty())
        dir = m_startData.debuggerRunData.command.executable().parentDir();
    const FilePath scriptFile
        = dir / ("qtc-cdb-" + QUuid::createUuid().toString(QUuid::Id128) + ".cmd");
    if (const Result<qint64> res = scriptFile.writeFileContents(contents); !res) {
        return ResultError(Tr::tr("Cannot write the debugger startup script \"%1\": %2")
                               .arg(scriptFile.toUserOutput(), res.error()));
    }
    return scriptFile;
}

void CdbImpl::removeStagedScripts()
{
    for (FilePath *file : {&m_initScriptFile, &m_environmentScriptFile}) {
        if (!file->isEmpty()) {
            file->removeFile();
            file->clear();
        }
    }
}

Result<> CdbImpl::setupProcess()
{
    const FilePath cdbExecutable = m_startData.debuggerRunData.command.executable();
    if (m_startData.extensionFileName.isEmpty())
        return ResultError(Tr::tr("No CDB extension directory is configured for the device."));
    const FilePath extension = m_startData.extensionDir / m_startData.extensionFileName;
    if (!extension.isFile()) {
        if (!cdbExecutable.isLocal()) {
            return ResultError(Tr::tr("The CDB extension \"%1\" cannot be found on the device.")
                                   .arg(extension.toUserOutput()));
        }
        return ResultError(
            Tr::tr("Internal error: The extension %1 cannot be found.\n"
                   "If you have updated %2 via Maintenance Tool, you may "
                   "need to rerun the Tool and select \"Add or remove components\" "
                   "and then select the "
                   "Qt > Tools > Qt Creator CDB Debugger Support component.\n"
                   "If you build %2 from sources and want to use a CDB executable "
                   "with another bitness than your %2 build, "
                   "you will need to build a separate CDB extension with the "
                   "same bitness as the CDB you want to use.")
                .arg(extension.toUserOutput(), QGuiApplication::applicationDisplayName()));
    }

    CommandLine cdbCommand = m_startData.debuggerRunData.command;
    const bool isRemoteServer
        = std::holds_alternative<AttachToRemoteServerData>(m_startData.inferiorStartData);
    if (isRemoteServer) { // Must come first.
        cdbCommand.addArgs({"-remote",
                            std::get<AttachToRemoteServerData>(m_startData.inferiorStartData)
                                .channel});
    }
    // "-a<name>" takes a bare DLL name, which cdb resolves through
    // _NT_DEBUGGER_EXTENSION_PATH. For a cdb on a device, load the extension by its absolute
    // device path instead, which does not depend on the environment reaching it through the
    // batch file staged below. ".load" needs the full path and consumes the rest of the
    // line, so it cannot share the single "-c" string with ".idle_cmd". Use a startup script.
    // A remote session loads it once the connection stands.
    const bool loadExtensionByPath = !cdbExecutable.isLocal();
    if (!loadExtensionByPath && !isRemoteServer)
        cdbCommand.addArg("-a" + m_startData.extensionFileName);
    const QString idleCommand = ".idle_cmd " + m_extensionCommandPrefix + "idle";
    cdbCommand.addArgs({"-lines", "-G"});
    if (loadExtensionByPath) {
        const Result<FilePath> scriptFile = stageScript(
            (".load " + extension.nativePath() + '\n' + idleCommand + '\n').toLocal8Bit());
        if (!scriptFile)
            return ResultError(scriptFile.error());
        m_initScriptFile = *scriptFile;
        cdbCommand.addArgs({"-cf", m_initScriptFile.nativePath()});
    } else {
        cdbCommand.addArgs({"-c", idleCommand});
    }
    const CdbImplSearchPaths &paths = m_startData.searchPaths;
    if (!paths.sourcePaths.isEmpty())
        cdbCommand.addArgs({"-srcpath", paths.sourcePaths.join(';')});
    // The inferior's own directory belongs to the symbol path, and the whole path
    // has to be passed at once: ".sympath" later would replace what is set here.
    QStringList symbolPaths = paths.symbolPaths;
    FilePath inferiorDir;
    if (std::holds_alternative<ProcessRunData>(m_startData.inferiorStartData)) {
        inferiorDir = std::get<ProcessRunData>(m_startData.inferiorStartData)
                          .command.executable().parentDir();
    } else if (std::holds_alternative<AttachToCoreData>(m_startData.inferiorStartData)) {
        // Opening a dump resolves the modules in it, which against cdb's default
        // of "srv*" is a walk to the symbol server for every one of them.
        inferiorDir = std::get<AttachToCoreData>(m_startData.inferiorStartData)
                          .executable.parentDir();
    } else if (isRemoteServer) {
        inferiorDir = std::get<AttachToRemoteServerData>(m_startData.inferiorStartData)
                          .symbolFile.parentDir();
    } else if (std::holds_alternative<AttachToTerminalStubData>(m_startData.inferiorStartData)) {
        inferiorDir = std::get<AttachToTerminalStubData>(m_startData.inferiorStartData)
                          .executable.parentDir();
    }
    if (!inferiorDir.isEmpty())
        symbolPaths.append(inferiorDir.nativePath());
    // An empty argument reaches cdb as a literal '""', which it rejects, leaving
    // it without any symbol path at all.
    if (!symbolPaths.isEmpty())
        cdbCommand.addArgs({"-y", symbolPaths.join(';')});
    // A console of cdb's own, unless the stub already gave the program one.
    if (m_startData.useTerminal
        && !std::holds_alternative<AttachToTerminalStubData>(m_startData.inferiorStartData)) {
        cdbCommand.addArg("-2");
    }
    if (m_startData.ignoreFirstChanceAccessViolation)
        cdbCommand.addArg("-x");
    if (!m_startData.additionalArguments.isEmpty())
        cdbCommand.addArgs(m_startData.additionalArguments, CommandLine::Raw);
    // cdb launches the inferior itself, so the inferior's environment and working directory
    // have to be the ones cdb is started with.
    ProcessRunData runData = m_startData.debuggerRunData;
    if (std::holds_alternative<ProcessRunData>(m_startData.inferiorStartData)) {
        const auto &inferiorRunData = std::get<ProcessRunData>(m_startData.inferiorStartData);
        // nativePath(), not toUserOutput(): for a remote inferior the latter yields the
        // urlish "ssh://host/C:/..." form, which cdb on the device cannot open.
        cdbCommand.addArg(inferiorRunData.command.executable().nativePath());
        cdbCommand.addArgs(inferiorRunData.command.arguments(), CommandLine::Raw);
        runData = inferiorRunData;
    } else if (std::holds_alternative<AttachToProcessData>(m_startData.inferiorStartData)) {
        const auto &attachData = std::get<AttachToProcessData>(m_startData.inferiorStartData);
        cdbCommand.addArgs({"-p", QString::number(attachData.pid.pid())});
        if (!attachData.crashParameter.isEmpty())
            cdbCommand.addArgs({"-e", attachData.crashParameter, "-g"});
    } else if (std::holds_alternative<AttachToTerminalStubData>(m_startData.inferiorStartData)) {
        const auto &stubData = std::get<AttachToTerminalStubData>(m_startData.inferiorStartData);
        // "-pr" lets the program the stub suspended run once cdb is attached to it,
        // "-pb" keeps cdb from breaking into it on the way.
        cdbCommand.addArgs({"-p", QString::number(stubData.pid.pid()), "-pr", "-pb"});
    } else if (std::holds_alternative<AttachToCoreData>(m_startData.inferiorStartData)) {
        const auto &coreData = std::get<AttachToCoreData>(m_startData.inferiorStartData);
        cdbCommand.addArgs({"-z", coreData.coreFile.nativePath()});
    }
    const FilePath workingDirectory = runData.workingDirectory.isDir()
                                          ? runData.workingDirectory : FilePath();
    const Result<Environment> deviceEnvironmentResult = cdbExecutable.deviceEnvironmentWithError();
    Environment env = runData.environment.hasChanges()
                          ? runData.environment : deviceEnvironmentResult.value_or(Environment());
    env.prependOrSet("_NT_DEBUGGER_EXTENSION_PATH", m_startData.extensionDir.nativePath());
    if (!env.hasKey(Constants::NO_DEBUG_HEAP))
        env.set(Constants::NO_DEBUG_HEAP, m_startData.enableHeapDebugging ? "0" : "1");
    // Without a console of its own, QTestLib and qDebug() have to reach the
    // debugger through OutputDebugString to be seen at all.
    if (!m_startData.useTerminal) {
        for (const QString &key : QStringList{"QT_LOGGING_TO_CONSOLE", "QT_FORCE_STDERR_LOGGING"}) {
            if (!env.hasKey(key))
                env.set(key, "0");
        }
    }
    if (cdbExecutable.isLocal()) {
        m_cdbProc.setCommand(cdbCommand);
        if (!workingDirectory.isEmpty())
            m_cdbProc.setWorkingDirectory(workingDirectory);
        m_cdbProc.setEnvironment(env);
        return ResultOk;
    }
    const Result<CdbDeviceStart> start = cdbDeviceStart(
        cdbCommand, env, deviceEnvironmentResult, workingDirectory,
        [this](const QByteArray &contents, const FilePath &dir) {
            return stageScript(contents, dir);
        });
    if (!start)
        return ResultError(start.error());
    m_environmentScriptFile = start->scriptFile;
    emit message(QString("Running %1\nfrom %2.")
                     .arg(cdbCommand.toUserOutput(), m_environmentScriptFile.toUserOutput()),
                 LogMisc);
    for (const QString &warning : start->warnings)
        emit message(warning, LogWarning);
    m_cdbProc.setCommand(start->command);
    return ResultOk;
}

void CdbImpl::handleInitialSessionIdle(const GdbMi &stopData)
{
    m_initialSessionIdleHandled = true;
    initializeSession([this, stopData] {
        for (const QString &command : m_startData.startupCommands)
            runCommand({command, NoFlags});
        if (!isCore())
            insertCrtDebugReportBreakpoints();
        if (m_isResetRestart) {
            m_isResetRestart = false;
            // insertBreakpoint() writes back into m_insertedBreakpoints.
            const QHash<QString, BreakpointParameters> restored = m_insertedBreakpoints;
            for (auto it = restored.cbegin(); it != restored.cend(); ++it)
                insertBreakpoint(0, it.key(), 0, it.value(), false);
        } else if (isCore()) {
            emit inferiorEvent(InferiorEvent::EngineSetupOk);
            emit inferiorEvent(InferiorEvent::RunOkAndInferiorUnrunnable);
            // What the dump was written for, as a live session would have said it.
            if (const std::optional<QString> exception = stoppedByException(stopData))
                emit signalReceived({}, *exception);
            return;
        } else if (const auto attach = std::get_if<AttachToProcessData>(
                       &m_startData.inferiorStartData)) {
            // cdb skips the break-in of a just-in-time attach, so the first stop
            // already is the crash.
            const bool resume = m_startData.continueAfterAttach
                                && attach->crashParameter.isEmpty();
            emit inferiorEvent(InferiorEvent::EngineSetupOk);
            emit inferiorEvent(resume ? InferiorEvent::RunAndInferiorStopOkAndResuming
                                      : InferiorEvent::RunAndInferiorStopOk);
            if (resume) {
                m_runIsContinue = true;
                emit inferiorEvent(InferiorEvent::RunRequested);
                emit inferiorEvent(InferiorEvent::RunOk);
                resumeAfterSetup();
            } else if (const std::optional<QString> exception = stoppedByException(stopData)) {
                emit signalReceived({}, *exception);
            }
            return;
        } else {
            if (m_startData.breakOnMain)
                insertMainBreakpoint();
            emit inferiorEvent(InferiorEvent::EngineSetupOk);
            emit inferiorEvent(InferiorEvent::RunAndInferiorRunOk);
        }
        resumeAfterSetup();
    });
}

void CdbImpl::start()
{
    if (const Result<> res = setupProcess(); !res) {
        removeStagedScripts();
        emit message(res.error(), LogError);
        emit inferiorEvent(InferiorEvent::EngineSetupFailed);
        return;
    }
    emit message(QString("Launching %1").arg(m_cdbProc.commandLine().toUserOutput()), LogMisc);
    m_cdbProc.start();
}

void CdbImpl::shutdownInferior(ShutdownMode mode)
{
    if (!m_cdbProc.isRunning()) {
        emit inferiorEvent(InferiorEvent::ShutdownFinished);
        return;
    }
    m_shuttingDown = true;
    // Ending the session takes the debuggee down with it.
    if (mode == ShutdownMode::Detach) {
        // cdb reads no command while the inferior runs, so this breaks in first.
        m_leavingSession = true;
        runCommand({".detach", BuiltinCommand, [this](const DebuggerResponse &) {
            quitSession();
            emit inferiorEvent(InferiorEvent::ShutdownFinished);
        }});
        return;
    }
    // A running inferior goes down with cdb, which is killed then.
    if (!m_inferiorRunning)
        quitSession();
    emit inferiorEvent(InferiorEvent::ShutdownFinished);
}

void CdbImpl::quitSession()
{
    m_quitWritten = true;
    // A remote session needs more force to quit, and the extension has to let go
    // of its callbacks before the session goes away under them.
    if (isRemoteServer())
        m_cdbProc.write(m_extensionCommandPrefix + "shutdownex\nqq\n");
    else
        m_cdbProc.write("q\n");
}

void CdbImpl::shutdownEngine()
{
    m_shuttingDown = true;
    if (!m_cdbProc.isRunning()) {
        emit inferiorEvent(InferiorEvent::EngineShutdownFinished);
        return;
    }
    // cdb is quitting, and its end finishes the shutdown.
    if (m_quitWritten) {
        m_engineShutdownPending = true;
        QTimer::singleShot(quitTimeout, this, [this] {
            if (m_cdbProc.isRunning())
                m_cdbProc.kill();
        });
        return;
    }
    m_cdbProc.kill();
    emit inferiorEvent(InferiorEvent::EngineShutdownFinished);
}

// A step that has to pass through the QML interpreter: the bridge asks the debug
// service what to do at the next JS statement, then the inferior is resumed. Whichever
// comes first ends the step, the service's notification or the native stop.
void CdbImpl::runInterpreterCommand(const QString &function, const QString &resumeCommand,
                                    bool armNativeCallHook)
{
    armInterpreterMessageWatch();
    runCommand({"theDumper." + function + "({})", ScriptCommand,
               [this, resumeCommand, armNativeCallHook](const DebuggerResponse &) {
        if (armNativeCallHook)
            setNativeCallHookArmed(true);
        m_expectSpontaneousStop = true;
        m_inferiorRunning = true;
        m_expectStaleStop = true;
        runCommand({resumeCommand, NoFlags});
    }});
}

// The interpreter calls the native call hook only while a step from QML into C++
// is armed. The hook has an empty body, though, and a release Qt folds it with
// every other empty function, so its breakpoint also fires for calls that have
// nothing to do with it - among them the ones the service makes for our own
// inferior calls. Keep it enabled only for the step that needs it.
void CdbImpl::setNativeCallHookArmed(bool armed)
{
    if (m_nativeCallHookArmed == armed)
        return;
    m_nativeCallHookArmed = armed;
    for (const QString &id : std::as_const(m_nativeCallHookIds))
        runCommand({(armed ? "be" : "bd") + id, NoFlags});
}

void CdbImpl::execute(const ExecutionRequest &request)
{
    if (m_inferiorExited && request.command != ExecutionCommand::Abort) {
        emit inferiorEvent(InferiorEvent::InferiorIll);
        return;
    }
    // A dump has nothing to run: cdb answers anything that would resume it with
    // "No runnable debuggees", and drops whatever was written after it.
    if (isCore() && request.command != ExecutionCommand::Interrupt
            && request.command != ExecutionCommand::Abort) {
        emit inferiorEvent(InferiorEvent::InferiorIll);
        return;
    }
    m_inInternalStop = false;
    m_stopReported = false;
    m_expectStaleStop = false;
    m_runIsContinue = false;
    setNativeCallHookArmed(false);
    switch (request.command) {
    case ExecutionCommand::Continue:
        if (m_inferiorRunning) {
            emit inferiorEvent(InferiorEvent::RunRequested);
            emit inferiorEvent(InferiorEvent::RunFailed);
            break;
        }
        if (m_startData.nativeMixed && request.currentFrameIsQml) {
            emit inferiorEvent(InferiorEvent::RunRequested);
            emit inferiorEvent(InferiorEvent::RunOk);
            m_interpreterStepArmed = false;
            m_runIsContinue = true;
            runInterpreterCommand("executeContinue", "g");
            break;
        }
        m_expectSpontaneousStop = true;
        m_inferiorRunning = true;
        m_runIsContinue = true;
        emit inferiorEvent(InferiorEvent::RunRequested);
        emit inferiorEvent(InferiorEvent::RunOk);
        runCommand({"g", NoFlags});
        break;
    case ExecutionCommand::Interrupt:
        // A step that is still waiting for the "jmc" query never started.
        m_pendingJustMyCodeQuery = 0;
        if (!m_inferiorRunning) {
            emit inferiorEvent(InferiorEvent::StopOk);
            break;
        }
        m_interruptRequested = true;
        interruptInferior();
        break;
    case ExecutionCommand::StepIn:
        if (m_startData.nativeMixed && !request.flag) {
            emit inferiorEvent(InferiorEvent::RunRequested);
            emit inferiorEvent(InferiorEvent::RunOk);
            m_interpreterStepArmed = true;
            if (request.currentFrameIsQml) {
                runInterpreterCommand("executeStep", "g", true);
            } else {
                // Crossing from C++ into QML: the interpreter is armed to pause at the
                // next JS statement while the native step runs, and the step ends
                // wherever the inferior arrives first.
                adjustOperateByInstruction(false);
                m_sourceStepInto = true;
                m_thunkStepsTaken = 0;
                runInterpreterCommand("armInterpreterStepIn", "t");
            }
            break;
        }
        m_expectSpontaneousStop = true;
        emit inferiorEvent(InferiorEvent::RunRequested);
        emit inferiorEvent(InferiorEvent::RunOk);
        adjustOperateByInstruction(request.flag);
        if (!request.flag && stepsWithJustMyCode()) {
            stepWithJustMyCode("t", true);
            break;
        }
        m_inferiorRunning = true;
        m_sourceStepInto = !request.flag;
        m_thunkStepsTaken = 0;
        runCommand({"t", NoFlags});
        break;
    case ExecutionCommand::StepOver:
        if (m_startData.nativeMixed && request.currentFrameIsQml && !request.flag) {
            emit inferiorEvent(InferiorEvent::RunRequested);
            emit inferiorEvent(InferiorEvent::RunOk);
            m_interpreterStepArmed = true;
            runInterpreterCommand("executeNext", "g");
            break;
        }
        m_expectSpontaneousStop = true;
        emit inferiorEvent(InferiorEvent::RunRequested);
        emit inferiorEvent(InferiorEvent::RunOk);
        adjustOperateByInstruction(request.flag);
        if (!request.flag && stepsWithJustMyCode()) {
            stepWithJustMyCode("p", false);
            break;
        }
        m_inferiorRunning = true;
        runCommand({"p", NoFlags});
        break;
    case ExecutionCommand::StepOut:
        if (m_startData.nativeMixed && (request.currentFrameIsQml || m_atNativeToQmlBoundary)) {
            emit inferiorEvent(InferiorEvent::RunRequested);
            emit inferiorEvent(InferiorEvent::RunOk);
            m_interpreterStepArmed = true;
            // Leaving a C++ method that QML called means arriving at the next JS
            // statement, not in the metacall machinery the return lands in.
            runInterpreterCommand(request.currentFrameIsQml ? QString("executeStepOut")
                                                            : QString("armInterpreterStepIn"),
                                  "g");
            break;
        }
        m_expectSpontaneousStop = true;
        emit inferiorEvent(InferiorEvent::RunRequested);
        emit inferiorEvent(InferiorEvent::RunOk);
        if (stepsWithJustMyCode() && m_lastOperateByInstruction != true) {
            stepWithJustMyCode("gu", false);
            break;
        }
        m_inferiorRunning = true;
        runCommand({"gu", NoFlags});
        break;
    case ExecutionCommand::Abort:
        shutdownEngine();
        break;
    case ExecutionCommand::RunToLine:
    case ExecutionCommand::RunToFunction: {
        const QString id = nextBreakpointId();
        m_internalBreakpointIds.insert(id);
        m_runToBreakpointIds.append(id);
        QString cmd;
        if (request.command == ExecutionCommand::RunToFunction) {
            cmd = "bu" + id + " /1 " + request.functionName;
        } else if (request.context.address) {
            cmd = "bu" + id + " /1 " + hexAddress(request.context.address);
        } else {
            BreakpointParameters params(BreakpointByFileAndLine);
            params.fileName = request.context.fileName;
            params.textPosition = request.context.textPosition;
            params.oneShot = true;
            cmd = breakpointInsertCommand(scopedToModule(params,
                                                         m_startData.moduleForSourceFile),
                                          id, sourcePathMap());
        }
        QString memberName;
        if (request.command == ExecutionCommand::RunToFunction && !request.exactName
                && !request.functionName.contains('!')) {
            memberName = request.functionName;
        }
        const auto addRunToBreakpoint = [this](quint64 address) {
            const QString subId = nextBreakpointId();
            m_internalBreakpointIds.insert(subId);
            m_runToBreakpointIds.append(subId);
            runCommand({"bu" + subId + " /1 " + hexAddress(address), NoFlags});
        };
        const auto resume = [this] {
            m_expectSpontaneousStop = true;
            m_inferiorRunning = true;
            m_runIsContinue = true;
            emit inferiorEvent(InferiorEvent::RunRequested);
            emit inferiorEvent(InferiorEvent::RunOk);
            runCommand({"g", NoFlags});
        };
        runCommand({cmd, BuiltinCommand, [this, memberName, addRunToBreakpoint, resume]
                                         (const DebuggerResponse &response) {
            // cdb refuses a breakpoint whose location is ambiguous, so a line with
            // several of them needs one per match, as insertBreakpoint() does.
            for (quint64 address : ambiguousMatchAddresses(response.data.data().split('\n')))
                addRunToBreakpoint(address);
            if (memberName.isEmpty()) {
                resume();
                return;
            }
            // A bare name also means a member of any class, as it does for gdb
            // and lldb. cdb finds those only through a wildcard over the scopes.
            runCommand({"x *!*::" + memberName, BuiltinCommand,
                        [memberName, addRunToBreakpoint, resume](const DebuggerResponse &response) {
                for (quint64 address : memberAddresses(response.data.data().split('\n'),
                                                       memberName)) {
                    addRunToBreakpoint(address);
                }
                resume();
            }});
        }});
        break;
    }
    case ExecutionCommand::JumpToLine: {
        const FilePath file = request.context.fileName;
        const int line = request.context.textPosition.line;
        if (request.context.address) {
            jumpToAddress(request.context.address, file, line);
            break;
        }
        const QString mapped = cdbSourcePathMapping(file.path(), sourcePathMap(),
                                                    SourceToDebugger);
        const QString expr = "? `" + file.withNewPath(mapped).nativePath() + ':'
                             + QString::number(line) + '`';
        runCommand({expr, BuiltinCommand,
                   [this, file, line](const DebuggerResponse &response) {
            const QString reply = response.data.data();
            const int eq = reply.lastIndexOf('=');
            if (eq == -1) {
                emit message("CdbImpl: could not resolve a jump target from: " + reply,
                             LogError);
                emit inferiorEvent(InferiorEvent::InferiorIll);
                return;
            }
            const QString hex = reply.mid(eq + 1).remove('`').trimmed();
            bool ok = false;
            const quint64 address = hex.toULongLong(&ok, 16);
            if (!ok) {
                emit message("CdbImpl: unparsable jump target: " + hex, LogError);
                emit inferiorEvent(InferiorEvent::InferiorIll);
                return;
            }
            jumpToAddress(address, file, line);
        }});
        break;
    }
    case ExecutionCommand::ResetInferior:
        emit inferiorEvent(InferiorEvent::RunRequested);
        emit inferiorEvent(InferiorEvent::RunOk);
        m_shuttingDown = true;
        m_isResetRestart = true;
        m_cdbProc.kill(); // restartSession() takes over from the done handler.
        break;
    case ExecutionCommand::RepeatLastCommand:
        if (!m_lastDebuggableCommand.function.isEmpty())
            runCommand(m_lastDebuggableCommand);
        break;
    case ExecutionCommand::Detach:
        m_leavingSession = true;
        runCommand({".detach", BuiltinCommand, [this](const DebuggerResponse &) {
            m_inferiorRunning = false;
            emit inferiorDone({0, InferiorExitStatus::Detached});
        }});
        break;
    case ExecutionCommand::Return:
    case ExecutionCommand::RecordReverse:
        emit message("CdbImpl: execution command not implemented.", LogWarning);
        break;
    }
}

// The modules cdb knows the given binaries as. cdb spells a module after its
// file name with everything that is not a letter, a digit or an underscore
// replaced, so two binaries can end up under the same name.
QStringList cdbModuleNames(const FilePaths &binaries)
{
    // An import library is not a module that gets loaded.
    const FilePaths loadable = Utils::filtered(binaries, [](const FilePath &binary) {
        const QStringView suffix = binary.suffixView();
        return suffix.compare(u"dll", Qt::CaseInsensitive) == 0
            || suffix.compare(u"exe", Qt::CaseInsensitive) == 0;
    });
    QStringList modules = Utils::transform(loadable, [](const FilePath &binary) {
        QString module = binary.completeBaseName();
        for (QChar &c : module) {
            if (!c.isLetterOrNumber() && c != '_')
                c = '_';
        }
        return module;
    });
    modules.removeDuplicates();
    return modules;
}

// The module cdb knows the given binaries as, empty unless there is exactly
// one that gets loaded.
QString cdbModuleName(const FilePaths &binaries)
{
    const QStringList modules = cdbModuleNames(binaries);
    return modules.size() == 1 ? modules.first() : QString();
}

// Names the module a breakpoint by file and line belongs to. Without one cdb
// takes the location for a symbol it has to resolve right away, so a
// breakpoint in a library that is not loaded yet is refused instead of
// deferred.
BreakpointParameters scopedToModule(
    const BreakpointParameters &params,
    const std::function<QString(const FilePath &)> &moduleForSourceFile)
{
    if (params.type != BreakpointByFileAndLine || !params.module.isEmpty()
            || !moduleForSourceFile) {
        return params;
    }
    BreakpointParameters result = params;
    result.module = moduleForSourceFile(params.fileName);
    return result;
}

// cdb knows no such breakpoint, so it becomes one on the function that
// implements what is asked for. BreakpointAtThrow is not among them, the
// caller answers that one with an exception event.
static BreakpointParameters fixedBreakpointParameters(const BreakpointParameters &params)
{
    BreakpointParameters fixed = params;
    switch (params.type) {
    case BreakpointAtExec:
        fixed.type = BreakpointByFunction;
        fixed.module = "kernel32";
        fixed.functionName = "CreateProcessW";
        break;
    case BreakpointAtMain:
        fixed.type = BreakpointByFunction;
        fixed.functionName = "main";
        fixed.oneShot = true;
        break;
    default:
        break;
    }
    return fixed;
}

static QString breakpointLocation(const BreakpointParameters &params,
                                  const QList<QPair<QString, QString>> &sourcePathMap)
{
    const QString scope = params.module.isEmpty() ? QString() : params.module + '!';
    switch (params.type) {
    case BreakpointByAddress:
        return hexAddress(params.address);
    case BreakpointByFunction:
        return scope + params.functionName;
    case BreakpointByFileAndLine: {
        // What cdb is to match is the file name the inferior was built from.
        // The mapping is spelled portably, the name that goes to cdb the way the
        // device the file lives on does.
        const QString mapped = cdbSourcePathMapping(params.fileName.path(), sourcePathMap,
                                                    SourceToDebugger);
        const QString file = params.pathUsage == BreakpointUseShortPath
                ? params.fileName.fileName()
                : params.fileName.withNewPath(mapped).nativePath();
        return '`' + scope + file + ':' + QString::number(params.textPosition.line) + '`';
    }
    case WatchpointAtAddress:
        // Read and write, and no space between the size and the 'r'.
        return 'r' + QString::number(params.size ? params.size : 1) + ' '
             + hexAddress(params.address);
    default:
        return {};
    }
}

// The command that sets one breakpoint, empty for a type cdb cannot express.
// A location passed in stands in for the one in the parameters, for a function
// that has been resolved to an address already.
QString breakpointInsertCommand(const BreakpointParameters &paramsIn, const QString &id,
                                const QList<QPair<QString, QString>> &sourcePathMap,
                                const QString &location)
{
    const BreakpointParameters params = fixedBreakpointParameters(paramsIn);
    const QString where = location.isEmpty() ? breakpointLocation(params, sourcePathMap)
                                             : location;
    if (where.isEmpty())
        return {};
    QString cmd;
    if (params.threadSpec >= 0)
        cmd += '~' + QString::number(params.threadSpec) + ' ';
    cmd += QLatin1String(params.type == WatchpointAtAddress ? "ba" : "bu") + id + ' ';
    if (params.oneShot)
        cmd += "/1 ";
    cmd += where;
    // cdb counts the passes it takes to stop, the view counts the ones it lets by.
    if (params.ignoreCount)
        cmd += " 0n" + QString::number(params.ignoreCount + 1);
    if (!params.command.isEmpty())
        cmd += " \"" + params.command + '"';
    return cmd;
}

// The extension's own dumpers only know the string encodings.
static QString extensionFormats(const QJsonObject &formats, bool hexKeys)
{
    QStringList result;
    for (auto it = formats.constBegin(); it != formats.constEnd(); ++it) {
        QString format;
        switch (it.value().toInt()) {
        case Latin1StringFormat: format = "latin"; break;
        case SeparateLatin1StringFormat: format = "latin:separate"; break;
        case Utf8StringFormat: format = "utf8"; break;
        case SeparateUtf8StringFormat: format = "utf8:separate"; break;
        case Utf16StringFormat: format = "utf16"; break;
        default: continue;
        }
        result.append((hexKeys ? toHex(it.key()) : it.key()) + '=' + format);
    }
    return result.join(',');
}

// The arguments of the extension's "locals" command, which fills the view
// when cdb has no Python.
QString extensionLocalsArguments(const RefreshRequest &request, int frameIndex)
{
    const bool partial = !request.partialVariable.isEmpty();
    QStringList args;
    if (!partial) {
        args.append("-D");
        if (!request.expandedINames.isEmpty()) {
            QStringList expanded = Utils::toList(request.expandedINames);
            expanded.sort();
            args.append("-e " + expanded.join(','));
        }
    }
    args.append("-v");
    if (request.dumperOptions.useDebuggingHelpers)
        args.append("-c");
    if (request.dumperOptions.sortStructMembers)
        args.append("-a");
    const QString typeFormats = extensionFormats(request.typeFormats, true);
    if (!typeFormats.isEmpty())
        args.append("-T " + typeFormats);
    const QString individualFormats = extensionFormats(request.individualFormats, false);
    if (!individualFormats.isEmpty())
        args.append("-I " + individualFormats);
    if (!request.uninitializedVariables.isEmpty()) {
        const QStringList inames
            = Utils::transform(request.uninitializedVariables,
                               [](const QString &v) -> QString { return "local." + v; });
        args.append("-u \"" + inames.join(',') + '"');
    }
    if (!partial)
        args.append("-W");
    if (!partial || request.partialVariable.startsWith("watch.")) {
        for (const QJsonValue &watcher : request.watchers) {
            const QJsonObject w = watcher.toObject();
            const QString iname = w["iname"].toString();
            // Tooltips are the dumper's, the extension's watch group only knows watchers.
            if (!iname.startsWith("watch."))
                continue;
            args.append("-w " + iname + " \"" + fromHex(w["exp"].toString()) + '"');
        }
    }
    args.append(QString::number(frameIndex));
    if (partial)
        args.append(request.partialVariable);
    return args.join(' ');
}

void CdbImpl::insertBreakpoint(quint64 requestId, const QString &id, int modelId,
                               const BreakpointParameters &params, bool report)
{
    if (!params.isCppBreakpoint()) {
        if (!m_startData.nativeMixed) {
            if (report)
                reportBreakpointEvent(requestId, BreakpointOp::Insert, false, {});
            return;
        }
        const auto insert = [this, requestId, modelId, params, report] {
            if (m_pythonVersion != 0)
                insertInterpreterBreakpoint(requestId, modelId, params, report);
            else if (report)
                reportBreakpointEvent(requestId, BreakpointOp::Insert, false, {});
        };
        if (m_bridgeProbeDone)
            insert();
        else
            m_pendingBridgeWork.append(insert);
        return;
    }
    if (!params.condition.isEmpty())
        m_conditionForBreakpointId.insert(id, params.condition);
    m_insertedBreakpoints.insert(id, params);
    // cdb reports a C++ throw as an event of its own, which is what the engine
    // breaks on. The runtime helper behind it is a symbol in whichever module
    // the inferior took its runtime from - resolvable here, but against a
    // dynamically linked runtime it matches an import thunk as well.
    if (params.type == BreakpointAtThrow) {
        m_throwBreakpoints.insert(id, params.enabled);
        syncExceptionEvents();
        reportBreakpointInserted(requestId, id, params.enabled, {}, 0, {}, {}, report);
        return;
    }
    BreakpointParameters fixed
        = scopedToModule(fixedBreakpointParameters(params), m_startData.moduleForSourceFile);
    // Another module can have a main() of its own.
    if (params.type == BreakpointAtMain && fixed.module.isEmpty())
        fixed.module = executableModule();
    if (fixed.type == BreakpointByFunction && !fixed.oneShot) {
        insertFunctionBreakpoint(requestId, id, fixed, report);
        return;
    }
    const QString cmd = breakpointInsertCommand(fixed, id, sourcePathMap());
    if (cmd.isEmpty()) {
        if (report)
            reportBreakpointEvent(requestId, BreakpointOp::Insert, false, {});
        return;
    }
    const bool enabled = params.enabled;
    const QString file = params.fileName.path();
    const int line = params.textPosition.line;
    const QString function = fixed.functionName;
    runCommand({cmd, BuiltinCommand,
               [this, requestId, id, fixed, enabled, file, line, function, report]
               (const DebuggerResponse &r) {
        const QStringList reply = r.data.data().split('\n');
        bool ambiguous = false;
        for (int i = qMax(0, reply.size() - 2); i < reply.size(); ++i)
            ambiguous |= reply.at(i).startsWith("Ambiguous symbol error");
        GdbMi locations;
        locations.m_type = GdbMi::List;
        locations.m_name = "locations";
        if (ambiguous) {
            const QLatin1String matchPrefix("Matched: ");
            int subId = 0;
            for (const QString &replyLine : reply) {
                if (!replyLine.startsWith(matchPrefix))
                    continue;
                const int addressStart = replyLine.lastIndexOf('(') + 1;
                const int addressEnd = replyLine.indexOf(')', addressStart);
                if (addressStart == 0 || addressEnd == -1)
                    continue;
                QString addressString = replyLine.mid(addressStart,
                                                      addressEnd - addressStart);
                addressString.remove('`');
                bool ok = false;
                const quint64 address = addressString.toULongLong(&ok, 16);
                if (!ok)
                    continue;
                QString matchedFunction = replyLine.mid(matchPrefix.size(),
                                              addressStart - 1 - matchPrefix.size());
                const int functionStart = matchedFunction.indexOf('!') + 1;
                const int functionOffset = matchedFunction.lastIndexOf('+');
                if (functionOffset > 0)
                    matchedFunction.truncate(functionOffset);
                if (functionStart > 0)
                    matchedFunction = matchedFunction.mid(functionStart);
                const QString target = hexAddress(address);
                const QString subResponseId = QString::number(id.toInt() + ++subId);
                m_parentForSubBreakpointId.insert(subResponseId, id);
                // The reply can come after the resume that followed a break-in, so
                // these are deferred like any other breakpoint command.
                runCommand({breakpointInsertCommand(fixed, subResponseId, sourcePathMap(),
                                                    target), BuiltinCommand});
                if (!enabled)
                    runCommand({"bd" + subResponseId, BuiltinCommand});
                GdbMi location;
                location.m_type = GdbMi::Tuple;
                location.addConst("number", subResponseId);
                location.addConst("func", matchedFunction);
                location.addConst("addr", target);
                location.addConst("enabled", "y");
                if (!file.isEmpty()) {
                    location.addConst("file", file);
                    location.addConst("line", QString::number(line));
                }
                locations.addChild(location);
            }
        }
        reportBreakpointInserted(requestId, id, enabled, file, line, function,
                                 locations, report);
    }});
    // cdb inserts a breakpoint enabled. Disabling it right away keeps the
    // order of the commands, which matters when a later breakpoint lands on
    // the same address. With the insert's flags it is deferred along with the
    // insert while the inferior runs, rather than overtaking it.
    if (!enabled)
        runCommand({"bd" + id, BuiltinCommand});
}

// What cdb takes in its breakpoint command itself, rather than what the engine
// applies at a stop. A change to any of it needs a breakpoint of its own.
static bool needsNewCdbBreakpoint(const BreakpointParameters &from,
                                  const BreakpointParameters &to)
{
    const BreakpointParts inPlace = ConditionPart | EnabledPart | MessagePart | TracePointPart;
    return (from.differencesTo(to) & ~inPlace) || from.size != to.size;
}

void CdbImpl::changeBreakpoint(const BreakpointChangeRequest &request)
{
    switch (request.op) {
    case BreakpointOp::Insert:
        insertBreakpoint(request.requestId, nextBreakpointId(), request.modelId,
                         request.params, true);
        break;
    case BreakpointOp::Remove:
        if (request.responseId.isEmpty()) {
            reportBreakpointEvent(request.requestId, request.op, false, {});
            break;
        }
        if (!request.params.isCppBreakpoint()) {
            changeInterpreterBreakpoint(request);
            break;
        }
        if (m_throwBreakpoints.remove(request.responseId)) {
            syncExceptionEvents();
            reportBreakpointEvent(request.requestId, request.op, true, {});
            break;
        }
        clearBreakpoint(request.responseId);
        reportBreakpointEvent(request.requestId, request.op, true, {});
        break;
    case BreakpointOp::Update: {
        const QString id = request.responseId;
        if (id.isEmpty()) {
            reportBreakpointEvent(request.requestId, request.op, false, {});
            break;
        }
        if (!request.params.isCppBreakpoint()) {
            changeInterpreterBreakpoint(request);
            break;
        }
        if (m_throwBreakpoints.contains(id)) {
            m_throwBreakpoints.insert(id, request.params.enabled);
            syncExceptionEvents();
            reportBreakpointEvent(request.requestId, request.op, true, {});
            break;
        }
        const auto inserted = m_insertedBreakpoints.constFind(id);
        if (inserted != m_insertedBreakpoints.cend()
                && needsNewCdbBreakpoint(*inserted, request.params)) {
            const int hits = m_breakpointHitCounts.value(id);
            clearBreakpoint(id);
            const QString newId = nextBreakpointId();
            if (hits)
                m_breakpointHitCounts.insert(newId, hits);
            m_replacingRequests.insert(request.requestId);
            insertBreakpoint(request.requestId, newId, request.modelId, request.params, true);
            break;
        }
        if (inserted != m_insertedBreakpoints.cend())
            m_insertedBreakpoints.insert(id, request.params);
        if (request.params.condition.isEmpty())
            m_conditionForBreakpointId.remove(id);
        else
            m_conditionForBreakpointId.insert(id, request.params.condition);
        applyBreakpointEnabled(id, request.params.enabled);
        reportBreakpointEvent(request.requestId, request.op, true, {});
        break;
    }
    case BreakpointOp::EnableSub: {
        const QString subId = request.subResponseId;
        if (subId.isEmpty()) {
            reportBreakpointEvent(request.requestId, request.op, false, {});
            break;
        }
        m_subBreakpointEnabled.insert(subId, request.enabled);
        const QString parentId = m_parentForSubBreakpointId.value(subId);
        const auto parent = m_insertedBreakpoints.constFind(parentId);
        if (parent != m_insertedBreakpoints.cend())
            applyBreakpointEnabled(parentId, parent->enabled);
        else
            applyBreakpointEnabled(subId, request.enabled);
        reportBreakpointEvent(request.requestId, request.op, true, {});
        break;
    }
    }
}

// A breakpoint with several locations is a cdb breakpoint per location. As with
// gdb, a location stops only while both it and its breakpoint are enabled.
void CdbImpl::applyBreakpointEnabled(const QString &id, bool enabled)
{
    const auto apply = [this](const QString &cdbId, bool on) {
        if (on)
            m_retiredWhileRunning.remove(cdbId);
        else if (m_inferiorRunning)
            m_retiredWhileRunning.insert(cdbId);
        runCommand({QLatin1String(on ? "be" : "bd") + cdbId, BuiltinCommand});
    };
    apply(id, enabled);
    for (const QString &subId : m_parentForSubBreakpointId.keys(id))
        apply(subId, enabled && m_subBreakpointEnabled.value(subId, true));
}

// The block of ids a breakpoint owns covers the ones of its locations.
void CdbImpl::clearBreakpoint(const QString &id)
{
    runCommand({"bc " + id + '-' + QString::number(id.toInt() + cdbBreakPointIdMinorPart - 1),
                BuiltinCommand});
    if (m_inferiorRunning)
        m_retiredWhileRunning.insert(id);
    m_insertedBreakpoints.remove(id);
    m_conditionForBreakpointId.remove(id);
    m_breakpointHitCounts.remove(id);
    m_unresolvedBreakpointIds.remove(id);
    for (const QString &subId : m_parentForSubBreakpointId.keys(id)) {
        if (m_inferiorRunning)
            m_retiredWhileRunning.insert(subId);
        m_parentForSubBreakpointId.remove(subId);
        m_subBreakpointEnabled.remove(subId);
    }
}

// A breakpoint that had to be put anew answers its change as the insert it is,
// and the client takes the new number from there.
void CdbImpl::reportBreakpointEvent(quint64 requestId, BreakpointOp op, bool ok,
                                    const GdbMi &data)
{
    if (op == BreakpointOp::Insert && m_replacingRequests.remove(requestId))
        op = BreakpointOp::Update;
    emit breakpointEvent(requestId, op, ok, data);
}

void CdbImpl::parseFunctionDisassembly(const QString &reply, ResolvedFunction *function)
{
    int declarationLine = 0;
    bool headerSeen = false;
    bool bodySeen = false;
    for (const QString &replyLine : reply.split('\n')) {
        if (!headerSeen) {
            const QString trimmed = replyLine.trimmed();
            const int bracket = trimmed.indexOf(" [");
            const int at = trimmed.lastIndexOf(" @ ");
            if (bracket <= 0 || at <= bracket || !trimmed.endsWith("]:"))
                continue;
            function->file = trimmed.mid(bracket + 2, at - bracket - 2);
            declarationLine = trimmed.mid(at + 3, trimmed.size() - at - 5).toInt();
            headerSeen = true;
            continue;
        }
        const QStringList parts = replyLine.trimmed().split(' ', Qt::SkipEmptyParts);
        if (parts.size() < 2)
            continue;
        int addressIndex = -1;
        for (int i = 1; i < parts.size(); ++i) {
            if (parts.at(i).contains('`')) {
                addressIndex = i;
                break;
            }
        }
        if (addressIndex < 1)
            continue;
        QString addressString = parts.at(addressIndex);
        addressString.remove('`');
        bool addressOk = false;
        const quint64 address = addressString.toULongLong(&addressOk, 16);
        if (!addressOk)
            continue;
        bool lineOk = false;
        const int sourceLine = parts.at(addressIndex - 1).toInt(&lineOk);
        if (!lineOk)
            continue;
        if (!bodySeen) {
            bodySeen = true;
            function->entryAddress = address;
            function->address = address;
            function->line = sourceLine;
        }
        if (sourceLine != declarationLine) {
            function->address = address;
            function->line = sourceLine;
            return;
        }
    }
}

void CdbImpl::insertFunctionBreakpoint(quint64 requestId, const QString &id,
                                       const BreakpointParameters &params, bool report)
{
    const QString module = params.module;
    const QString functionName = params.functionName;
    const bool enabled = params.enabled;
    const QString scope = (module.isEmpty() ? QString("*") : module) + '!';
    const QString fallbackTarget = module.isEmpty() ? functionName : module + '!' + functionName;
    runCommand({"x " + scope + functionName + '*', BuiltinCommand,
               [this, requestId, id, params, enabled, functionName, fallbackTarget, report]
               (const DebuggerResponse &response) {
        QList<ResolvedFunction> candidates;
        for (const QString &replyLine : response.data.data().split('\n')) {
            const QString trimmed = replyLine.trimmed();
            const int space = trimmed.indexOf(' ');
            if (space <= 0)
                continue;
            QString symbol = trimmed.mid(space).trimmed();
            const int signature = symbol.lastIndexOf(" (");
            if (signature > 0)
                symbol.truncate(signature);
            const QString name = symbol.mid(symbol.indexOf('!') + 1);
            if (name != functionName && !name.startsWith(functionName + '<'))
                continue;
            QString addressString = trimmed.left(space);
            addressString.remove('`');
            bool addressOk = false;
            const quint64 address = addressString.toULongLong(&addressOk, 16);
            if (!addressOk) {
                emit message("CdbImpl: no address for " + symbol + " in: " + trimmed, LogWarning);
                continue;
            }
            ResolvedFunction candidate;
            candidate.qualifiedName = symbol;
            candidate.name = name;
            candidate.address = address;
            candidates.append(candidate);
        }
        if (candidates.isEmpty()) {
            const QString file;
            runCommand({breakpointInsertCommand(params, id, sourcePathMap(), fallbackTarget),
                       BuiltinCommand,
                       [this, requestId, id, enabled, functionName, file, report]
                       (const DebuggerResponse &) {
                reportBreakpointInserted(requestId, id, enabled, file, 0, functionName, {}, report);
            }});
            return;
        }
        struct Resolution
        {
            int pending = 0;
            QList<ResolvedFunction> functions;
        };
        const auto resolution = std::make_shared<Resolution>();
        resolution->pending = candidates.size();
        resolution->functions = candidates;
        for (int i = 0; i < candidates.size(); ++i) {
            // By address, not by name: cdb cannot parse the "<int>" in a template
            // instantiation's name, and the entry address already stands in should
            // the disassembly not yield a body line to skip the prologue.
            const QString target = hexAddress(candidates.at(i).address);
            runCommand({"uf " + target, BuiltinCommand,
                       [this, requestId, id, params, resolution, i, report]
                       (const DebuggerResponse &ufResponse) {
                ResolvedFunction &function = resolution->functions[i];
                parseFunctionDisassembly(ufResponse.data.data(), &function);
                if (--resolution->pending > 0)
                    return;
                setResolvedFunctionBreakpoints(requestId, id, params,
                                               resolution->functions, report);
            }});
        }
    }});
}

void CdbImpl::setResolvedFunctionBreakpoints(quint64 requestId, const QString &id,
                                             const BreakpointParameters &params,
                                             const QList<ResolvedFunction> &functions, bool report)
{
    const bool enabled = params.enabled;
    QList<ResolvedFunction> resolved;
    for (const ResolvedFunction &function : functions) {
        if (function.address != 0)
            resolved.append(function);
    }
    if (resolved.isEmpty()) {
        reportBreakpointEvent(requestId, BreakpointOp::Insert, false, {});
        return;
    }
    if (resolved.size() == 1) {
        const ResolvedFunction &function = resolved.constFirst();
        runCommand({breakpointInsertCommand(params, id, sourcePathMap(),
                                            hexAddress(function.address)), BuiltinCommand});
        if (!enabled)
            runCommand({"bd" + id, BuiltinCommand});
        reportBreakpointInserted(requestId, id, enabled, function.file, function.line,
                                 function.name, {}, report);
        return;
    }
    GdbMi locations;
    locations.m_type = GdbMi::List;
    locations.m_name = "locations";
    int subId = 0;
    for (const ResolvedFunction &function : resolved) {
        const QString subResponseId = QString::number(id.toInt() + ++subId);
        m_parentForSubBreakpointId.insert(subResponseId, id);
        runCommand({breakpointInsertCommand(params, subResponseId, sourcePathMap(),
                                            hexAddress(function.address)), BuiltinCommand});
        if (!enabled)
            runCommand({"bd" + subResponseId, BuiltinCommand});
        GdbMi location;
        location.m_type = GdbMi::Tuple;
        location.addConst("number", subResponseId);
        location.addConst("func", function.name);
        location.addConst("addr", hexAddress(function.address));
        location.addConst("enabled", "y");
        location.addConst("file", function.file);
        location.addConst("line", QString::number(function.line));
        locations.addChild(location);
    }
    const ResolvedFunction &first = resolved.constFirst();
    reportBreakpointInserted(requestId, id, enabled, first.file, first.line,
                             params.functionName, locations, report);
}

// The function "ln" names the nearest symbol at or before an address with, as in
// "(00007ff7`be868130)   inferior!bump+0xee   |  (00007ff7`be868230)   inferior!next".
static QString functionFromNearSymbols(const QString &reply)
{
    for (const QString &line : reply.split('\n')) {
        if (!line.startsWith('('))
            continue;
        const int addressEnd = line.indexOf(')');
        if (addressEnd == -1)
            continue;
        QString symbol = line.mid(addressEnd + 1).trimmed();
        symbol.truncate(symbol.indexOf(' ') == -1 ? symbol.size() : symbol.indexOf(' '));
        const int offset = symbol.lastIndexOf("+0x");
        if (offset > 0)
            symbol.truncate(offset);
        return symbol.mid(symbol.indexOf('!') + 1);
    }
    return {};
}

void CdbImpl::reportBreakpointInserted(quint64 requestId, const QString &id, bool enabled,
                                       const QString &file, int line, const QString &function,
                                       const GdbMi &locations, bool report)
{
    if (!report)
        return;
    const auto emitInserted = [this, requestId, id, enabled, file, line, function,
                               locations](const GdbMi &resolved, const QString &resolvedFunction) {
        GdbMi bkpt;
        bkpt.m_type = GdbMi::Tuple;
        bkpt.addConst("number", id);
        bkpt.addConst("enabled", QLatin1String(enabled ? "y" : "n"));
        // Left out, the client takes them for unset.
        if (const QString cond = m_conditionForBreakpointId.value(id); !cond.isEmpty())
            bkpt.addConst("cond", cond);
        if (m_insertedBreakpoints.value(id).oneShot)
            bkpt.addConst("disp", "del");
        if (!file.isEmpty()) {
            bkpt.addConst("file", file);
            bkpt.addConst("line", QString::number(line));
        }
        const QString func = function.isEmpty() ? resolvedFunction : function;
        if (!func.isEmpty())
            bkpt.addConst("func", func);
        // cdb has no catchpoint of its own; it stands in for one with a breakpoint on
        // the function behind the event, so the view is told what it really catches.
        if (m_insertedBreakpoints.value(id).type == BreakpointAtExec)
            bkpt.addConst("catch-type", "exec");
        // cdb does not echo the thread a breakpoint is restricted to; the one the
        // insert was asked for stands in for it, so a thread specific breakpoint is
        // reported the same way gdb reports one.
        if (const int threadSpec = m_insertedBreakpoints.value(id).threadSpec; threadSpec >= 0)
            bkpt.addConst("thread", QString::number(threadSpec));
        if (resolved["addr"].isValid())
            bkpt.addChild(resolved["addr"]);
        if (resolved["module"].isValid())
            bkpt.addChild(resolved["module"]);
        if (locations.childCount() > 0)
            bkpt.addChild(locations);
        GdbMi list;
        list.m_type = GdbMi::List;
        list.addChild(bkpt);
        reportBreakpointEvent(requestId, BreakpointOp::Insert, true, list);
    };
    if (locations.childCount() > 0 || (file.isEmpty() && function.isEmpty())) {
        emitInserted({}, {});
        return;
    }
    // Where cdb put the breakpoint is not part of what it answers an insert with, and
    // for one in a module that is not loaded yet there is nothing to answer at all.
    // Ask for it now, and again at the next stop until it has an address.
    m_unresolvedBreakpointIds.insert(id);
    DebuggerCommand cmd("breakpoints", ExtensionCommand);
    cmd.args = "-v";
    cmd.callback = [this, id, emitInserted](const DebuggerResponse &response) {
        GdbMi resolved;
        if (response.resultClass == ResultDone) {
            const GdbMi list = resolvedBreakpointUpdates(response.data,
                                                         &m_unresolvedBreakpointIds,
                                                         sourcePathMap(),
                                                         m_conditionForBreakpointId);
            for (const GdbMi &one : list) {
                if (one["number"].data() == id)
                    resolved = one;
            }
            // Others that resolved on the way are due an update of their own.
            GdbMi others;
            others.m_type = GdbMi::List;
            for (const GdbMi &one : list) {
                if (one["number"].data() != id)
                    others.addChild(one);
            }
            if (others.childCount() > 0)
                emit breakpointModified(others);
        }
        const QString address = resolved["addr"].data();
        if (address.isEmpty()) {
            emitInserted(resolved, {});
            return;
        }
        runCommand({"ln " + address, BuiltinCommand,
                   [emitInserted, resolved](const DebuggerResponse &nearSymbols) {
            emitInserted(resolved, functionFromNearSymbols(nearSymbols.data.data()));
        }});
    };
    runCommand(cmd);
}

// Turns what "breakpoints -v" answers into the update the breakpoint view takes,
// for those of the wanted ids cdb has a location for by now. Their ids are taken
// off the wanted list, a still deferred one stays on it.
GdbMi resolvedBreakpointUpdates(const GdbMi &reported, QSet<QString> *wanted,
                                const QList<QPair<QString, QString>> &sourcePathMap,
                                const QHash<QString, QString> &conditions)
{
    GdbMi list;
    list.m_type = GdbMi::List;
    for (const GdbMi &one : reported) {
        const QString id = one["id"].data();
        if (!wanted->contains(id))
            continue;
        // Only a breakpoint that is no longer deferred is reported with a location.
        const QString address = one["address"].data();
        if (address.isEmpty())
            continue;
        wanted->remove(id);
        GdbMi bkpt;
        bkpt.m_type = GdbMi::Tuple;
        bkpt.addConst("number", id);
        bkpt.addConst("enabled", QLatin1String(one["enabled"].data() == "true" ? "y" : "n"));
        bkpt.addConst("addr", address);
        const QString module = one["module"].data();
        if (!module.isEmpty())
            bkpt.addConst("module", module);
        const QString file = one["srcfile"].data();
        if (!file.isEmpty()) {
            bkpt.addConst("file", mappedFromDebugger(file, sourcePathMap));
            bkpt.addConst("line", one["srcline"].data());
        }
        // An update stands for the whole state of the breakpoint, so a condition
        // left out of it counts as none rather than as unchanged.
        const QString condition = conditions.value(id);
        if (!condition.isEmpty())
            bkpt.addConst("cond", condition);
        list.addChild(bkpt);
    }
    return list;
}

// Completes the breakpoints whose location cdb only knows once the module holding
// them is loaded. A deferred one shows in the view without address or module until
// then, and a breakpoint by file and line never learns its address otherwise.
void CdbImpl::listBreakpoints()
{
    if (m_unresolvedBreakpointIds.isEmpty())
        return;
    DebuggerCommand cmd("breakpoints", ExtensionCommand);
    cmd.args = "-v";
    cmd.callback = [this](const DebuggerResponse &response) {
        if (response.resultClass != ResultDone)
            return;
        const GdbMi list = resolvedBreakpointUpdates(response.data, &m_unresolvedBreakpointIds,
                                                     sourcePathMap(), m_conditionForBreakpointId);
        if (list.childCount() > 0)
            emit breakpointModified(list);
    };
    runCommand(cmd);
}

QString CdbImpl::nextBreakpointId()
{
    return QString::number(cdbBreakPointStartId
                           + (m_nextBreakpointId++) * cdbBreakPointIdMinorPart);
}

static bool isSameLocation(const BreakpointParameters &one, const BreakpointParameters &other)
{
    return one.type == other.type && one.fileName == other.fileName
        && one.textPosition.line == other.textPosition.line
        && one.functionName == other.functionName && one.address == other.address;
}

// Several breakpoints can share one location, and cdb reports the hit only once.
// So what the user gets to see is the messages of all of them, and the session
// resumes unless one of them is a real breakpoint rather than a tracepoint.
BreakpointStopMessages breakpointStopMessages(
    const QHash<QString, BreakpointParameters> &inserted, const QString &stoppedId)
{
    BreakpointStopMessages result;
    const BreakpointParameters stopped = inserted.value(stoppedId);
    for (const BreakpointParameters &params : inserted) {
        if (!isSameLocation(params, stopped))
            continue;
        if (params.tracepoint)
            result.tracepointMessages.append(params.message);
        else
            result.stopAfterwards = true;
    }
    if (result.tracepointMessages.isEmpty())
        result.plainMessage = stopped.message;
    return result;
}

void CdbImpl::reportTracepoint(const QStringList &tracepointMessages, const GdbMi &stopData,
                               bool stopAfterwards)
{
    const auto finish = [this, stopData, stopAfterwards] {
        if (stopAfterwards) {
            reportStop(stopData);
            return;
        }
        m_expectSpontaneousStop = true;
        m_inferiorRunning = true;
        runCommand({"g", NoFlags});
    };
    static const QRegularExpression captureExpression(R"(\{([^{}]+)\})");
    QStringList captures;
    for (const QString &tracepointMessage : tracepointMessages) {
        QRegularExpressionMatchIterator it = captureExpression.globalMatch(tracepointMessage);
        while (it.hasNext()) {
            const QString capture = it.next().captured(1);
            if (!captures.contains(capture))
                captures.append(capture);
        }
    }
    if (captures.isEmpty()) {
        for (const QString &tracepointMessage : tracepointMessages) {
            if (tracepointMessage.isEmpty())
                continue;
            emit message(tracepointMessage, AppOutput);
            emit message(tracepointMessage, LogMisc);
        }
        finish();
        return;
    }

    QString args = "-v -D -W";
    for (int i = 0; i < captures.size(); ++i)
        args += QString(" -w watch.%1 \"%2\"").arg(i).arg(captures.at(i));
    args += " 0";
    DebuggerCommand cmd("locals", ExtensionCommand);
    cmd.args = args;
    m_expandingTracepoint = true;
    cmd.callback = [this, tracepointMessages, captures, finish](const DebuggerResponse &response) {
        m_expandingTracepoint = false;
        for (const QString &tracepointMessage : tracepointMessages) {
            QString expanded = tracepointMessage;
            for (int i = 0; i < captures.size(); ++i) {
                QString value;
                for (const GdbMi &item : response.data) {
                    if (item["iname"].data() != QString("watch.%1").arg(i))
                        continue;
                    value = decodeData(item["value"].data(), item["valueencoded"].data());
                    break;
                }
                if (!value.isEmpty())
                    expanded.replace('{' + captures.at(i) + '}', value);
            }
            emit message(expanded, AppOutput);
            emit message(expanded, LogMisc);
        }
        finish();
    };
    runCommand(cmd);
}

// A QML breakpoint lives in the NativeQmlDebugger service, so changing one is a
// service round trip and not a cdb 'bc'/'bd'. The service only takes back the
// number it handed out, and it has no update of its own, so an update is a
// remove followed by a fresh insert. The number is tracked per model id: one
// that was inserted while the service was not up yet is reported as pending
// and only gets its number when the connector hook resolves it.
void CdbImpl::changeInterpreterBreakpoint(const BreakpointChangeRequest &request)
{
    const quint64 requestId = request.requestId;
    const BreakpointOp op = request.op;
    const int modelId = request.modelId;
    const BreakpointParameters params = request.params;
    const int number = m_interpreterBreakpointNumbers.value(modelId,
                                                            request.responseId.toInt());
    DebuggerCommand cmd("theDumper.removeInterpreterBreakpoint", ScriptCommand);
    // The other backends hand the number over the way they got it, as a string.
    cmd.arg("id", QString::number(number));
    cmd.callback = [this, requestId, op, modelId, params](const DebuggerResponse &response) {
        const bool removed = response.resultClass == ResultDone;
        m_interpreterBreakpointNumbers.remove(modelId);
        if (op == BreakpointOp::Remove || !removed) {
            reportBreakpointEvent(requestId, op, removed, {});
            return;
        }
        insertInterpreterBreakpoint(0, modelId, params, false);
        reportBreakpointEvent(requestId, op, true, {});
    };
    runServiceCommand(cmd);
}

void CdbImpl::insertInterpreterBreakpoint(quint64 requestId, int modelId,
                                          const BreakpointParameters &params, bool report)
{
    DebuggerCommand cmd("theDumper.insertInterpreterBreakpoint", ScriptCommand);
    cmd.arg("modelid", modelId);
    cmd.arg("file", params.fileName.path());
    cmd.arg("line", params.textPosition.line);
    cmd.arg("enabled", params.enabled);
    cmd.arg("condition", toHex(params.condition));
    cmd.arg("ignorecount", params.ignoreCount);
    const InterpreterBreakpoint pending{modelId, params};
    cmd.callback = [this, requestId, modelId, report, pending]
                   (const DebuggerResponse &response) {
        if (response.resultClass != ResultDone) {
            if (report)
                reportBreakpointEvent(requestId, BreakpointOp::Insert, false, {});
            return;
        }
        GdbMi result;
        for (const GdbMi &line : response.data["msg"]) {
            const QString text = line.data();
            if (!text.startsWith("interpreterresult="))
                continue;
            QStringDecoder decoder(QStringEncoder::Utf8);
            result.fromString(text.mid(int(strlen("interpreterresult="))), decoder);
            break;
        }
        const int number = result["number"].data().toInt();
        if (number > 0)
            m_interpreterBreakpointNumbers.insert(modelId, number);
        if (!report)
            return;
        GdbMi list;
        list.m_type = GdbMi::List;
        if (result.isValid()) {
            GdbMi bkpt = result;
            bkpt.m_name = "bkpt";
            list.addChild(bkpt);
        }
        if (result["pending"].data() == "1")
            m_pendingInterpreterBreakpoints.append(pending);
        reportBreakpointEvent(requestId, BreakpointOp::Insert, true, list);
    };
    runServiceCommand(cmd);
}

// An inferior call into the QML debug service needs the thread that owns the QML
// engine stopped in code of its own. An interrupt gives neither: cdb makes the
// injected break-in thread current, and the service faults when it runs there,
// while a call on the interrupted QML thread hangs, as that thread sits in a
// kernel wait and never comes back to user code to take it. So a service command
// that arrives while the program runs, or at a stop an interrupt produced, waits
// for the program to reach Qt's event delivery, which is such a place.
void CdbImpl::runServiceCommand(const DebuggerCommand &cmd)
{
    if (!m_inferiorRunning && !m_atInterruptStop) {
        runCommand(cmd);
        return;
    }
    m_serviceCommands.append(cmd);
    armServiceSafePoint();
}

void CdbImpl::armServiceSafePoint()
{
    if (!m_serviceSafePointId.isEmpty())
        return;
    if (m_qtCoreModule.isEmpty()) {
        emit message("CdbImpl: no Qt core module, so a QML breakpoint cannot be "
                     "changed while the program runs.", LogWarning);
        return;
    }
    m_serviceSafePointId = nextBreakpointId();
    m_internalBreakpointIds.insert(m_serviceSafePointId);
    const DebuggerCommand arm{QString("bu%1 %2!QCoreApplication::notifyInternal2")
                                  .arg(m_serviceSafePointId, m_qtCoreModule), NoFlags};
    if (!m_inferiorRunning) {
        runCommand(arm);
        return;
    }
    // cdb takes what is written into a running session only at the next stop, so
    // the breakpoint has to be set at a stop of the engine's own.
    m_deferredCommands.append(arm);
    if (!m_callbackStop) {
        m_callbackStop = true;
        interruptInferior();
    }
}

// Every thread running an event loop delivers events, so the ones that do not
// own the QML engine are passed over.
void CdbImpl::handleServiceSafePoint(const GdbMi &stopData)
{
    if (!m_qmlThreadId.isEmpty() && stopData["threadId"].data() != m_qmlThreadId) {
        resumeFromInternalStop();
        return;
    }
    m_inInternalStop = true;
    const QList<DebuggerCommand> commands = m_serviceCommands;
    m_serviceCommands.clear();
    for (const DebuggerCommand &command : commands)
        runCommand(command);
    m_resumeWhenServiceRepliesDrain = true;
    finishServiceSafePoint();
}

// A round trip disables the message watch for its duration and enables it again
// from its reply, so the resume has to wait for the last reply to have arrived.
// Written before it, the resume runs first and leaves the watch disabled for the
// whole run, and the breakpoint just inserted is then never announced.
void CdbImpl::finishServiceSafePoint()
{
    if (!m_commandForToken.isEmpty())
        return;
    m_resumeWhenServiceRepliesDrain = false;
    runCommand({"bc" + m_serviceSafePointId, NoFlags});
    m_internalBreakpointIds.remove(m_serviceSafePointId);
    m_serviceSafePointId.clear();
    resumeFromInternalStop();
}

// The frame the current thread stopped in, however the extension reported it.
static QString stoppedFunction(const GdbMi &stopData)
{
    const GdbMi stack = stopData["stack"];
    if (stack.childCount() > 0)
        return stack.childAt(0)["function"].data();
    const QString threadId = stopData["threadId"].data();
    for (const GdbMi &thread : stopData["threads"]["threads"]) {
        if (thread["id"].data() == threadId)
            return thread["frame"]["function"].data();
    }
    return {};
}

// The bridge decodes the pending QML debug event and says whether it is a real
// stop. Anything else is machinery to continue past.
void CdbImpl::handleInterpreterMessage(const GdbMi &stopData)
{
    runCommand({"theDumper.reportInterpreterMessage()", ScriptCommand,
               [this, stopData](const DebuggerResponse &response) {
        static const QLatin1String prefix("interpretermessage=");
        bool isBreak = false;
        for (const GdbMi &line : response.data["msg"]) {
            const QString text = line.data();
            if (!text.startsWith(prefix))
                continue;
            GdbMi decoded;
            QStringDecoder decoder(QStringEncoder::Utf8);
            decoded.fromString(text.mid(prefix.size()), decoder);
            isBreak = decoded["event"].data() == "break";
            break;
        }
        if (isBreak) {
            if (m_interpreterStepArmed) {
                // The step this message answers is spent, and so is the native call
                // hook that was armed along with it.
                m_interpreterStepArmed = false;
                runCommand({"theDumper.disarmInterpreterStep()", ScriptCommand,
                           [this, stopData](const DebuggerResponse &) {
                    reportStop(stopData);
                }});
                return;
            }
            reportStop(stopData);
            return;
        }
        resumeFromInternalStop();
    }});
}

// Hands the inferior back after the engine drove it through a stop of its own.
// m_inInternalStop stays set: dbgeng re-announces the stop the calls were made
// from after this resume, and that notification must not reach the client.
void CdbImpl::resumeFromInternalStop()
{
    m_stopReported = false;
    m_expectSpontaneousStop = true;
    m_inferiorRunning = true;
    m_expectStaleStop = true;
    runCommand({"g", NoFlags});
}

// A function breakpoint of cdb's sits on the entry instruction, i.e. ahead of the
// prologue that establishes the frame the hook's argument is addressed against.
// Reading it there gives whatever the stack slot held before. Run to the first
// line of the body, where the frame is what the debug info describes.
void CdbImpl::stepIntoNativeCallHookBody(const GdbMi &stopData)
{
    m_inInternalStop = true;
    runCommand({"uf @$ip", BuiltinCommand,
               [this, stopData](const DebuggerResponse &response) {
        ResolvedFunction function;
        parseFunctionDisassembly(response.data.data(), &function);
        if (function.address == 0) {
            descendIntoNativeMethod(stopData);
            return;
        }
        m_nativeCallDescent = NativeCallDescent::ToHookBody;
        m_inferiorRunning = true;
        runCommand({"pa " + hexAddress(function.address), NoFlags});
    }});
}

// Stopped in the hook the interpreter calls right before it dispatches a C++ method
// called from QML. That dispatch goes through the generic metacall, which no single
// step gets into, so break at the receiver's generated dispatch function instead.
void CdbImpl::descendIntoNativeMethod(const GdbMi &stopData)
{
    m_inInternalStop = true;
    m_interpreterStepArmed = false;
    // Leaving QML for C++, so the interpreter step that raced this hook is spent,
    // and so is the hook itself.
    runCommand({"theDumper.disarmInterpreterStep()", ScriptCommand,
               [this, stopData](const DebuggerResponse &) {
        runCommand({"print('nativecalltarget=%d' % theDumper.nativeCallTargetAddress())",
                    ScriptCommand, [this, stopData](const DebuggerResponse &response) {
            static const QLatin1String prefix("nativecalltarget=");
            quint64 address = 0;
            for (const GdbMi &line : response.data["msg"]) {
                const QString text = line.data();
                if (text.startsWith(prefix))
                    address = text.mid(prefix.size()).trimmed().toULongLong();
            }
            m_inInternalStop = false;
            if (address == 0) {
                // No debug info for the hook's argument, so where the call goes is
                // anyone's guess. Report the hook itself rather than run on blindly.
                reportStop(stopData);
                return;
            }
            m_metacallBreakpointId = nextBreakpointId();
            m_internalBreakpointIds.insert(m_metacallBreakpointId);
            runCommand({QString("bu%1 /1 0x%2").arg(m_metacallBreakpointId,
                                                    QString::number(address, 16)), NoFlags});
            m_nativeCallDescent = NativeCallDescent::ToMetacall;
            m_expectSpontaneousStop = true;
            m_inferiorRunning = true;
            runCommand({"g", NoFlags});
        }});
    }});
}

// Walk out of the generated qt_static_metacall trampoline into the method it
// dispatches to, bounded in case the walk goes astray.
void CdbImpl::stepOutOfMetacallTrampoline(const GdbMi &stopData)
{
    if (!stoppedFunction(stopData).contains("qt_static_metacall")
            || m_nativeCallStepsTaken >= 32) {
        m_nativeCallDescent = NativeCallDescent::None;
        // An incremental link dispatches the call through a thunk, and the method
        // itself is one step further on. Let the stop report walk that.
        m_sourceStepInto = true;
        m_thunkStepsTaken = 0;
        m_nativeMethodBodyHopPending = true;
        reportStop(stopData);
        return;
    }
    ++m_nativeCallStepsTaken;
    m_nativeCallDescent = NativeCallDescent::SteppingOut;
    m_inferiorRunning = true;
    runCommand({"t", NoFlags});
}

// The step that ends the descent lands on the method's entry instruction, i.e. on
// its opening brace and ahead of the prologue, where the arguments and "this" still
// read as whatever the stack held before. Step to the first line of the body, where
// the frame is what the debug information describes.
void CdbImpl::stepIntoNativeMethodBody(const GdbMi &stopData)
{
    const GdbMi stack = stopData["stack"];
    bool ok = false;
    const quint64 ip = stack.childCount() == 0
            ? 0 : stack.childAt(0)["address"].data().toULongLong(&ok, 0);
    if (!ok) {
        reportStop(stopData);
        return;
    }
    m_inInternalStop = true;
    runCommand({"uf @$ip", BuiltinCommand,
               [this, stopData, ip](const DebuggerResponse &response) {
        ResolvedFunction function;
        parseFunctionDisassembly(response.data.data(), &function);
        // Not on the entry after all, so the frame is already established. Running
        // to an address behind the current one would take the inferior anywhere.
        if (function.entryAddress != ip || function.address <= ip) {
            reportStop(stopData);
            return;
        }
        m_nativeCallDescent = NativeCallDescent::ToMethodBody;
        m_inferiorRunning = true;
        runCommand({"l+t", NoFlags});
        runCommand({"p", NoFlags});
    }});
}

// The stops the descent needs are the engine's own. The client only gets to see
// where it ends, in the C++ method the interpreter was about to call.
bool CdbImpl::handleNativeCallStop(const GdbMi &stopData, const QString &stopFunction)
{
    if (m_interruptRequested) {
        // The user wants the inferior where it is, not where the descent was headed.
        m_nativeCallDescent = NativeCallDescent::None;
        return false;
    }
    const QString breakpointId = stopData["breakpointId"].data();
    if (m_nativeCallDescent == NativeCallDescent::ToMethodBody) {
        m_nativeCallDescent = NativeCallDescent::None;
        reportStop(stopData);
        return true;
    }
    if (m_nativeCallDescent == NativeCallDescent::ToHookBody) {
        m_nativeCallDescent = NativeCallDescent::None;
        descendIntoNativeMethod(stopData);
        return true;
    }
    if (stopFunction.endsWith("qt_v4AboutToCallNativeMethodHook")
            || m_nativeCallHookIds.contains(breakpointId)) {
        setNativeCallHookArmed(false);
        m_nativeCallStepsTaken = 0;
        stepIntoNativeCallHookBody(stopData);
        return true;
    }
    if (m_nativeCallDescent == NativeCallDescent::ToMetacall
            && breakpointId != m_metacallBreakpointId) {
        // Something else got there first, so the method is never reached this way.
        m_nativeCallDescent = NativeCallDescent::None;
        runCommand({"bc" + m_metacallBreakpointId, NoFlags});
        return false;
    }
    if (m_nativeCallDescent == NativeCallDescent::None)
        return false;
    stepOutOfMetacallTrampoline(stopData);
    return true;
}

// qt_qmlDebugMessageAvailable() has an empty body, so a release Qt inlines it away
// just like the connector hook. Watch the service's own message length instead; the
// plugin is loaded by the time the connector reports itself open.
void CdbImpl::armInterpreterMessageWatch()
{
    if (m_interpreterMessageWatchArmed)
        return;
    m_interpreterMessageWatchArmed = true;
    runCommand({"lm1m m qmldbg_native*", BuiltinCommand,
               [this](const DebuggerResponse &response) {
        QString service;
        for (const QString &line : response.data.data().split(QChar::LineFeed)) {
            const QString name = line.trimmed();
            if (name == "qmldbg_native" || name == "qmldbg_natived") {
                service = name;
                break;
            }
        }
        // Only a release build inlines the hook away; a debug one calls it, and the
        // breakpoint there is exact where this watch would also catch our own traffic.
        if (service != "qmldbg_native")
            return;
        const QString watchId = nextBreakpointId();
        m_internalBreakpointIds.insert(watchId);
        m_interpreterMessageIds.insert(watchId);
        runCommand({QString("ba%1 w4 %2!qt_qmlDebugMessageLength").arg(watchId, service),
                    NoFlags});
    }});
}

void CdbImpl::resolvePendingInterpreterBreakpoints()
{
    armInterpreterMessageWatch();
    const QList<InterpreterBreakpoint> pending = m_pendingInterpreterBreakpoints;
    m_pendingInterpreterBreakpoints.clear();
    if (pending.isEmpty()) {
        resumeFromInternalStop();
        return;
    }
    const auto outstanding = std::make_shared<int>(pending.size());
    for (const InterpreterBreakpoint &breakpoint : pending) {
        DebuggerCommand cmd("theDumper.resolvePendingInterpreterBreakpoint", ScriptCommand);
        cmd.arg("modelid", breakpoint.modelId);
        cmd.arg("file", breakpoint.params.fileName.path());
        cmd.arg("line", breakpoint.params.textPosition.line);
        cmd.arg("enabled", breakpoint.params.enabled);
        cmd.arg("condition", toHex(breakpoint.params.condition));
        cmd.arg("ignorecount", breakpoint.params.ignoreCount);
        const int modelId = breakpoint.modelId;
        cmd.callback = [this, outstanding, modelId](const DebuggerResponse &response) {
            if (response.resultClass != ResultDone) {
                emit message(QString("CdbImpl: could not resolve a pending QML "
                                     "breakpoint: %1").arg(response.data["msg"].data()),
                             LogWarning);
            } else {
                for (const GdbMi &line : response.data["msg"]) {
                    const QString text = line.data();
                    if (!text.startsWith("interpreterasync="))
                        continue;
                    GdbMi all;
                    QStringDecoder decoder(QStringEncoder::Utf8);
                    all.fromStringMultiple(text, decoder);
                    if (all["asyncclass"].data() != "breakpointmodified")
                        continue;
                    const int number = all["interpreterasync"]["number"].data().toInt();
                    if (number > 0)
                        m_interpreterBreakpointNumbers.insert(modelId, number);
                    GdbMi list;
                    list.m_type = GdbMi::List;
                    list.addChild(all["interpreterasync"]);
                    emit breakpointModified(list);
                }
            }
            if (--*outstanding > 0)
                return;
            resumeFromInternalStop();
        };
        runCommand(cmd);
    }
}

static QString moduleName(const QString &reply)
{
    const QStringList lines = reply.split(QChar::LineFeed);
    for (const QString &line : lines) {
        const QString name = line.trimmed();
        if (!name.isEmpty() && !name.contains(' '))
            return name;
    }
    return {};
}

void CdbImpl::armInterpreterHooks()
{
    if (!m_interpreterResolverIds.isEmpty())
        return;
    for (const QString &module : {QString("qmldbg_natived"), QString("qmldbg_native")}) {
        const QString resolverId = nextBreakpointId();
        m_internalBreakpointIds.insert(resolverId);
        m_interpreterResolverIds.insert(resolverId);
        runCommand({"bu" + resolverId + ' ' + module + "!qt_qmlDebugConnectorOpen", NoFlags});

        const QString messageId = nextBreakpointId();
        m_internalBreakpointIds.insert(messageId);
        m_interpreterMessageIds.insert(messageId);
        runCommand({"bu" + messageId + ' ' + module + "!qt_qmlDebugMessageAvailable", NoFlags});
    }
    // Where the interpreter is about to dispatch a C++ method called from QML.
    // The breakpoint only fires while the bridge has the hook flag set, which it
    // does for the duration of a step from a QML frame. A Qt without the hook
    // leaves it deferred, and the step stays a step over the call.
    for (const QString &module : {QString("Qt6Qmld"), QString("Qt6Qml"),
                                  QString("Qt5Qmld"), QString("Qt5Qml")}) {
        const QString hookId = nextBreakpointId();
        m_internalBreakpointIds.insert(hookId);
        m_nativeCallHookIds.insert(hookId);
        runCommand({"bu" + hookId + ' ' + module + "!qt_v4AboutToCallNativeMethodHook",
                    NoFlags});
        if (!m_nativeCallHookArmed)
            runCommand({"bd" + hookId, NoFlags});
    }
    // A release Qt inlines qt_qmlDebugConnectorOpen() into its only caller,
    // QQmlNativeDebugConnector::open(), which leaves the exported symbol the
    // breakpoints above name orphaned. Watch the store that function makes to
    // qtHookData[QHooks::Startup] instead: that happens wherever the compiler
    // put the code. Qt linked into the executable is not covered.
    runCommand({"lm1m m Qt?Core*", BuiltinCommand, [this](const DebuggerResponse &response) {
        const QString qtCore = moduleName(response.data.data());
        m_qtCoreModule = qtCore;
        if (qtCore.isEmpty()) {
            emit message("CdbImpl: no Qt core module, so no QML breakpoint resolver hook.",
                         LogWarning);
            return;
        }
        const QString hookId = nextBreakpointId();
        m_internalBreakpointIds.insert(hookId);
        m_interpreterResolverIds.insert(hookId);
        m_hookDataWatch = QString("ba%1 w1 %2!qtHookData+@$ptrsize*5").arg(hookId, qtCore);
        runCommand({m_hookDataWatch, NoFlags});
        if (isAttach())
            return;
        // A data watch set at the initial break does not fire on its own. Set
        // again once the program runs code of its own, it does.
        m_hookDataRearmId = nextBreakpointId();
        m_internalBreakpointIds.insert(m_hookDataRearmId);
        runCommand({"bp" + m_hookDataRearmId + " /1 $exentry", NoFlags});
    }});
}

void CdbImpl::flushPendingBridgeWork()
{
    m_bridgeProbeDone = true;
    const QList<std::function<void()>> pending = m_pendingBridgeWork;
    m_pendingBridgeWork.clear();
    for (const std::function<void()> &work : pending)
        work();
}

// addDumperModule() only takes the name down; loadDumpers() is what imports it.
void CdbImpl::loadConfiguredDumpers()
{
    if (cdbReadsHostFiles() && m_startData.extraDumperFile.isReadableFile()) {
        DebuggerCommand cmd("theDumper.addDumperModule", ScriptCommand);
        cmd.arg("path", m_startData.extraDumperFile.path());
        runCommand(cmd);
    }
    const QStringList commands
        = m_startData.extraDumperCommands.split('\n', Qt::SkipEmptyParts);
    // What a configured command printed reaches the log the way any other
    // script output does, so these need no callback of their own.
    for (const QString &command : commands)
        runCommand({command, ScriptCommand});
    runCommand({"theDumper.loadDumpers(None)", ScriptCommand,
               [this](const DebuggerResponse &response) {
        emit refreshDataReceived(0, RefreshKind::DebuggingHelpers, response.data["result"]);
    }});
}

// A cdb on another machine cannot read the dumper scripts here, so they
// travel as source. A reload runs the dumper modules again into the module
// objects the bridge already holds, as importlib finds no files for them there.
// Returns the dumper modules, quoted for a Python list.
Result<QStringList> CdbImpl::pipeDumperModules(DumperPipe mode)
{
    const bool reload = mode == DumperPipe::Reload;
    const Result<PipedDumperScripts> scripts = pipedDumperScripts(
        m_startData.dumperScriptsDir, "cdbbridge", m_startData.extraDumperFile, mode);
    if (!scripts)
        return ResultError(scripts.error());
    if (!scripts->extraDumperFileError.isEmpty())
        emit message("CdbImpl: " + scripts->extraDumperFileError, LogWarning);
    runCommand({"import sys, types", ScriptCommand});
    QStringList typeModules;
    for (const PipedDumperModule &module : scripts->modules) {
        emit message("CdbImpl: sending " + module.name + " to the cdb server", LogMisc);
        const QString pyName = cdbPythonString(module.name);
        runCommand({QLatin1String(reload
                                      ? "module = sys.modules.get(%1) or types.ModuleType(%1)"
                                      : "module = types.ModuleType(%1)").arg(pyName),
                    ScriptCommand});
        // Every piece of a long command is a round trip to the server. qCompress()
        // puts a 4-byte length in front of the zlib stream.
        const QByteArray packed = qCompress(module.source, 9).toBase64();
        DebuggerCommand exec(QString("exec(__import__('zlib').decompress("
                                     "__import__('binascii').a2b_base64('%1')[4:])"
                                     ".decode('utf-8'), module.__dict__)")
                                 .arg(QString::fromLatin1(packed)),
                             int(ScriptCommand) | DebuggerCommand::Silent);
        exec.callback = [this, name = module.name](const DebuggerResponse &response) {
            if (response.resultClass != ResultDone) {
                emit message("CdbImpl: the cdb server could not load " + name + ": "
                                 + response.data["msg"].data(), LogWarning);
            }
        };
        runCommand(exec);
        runCommand({"sys.modules[" + pyName + "] = module", ScriptCommand});
        if (module.isTypes)
            typeModules.append(pyName);
    }
    return typeModules;
}

void CdbImpl::setupScripting()
{
    if (!m_startData.usePythonDumper) {
        emit message("CdbImpl: the Python dumper is turned off, so no dumper bridge.", LogMisc);
        flushPendingBridgeWork();
        return;
    }
    runCommand({"print(sys.version)", ScriptCommand, [this](const DebuggerResponse &response) {
        const GdbMi data = response.data["msg"];
        if (response.resultClass != ResultDone || data.childCount() == 0) {
            emit message(QString("CdbImpl: no Python in the cdb extension, so no dumper "
                                 "bridge: %1").arg(response.data["msg"].data()), LogWarning);
            flushPendingBridgeWork();
            return;
        }
        const QString reportedVersion = data.childAt(0).data();
        const QStringList version = reportedVersion.split(' ').constFirst().split('.');
        bool ok = version.size() == 3;
        unsigned packed = ok ? version.at(0).toUInt(&ok) : 0;
        for (int i = 1; ok && i < 3; ++i)
            packed = (packed << 8) | version.at(i).toUInt(&ok);
        if (!ok) {
            emit message(QString("CdbImpl: cannot parse sys.version: %1").arg(reportedVersion),
                         LogWarning);
            flushPendingBridgeWork();
            return;
        }
        if (packed <= 0x030000) {
            emit message(QString("CdbImpl: the dumpers need Python 3, the cdb extension "
                                 "runs %1").arg(reportedVersion.trimmed()), LogWarning);
            flushPendingBridgeWork();
            return;
        }
        m_pythonVersion = packed;
        emit message(QString("CdbImpl: Python %1 in the cdb extension")
                         .arg(reportedVersion.trimmed()), LogMisc);

        QStringList typeModules;
        if (!cdbReadsHostFiles()) {
            const Result<QStringList> piped = pipeDumperModules(DumperPipe::Initial);
            if (!piped) {
                emit message(QString("CdbImpl: cannot send the dumpers to the cdb server: %1")
                                 .arg(piped.error()), LogError);
                m_pythonVersion = 0;
                flushPendingBridgeWork();
                return;
            }
            typeModules = *piped;
        } else {
            const QString dumperPath = m_startData.dumperScriptsDir.nativePath();
            runCommand({"sys.path.insert(1, " + cdbPythonString(dumperPath) + ')',
                        ScriptCommand});
        }
        runCommand({"from cdbbridge import Dumper", ScriptCommand});
        runCommand({"theDumper = Dumper()", ScriptCommand,
                   [this, typeModules](const DebuggerResponse &response) {
            if (response.resultClass != ResultDone) {
                emit message(QString("CdbImpl: could not construct the dumper bridge: %1")
                                 .arg(response.data["msg"].data()), LogError);
                m_pythonVersion = 0;
                flushPendingBridgeWork();
                return;
            }
            // Without a file to look next to, the bridge finds no dumper modules
            // of its own.
            if (!typeModules.isEmpty()) {
                runCommand({"theDumper.dumpermodules = [" + typeModules.join(',') + ']',
                            ScriptCommand});
            }
            // The bridge picks the session mode up from a locals fetch, which a
            // QML frame answers from the interpreter before it reads the options.
            // The interpreter steps go by that flag, so set it here for good.
            if (m_startData.nativeMixed)
                runCommand({"theDumper.nativeMixed = 1", ScriptCommand});
            loadConfiguredDumpers();
            flushPendingBridgeWork();
        }});
    }});
}

// Continues ExecutionCommand::ResetInferior once the killed session is gone.
// m_isResetRestart stays set until the fresh session is idle, which is what tells
// the session_idle handler to re-insert the breakpoints instead of reporting a setup.
void CdbImpl::restartSession()
{
    m_shuttingDown = false;
    m_accessible = false;
    m_initialSessionIdleHandled = false;
    m_inferiorExited = false;
    m_inferiorRunning = false;
    m_expectSpontaneousStop = false;
    m_interruptRequested = false;
    m_inInternalStop = false;
    m_stopReported = false;
    m_expectStaleStop = false;
    m_callbackStop = false;
    m_deferredCommands.clear();
    m_throwBreakpoints.clear();
    m_wow64State = Wow64State::Unknown;
    m_pendingStackBitness.clear();
    m_evaluatingCondition = false;
    m_expandingTracepoint = false;
    m_lastOperateByInstruction.reset();
    m_parentForSubBreakpointId.clear();
    m_subBreakpointEnabled.clear();
    m_retiredWhileRunning.clear();
    m_replacingRequests.clear();
    m_leavingSession = false;
    m_quitWritten = false;
    m_engineShutdownPending = false;
    m_unresolvedBreakpointIds.clear();
    m_conditionForBreakpointId.clear();
    m_normalizedFileCache.clear();
    m_symbolAddressCache.clear();
    m_internalBreakpointIds.clear();
    m_runToBreakpointIds.clear();
    m_breakpointHitCounts.clear();
    m_stopAnnounced = false;
    m_justMyCode = {};
    m_justMyCodeStepping = false;
    m_justMyCodeStepInto = false;
    m_justMyCodeArmed = false;
    m_justMyCodeUnsupported = false;
    m_pendingJustMyCodeQuery = 0;
    m_pythonVersion = 0;
    m_currentFrameIndex = 0;
    m_interpreterResolverIds.clear();
    m_hookDataWatch.clear();
    m_hookDataRearmId.clear();
    m_interpreterMessageIds.clear();
    m_interpreterMessageWatchArmed = false;
    m_interpreterStepArmed = false;
    m_atNativeToQmlBoundary = false;
    m_nativeCallHookIds.clear();
    m_nativeCallHookArmed = false;
    m_metacallBreakpointId.clear();
    m_nativeCallDescent = NativeCallDescent::None;
    m_pendingBridgeWork.clear();
    m_bridgeProbeDone = false;
    m_currentBuiltinResponseToken = -1;
    m_currentBuiltinResponse.clear();
    m_extensionMessageBuffer.clear();
    m_commandForToken.clear();
    m_cdbProc.start();
}

bool CdbImpl::isAttach() const
{
    return std::holds_alternative<AttachToProcessData>(m_startData.inferiorStartData);
}

QList<QPair<QString, QString>> CdbImpl::sourcePathMap() const
{
    return m_startData.searchPaths.sourcePathMap;
}

bool CdbImpl::isCore() const
{
    return std::holds_alternative<AttachToCoreData>(m_startData.inferiorStartData);
}

bool CdbImpl::isRemoteServer() const
{
    return std::holds_alternative<AttachToRemoteServerData>(m_startData.inferiorStartData);
}

// A cdb on a device or behind a cdb server cannot read Qt Creator's files on this host.
bool CdbImpl::cdbReadsHostFiles() const
{
    return !isRemoteServer() && m_startData.debuggerRunData.command.executable().isLocal();
}

// A 32-bit inferior on a 64-bit host runs behind the wow64 layer, and until cdb
// is switched over to it, the layer's own frames and registers are all it reads
// of the inferior.
void CdbImpl::ensureStackBitness(const std::function<void()> &whenReady)
{
    if (m_wow64State != Wow64State::Unknown) {
        whenReady();
        return;
    }
    m_pendingStackBitness.append(whenReady);
    if (m_pendingStackBitness.size() > 1) // A check is already on its way.
        return;
    runCommand({"lm m wow64", BuiltinCommand, [this](const DebuggerResponse &response) {
        if (!response.data.data().contains("wow64")) {
            settleStackBitness(Wow64State::None);
            return;
        }
        checkStackBitness(true);
    }});
}

void CdbImpl::settleStackBitness(Wow64State state)
{
    m_wow64State = state;
    const QList<std::function<void()>> pending = m_pendingStackBitness;
    m_pendingStackBitness.clear();
    for (const std::function<void()> &callback : pending)
        callback();
}

// The header of "k" names the frame pointer of the mode cdb is in: "ChildEBP" for
// the 32-bit stack, "Child-SP" for the 64-bit one. The reply of the switch no
// longer says which mode it is in.
void CdbImpl::checkStackBitness(bool maySwitch)
{
    runCommand({"k", BuiltinCommand, [this, maySwitch](const DebuggerResponse &response) {
        const QStringList lines = response.data.data().split('\n');
        for (const QString &line : lines) {
            if (line.startsWith("ChildEBP")) {
                settleStackBitness(Wow64State::Stack32Bit);
                return;
            }
            if (line.startsWith("Child-SP")) {
                if (!maySwitch)
                    break;
                runCommand({"!wow64exts.sw", BuiltinCommand, [this](const DebuggerResponse &) {
                    checkStackBitness(false);
                }});
                return;
            }
        }
        settleStackBitness(Wow64State::None);
    }});
}

// cdb breaks on the C++ EH exception while it is armed, so it is armed exactly
// while a throw breakpoint wants it or the configuration asks for it.
void CdbImpl::syncExceptionEvents()
{
    const bool wanted = m_startData.breakEvents.contains("eh")
                        || std::any_of(m_throwBreakpoints.cbegin(), m_throwBreakpoints.cend(),
                                       [](bool enabled) { return enabled; });
    runCommand({QLatin1String(wanted ? "sxe eh" : "sxn eh"), BuiltinCommand});
}

// A console event would need the ctrl-c stub, and reaches every process in the
// group rather than the inferior alone. A break-in thread stops the inferior
// itself, and cdb reports it as the break instruction it is.
void CdbImpl::interruptInferior()
{
#ifdef Q_OS_WIN
    if (m_inferiorPid.isValid()) {
        const DWORD access = PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION
                             | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ;
        if (HANDLE inferior = OpenProcess(access, FALSE, DWORD(m_inferiorPid.pid()))) {
            const bool broke = DebugBreakProcess(inferior);
            CloseHandle(inferior);
            if (broke)
                return;
        }
        emit message(QString("CdbImpl: could not break into process %1, asking cdb instead.")
                         .arg(m_inferiorPid.pid()), LogWarning);
    }
#endif
    m_cdbProc.interrupt();
}

// One shot, and qualified by the module the program starts in: an unqualified
// "main" makes cdb search every module it has symbols for.
// cdb names a module after its image without the suffix.
QString CdbImpl::executableModule() const
{
    if (!std::holds_alternative<ProcessRunData>(m_startData.inferiorStartData))
        return {};
    const QString fileName = std::get<ProcessRunData>(m_startData.inferiorStartData)
                                 .command.executable().fileName();
    return fileName.left(fileName.indexOf('.'));
}

void CdbImpl::insertMainBreakpoint()
{
    BreakpointParameters params(BreakpointByFunction);
    params.functionName = "main";
    params.oneShot = true;
    params.enabled = true;
    params.module = executableModule();
    const QString id = nextBreakpointId();
    m_internalBreakpointIds.insert(id);
    insertBreakpoint(0, id, 0, params, false);
}

// The debug runtime calls these when it has something to say about a bad free,
// a wild pointer or a failed assertion, which is the point to stop at.
void CdbImpl::insertCrtDebugReportBreakpoints()
{
    const QString module = m_startData.crtDebugReportModule;
    if (module.isEmpty())
        return;
    const QString report = '_' + QLatin1String(Constants::CRT_DEBUG_REPORT);
    for (const QString &function : {report, QString(report + 'W')}) {
        BreakpointParameters params(BreakpointByFunction);
        params.functionName = function;
        params.module = module;
        params.enabled = true;
        const QString id = nextBreakpointId();
        m_internalBreakpointIds.insert(id);
        insertBreakpoint(0, id, 0, params, false);
    }
}

void CdbImpl::resumeAfterSetup()
{
    if (!m_commandForToken.isEmpty()) {
        m_resumeWhenRepliesDrain = true;
        return;
    }
    m_resumeWhenRepliesDrain = false;
    m_expectSpontaneousStop = true;
    m_inferiorRunning = true;
    runCommand({"g", NoFlags});
}

void CdbImpl::initializeSession(const std::function<void()> &whenReady)
{
    runCommand({".symopt+0x8000", NoFlags});
    runCommand({m_extensionCommandPrefix
                    + setParameterArguments(m_startData.reportFirstChanceExceptions,
                                            m_startData.reportSecondChanceExceptions),
                NoFlags});
    runCommand({"sxn ibp", NoFlags});
    runCommand({"sxn ud", NoFlags});
    runCommand({"sxn 0x4000001f", NoFlags}); // The wow64 layer's own breakpoint.
    runCommand({"sxn 0x40010005", NoFlags}); // The interrupt this side sends itself.
    for (const QString &event : m_startData.breakEvents) {
        if (event != "eh") // Kept in step with the throw breakpoints instead.
            runCommand({"sxe " + event, NoFlags});
    }
    syncExceptionEvents();
    runCommand({".asm source_line", NoFlags});
    if (m_startData.nativeMixed)
        armInterpreterHooks();
    setupScripting();
    runCommand({"pid", ExtensionCommand, [this, whenReady](const DebuggerResponse &response) {
        if (response.resultClass == ResultDone) {
            m_inferiorPid = response.data.toProcessHandle();
            emit inferiorPidKnown(m_inferiorPid);
        } else if (!isCore()) { // A dump has no process to ask.
            emit message(QString("CdbImpl: failed to determine the inferior pid: %1")
                             .arg(response.data["msg"].data()), LogError);
            // Without it there is no interrupting the inferior. A restart has
            // been set up once already, and keeps going as it can.
            if (!m_isResetRestart) {
                emit inferiorEvent(InferiorEvent::EngineSetupFailed);
                return;
            }
        }
        if (whenReady)
            whenReady();
    }});
}

static GdbMi interpreterStackFrames(const GdbMi &msg)
{
    static const QLatin1String prefix("qmlstack=");
    GdbMi frames;
    frames.m_type = GdbMi::List;
    for (const GdbMi &line : msg) {
        const QString text = line.data();
        if (!text.startsWith(prefix))
            continue;
        const QJsonObject root = QJsonDocument::fromJson(
                                     text.mid(prefix.size()).toUtf8()).object();
        const QJsonArray reported = root.value("frames").toArray();
        for (const QJsonValue &value : reported) {
            const QJsonObject frame = value.toObject();
            GdbMi item;
            item.m_type = GdbMi::Tuple;
            item.m_name = "frame";
            item.addConst("function", frame.value("function").toString());
            item.addConst("file", frame.value("file").toString());
            item.addConst("line", QString::number(frame.value("line").toInt()));
            item.addConst("language", frame.value("language").toString());
            item.addConst("context", frame.value("context").toString());
            frames.addChild(item);
        }
        break;
    }
    return frames;
}

// The executable the inferior runs, as a plain file name, or empty when the
// session has no binary to name (a bare attach by pid).
static QString inferiorBinaryName(const InferiorStartData &startData)
{
    if (const auto run = std::get_if<ProcessRunData>(&startData))
        return run->command.executable().fileName();
    if (const auto core = std::get_if<AttachToCoreData>(&startData))
        return core->executable.fileName();
    if (const auto stub = std::get_if<AttachToTerminalStubData>(&startData))
        return stub->executable.fileName();
    if (const auto remote = std::get_if<AttachToRemoteServerData>(&startData))
        return remote->remoteExecutable.fileName();
    return {};
}

// The extension reports the full path as "fullname" and the plain base name as "file", and
// the module as "from". StackFrame::parseFrame() expects the path in "file" and the module
// in "module" - a base name there would be resolved against the build directory.
static GdbMi normalizedFrame(const GdbMi &frameMi,
                             const QList<QPair<QString, QString>> &sourcePathMap,
                             const QString &binaryName,
                             QHash<QString, QString> *nameCache)
{
    const QString fullName = mappedFromDebugger(frameMi["fullname"].data(), sourcePathMap);
    const QString module = frameMi["from"].data();
    if (fullName.isEmpty() && module.isEmpty())
        return frameMi;
    GdbMi frame;
    frame.m_type = GdbMi::Tuple;
    frame.m_name = frameMi.m_name;
    for (const GdbMi &child : frameMi) {
        if ((child.m_name == "file" || child.m_name == "fullname") && !fullName.isEmpty())
            continue;
        frame.addChild(child);
    }
    if (!fullName.isEmpty()) {
        frame.addConst("fullname", fullName);
        frame.addConst("file", normalizedSourceFileName(fullName, nameCache));
    }
    if (!module.isEmpty()) {
        // cdb names a module after its base name, but the stack view's module column
        // is the binary a frame runs in, so the inferior's frames name its file the
        // way every other backend reports it.
        const bool isInferior = !binaryName.isEmpty()
            && module.compare(FilePath::fromString(binaryName).completeBaseName(),
                              Qt::CaseInsensitive) == 0;
        frame.addConst("module", isInferior ? binaryName : module);
    }
    return frame;
}

// The extension names a thread's stopped frame the way it names a stack frame:
// "function"/"address"/"from", the full path in "fullname". The threads view
// reads the gdb short spellings "func"/"addr" and the module in "from", and it
// wants the state named. A thread the debugger can list is one it stopped.
static GdbMi threadsTree(const GdbMi &reply,
                         const QList<QPair<QString, QString>> &sourcePathMap,
                         QHash<QString, QString> *nameCache)
{
    GdbMi threads;
    threads.m_type = GdbMi::List;
    threads.m_name = "threads";
    for (const GdbMi &reported : reply["threads"]) {
        GdbMi thread;
        thread.m_type = GdbMi::Tuple;
        for (const GdbMi &child : reported) {
            if (child.m_name == "frame") {
                const QString fullName = mappedFromDebugger(child["fullname"].data(),
                                                            sourcePathMap);
                GdbMi frame;
                frame.m_type = GdbMi::Tuple;
                frame.m_name = "frame";
                for (const GdbMi &frameChild : child) {
                    if (frameChild.m_name == "function")
                        frame.addConst("func", frameChild.data());
                    else if (frameChild.m_name == "address")
                        frame.addConst("addr", frameChild.data());
                    else if (frameChild.m_name == "fullname")
                        frame.addConst("fullname", fullName);
                    else if (frameChild.m_name == "file" && !fullName.isEmpty())
                        frame.addConst("file", normalizedSourceFileName(fullName, nameCache));
                    else
                        frame.addChild(frameChild);
                }
                thread.addChild(frame);
            } else {
                thread.addChild(child);
            }
        }
        thread.addConst("state", "stopped");
        threads.addChild(thread);
    }
    GdbMi wrapper;
    wrapper.m_type = GdbMi::Tuple;
    wrapper.addChild(threads);
    if (const GdbMi current = reply["current-thread-id"]; current.isValid())
        wrapper.addConst("current-thread-id", current.data());
    return wrapper;
}

static GdbMi stackTreeFromFrames(const GdbMi &reply,
                                 const QList<QPair<QString, QString>> &sourcePathMap,
                                 const QString &binaryName,
                                 QHash<QString, QString> *nameCache)
{
    GdbMi frames;
    frames.m_type = GdbMi::List;
    for (const GdbMi &frameMi : reply)
        frames.addChild(normalizedFrame(frameMi, sourcePathMap, binaryName, nameCache));
    frames.m_name = "frames";
    GdbMi stack;
    stack.m_type = GdbMi::Tuple;
    stack.m_name = "stack";
    stack.addChild(frames);
    GdbMi wrapper;
    wrapper.m_type = GdbMi::Tuple;
    wrapper.addChild(stack);
    return wrapper;
}

// Where the QML frames belong in a native mixed stack: the frame that reports a QML
// debug event, or the interpreter itself when a C++ method called from QML is where
// the inferior stopped. Against a Qt without private symbols cdb names a frame after
// the nearest exported one, so the reporting frame turns up under whichever of the
// native debug plugin's "qt_qmlDebug" exports precedes it.
static bool isQmlSplicePoint(const QString &function)
{
    return function.startsWith("qt_qmlDebug")
           || function.contains("QV4::Moth::VME::");
}

static int qmlSpliceIndex(const GdbMi &frames)
{
    for (int index = 0, total = frames.childCount(); index < total; ++index) {
        if (isQmlSplicePoint(frames.childAt(index)["function"].data()))
            return index;
    }
    return -1;
}

// Mirrors DumperBase.isInterpreterMachineryFrame(), which marks the same frames for
// gdb and lldb, where the stack is built in the bridge rather than in the engine.
static bool isInterpreterMachineryFrame(const QString &function)
{
    if (function.startsWith("qt_qmlDebug") || function.startsWith("qt_v4")
            || function.startsWith("debug_slowPath")) {
        return true;
    }
    static const QStringList needles = {"QV4::Moth::VME::", "QV4::doCall",
                                        "QV4::Function::call", "QV4::convertAndCall",
                                        "QQmlNativeDebugConnector::", "DebugService",
                                        "NativeDebugger::", "QtPrivate::",
                                        "QMetaObject::activate", "doActivate"};
    for (const QString &needle : needles) {
        if (function.contains(needle))
            return true;
    }
    // Lambdas in the V4 dispatch. Only sensible because the caller limits the check
    // to the block below the interpreter.
    return function.endsWith("operator()");
}

// A frame on the metacall path from the interpreter down to a C++ method: the generated
// trampolines, and whatever the Qt libraries do between them. A frame the inferior has
// no source for is machinery too, which in a release build is all of them.
static bool isQmlCallMachineryFrame(const GdbMi &frame)
{
    const QString function = frame["function"].data();
    if (function.contains("qt_static_metacall") || function.contains("qt_metacall"))
        return true;
    if (frame["fullname"].data().isEmpty())
        return true;
    const QString module = frame["from"].data();
    return module.size() > 2 && module.startsWith("Qt") && module.at(2).isDigit();
}

static GdbMi markedAsMachinery(const GdbMi &frame)
{
    GdbMi marked = frame;
    marked.addConst("usable", "0");
    marked.addConst("machinery", "1");
    return marked;
}

// Puts the QML frames on top of the native frame running the interpreter. Neither that
// frame and the interpreter machinery below it, nor the metacall run above it, are of
// interest to the user, so they are marked for the view to collapse.
static GdbMi splicedFrames(const GdbMi &nativeFrames, const GdbMi &qmlFrames, int spliceIndex)
{
    int metacallRun = spliceIndex;
    while (metacallRun > 0 && isQmlCallMachineryFrame(nativeFrames.childAt(metacallRun - 1)))
        --metacallRun;

    GdbMi frames;
    frames.m_type = GdbMi::List;
    bool inMachinery = false;
    for (int index = 0, total = nativeFrames.childCount(); index < total; ++index) {
        const GdbMi &frame = nativeFrames.childAt(index);
        if (index == spliceIndex) {
            for (const GdbMi &qmlFrame : qmlFrames)
                frames.addChild(qmlFrame);
            inMachinery = true;
        }
        bool machinery = index >= metacallRun && index < spliceIndex;
        if (inMachinery) {
            inMachinery = isInterpreterMachineryFrame(frame["function"].data());
            machinery = inMachinery;
        }
        frames.addChild(machinery ? markedAsMachinery(frame) : frame);
    }
    return frames;
}

// The QML frames live in the interpreter, so only the bridge can produce them.
void CdbImpl::reportSplicedStack(quint64 requestId, const GdbMi &nativeFrames)
{
    DebuggerCommand cmd("print('qmlstack=%s' % __import__('json').dumps("
                        "theDumper.extractInterpreterStack()))", ScriptCommand);
    // Asking the service runs the inferior, which makes dbgeng re-announce the stop
    // the call was made from. That notification is the engine's own doing.
    m_inInternalStop = true;
    cmd.callback = [this, requestId, nativeFrames](const DebuggerResponse &response) {
        m_inInternalStop = false;
        const GdbMi qmlFrames = response.resultClass == ResultDone
                                    ? interpreterStackFrames(response.data["msg"])
                                    : GdbMi();
        const GdbMi frames = splicedFrames(nativeFrames, qmlFrames,
                                           qmlSpliceIndex(nativeFrames));
        emit refreshDataReceived(requestId, RefreshKind::FullStack,
                                 stackTreeFromFrames(frames, sourcePathMap(),
                                                     inferiorBinaryName(m_startData.inferiorStartData),
                                                     &m_normalizedFileCache));
    };
    runCommand(cmd);
}

void CdbImpl::refresh(const RefreshRequest &request)
{
    if (m_wow64State == Wow64State::Unknown) {
        ensureStackBitness([this, request] { refresh(request); });
        return;
    }
    if (request.kind == RefreshKind::FullBacktrace) {
        const quint64 requestId = request.requestId;
        runCommand({"~*kp", BuiltinCommand,
                   [this, requestId](const DebuggerResponse &response) {
            emit refreshDataReceived(requestId, RefreshKind::FullBacktrace,
                                     GdbMi::makeConst({}, response.data.data()));
        }});
        return;
    }
    if (request.kind == RefreshKind::Modules) {
        const quint64 requestId = request.requestId;
        runCommand({"modules", ExtensionCommand,
                   [this, requestId](const DebuggerResponse &response) {
            if (response.resultClass != ResultDone) {
                emit message("CdbImpl: failed to determine modules: "
                                 + response.data["msg"].data(), LogError);
                return;
            }
            emit refreshDataReceived(requestId, RefreshKind::Modules,
                                     modulesTree(response.data));
        }});
        return;
    }
    if (request.kind == RefreshKind::Registers) {
        const quint64 requestId = request.requestId;
        runCommand({"registers", ExtensionCommand,
                   [this, requestId](const DebuggerResponse &response) {
            if (response.resultClass != ResultDone) {
                emit message(QString("CdbImpl: failed to determine registers: %1")
                                 .arg(response.data["msg"].data()), LogError);
                GdbMi empty;
                empty.m_type = GdbMi::List;
                emit refreshDataReceived(requestId, RefreshKind::Registers, empty);
                return;
            }
            emit refreshDataReceived(requestId, RefreshKind::Registers,
                                     registersTree(response.data));
        }});
        return;
    }
    // The QML frames come from a call into the inferior, which a dump cannot run,
    // so there only the native frames are left.
    if (request.kind == RefreshKind::FullStack
        || (request.kind == RefreshKind::QmlStack && isCore())) {
        const quint64 requestId = request.requestId;
        DebuggerCommand cmd("stack", ExtensionCommand,
                           [this, requestId](const DebuggerResponse &response) {
            if (m_startData.nativeMixed && !isCore() && qmlSpliceIndex(response.data) >= 0) {
                reportSplicedStack(requestId, response.data);
                return;
            }
            emit refreshDataReceived(requestId, RefreshKind::FullStack,
                                     stackTreeFromFrames(response.data, sourcePathMap(),
                                                         inferiorBinaryName(m_startData.inferiorStartData),
                                                         &m_normalizedFileCache));
        });
        cmd.args = request.stackDepthLimit < 0 ? QString("unlimited")
                                               : QString::number(request.stackDepthLimit);
        runCommand(cmd);
        return;
    }
    if (request.kind == RefreshKind::QmlStack) {
        const quint64 requestId = request.requestId;
        // The QML frames go in front of the native ones. When none can be had -
        // as on a core, where the call into the QML engine cannot run - the
        // native frames are the answer, not an empty stack that drops them.
        const auto reportStack = [this, requestId](const GdbMi &qmlFrames) {
            DebuggerCommand stack("stack", ExtensionCommand,
                                  [this, requestId, qmlFrames](const DebuggerResponse &response) {
                GdbMi frames;
                frames.m_type = GdbMi::List;
                for (const GdbMi &frame : qmlFrames)
                    frames.addChild(frame);
                if (response.resultClass == ResultDone) {
                    for (const GdbMi &frame : response.data)
                        frames.addChild(frame);
                }
                emit refreshDataReceived(requestId, RefreshKind::FullStack,
                                         stackTreeFromFrames(frames, sourcePathMap(),
                                                             inferiorBinaryName(m_startData.inferiorStartData),
                                                             &m_normalizedFileCache));
            });
            stack.args = "unlimited";
            runCommand(stack);
        };
        DebuggerCommand cmd("print('qmlstack=%s' % __import__('json').dumps("
                            "theDumper.extractInterpreterStack()))", ScriptCommand);
        cmd.callback = [this, reportStack](const DebuggerResponse &response) {
            const GdbMi frames = response.resultClass == ResultDone
                                     ? interpreterStackFrames(response.data["msg"])
                                     : GdbMi();
            if (frames.childCount() != 0) {
                reportStack(frames);
                return;
            }
            runCommand({"qmlstack", ExtensionCommand,
                       [this, reportStack](const DebuggerResponse &fallback) {
                if (fallback.resultClass != ResultDone) {
                    emit message("CdbImpl: could not create a QML stack trace: "
                                     + fallback.data["msg"].data(), LogWarning);
                    reportStack({});
                    return;
                }
                reportStack(fallback.data);
            }});
        };
        runCommand(cmd);
        return;
    }
    if (request.kind == RefreshKind::ModuleSymbolState) {
        const quint64 requestId = request.requestId;
        const QString module = request.path.path();
        runCommand({"ld " + module, BuiltinCommand});
        runCommand({"lm m " + module, BuiltinCommand,
                   [this, requestId, module](const DebuggerResponse &response) {
            GdbMi state;
            state.m_type = GdbMi::Tuple;
            state.addConst("module", module);
            const bool priv = response.data.data().contains("private pdb symbols");
            state.addConst("private", priv ? "1" : "0");
            emit refreshDataReceived(requestId, RefreshKind::ModuleSymbolState, state);
        }});
        return;
    }
    if (request.kind == RefreshKind::Threads) {
        const quint64 requestId = request.requestId;
        runCommand({"threads", ExtensionCommand, [this, requestId](const DebuggerResponse &response) {
            if (response.resultClass != ResultDone) {
                emit message("CdbImpl: failed to determine threads: "
                                 + response.data["msg"].data(), LogError);
                return;
            }
            emit refreshDataReceived(requestId, RefreshKind::Threads,
                                     threadsTree(response.data, sourcePathMap(),
                                                 &m_normalizedFileCache));
        }});
        return;
    }
    if (request.kind == RefreshKind::DebuggingHelpers) {
        const quint64 requestId = request.requestId;
        QString reload = "theDumper.reloadDumpers(None)";
        if (!cdbReadsHostFiles()) {
            const Result<QStringList> piped = pipeDumperModules(DumperPipe::Reload);
            if (!piped) {
                emit message("CdbImpl: cannot send the dumpers to the cdb server: "
                                 + piped.error(), LogError);
            } else if (!piped->isEmpty()) {
                runCommand({"theDumper.dumpermodules += [m for m in [" + piped->join(',')
                                + "] if m not in theDumper.dumpermodules]",
                            ScriptCommand});
            }
            reload = "theDumper.loadDumpers(None)";
        }
        runCommand({reload, ScriptCommand,
                   [this, requestId](const DebuggerResponse &response) {
            emit refreshDataReceived(requestId, RefreshKind::DebuggingHelpers,
                                     response.data["result"]);
        }});
        return;
    }
    if (request.kind == RefreshKind::AllSymbols) {
        runCommand({".reload /f", NoFlags});
        return;
    }
    if (request.kind != RefreshKind::Locals) {
        emit message("CdbImpl: refresh kind not implemented.", LogWarning);
        return;
    }
    const quint64 requestId = request.requestId;
    // Without Python the extension's own symbol group and dumpers fill the view.
    if (m_pythonVersion == 0) {
        const bool partial = !request.partialVariable.isEmpty();
        DebuggerCommand cmd("locals", ExtensionCommand);
        cmd.args = extensionLocalsArguments(request, m_currentFrameIndex);
        cmd.callback = [this, requestId, partial](const DebuggerResponse &response) {
            GdbMi all;
            if (response.resultClass == ResultDone) {
                all.m_type = GdbMi::Tuple;
                all.addChild(response.data);
                all.addConst("partial", QLatin1String(partial ? "1" : "0"));
            } else {
                emit message(QString("CdbImpl: could not update the locals: %1")
                                 .arg(response.data["msg"].data()), LogWarning);
            }
            emit refreshDataReceived(requestId, RefreshKind::Locals, all);
        };
        runCommand(cmd);
        return;
    }
    const DumperOptions &options = request.dumperOptions;
    DebuggerCommand cmd("theDumper.fetchVariables", ScriptCommand);
    cmd.arg("fancy", options.useDebuggingHelpers);
    cmd.arg("autoderef", request.autoDerefPointers);
    cmd.arg("dyntype", options.useDynamicType);
    cmd.arg("qobjectnames", options.showQObjectNames);
    cmd.arg("timestamps", options.logTimeStamps);
    cmd.arg("stringcutoff", options.maximalStringLength);
    cmd.arg("displaystringlimit", options.displayStringLimit);
    cmd.arg("qtversion", m_startData.qtVersion);
    cmd.arg("qtnamespace", m_startData.qtNamespace);
    cmd.arg("passexceptions", qtcEnvironmentVariableIsSet("QTC_DEBUGGER_PYTHON_VERBOSE"));
    cmd.arg("partialvar", request.partialVariable);
    cmd.arg("uninitialized", request.uninitializedVariables);
    cmd.arg("context", request.context);
    cmd.arg("nativemixed", m_startData.nativeMixed);
    cmd.arg("allowinferiorcalls", request.allowInferiorCalls);
    cmd.arg("expanded", request.expandedForDumpers());
    cmd.arg("typeformats", request.typeFormats);
    cmd.arg("formats", request.individualFormats);
    cmd.arg("formattypes", request.formatTypes);
    cmd.arg("watchers", request.watchers);
    m_lastDebuggableCommand = cmd;
    m_lastDebuggableCommand.arg("passexceptions", true);
    cmd.callback = [this, requestId](const DebuggerResponse &response) {
        if (response.resultClass != ResultDone) {
            emit message(QString("CdbImpl: could not update the locals: %1")
                             .arg(response.data["msg"].data()), LogWarning);
        }
        emit refreshDataReceived(requestId, RefreshKind::Locals, response.data["result"]);
    };
    runCommand(cmd);
}

void CdbImpl::activateFrame(int index)
{
    if (index < 0)
        return;
    m_currentFrameIndex = index;
    runCommand({".frame " + hexAddress(quint64(index)), NoFlags});
}

void CdbImpl::selectThread(const QString &threadId)
{
    m_currentFrameIndex = 0;
    runCommand({'~' + threadId + " s", NoFlags});
}

void CdbImpl::setRegisterValue(const QString &name, const QString &value)
{
    runCommand({"r " + name + '=' + value, NoFlags});
}

void CdbImpl::accessMemory(MemoryOp op, quint64 requestId, quint64 addr, quint64 lengthOrSize,
                           const QByteArray &data)
{
    if (op == MemoryOp::Change) {
        QTC_ASSERT(!data.isEmpty(), return);
        runCommand({cdbWriteMemoryCommand(addr, data), NoFlags});
        return;
    }
    const quint64 length = lengthOrSize;
    DebuggerCommand cmd("memory", ExtensionCommand);
    cmd.args = QString("%1 %2").arg(addr).arg(length);
    cmd.callback = [this, requestId, addr, length](const DebuggerResponse &response) {
        MemoryReadResult result(addr, length);
        if (response.resultClass == ResultDone) {
            const QByteArray bytes = QByteArray::fromHex(response.data.data().toUtf8());
            const quint64 read = qMin(quint64(bytes.size()), length);
            memcpy(result.data.data(), bytes.constData(), read);
            if (read < length)
                result.setUnreadable(read, length - read, "CDB returned fewer bytes.");
        } else {
            const QString reason = response.data["msg"].data();
            emit message(QString("CdbImpl: failed to read %1 bytes at 0x%2: %3")
                             .arg(length).arg(addr, 0, 16).arg(reason), LogWarning);
            result.setUnreadable(0, length, reason);
        }
        emit memoryRead(requestId, result);
    };
    runCommand(cmd);
}

// One per symbol the 'x' command matched.
QList<quint64> symbolAddresses(const QString &reply)
{
    QList<quint64> addresses;
    const QStringList lines = reply.split(QChar::LineFeed);
    for (const QString &line : lines) {
        QString token = line.trimmed().section(' ', 0, 0);
        token.remove('`');
        bool ok = false;
        const quint64 address = token.toULongLong(&ok, 16);
        if (ok && address)
            addresses.append(address);
    }
    return addresses;
}

// The one a disassembly around the given address has to start from: the closest
// below it, as 'x' lists the overloads of a name in no useful order.
static quint64 enclosingFunctionAddress(const QList<quint64> &functionAddresses, quint64 address)
{
    quint64 closest = 0;
    for (const quint64 candidate : functionAddresses) {
        if (candidate <= address && candidate > closest)
            closest = candidate;
    }
    return closest;
}

DisassemblyRange disassemblyRange(quint64 address, const QList<quint64> &functionAddresses)
{
    enum { Window = 512 };
    if (!address) {
        if (functionAddresses.isEmpty())
            return {};
        const quint64 start = functionAddresses.constFirst();
        return {start, start + Window / 2};
    }
    const quint64 window = address > Window / 2 ? address - Window / 2 : 0;
    return {qMax(window, enclosingFunctionAddress(functionAddresses, address)),
            address + Window / 2};
}

// cdb names a module after its file without the extension. Without a module the
// name is looked up in all of them.
QString cdbSymbolName(const QString &module, const QString &functionName)
{
    if (module.isEmpty())
        return "*!" + functionName;
    QString name = module.mid(qMax(module.lastIndexOf('/'), module.lastIndexOf('\\')) + 1);
    if (name.endsWith(".exe", Qt::CaseInsensitive) || name.endsWith(".dll", Qt::CaseInsensitive))
        name.chop(4);
    return name + '!' + functionName;
}

void CdbImpl::fetchDisassembly(quint64 requestId, quint64 address, const QString &functionName,
                               const QString &module, DisassemblyFlavor)
{
    if (functionName.isEmpty()) {
        if (!address) {
            emit message("CdbImpl: cannot disassemble without an address or a name.",
                         LogWarning);
            emit disassemblyReceived(requestId, {});
            return;
        }
        disassemble(requestId, disassemblyRange(address, {}));
        return;
    }
    // The name is what says where the function the address is in begins, so it is
    // resolved even when there is an address: x86 instructions have no length a
    // disassembly could find its way to a boundary by.
    const QString symbol = cdbSymbolName(module, functionName);
    const auto cached = m_symbolAddressCache.constFind(symbol);
    if (cached != m_symbolAddressCache.constEnd()) {
        disassembleFunction(requestId, address, functionName, cached.value());
        return;
    }
    runCommand({"x " + symbol, BuiltinCommand,
               [this, requestId, address, functionName, symbol](const DebuggerResponse &response) {
        const QList<quint64> addresses = symbolAddresses(response.data.data());
        if (!addresses.isEmpty())
            m_symbolAddressCache.insert(symbol, addresses);
        disassembleFunction(requestId, address, functionName, addresses);
    }});
}

void CdbImpl::disassembleFunction(quint64 requestId, quint64 address, const QString &functionName,
                                  const QList<quint64> &functionAddresses)
{
    if (!address && functionAddresses.size() > 1) {
        emit message(QString("CdbImpl: several overloads of \"%1\" were found, taking 0x%2.")
                         .arg(functionName)
                         .arg(functionAddresses.constFirst(), 0, 16), LogMisc);
    }
    const DisassemblyRange range = disassemblyRange(address, functionAddresses);
    if (range.isEmpty()) {
        emit message(QString("CdbImpl: cannot resolve \"%1\" to disassemble it.")
                         .arg(functionName), LogWarning);
        emit disassemblyReceived(requestId, {});
        return;
    }
    // A window of bytes can end before the function does, "uf" takes all of it.
    const quint64 start = address ? enclosingFunctionAddress(functionAddresses, address)
                                  : functionAddresses.value(0);
    if (!start) {
        disassemble(requestId, range);
        return;
    }
    runCommand({"uf /o " + hexAddress(start), BuiltinCommand,
               [this, requestId, range, start, address](const DebuggerResponse &response) {
        const DisassemblerLines lines = response.resultClass == ResultDone
                                            ? parseCdbDisassembler(response.data.data())
                                            : DisassemblerLines();
        if (!lines.coversAddress(start) || (address && !lines.coversAddress(address))) {
            disassemble(requestId, range);
            return;
        }
        emit disassemblyReceived(requestId, lines);
    }});
}

void CdbImpl::disassemble(quint64 requestId, const DisassemblyRange &range)
{
    const QString cmd = QString("u 0x%1 0x%2").arg(range.start, 0, 16).arg(range.end, 0, 16);
    runCommand({cmd, BuiltinCommand, [this, requestId](const DebuggerResponse &response) {
        emit disassemblyReceived(requestId, parseCdbDisassembler(response.data.data()));
    }});
}

void CdbImpl::setPeripheralRegisterValue(quint64 address, quint64 value)
{
    const quint32 intValue = quint32(value);
    const QByteArray data(reinterpret_cast<const char *>(&intValue), sizeof(intValue));
    runCommand({cdbWriteMemoryCommand(address, data), NoFlags});
}

void CdbImpl::watchPoint(quint64 requestId, const QPoint &pnt)
{
    Q_UNUSED(requestId)
    Q_UNUSED(pnt)
}

void CdbImpl::createSnapshot(quint64 requestId)
{
    Q_UNUSED(requestId)
}

void CdbImpl::assignValueInDebugger(const WatchItemData &item, const QString &expr,
                                    const QString &value)
{
    const auto hex = [](const QString &s) { return QString::fromUtf8(s.toUtf8().toHex()); };
    // Without Python the locals are the extension's own symbol group, which
    // knows them by their iname. Watchers live in its watch group.
    const bool byIName = expr.isEmpty() || (m_pythonVersion == 0 && !item.isWatcher);
    const QString target = byIName ? item.iname : QString("-e " + hex(expr));
    const QString assignment = "-h " + target + '=' + hex(value);
    DebuggerCommand cmd("assign", ExtensionCommand, [this](const DebuggerResponse &response) {
        if (response.resultClass != ResultDone) {
            const QString reason = response.data["msg"].data();
            emit message("Assignment failed: " + reason, LogError);
            emit message(Tr::tr("Cannot assign the value: %1").arg(reason), StatusBar);
        }
    });
    cmd.args = assignment;
    runCommand(cmd);
}

void CdbImpl::executeDebuggerCommand(const QString &command,
                                     const WatchItemData &inspectorItem)
{
    Q_UNUSED(inspectorItem)
    const bool running = m_inferiorRunning;
    // Tokenized, so that the command counts as one awaiting a reply, and its
    // output is reported the way a plain one would print it.
    runCommand({command, BuiltinCommand, [this](const DebuggerResponse &response) {
        const QString output = response.data.data();
        if (!output.isEmpty())
            emit message(output, LogMisc);
        if (!m_inferiorRunning)
            emit debuggerCommandDone();
    }});
    // A command that resumes the inferior is seen by nobody but this backend, and
    // unannounced the stop that ends it would be taken for the one before.
    static const QRegularExpression resumeRe(
        "^\\s*(~\\S*\\s*)?(g|gh|gn|gu|p|pa|pc|pct|ph|pt|t|ta|tb|tc|tct|th|tt)(\\s|$)");
    if (!running && !isCore() && resumeRe.match(command).hasMatch()) {
        m_inInternalStop = false;
        m_stopReported = false;
        m_expectStaleStop = false;
        m_expectSpontaneousStop = true;
        m_inferiorRunning = true;
        emit inferiorEvent(InferiorEvent::RunRequested);
        emit inferiorEvent(InferiorEvent::RunOk);
    }
}

void CdbImpl::handleCdbOutputLine(const QString &rawLine)
{
    QString line = rawLine;
    if (line.endsWith('\n'))
        line.chop(1);
    while (isCdbPrompt(line))
        line.remove(0, CdbPromptLength);

    static const QString secureDenial = "SECURE: File not allowed to be loaded";
    if (!m_initialSessionIdleHandled && line.startsWith(secureDenial)
            && line.endsWith("qtcreatorcdbext.dll")) {
        const QString blocked = line.mid(secureDenial.size()).trimmed();
        emit startFailed(Tr::tr("Debugger Start Failed"),
                         Tr::tr("The system prevents loading of \"%1\", which is required for "
                                "debugging. Make sure that your antivirus solution is up to date "
                                "and if that does not work consider adding an exception for "
                                "\"%1\".").arg(blocked),
                         Key("SecureInfoCdbextCannotBeLoaded"));
        emit inferiorEvent(InferiorEvent::EngineSetupFailed);
        return;
    }

    static const QString extPrefix = "<qtcreatorcdbext>|";
    if (line.size() > extPrefix.size() && line.startsWith(extPrefix)) {
        const char type = char(line.at(extPrefix.size()).unicode());
        const int tokenPos = extPrefix.size() + 2;
        const int tokenEnd = line.indexOf('|', tokenPos);
        QTC_ASSERT(tokenEnd != -1, return);
        const int token = line.mid(tokenPos, tokenEnd - tokenPos).toInt();
        const int chunksPos = tokenEnd + 1;
        const int chunksEnd = line.indexOf('|', chunksPos);
        QTC_ASSERT(chunksEnd != -1, return);
        const int remainingChunks = line.mid(chunksPos, chunksEnd - chunksPos).toInt();
        const int whatPos = chunksEnd + 1;
        const int whatEnd = line.indexOf('|', whatPos);
        QTC_ASSERT(whatEnd != -1, return);
        const QString what = line.mid(whatPos, whatEnd - whatPos);
        m_extensionMessageBuffer += line.mid(whatEnd + 1);
        if (remainingChunks == 0) {
            handleExtensionMessage(type, token, what, m_extensionMessageBuffer);
            m_extensionMessageBuffer.clear();
        }
        return;
    }

    int token = 0;
    bool isStart = false;
    const bool isCommandToken = checkCommandToken(m_tokenPrefix, line, &token, &isStart);
    if (m_currentBuiltinResponseToken != -1) {
        QTC_ASSERT(!isStart, return);
        if (isCommandToken) {
            const DebuggerCommand command = m_commandForToken.take(token);
            if (command.callback) {
                DebuggerResponse response;
                response.token = token;
                response.resultClass = ResultDone;
                response.data.m_name = "data";
                response.data.m_data = m_currentBuiltinResponse;
                response.data.m_type = GdbMi::Tuple;
                command.callback(response);
            }
            m_currentBuiltinResponseToken = -1;
            m_currentBuiltinResponse.clear();
            if (m_resumeWhenRepliesDrain)
                resumeAfterSetup();
            if (m_resumeWhenServiceRepliesDrain)
                finishServiceSafePoint();
        } else {
            if (!m_currentBuiltinResponse.isEmpty())
                m_currentBuiltinResponse.push_back('\n');
            m_currentBuiltinResponse.push_back(line);
        }
        return;
    }
    if (isCommandToken) {
        m_currentBuiltinResponseToken = token;
        return;
    }
    static const QRegularExpression hitRe("^Breakpoint (\\d+) hit$");
    const QRegularExpressionMatch hit = hitRe.match(line);
    if (hit.hasMatch()) {
        m_stopAnnounced = true;
        const QString number = hit.captured(1);
        if (m_internalBreakpointIds.contains(number)) {
            emit message(line, LogMisc);
            return;
        }
        if (m_retiredWhileRunning.contains(number)
                || m_retiredWhileRunning.contains(m_parentForSubBreakpointId.value(number))) {
            // The user took it away or disabled it. The stop that follows is dropped.
            emit message(line, LogMisc);
            return;
        }
        const QString reportedNumber = m_parentForSubBreakpointId.value(number, number);
        if (m_insertedBreakpoints.value(reportedNumber).oneShot) {
            // cdb takes a one-shot breakpoint back the moment it hits, so the
            // view keeps one the debugger no longer has unless it is told.
            // It does so only for the one of several locations that was hit.
            QStringList others;
            for (const QString &subId : m_parentForSubBreakpointId.keys(reportedNumber)) {
                if (subId != number)
                    others.append(subId);
                m_parentForSubBreakpointId.remove(subId);
            }
            if (!others.isEmpty())
                runCommand({"bc " + others.join(' '), NoFlags});
            m_insertedBreakpoints.remove(reportedNumber);
            m_conditionForBreakpointId.remove(reportedNumber);
            m_breakpointHitCounts.remove(reportedNumber);
            m_unresolvedBreakpointIds.remove(reportedNumber);
            GdbMi removed;
            removed.m_type = GdbMi::Tuple;
            removed.addConst("number", reportedNumber);
            reportBreakpointEvent(0, BreakpointOp::Remove, true, removed);
            emit message(line, LogMisc);
            return;
        }
        const int times = ++m_breakpointHitCounts[reportedNumber];
        GdbMi bkpt;
        bkpt.m_type = GdbMi::Tuple;
        bkpt.addConst("number", reportedNumber);
        bkpt.addConst("enabled", "y");
        bkpt.addConst("times", QString::number(times));
        // The model reads an update as the whole state of the breakpoint, so a
        // condition left out of it counts as none rather than as unchanged.
        const QString condition = m_conditionForBreakpointId.value(reportedNumber);
        if (!condition.isEmpty())
            bkpt.addConst("cond", condition);
        GdbMi list;
        list.m_type = GdbMi::List;
        list.addChild(bkpt);
        emit breakpointModified(list);
        emit message(line, LogMisc);
        return;
    }
    if (const std::optional<QString> module = loadedModule(line)) {
        emit libraryEvent(LibraryEvent::Loaded, libraryEventData(*module));
        emit message(line, LogMisc);
        return;
    }
    if (const std::optional<QString> module = unloadedModule(line)) {
        emit libraryEvent(LibraryEvent::Unloaded, libraryEventData(*module));
        emit message(line, LogMisc);
        return;
    }
    // cdb announces where a run stopped as "module!function+offset:", followed by
    // the instruction there, before the session goes idle.
    static const QRegularExpression locationRe("^\\S+!\\S+( \\[.*\\])?:$");
    if (locationRe.match(line).hasMatch())
        m_stopAnnounced = true;
    // What cdb relays inline while the inferior runs is the debuggee's own output.
    // Once the session is accessible again cdb has the inferior stopped and is
    // printing its own location banner, which is traffic of ours, not the program's.
    emit message(line, m_inferiorRunning && !m_accessible && !m_stopAnnounced
                     ? AppOutput : LogMisc);
}

// Whatever the Python bridge printed on its way to an answer. That is where a
// dumper reports what went wrong with it, so it has to reach the log even when
// the reply itself counts as a success.
QStringList scriptMessages(const GdbMi &data)
{
    QStringList result;
    for (const GdbMi &entry : data["msg"])
        result.append(entry.name() == "bridgemessage" ? entry["msg"].data() : entry.data());
    result.removeAll({});
    return result;
}

// What the debuggee passed to OutputDebugString, hex encoded UTF-16 as the
// extension's output callback sends it.
QString debuggeeOutput(const QString &hexEncodedUtf16)
{
    const QByteArray encoded = QByteArray::fromHex(hexEncodedUtf16.toLatin1());
    const QString text = QString::fromUtf16(reinterpret_cast<const char16_t *>(encoded.data()),
                                            encoded.size() / 2);
    return text.endsWith('\n') ? text : text + '\n';
}

void CdbImpl::handleExtensionMessage(char type, int token, const QString &what,
                                     const QString &payload)
{
    const auto logScriptMessages = [this](const GdbMi &data) {
        for (const QString &line : scriptMessages(data))
            emit message(line, LogMisc);
    };
    if (type == 'R' || type == 'N') {
        const auto logRawScriptMessages = [&] {
            QStringDecoder decoder(QStringEncoder::System);
            GdbMi data;
            data.fromString(payload, decoder);
            // An answer without script output, like the one a typed "locals"
            // gives, is what the user asked to see.
            if (data.isValid() && !scriptMessages(data).isEmpty())
                logScriptMessages(data);
            else if (!payload.isEmpty())
                emit message(payload, LogMisc);
        };
        // No token means output nobody asked for, typically a command the user
        // typed into the debugger console.
        if (token == -1) {
            logRawScriptMessages();
            return;
        }
        const DebuggerCommand command = m_commandForToken.take(token);
        if (!command.callback) {
            logRawScriptMessages();
            return;
        }
        DebuggerResponse response;
        response.token = token;
        response.data.m_name = "data";
        if (type == 'R') {
            response.resultClass = ResultDone;
            QStringDecoder decoder(QStringEncoder::System);
            response.data.fromString(payload, decoder);
            if (response.data.isValid()) {
                logScriptMessages(response.data);
            } else {
                response.data.m_data = payload;
                response.data.m_type = GdbMi::Tuple;
            }
        } else {
            response.resultClass = ResultFail;
            GdbMi msg;
            msg.m_name = "msg";
            msg.m_data = payload;
            msg.m_type = GdbMi::Tuple;
            response.data.m_type = GdbMi::Tuple;
            response.data.addChild(msg);
        }
        command.callback(response);
        if (m_resumeWhenRepliesDrain)
            resumeAfterSetup();
        if (m_resumeWhenServiceRepliesDrain)
            finishServiceSafePoint();
        return;
    }

    if (what == "debuggee_output") {
        emit message(debuggeeOutput(payload), AppOutput);
        return;
    }

    if (what == "exception") {
        GdbMi data;
        QStringDecoder decoder(QStringEncoder::System);
        data.fromString(payload, decoder);
        WinException exception;
        exception.fromGdbMI(data);
        if (exception.exceptionCode == winExceptionWX86Breakpoint
                || exception.exceptionCode == winExceptionSetThreadName) {
            return;
        }
        ExceptionReport report;
        report.description = exception.toString(true).trimmed();
        report.withoutLocation = exception.toString(false).trimmed();
        report.file = FilePath::fromUserInput(exception.file);
        report.line = exception.lineNumber;
        report.fatal = isFatalWinException(exception.exceptionCode);
        report.isCppException = exception.exceptionCode == winExceptionCppException;
        if (!isDebuggerWinException(exception.exceptionCode))
            emit exceptionReported(report);
        return;
    }

    if (what == "module_unloaded") {
        m_justMyCode.forget(payload.trimmed().toULongLong(nullptr, 0));
        return;
    }

    if (what == "event" && payload.startsWith("Process exited")) {
        m_inferiorRunning = false;
        if (!m_shuttingDown && !m_inferiorExited) {
            m_inferiorExited = true;
            static const QRegularExpression exitCode(R"(\((\d+)\))");
            const QRegularExpressionMatch match = exitCode.match(payload);
            emit inferiorDone({match.hasMatch() ? match.captured(1).toInt() : 0,
                               InferiorExitStatus::Normal});
        }
        return;
    }

    if (what == "event") {
        emit progressMessage(payload);
        return;
    }

    if (what == "session_accessible") {
        m_accessible = true;
        return;
    }

    // 7 is dbgeng's DEBUG_SESSION_END, and only a session that was accessible
    // can end - cdb reports one inaccessible session before the first one opens.
    if (what == "session_inaccessible") {
        if (!m_accessible)
            return;
        m_accessible = false;
        if (payload.trimmed() == "7") {
            m_inferiorRunning = false;
            if (!m_shuttingDown && !m_inferiorExited) {
                m_inferiorExited = true;
                emit inferiorDone({0, InferiorExitStatus::Normal});
            }
            return;
        }
        // A console command of the user's resumed the inferior: the engine did not
        // drive this run, so nobody has announced it. Report it, or the stop that
        // ends it arrives in the stopped state it never left and cannot take it.
        if (m_stopReported && !m_inferiorRunning && !m_inInternalStop && !m_callbackStop
                && !m_interruptRequested && m_initialSessionIdleHandled && !m_shuttingDown) {
            m_inferiorRunning = true;
            emit inferiorEvent(InferiorEvent::RunRequested);
            emit inferiorEvent(InferiorEvent::RunOk);
        }
        return;
    }

    if (what == "session_idle") {
        m_stopAnnounced = false;
        GdbMi stopData;
        QStringDecoder decoder(QStringEncoder::System);
        stopData.fromString(payload, decoder);
        if (!m_initialSessionIdleHandled) {
            handleInitialSessionIdle(stopData);
            return;
        }
        // An inferior call of ours makes dbgeng re-announce the stop it was made
        // from, without a reason or a breakpoint id to route by. Recognizing it
        // by location needs private symbols, which a release
        // Qt does not ship; that the engine itself is driving the inferior is
        // known either way.
        const QString stopFunction = stoppedFunction(stopData);
        // An interrupt of the engine's own is served asynchronously, so the program
        // can reach a stop of its own first. Only the break-in itself is the engine's
        // to swallow; taking the next stop for it whatever it is loses that one and
        // leaves the break-in to be taken for something else later.
        const bool ownBreakIn = m_callbackStop && stoppedInArtificialThread(stopData);
        // cdb cannot stop where it is already stopped, so while the client sits on
        // a stop of ours anything announced here is that same stop coming back from
        // an inferior call, and acting on it a second time would take the inferior
        // away from under the client.
        if (m_stopReported && !m_inferiorRunning && !ownBreakIn && !m_interruptRequested)
            return;
        // Same while a stop of the engine's own is still being worked on: nothing was
        // resumed since, so cdb sits where it was and the announcement is that stop.
        if (m_inInternalStop && !m_inferiorRunning && !ownBreakIn
                && !m_interruptRequested) {
            return;
        }
        // The resume written after a round trip of the engine's own gets the stop
        // those calls were made from announced once more, without a reason or a
        // breakpoint id. Taking it for the stop that ends the resume would leave the
        // client's commands going into a live session, where they never execute.
        // The extension does not report exceptions from inside its own calls, so
        // one that comes here was raised by the program after the resume.
        if (m_expectStaleStop && !m_interruptRequested && !ownBreakIn
                && stopData["reason"].data() != "breakpoint"
                && stopData["reason"].data() != "exception"
                && stopData["breakpointId"].data().isEmpty()) {
            m_expectStaleStop = false;
            return;
        }
        m_expectStaleStop = false;
        m_inferiorRunning = false;
        m_atInterruptStop = m_interruptRequested;
        // Held back while the session ran; cdb runs them before any resume
        // written after them.
        const QList<DebuggerCommand> deferred = m_deferredCommands;
        m_deferredCommands.clear();
        for (const DebuggerCommand &cmd : deferred)
            runCommand(cmd);
        // The session ends here, and the commands that end it are out.
        if (m_leavingSession)
            return;
        // The program can reach a breakpoint the client took away or disabled
        // before the break-in that carries that change does. The break-in is
        // still to come, and is swallowed when it does. A step that ends there
        // is reported as the stop it is.
        const QSet<QString> retired = std::exchange(m_retiredWhileRunning, {});
        const QString hitId = stopData["breakpointId"].data();
        if (!ownBreakIn && m_runIsContinue && stopData["reason"].data() == "breakpoint"
                && (retired.contains(hitId)
                    || retired.contains(m_parentForSubBreakpointId.value(hitId)))) {
            m_expectSpontaneousStop = true;
            m_inferiorRunning = true;
            runCommand({"g", NoFlags});
            return;
        }
        updateJustMyCodeAtStop(stopData, ownBreakIn);
        if (!m_serviceSafePointId.isEmpty() && !m_interruptRequested
                && stopData["breakpointId"].data() == m_serviceSafePointId) {
            handleServiceSafePoint(stopData);
            return;
        }
        if (!m_hookDataRearmId.isEmpty()
                && stopData["breakpointId"].data() == m_hookDataRearmId) {
            m_internalBreakpointIds.remove(m_hookDataRearmId);
            m_hookDataRearmId.clear();
            runCommand({m_hookDataWatch, NoFlags});
            if (!m_interruptRequested) {
                resumeFromInternalStop();
                return;
            }
        }
        if (ownBreakIn) {
            // Ours, to get a command in: the client never learns about it. What the
            // interrupt was for has just been written above, so there is nothing
            // left to do here but hand the program back.
            m_callbackStop = false;
            resumeFromInternalStop();
            return;
        }
        if (m_startData.nativeMixed && handleNativeCallStop(stopData, stopFunction))
            return;
        if (stopFunction.endsWith("qt_qmlDebugMessageAvailable")
                || m_interpreterMessageIds.contains(stopData["breakpointId"].data())) {
            m_qmlThreadId = stopData["threadId"].data();
            m_inInternalStop = true;
            handleInterpreterMessage(stopData);
            return;
        }
        if (stopFunction.endsWith("qt_qmlDebugConnectorOpen")
                || (stopData["reason"].data() == "breakpoint"
                    && m_interpreterResolverIds.contains(stopData["breakpointId"].data()))) {
            m_qmlThreadId = stopData["threadId"].data();
            m_inInternalStop = true;
            resolvePendingInterpreterBreakpoints();
            return;
        }
        const QString stoppedId = m_parentForSubBreakpointId.value(
            stopData["breakpointId"].data(), stopData["breakpointId"].data());
        const QString condition = m_conditionForBreakpointId.value(stoppedId);
        if (!condition.isEmpty() && !m_evaluatingCondition
                && stopData["reason"].data() == "breakpoint") {
            QString args = condition;
            if (args.contains(' ') && !args.startsWith('"'))
                args = '"' + args + '"';
            m_evaluatingCondition = true;
            DebuggerCommand cmd("expression", ExtensionCommand);
            cmd.args = args;
            cmd.callback = [this, stopData, condition](const DebuggerResponse &response) {
                m_evaluatingCondition = false;
                const bool failed = response.resultClass != ResultDone;
                if (failed) {
                    emit message(QString("CdbImpl: could not evaluate the condition "
                                         "\"%1\": %2")
                                     .arg(condition, response.data["msg"].data()), LogError);
                }
                const int value = failed ? 1 : response.data.data().toInt();
                emit message(QString("CdbImpl: condition \"%1\" evaluated to %2, %3.")
                                 .arg(condition).arg(value)
                                 .arg(QLatin1String(value ? "stopping" : "continuing")),
                             LogMisc);
                if (value) {
                    reportStop(stopData);
                    return;
                }
                m_expectSpontaneousStop = true;
                m_inferiorRunning = true;
                runCommand({"g", NoFlags});
            };
            runCommand(cmd);
            return;
        }
        if (stopData["reason"].data() == "breakpoint" && !m_expandingTracepoint
                && m_insertedBreakpoints.contains(stoppedId)) {
            const BreakpointStopMessages messages
                = breakpointStopMessages(m_insertedBreakpoints, stoppedId);
            if (!messages.tracepointMessages.isEmpty()) {
                reportTracepoint(messages.tracepointMessages, stopData, messages.stopAfterwards);
                return;
            }
            if (!messages.plainMessage.isEmpty()) {
                emit message(messages.plainMessage + '\n', AppOutput);
                emit message(messages.plainMessage, LogMisc);
            }
        }
        reportStop(stopData);
        return;
    }
}

// Windows serves an interrupt request by running DebugBreakProcess() in a
// thread it creates for it, and a console Ctrl-C the same way, so the stop cdb
// reports sits in ntdll and not in the program. Thread 0 is where the program is.
bool stoppedInArtificialThread(const GdbMi &stopData)
{
    if (stopData["reason"].data() != "exception")
        return false;
    WinException exception;
    exception.fromGdbMI(stopData);
    if (exception.exceptionCode == winExceptionCtrlPressed)
        return true;
    // EXCEPTION_BREAKPOINT, spelled out because isDebuggerWinException() is
    // hardwired to false off Windows and this is exercised in a test there.
    return exception.exceptionCode == 0x80000003
           && exception.function == "ntdll!DbgBreakPoint";
}

// An exception the program raised, as opposed to a break the debugger caused
// or one that cdb lets pass silently, is worth a word to the user.
std::optional<QString> stoppedByException(const GdbMi &stopData)
{
    if (stopData["reason"].data() != "exception")
        return {};
    WinException exception;
    exception.fromGdbMI(stopData);
    switch (exception.exceptionCode) {
    case 0x80000003: // EXCEPTION_BREAKPOINT
    case 0x80000004: // EXCEPTION_SINGLE_STEP
    case winExceptionCtrlPressed:
    case winExceptionSetThreadName:
    case winExceptionWX86Breakpoint:
        return {};
    }
    return Tr::tr("Stopped in thread %1 by: %2.")
        .arg(stopData["threadId"].data(), exception.toString());
}

// A break the debugger caused: an interrupt request, Ctrl-C in the console, or a
// breakpoint or single step exception that is not one of its breakpoints.
bool stoppedByBreakIn(const GdbMi &stopData)
{
    if (stopData["reason"].data() != "exception")
        return false;
    WinException exception;
    exception.fromGdbMI(stopData);
    return exception.exceptionCode == 0x80000003 // EXCEPTION_BREAKPOINT
           || exception.exceptionCode == 0x80000004 // EXCEPTION_SINGLE_STEP
           || exception.exceptionCode == winExceptionCtrlPressed;
}

// Stepping into a call can land on the jump the linker put in front of the
// function, which has no source of its own. The engine steps once more from
// there, so that what gets reported is the function itself.
// Where a step into ended up. cdb stops on the linker thunk before it reaches
// the function, and a function whose sources are not on this machine is nothing
// to show, so neither is a place to leave the user in.
StepIntoLanding stepIntoLanding(const GdbMi &stopData,
                                const std::function<bool(const QString &)> &hasSource)
{
    const GdbMi stack = stopData["stack"];
    if (stack.childCount() == 0)
        return StepIntoLanding::Arrived;
    const GdbMi &top = stack.childAt(0);
    const QString file = top["fullname"].data();
    if (file.isEmpty()) {
        return top["function"].data().contains("ILT+") ? StepIntoLanding::OnThunk
                                                       : StepIntoLanding::WithoutSource;
    }
    return hasSource(file) ? StepIntoLanding::Arrived : StepIntoLanding::WithoutSource;
}

// With a project to go by, the code in its directory is the user's. Without
// one, all code is, except for what the Visual Studio debugger excludes by
// default: the runtime, the standard library and the Windows SDK.
bool isJustMyCodeUserFile(const FilePath &file, const FilePath &projectDirectory)
{
    if (file.isEmpty())
        return false;
    if (!projectDirectory.isEmpty())
        return file.isChildOf(projectDirectory);
    static const QRegularExpression systemFile(
        "/(VC/include|VC/Tools/.*/include|VC/atlmfc|VC/Tools/.*/atlmfc"
        "|Windows Kits/.*/include|vctools/crt)/",
        QRegularExpression::CaseInsensitiveOption);
    return !systemFile.match(file.path()).hasMatch();
}

/*!
    \class Debugger::Internal::JustMyCode
    \internal

    Steps through the code of the user only, in binaries built with /JMC.

    Such a binary calls \c __CheckForDebuggerJustMyCode() on entry to every
    function, with a flag that belongs to the source file of the function.
    The helper runs a \c nop if the flag is set and the calling thread is the
    one that \c __DebuggerCurrentSteppingThreadId names. The compiler sets all
    flags, so the ones of files that are not the user's are cleared first.
    A breakpoint on the \c nop then stops in the next function of the user
    that the stepped thread enters.

    A step into traces, so that it also enters code of the user that was built
    without /JMC. Where it arrives in code that is not the user's, it steps out
    again, and the breakpoint on the \c nop catches the functions of the user
    that are called on the way.
*/

QString JustMyCode::queryArguments() const
{
    return Utils::transform(m_images, [](const Image &image) {
        return hexAddress(image.base);
    }).join(' ');
}

// Takes in the reply to the "jmc" extension command. Returns the commands that
// prepare the images it describes, which are the ones not seen before.
QStringList JustMyCode::adopt(const GdbMi &reply, const IsUserFile &isUserFile,
                              const std::function<QString()> &nextBreakpointId)
{
    // Stay well below the 4096 characters of a cdb command line.
    constexpr int maxCommandLength = 3000;
    m_threadId = reply["thread"].data();
    m_startFrame = reply["start"]["frame"];
    m_startDepth = reply["start"]["depth"].toInt();
    QStringList commands;
    for (const GdbMi &image : reply["modules"]) {
        QString clearFlags;
        for (const GdbMi &flag : image["flags"]) {
            const GdbMi &files = flag["files"];
            if (std::any_of(files.begin(), files.end(),
                            [&](const GdbMi &file) { return isUserFile(file.data()); })) {
                continue;
            }
            if (clearFlags.size() > maxCommandLength) {
                commands.append(clearFlags);
                clearFlags.clear();
            }
            if (!clearFlags.isEmpty())
                clearFlags += ';';
            clearFlags += "eb " + flag["address"].data() + " 0";
        }
        if (!clearFlags.isEmpty())
            commands.append(clearFlags);
        const QString id = nextBreakpointId();
        m_images.append({image["base"].toAddress(), image["tid"].toAddress(), id});
        commands.append("bp" + id + ' ' + image["nop"].data());
    }
    const quint64 current = reply["current"].toAddress();
    m_currentImageInstrumented = std::any_of(m_images.cbegin(), m_images.cend(),
                                             [current](const Image &image) {
                                                 return image.base == current;
                                             });
    return commands;
}

QStringList JustMyCode::armCommands() const
{
    return Utils::transform(m_images, [this](const Image &image) -> QString {
        return "ed " + hexAddress(image.threadIdAddress) + " 0n" + m_threadId;
    });
}

QStringList JustMyCode::disarmCommands() const
{
    return Utils::transform(m_images, [](const Image &image) -> QString {
        return "ed " + hexAddress(image.threadIdAddress) + " 0";
    });
}

bool JustMyCode::isStepBreakpoint(const QString &id) const
{
    return std::any_of(m_images.cbegin(), m_images.cend(),
                       [&id](const Image &image) { return image.breakpointId == id; });
}

// True if a stop belongs to the step, and is not something else that
// interrupted it: an exception, or a breakpoint the engine or the user set.
// cdb gives the ones it sets for itself, such as the one on the return address
// of a step out, ids below those.
bool JustMyCode::isStepStop(const GdbMi &stopData) const
{
    const QString reason = stopData["reason"].data();
    if (reason == "exception")
        return false;
    if (reason != "breakpoint")
        return true;
    const QString id = stopData["breakpointId"].data();
    return isStepBreakpoint(id) || id.toInt() < cdbInternalBreakPointStartId;
}

// What to do at a stop of a step: keep going, or leave it at that.
JustMyCode::Next JustMyCode::next(const GdbMi &stopData, bool stepInto,
                                  const IsUserFile &isUserFile) const
{
    if (!isStepStop(stopData))
        return Next::Stop;
    if (stopData["reason"].data() == "breakpoint"
        && isStepBreakpoint(stopData["breakpointId"].data())) {
        // In the helper, which a function of the user called on entry.
        return Next::ReturnFromHelper;
    }
    const GdbMi stack = stopData["stack"];
    if (stepInto) {
        if (stepIntoLanding(stopData, isUserFile) == StepIntoLanding::OnThunk)
            return Next::StepAgain;
        // Back from a call out of the user's code, with the rest of the line to go.
        if (isOnStartLine(stack))
            return Next::StepAgain;
    }
    return leavesForUserCode(stack, isUserFile) ? Next::StepOut : Next::Stop;
}

bool JustMyCode::isOnStartLine(const GdbMi &stack) const
{
    if (stack.childCount() != m_startDepth || stack.childCount() == 0 || !m_startFrame.isValid())
        return false;
    const GdbMi &top = stack.childAt(0);
    for (const char *field : {"function", "from", "fullname", "line"}) {
        if (top[field].data() != m_startFrame[field].data())
            return false;
    }
    return true;
}

// Drops what is known about an image that was unloaded. The breakpoint on its
// nop is left for the engine to clear, see takeForgottenBreakpointIds().
void JustMyCode::forget(quint64 base)
{
    for (auto it = m_images.begin(); it != m_images.end(); ++it) {
        if (it->base == base) {
            m_forgottenBreakpointIds.append(it->breakpointId);
            m_images.erase(it);
            return;
        }
    }
}

QStringList JustMyCode::takeForgottenBreakpointIds()
{
    return std::exchange(m_forgottenBreakpointIds, {});
}

// True if a step ended outside the code of the user, with code of the user
// further up the stack to return to.
bool JustMyCode::leavesForUserCode(const GdbMi &stack, const IsUserFile &isUserFile)
{
    if (stack.childCount() == 0 || isUserFile(stack.childAt(0)["fullname"].data()))
        return false;
    return std::any_of(std::next(stack.begin()), stack.end(), [&](const GdbMi &frame) {
        return isUserFile(frame["fullname"].data());
    });
}

// True if the frame the inferior stopped in was called straight from the QML
// interpreter through the metacall machinery, with no user C++ frame in between.
// Stepping out of it returns to the QML caller.
static bool atNativeToQmlBoundary(const GdbMi &frames)
{
    const int total = qMin(frames.childCount(), int(StopStackDepth));
    for (int index = 1; index < total; ++index) {
        const GdbMi &frame = frames.childAt(index);
        const QString function = frame["function"].data();
        if (function.contains("QV4::Moth::VME::") || function.contains("callInternal"))
            return true;
        if (!isQmlCallMachineryFrame(frame))
            return false;
    }
    return false;
}

void CdbImpl::reportStop(const GdbMi &stopData)
{
    if (m_wow64State == Wow64State::Unknown) {
        ensureStackBitness([this, stopData] { reportStop(stopData); });
        return;
    }
    if (continueJustMyCodeStep(stopData))
        return;
    setNativeCallHookArmed(false);
    if (m_sourceStepInto) {
        const StepIntoLanding landing = stepIntoLanding(stopData, [this](const QString &file) {
            return FilePath::fromUserInput(mappedFromDebugger(file, sourcePathMap()))
                .isReadableFile();
        });
        if (landing == StepIntoLanding::OnThunk && m_thunkStepsTaken < 3) {
            ++m_thunkStepsTaken;
            m_inferiorRunning = true;
            runCommand({"t", NoFlags});
            return;
        }
        m_sourceStepInto = false;
        if (landing == StepIntoLanding::WithoutSource) {
            emit message(Tr::tr("Step into: Reached frame without source, stepping out..."), LogMisc);
            m_inferiorRunning = true;
            runCommand({"gu", NoFlags});
            return;
        }
    }
    m_sourceStepInto = false;
    if (m_nativeMethodBodyHopPending) {
        m_nativeMethodBodyHopPending = false;
        stepIntoNativeMethodBody(stopData);
        return;
    }
    // The native half of a mixed step got there first, so the interpreter step lost
    // the race. Take it back, or it fires on some later continue.
    if (m_interpreterStepArmed) {
        m_interpreterStepArmed = false;
        m_inInternalStop = true;
        runCommand({"theDumper.disarmInterpreterStep()", ScriptCommand,
                   [this, stopData](const DebuggerResponse &) {
            m_inInternalStop = false;
            reportStop(stopData);
        }});
        return;
    }
    if (!m_runToBreakpointIds.isEmpty()) {
        // "/1" removes only the breakpoint that fired, so the other locations of an
        // ambiguous run-to target would stop a later run.
        runCommand({"bc " + m_runToBreakpointIds.join(' '), NoFlags});
        for (const QString &id : std::as_const(m_runToBreakpointIds))
            m_internalBreakpointIds.remove(id);
        m_runToBreakpointIds.clear();
    }

    const QString stackError = stopData["stackerror"].data();
    if (!stackError.isEmpty())
        emit message(stackError, LogError);
    const QString threadError = stopData["threaderror"].data();
    if (!threadError.isEmpty())
        emit message(threadError, LogError);

    const GdbMi stack = stopData["stack"];
    m_atNativeToQmlBoundary = m_startData.nativeMixed && atNativeToQmlBoundary(stack);
    if (stack.childCount() > 0) {
        const GdbMi &topFrame = stack.childAt(0);
        const QString fullName = mappedFromDebugger(topFrame["fullname"].data(),
                                                    sourcePathMap());
        // The client finds the file on the device and leaves out what is not there.
        if (!fullName.isEmpty())
            emit locationChanged(FilePath::fromUserInput(fullName), topFrame["line"].toInt());
    }
    m_inferiorRunning = false;
    m_inInternalStop = false;
    m_stopReported = true;
    setNativeCallHookArmed(false);
    if (stoppedInArtificialThread(stopData)) {
        emit message(Tr::tr("Switching to main thread..."), LogMisc);
        runCommand({"~0 s", NoFlags});
    }
    listBreakpoints();
    if (m_interruptRequested) {
        m_interruptRequested = false;
        emit inferiorEvent(InferiorEvent::StopOk);
    } else if (m_expectSpontaneousStop) {
        emit inferiorEvent(InferiorEvent::SpontaneousStop);
    } else {
        emit inferiorEvent(InferiorEvent::StopOk);
    }
    m_expectSpontaneousStop = false;
    if (const std::optional<QString> exception = stoppedByException(stopData))
        emit signalReceived({}, *exception);
    else if (stoppedByBreakIn(stopData))
        emit message(Tr::tr("Interrupted."), StatusBar);
    const QString reason = stopData["reason"].data();
    if (reason != "breakpoint" && reason != "exception")
        emit stopReasonReported(reason == "unknown" ? QString() : reason);
    if (reason == "breakpoint") {
        const QString hitId = stopData["breakpointId"].data();
        const QString id = m_parentForSubBreakpointId.value(hitId, hitId);
        const auto bp = m_insertedBreakpoints.constFind(id);
        if (bp == m_insertedBreakpoints.cend())
            return;
        if (bp->type == WatchpointAtAddress)
            emit watchpointTriggered(id, '*' + hexAddress(bp->address), {}, {});
        else
            emit breakpointTriggered(id, stopData["threadId"].data());
    }
}

bool CdbImpl::isJustMyCodeUserFile(const QString &debuggerFile) const
{
    return Internal::isJustMyCodeUserFile(
        FilePath::fromUserInput(mappedFromDebugger(debuggerFile, sourcePathMap())),
        m_startData.projectDirectory);
}

bool CdbImpl::stepsWithJustMyCode() const
{
    return m_startData.justMyCode && !m_justMyCodeUnsupported;
}

// Sets up the images built with /JMC that are new since the last step. A step
// that does not start in one of them is a plain one.
void CdbImpl::stepWithJustMyCode(const QString &command, bool stepInto)
{
    DebuggerCommand query("jmc", ExtensionCommand);
    const QString knownImages = m_justMyCode.queryArguments();
    if (!knownImages.isEmpty())
        query.args = knownImages;
    const int queryId = ++m_lastJustMyCodeQuery;
    m_pendingJustMyCodeQuery = queryId;
    struct Reply
    {
        bool answered = false;
        bool instrumented = false;
    };
    const auto reply = std::make_shared<Reply>();
    query.callback = [this, reply](const DebuggerResponse &response) {
        reply->answered = true;
        if (response.resultClass != ResultDone)
            return;
        const QStringList setup = m_justMyCode.adopt(
            response.data,
            [this](const QString &file) { return isJustMyCodeUserFile(file); },
            [this] {
                const QString id = nextBreakpointId();
                m_internalBreakpointIds.insert(id);
                return id;
            });
        for (const QString &setupCommand : setup)
            runCommand({setupCommand, NoFlags});
        reply->instrumented = m_justMyCode.isCurrentImageInstrumented();
    };
    runCommand(query);
    const int queryToken = m_nextCommandToken;
    // An extension without the command leaves it unanswered. cdb runs the
    // commands in turn, so any answer has come by the time this one ends.
    DebuggerCommand step(".echo", BuiltinCommand);
    step.callback = [this, command, stepInto, queryId, queryToken, reply](
                        const DebuggerResponse &) {
        if (!reply->answered) {
            m_commandForToken.remove(queryToken);
            restartWatchdog();
            m_justMyCodeUnsupported = true;
            emit message(Tr::tr("The debugger extension does not support "
                                "Just My Code stepping."),
                         LogWarning);
        }
        const bool instrumented = reply->instrumented;
        // An interrupt while the query ran reported the step as stopped already.
        if (m_pendingJustMyCodeQuery != queryId || m_shuttingDown)
            return;
        m_pendingJustMyCodeQuery = 0;
        m_inferiorRunning = true;
        if (!instrumented) {
            m_sourceStepInto = stepInto;
            m_thunkStepsTaken = 0;
            runCommand({command, NoFlags});
            return;
        }
        m_justMyCodeStepping = true;
        m_justMyCodeStepInto = stepInto;
        setJustMyCodeArmed(stepInto);
        runCommand({command, NoFlags});
    };
    runCommand(step);
}

void CdbImpl::setJustMyCodeArmed(bool armed)
{
    if (m_justMyCodeArmed == armed)
        return;
    m_justMyCodeArmed = armed;
    const QStringList commands = armed ? m_justMyCode.armCommands()
                                       : m_justMyCode.disarmCommands();
    for (const QString &command : commands)
        runCommand({command, NoFlags});
}

// Keeps a Just My Code step going until it arrives in code of the user, or
// something else stops it.
bool CdbImpl::continueJustMyCodeStep(const GdbMi &stopData)
{
    if (!m_justMyCodeStepping)
        return false;
    const auto isUserFile = [this](const QString &file) { return isJustMyCodeUserFile(file); };
    switch (m_justMyCode.next(stopData, m_justMyCodeStepInto, isUserFile)) {
    case JustMyCode::Next::ReturnFromHelper:
        m_inferiorRunning = true;
        runCommand({"gu", NoFlags});
        return true;
    case JustMyCode::Next::StepOut:
        emit message("Just My Code: Stepping out to user code...", LogMisc);
        setJustMyCodeArmed(true);
        m_inferiorRunning = true;
        runCommand({"gu", NoFlags});
        return true;
    case JustMyCode::Next::StepAgain:
        m_inferiorRunning = true;
        runCommand({"t", NoFlags});
        return true;
    case JustMyCode::Next::Stop:
        break;
    }
    endJustMyCodeStep();
    return false;
}

void CdbImpl::endJustMyCodeStep()
{
    m_justMyCodeStepping = false;
    setJustMyCodeArmed(false);
}

// Clears the breakpoints on the nops of images that were unloaded, and ends a
// step that something else stopped. The engine resumes from some of those
// stops on its own, which must not leave the thread armed. A break-in of the
// engine's own is not one of them: the step goes on after it, and the
// breakpoints on the nops still end it.
void CdbImpl::updateJustMyCodeAtStop(const GdbMi &stopData, bool ownBreakIn)
{
    const QStringList forgotten = m_justMyCode.takeForgottenBreakpointIds();
    if (!forgotten.isEmpty()) {
        runCommand({"bc " + forgotten.join(' '), NoFlags});
        for (const QString &id : forgotten)
            m_internalBreakpointIds.remove(id);
    }
    if (m_justMyCodeStepping && !ownBreakIn && !m_justMyCode.isStepStop(stopData))
        endJustMyCodeStep();
}

void CdbImpl::adjustOperateByInstruction(bool operateByInstruction)
{
    if (m_lastOperateByInstruction == operateByInstruction)
        return;
    m_lastOperateByInstruction = operateByInstruction;
    runCommand({operateByInstruction ? QLatin1String("l-t") : QLatin1String("l+t"), NoFlags});
}

void CdbImpl::jumpToAddress(quint64 address, const Utils::FilePath &file, int line)
{
    const QLatin1String pcRegister(m_startData.inferiorWordWidth == 64 ? "rip" : "eip");
    runCommand({"r " + pcRegister + "=0x" + QString::number(address, 16), NoFlags});
    if (!file.isEmpty())
        emit locationChanged(file, line);
    emit inferiorEvent(InferiorEvent::SpontaneousStop);
}

constexpr int maxCdbCommandLength = 4096;

// Longer arguments go in pieces numbered down to 0, which the extension
// collects until the last one arrives. It skips the blanks in front of each
// piece, so no piece may start with one. cdb's limit is in bytes, so a piece
// is measured in UTF-8, which is never shorter than the process's encoding.
QString extensionCommandLines(const QString &prefix, int token, const QString &arguments)
{
    // " -t ", the token, '.', up to three digits of piece number, ' ' and '\n'.
    const qsizetype tokenLength = 4 + QString::number(token).size() + 1 + 3 + 1 + 1;
    const qsizetype maxPieceBytes = maxCdbCommandLength - prefix.size() - tokenLength;
    QStringList pieces;
    for (qsizetype pos = 0; pos < arguments.size(); ) {
        qsizetype end = pos;
        for (qsizetype bytes = 0; end < arguments.size(); ) {
            const char16_t c = arguments.at(end).unicode();
            const bool pair = QChar::isHighSurrogate(c) && end + 1 < arguments.size()
                              && arguments.at(end + 1).isLowSurrogate();
            const int size = pair ? 4 : c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
            if (bytes + size > maxPieceBytes)
                break;
            bytes += size;
            end += pair ? 2 : 1;
        }
        if (end < arguments.size()) {
            qsizetype cut = end;
            while (cut > pos && arguments.at(cut) == ' ')
                --cut;
            if (cut > pos && arguments.at(cut).isLowSurrogate())
                --cut;
            if (cut > pos)
                end = cut;
        }
        pieces.append(arguments.mid(pos, end - pos));
        pos = end;
    }
    if (pieces.isEmpty())
        pieces.append(QString());
    QString lines;
    qsizetype piece = pieces.size();
    for (const QString &text : std::as_const(pieces)) {
        lines += prefix + " -t " + QString::number(token) + '.' + QString::number(--piece)
                 + ' ' + text + '\n';
    }
    return lines;
}

void CdbImpl::runCommand(const DebuggerCommand &dbgCmd)
{
    if (!m_cdbProc.isRunning()) {
        if (!m_shuttingDown) {
            emit message("CdbImpl: dropping \"" + dbgCmd.function + "\", the session is gone.",
                         LogWarning);
        }
        return;
    }
    // A command written into a running session is executed by cdb at the next
    // stop, ahead of the engine's own handling of it. Interrupt and re-issue it
    // once the inferior is back.
    if (m_inferiorRunning && dbgCmd.flags != NoFlags) {
        m_deferredCommands.append(dbgCmd);
        if (!m_callbackStop) {
            m_callbackStop = true;
            interruptInferior();
        }
        restartWatchdog();
        return;
    }
    if (dbgCmd.flags & ScriptCommand) {
        // A dumper script talks to the QML service, and the service answers by
        // writing the global the message watch sits on and calling the hook the
        // message breakpoint sits in. Both would report our own traffic as a stop
        // of the inferior's, so keep them out of it for the round trip.
        // The same goes for the native call hook while a step has it armed.
        const QStringList messageIds(m_interpreterMessageIds.cbegin(),
                                     m_interpreterMessageIds.cend());
        const QStringList hookIds = m_nativeCallHookArmed
            ? QStringList(m_nativeCallHookIds.cbegin(), m_nativeCallHookIds.cend())
            : QStringList();
        for (const QString &id : messageIds + hookIds)
            runCommand({"bd" + id, NoFlags});
        const DebuggerCommand::Callback callback = dbgCmd.callback;
        const int flags = ExtensionCommand | (dbgCmd.flags & DebuggerCommand::Silent);
        DebuggerCommand scriptCmd("script", flags,
                                  [this, messageIds, hookIds, callback](const DebuggerResponse &r) {
            for (const QString &id : messageIds)
                runCommand({"be" + id, NoFlags});
            if (m_nativeCallHookArmed) {
                for (const QString &id : hookIds)
                    runCommand({"be" + id, NoFlags});
            }
            if (callback)
                callback(r);
        });
        scriptCmd.args = dbgCmd.args.isNull()
                       ? dbgCmd.function
                       : dbgCmd.function + '(' + dbgCmd.argsToPython() + ')';
        runCommand(scriptCmd);
        return;
    }
    QString fullCmd;
    if (dbgCmd.flags == NoFlags) {
        fullCmd = dbgCmd.function + '\n';
    } else if (dbgCmd.flags & BuiltinCommand) {
        const int token = ++m_nextCommandToken;
        m_commandForToken.insert(token, dbgCmd);
        fullCmd = ".echo \"" + m_tokenPrefix + QString::number(token) + "<\"\n"
                + dbgCmd.function + "\n"
                + ".echo \"" + m_tokenPrefix + QString::number(token) + ">\"\n";
    } else if (dbgCmd.flags & ExtensionCommand) {
        const int token = ++m_nextCommandToken;
        m_commandForToken.insert(token, dbgCmd);
        const QString prefix = m_extensionCommandPrefix + dbgCmd.function;
        const QString arguments = dbgCmd.args.isString() ? dbgCmd.args.toString() : QString();
        fullCmd = extensionCommandLines(prefix, token, arguments);
    }
    if (!(dbgCmd.flags & ExtensionCommand)
        && dbgCmd.function.toUtf8().size() + 1 > maxCdbCommandLength) {
        emit message(QString("CdbImpl: \"%1\" is longer than %2 bytes, cdb will likely "
                             "fail to execute it.")
                         .arg(dbgCmd.function.left(40), QString::number(maxCdbCommandLength)),
                     LogWarning);
    }
    if (!(dbgCmd.flags & DebuggerCommand::Silent))
        emit message(fullCmd.trimmed(), LogInput);
    m_cdbProc.write(fullCmd);
    restartWatchdog();
}

// Only commands carrying a token are waited for: cdb answers nothing for the
// rest, and a resumed inferior may keep it silent for as long as it likes.
void CdbImpl::restartWatchdog()
{
    if (m_startData.watchdogTimeout == std::chrono::seconds::zero())
        return;
    if (m_commandForToken.isEmpty() && m_deferredCommands.isEmpty())
        m_watchdog.stop();
    else
        m_watchdog.start();
}

} // namespace Debugger::Internal
