// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "../debuggerengineinterface.h"

#include <utils/aspects.h>
#include <utils/commandline.h>
#include <utils/filepath.h>
#include <utils/processinterface.h>

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace Debugger::Internal {

// Where a debug adapter is, and how to reach it.
class DEBUGGER_EXPORT DapAdapterDescriptor
{
public:
    enum class Kind { Executable, Server, Pipe };

    Kind kind = Kind::Executable;
    // Executable: what to run, and the environment to run it in.
    Utils::CommandLine command;
    Utils::ProcessRunData runData;
    // Server: where it is already listening.
    QString host;
    quint16 port = 0;
    // Pipe: the local socket or named pipe it is already listening on.
    QString pipePath;
};

class DEBUGGER_EXPORT BridgeStartData
{
public:
    QStringList startupArguments;
    QString bridgeModule;
    QString serverCall;
};

DEBUGGER_EXPORT BridgeStartData dapHostRecipe(bool loadInitFile);

// How a gdb is started as a debug adapter: the interpreter it is to speak, and
// whether it reads the init file in the user's home before it starts speaking
// it.
DEBUGGER_EXPORT Utils::CommandLine gdbAdapterRecipe(const Utils::FilePath &gdb,
                                                    bool loadInitFile);

// What a backend speaking a DAP-shaped protocol is started with.
// A way to the adapter for whoever asked for the session. The backend fills
// this in as the session comes up and empties it when the session is over, so
// a caller holding the channel can tell whether there is anything to ask.
class DEBUGGER_EXPORT DapSessionChannel
{
public:
    using Answer = std::function<void(const Utils::Result<QJsonObject> &body)>;
    // Requests only the adapter itself defines. An extension asks its own
    // adapter things the protocol does not cover - cortex-debug asks for the
    // arguments its session was launched with, before it does anything else.
    using Sender = std::function<void(const QString &command, const QJsonObject &arguments,
                                      const Answer &answer)>;
    Sender send;

    // Set by the caller: the session is up - the adapter has accepted the
    // launch and can be asked things - or it ended before it ever was. Only
    // then is there a session to announce; an adapter told about it earlier
    // answers out of an empty state.
    std::function<void(bool running)> reportRunning;

    // Where the program stopped, and in which frame, so a follower can ask
    // the adapter about that frame. A frame below zero says it runs again.
    std::function<void(int frameId, const Utils::FilePath &file, int line)> reportStopped;

    // An event only the adapter itself defines, as it sent it. An adapter may
    // hold its launch back until the extension it was written for answered one.
    std::function<void(const QString &event, const QJsonObject &body)> reportEvent;

    // What the adapter puts out, as it put it out. An adapter may say there
    // what it has no event of its own for.
    std::function<void(const QString &category, const QString &output)> reportOutput;
};

class DEBUGGER_EXPORT DapStartData
{
public:
    // An adapter someone else provides, spoken to in stock DAP.
    DapAdapterDescriptor adapter;
    // Filled in by whoever wants to follow the session and reach its adapter.
    std::shared_ptr<DapSessionChannel> channel;
    // What to call ourselves in the initialize request.
    QString adapterId = "qtcreator";
    // The launch or attach body. It follows the adapter's own schema, so it is
    // passed through untouched.
    QJsonObject configuration;
    bool attach = false;
    // Whether the launch goes out as soon as the adapter answered the
    // initialize request, as VS Code sends it, rather than once the adapter
    // said it is initialized. An adapter that sets its session up in the
    // launch is only initialized by it. Attaching always waits.
    bool launchBeforeInitialized = false;

    // A host of Qt Creator's own, with the Qt dumpers behind it.
    Utils::ProcessRunData debuggerRunData;
    InferiorStartData inferiorStartData;
    Utils::FilePath dumperScriptsDir;
    BridgeStartData bridgeStartData;
    Utils::FilePaths extraDumperFiles;
    QStringList extraDumperCommands;
    DebuggerUserCommands userCommands;
    Utils::FilePath sysroot;
    // Somebody else to run the debugger as, "root" for instance.
    QString runAsUser;
    QList<QPair<QString, QString>> sourcePathMap;
    Utils::FilePaths sourceDirectories;
    // Where the separately built debug information is, and where the libraries
    // a remote target reports are to be found on this machine.
    Utils::FilePath debugInfoLocation;
    Utils::FilePaths solibSearchPath;
    // Unset leaves whatever the debugger itself defaults to in place.
    std::optional<bool> useDebugInfoD;
    // Whether the inferior keeps the Windows debug heap. Unset where there is
    // no such heap to keep, which is anywhere but Windows.
    Utils::TriState enableHeapDebugging;
    bool breakOnMain = false;
    // Which symbol main() is: a Windows Qt application without a terminal
    // enters through qMain(), the C runtime's main() being Qt's own.
    QString mainFunctionName = "main";
    // Break before abort(), qWarning() and qFatal() rather than in them.
    bool breakOnAbort = false;
    bool breakOnWarning = false;
    bool breakOnFatal = false;
    bool breakOnSanitizer = false;
    bool continueAfterAttach = false;
    bool continueInsteadOfRun = false;
    // Shutting a debug monitor (gdbserver --multi) down with the session.
    bool exitMonitorAtClose = false;
    // Whether the debugger's own dumpers are used beside the Qt ones, whether
    // its symbol index cache is, and whether a fork is followed rather than
    // detached from.
    bool loadSystemDumpers = false;
    bool useIndexCache = false;
    bool multiInferior = false;
    // Whether every command's turnaround goes into the log.
    bool logTimeStamps = false;
    bool nativeMixedDebugging = false;
    // Whether a tracepoint is the dumpers' own rather than the debugger's.
    bool pseudoTracepoints = false;
    bool skipKnownFrames = false;
    // How long a request may go unanswered before the user is told. Zero
    // leaves the debugger unwatched.
    std::chrono::seconds watchdogTimeout{0};
    // Dumper context the interface's RefreshRequest does not carry.
    int qtVersion = 0;
    QString qtNamespace;
};

} // namespace Debugger::Internal
