// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "harmonyosdebugsupport.h"

#include "harmonyosconfigurations.h"
#include "harmonyosconstants.h"
#include "harmonyosdeploystep.h"
#include "harmonyosdevice.h"
#include "harmonyosrunconfiguration.h"
#include "harmonyossdk.h"
#include "harmonyossettings.h"
#include "harmonyostr.h"

#include <coreplugin/icore.h>

#include <debugger/debuggerruncontrol.h>

#include <projectexplorer/abi.h>
#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/buildstep.h>
#include <projectexplorer/buildsteplist.h>
#include <projectexplorer/deployconfiguration.h>
#include <projectexplorer/kitaspect.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/runcontrol.h>
#include <projectexplorer/toolchainkitaspect.h>

#include <qtsupport/qtkitaspect.h>

#include <utils/environment.h>
#include <utils/qtcprocess.h>

#include <QtTaskTree/qbarriertask.h>
#include <QtTaskTree/qconditional.h>
#include <QtTaskTree/qtcpsocketwrappertask.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QPointer>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>

#ifdef WITH_TESTS
#include <QTest>
#endif

using namespace std::chrono_literals;

using namespace Debugger;
using namespace ProjectExplorer;
using namespace QtTaskTree;
using namespace Utils;

namespace HarmonyOs::Internal {

// The device refuses to let anything be launched under a debugger, so the
// application starts the debug server itself and this attaches to it.
static DebuggerRunParameters debuggerRunParameters(RunControl *runControl)
{
    DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl);
    rp.setStartMode(AttachToRemoteServer);
    rp.setSkipDebugServer(true);
    // The application starts a platform, not a bare server, so that the debugger can ask
    // it what the process has mapped: nothing else on this device can say.
    rp.setLldbPlatform("remote-ohos");
    rp.setUseContinueInsteadOfRun(true);
    rp.setRestartByRerun(true);
    rp.setRemoteChannel(QString("127.0.0.1:%1").arg(Constants::HARMONYOS_DEBUG_PORT));

    if (BuildConfiguration * const bc = runControl->buildConfiguration()) {
        // The application is a module the platform loads, so that is where its symbols are.
        const FilePath application
            = bc->buildDirectory().pathAppended("lib" + bc->activeBuildKey() + ".so");
        if (application.exists()) {
            rp.setInferiorExecutable(application);
            rp.setSymbolFile(application);
        }

        FilePaths solibSearchPath = {bc->buildDirectory(),
                                     generatedProjectDir(bc->buildDirectory(),
                                                         bc->activeBuildKey())
                                         .pathAppended("entry/libs/arm64-v8a")};
        if (QtSupport::QtVersion * const qt = QtSupport::QtKitAspect::qtVersion(runControl->kit()))
            solibSearchPath.append(qt->qtSoPaths());
        FilePath::removeDuplicates(solibSearchPath);
        rp.setSolibSearchPath(solibSearchPath);
    }
    return rp;
}

// What the target already has under the same file name, a dependency of the application or
// a copy behind a symbolic link, makes a module ambiguous to the command line. The bridge
// keeps the module it added.
static QString placeModuleCommand(const FilePath &file, const QString &slide)
{
    QString path = file.path();
    path.replace('\\', "\\\\").replace('"', "\\\"");
    return QString("script lldb.theDumper.placeModule(\"%1\", %2)").arg(path, slide);
}

static void reportApplicationKeepsRunning(RunControl *runControl)
{
    runControl->postMessage(Tr::tr("The application keeps running. Stop ends it."),
                            NormalMessageFormat);
}

// Once released, the application outlives a Detach: this never finishes, so only the run
// ends the group. A debugger that ends before the release or with the application ends
// the run.
static ExecutableItem runOnAfterRelease(RunControl *runControl, const Storage<RunnerHold> &hold)
{
    return QBarrierTask([runControl, hold](QBarrier &) {
        if (!hold->released || hold->ended)
            return SetupResult::StopWithError;
        reportApplicationKeepsRunning(runControl);
        return SetupResult::Continue;
    });
}

// Running without installing, the process is the runner's, and the application and its Qt
// are mapped into anonymous memory, where the debugger cannot see them. The runner reports
// where it put them and holds before anything of the application runs.
static Group runnerDebugRecipe(RunControl *runControl,
                               const std::function<CommandLine(const QStringList &)> &command)
{
    DebuggerRunParameters rp = debuggerRunParameters(runControl);
    rp.setCloseMode(KillAtClose);
    // The runner and its shim are mapped from files, and these are their local copies.
    FilePaths solibSearchPath = rp.solibSearchPath();
    solibSearchPath.append(Core::ICore::userResourcePath("harmonyos"));
    rp.setSolibSearchPath(solibSearchPath);

    const Storage<RunnerHold> hold;
    const auto kicker = [runControl, hold](const QStoredBarrier &held) {
        return deviceRunRecipe(runControl, RunnerDebugging{hold, held});
    };

    const auto onListeningSetup = [command](Process &process) {
        process.setCommand(command({"shell", "netstat", "-ln"}));
        Sdk::setupHdcProcess(process);
    };
    const auto onListeningDone = [](const Process &process) {
        const QString port = QString(":%1").arg(Constants::HARMONYOS_DEBUG_PORT);
        const QStringList lines = process.cleanedStdOut().split('\n', Qt::SkipEmptyParts);
        for (const QString &line : lines) {
            if (line.contains(port) && line.contains("LISTEN"))
                return toDoneResult(true);
        }
        return toDoneResult(false);
    };

    const QString forward = QString("tcp:%1").arg(Constants::HARMONYOS_DEBUG_PORT);
    const auto onForwardSetup = [command, forward](Process &process) {
        process.setCommand(command({"fport", forward, forward}));
        Sdk::setupHdcProcess(process);
    };
    const auto onForwardDone = [runControl](const Process &process) {
        if (process.allOutput().contains("[Fail]")) {
            runControl->postMessage(process.allOutput().trimmed(), ErrorMessageFormat);
            return false;
        }
        return true;
    };

    const auto modifier = [hold](DebuggerRunParameters &rp) {
        rp.setAttachPid(ProcessHandle(hold->pid));
        QStringList commands;
        for (const auto &[file, slide] : std::as_const(hold->slides))
            commands.append(placeModuleCommand(file, slide));
        rp.setCommandsAfterConnect(commands.join('\n'));
    };

    return Group {
        hold,
        When (kicker, WorkflowPolicy::StopOnSuccessOrError) >> Do {
            Group {
                Group {
                    Forever {
                        stopOnSuccess,
                        ProcessTask(onListeningSetup, onListeningDone),
                        timeoutTask(500ms)
                    }.withTimeout(30s),
                    onGroupDone([runControl](DoneWith result) {
                        if (result != DoneWith::Success) {
                            runControl->postMessage(
                                Tr::tr("The runner did not start a debug server on port %1.")
                                    .arg(Constants::HARMONYOS_DEBUG_PORT),
                                ErrorMessageFormat);
                        }
                    })
                },
                ProcessTask(onForwardSetup, onForwardDone),
                debuggerRecipe(runControl, rp, modifier),
                onGroupDone([command, forward] {
                    Process::startDetached(command({"fport", "rm", forward, forward}));
                })
            },
            runOnAfterRelease(runControl, hold)
        }
    };
}

// A forward outlives the run that made it when Qt Creator does not get to clean up, and the
// port on the device is the one the library was built to ask, so a leftover has to go
// before this run can claim it. Which host port it points at is only in the list.
static Group dropStaleGateRecipe(const HdcCommand &command)
{
    const Storage<QString> staleStorage;

    const auto onGateListSetup = [command](Process &process) {
        process.setCommand(command({"fport", "ls"}));
        Sdk::setupHdcProcess(process);
    };
    const auto onGateListDone = [staleStorage](const Process &process) {
        const QString gate = QString("tcp:%1").arg(Constants::HARMONYOS_GATE_PORT);
        const QStringList lines = process.cleanedStdOut().split('\n', Qt::SkipEmptyParts);
        for (const QString &line : lines) {
            if (!line.contains("[Reverse]"))
                continue;
            const QStringList fields = line.simplified().split(' ');
            const qsizetype at = fields.indexOf(gate);
            if (at >= 0 && at + 1 < fields.size())
                *staleStorage = fields.at(at + 1);
        }
    };
    const auto onGateDropSetup = [command, staleStorage](Process &process) {
        if (staleStorage->isEmpty())
            return SetupResult::StopWithSuccess;
        const QString gate = QString("tcp:%1").arg(Constants::HARMONYOS_GATE_PORT);
        process.setCommand(command({"fport", "rm", gate, *staleStorage}));
        Sdk::setupHdcProcess(process);
        return SetupResult::Continue;
    };

    return Group {
        finishAllAndSuccess,
        staleStorage,
        ProcessTask(onGateListSetup, onGateListDone),
        ProcessTask(onGateDropSetup)
    };
}

static ExecutableItem waitForPidTask(const HdcCommand &command, const QString &bundle,
                                     const Storage<QString> &pidStorage)
{
    const auto storePid = [pidStorage](const QString &pid) {
        *pidStorage = pid;
        return !pid.isEmpty();
    };
    return Forever {
        stopOnSuccess,
        pidOfTask(command, bundle, storePid),
        timeoutTask(500ms)
    }.withTimeout(10s);
}

// A detached application keeps running, as on the desktop.
static Group keepsRunningRecipe(RunControl *runControl, const HdcCommand &command,
                                const QString &bundle, const Storage<QString> &pidStorage)
{
    const Storage<bool> keptRunning;
    const auto onRunning = [runControl, keptRunning] {
        *keptRunning = true;
        reportApplicationKeepsRunning(runControl);
    };
    // One that ended under the debugger had its end reported by the debugger.
    const auto onGone = [runControl, bundle, keptRunning] {
        if (*keptRunning)
            reportApplicationEnded(runControl, bundle);
    };
    return Group {
        keptRunning,
        untilApplicationGone(runControl, command, bundle, pidStorage, onRunning),
        QSyncTask(onGone)
    }.withCancel(runControl->canceler(), {forceStopTask(command, bundle)});
}

const std::chrono::milliseconds applicationEndGrace = 2s;
const std::chrono::milliseconds debuggerStopTimeout = 3s;

static Group endingWithApplicationRecipe(
    const ExecutableItem &debugger,
    const ExecutableItem &stopRequested,
    const ExecutableItem &untilGone,
    const ExecutableItem &deviceAnswers,
    const ExecutableItem &stillGone,
    const std::function<void()> &onEnded,
    const std::function<void()> &onStopForced,
    std::chrono::milliseconds grace,
    std::chrono::milliseconds stopTimeout)
{
    const Storage<bool> stopping;
    const Storage<bool> deviceLost;
    const ExecutableItem untilDeviceAnswers = Forever {
        stopOnSuccess,
        deviceAnswers,
        timeoutTask(grace)
    };
    const auto onGone = [stopping, onEnded] {
        if (!*stopping)
            onEnded();
    };
    return Group {
        parallel,
        stopOnSuccessOrError,
        stopping,
        deviceLost,
        debugger,
        Group {
            stopRequested,
            QSyncTask([stopping] { *stopping = true; }),
            Forever {
                stopOnSuccess,
                QSyncTask([deviceLost] { return *deviceLost; }),
                timeoutTask(grace)
            },
            timeoutTask(stopTimeout, DoneResult::Success),
            QSyncTask(onStopForced),
            errorItem
        },
        Group {
            Forever {
                stopOnSuccess,
                Group {
                    untilGone || Group {
                        QSyncTask([deviceLost] { *deviceLost = true; }),
                        untilDeviceAnswers,
                        QSyncTask([deviceLost] { *deviceLost = false; })
                    },
                    timeoutTask(grace, DoneResult::Success),
                    stillGone
                }
            },
            QSyncTask(onGone),
            timeoutTask(stopTimeout, DoneResult::Success)
        }
    };
}

static ExecutableItem stopRequestTask(RunControl *runControl)
{
    return QBarrierTask([runControl](QBarrier &barrier) {
        QObject::connect(
            runControl,
            &RunControl::canceled,
            &barrier,
            &QBarrier::advance,
            Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
    });
}

static Group watchedDebuggerRecipe(
    RunControl *runControl,
    const HdcCommand &command,
    const QString &bundle,
    const Storage<QString> &pidStorage,
    const ExecutableItem &debugger)
{
    const auto isStillGone = [pidStorage](const QString &output) {
        return applicationState(output, *pidStorage) == ApplicationState::Ended;
    };
    const auto isAnswer = [pidStorage](const QString &output) {
        return applicationState(output, *pidStorage) != ApplicationState::Unknown;
    };
    const auto onEnded = [runControl, bundle] {
        reportApplicationEnded(runControl, bundle);
        runControl->initiateStop();
    };
    const auto onStopForced = [runControl] {
        runControl->postMessage(
            Tr::tr("Stopping the debugging session because the device does not answer."),
            NormalMessageFormat);
    };
    return endingWithApplicationRecipe(
        debugger,
        stopRequestTask(runControl),
        untilApplicationGone(runControl, command, bundle, pidStorage),
        pidOfProcessTask(command, bundle, isAnswer),
        pidOfProcessTask(command, bundle, isStillGone),
        onEnded,
        onStopForced,
        applicationEndGrace,
        debuggerStopTimeout);
}

// hdc exits with 0 whatever happened, so what it prints is what tells. A command on the
// device that prints nothing when it works has nothing expected of it.
static Result<> checkHdcAnswer(const QString &output, const QString &expected)
{
    const QString answer = output.trimmed();
    if (expected.isEmpty() ? answer.isEmpty() : answer.contains(expected))
        return ResultOk;
    return ResultError(answer.isEmpty() ? Tr::tr("The device did not answer.") : answer);
}

// The failure message takes the answer as %1.
static ExecutableItem checkedHdcTask(RunControl *runControl,
                                     const HdcCommand &command,
                                     const std::function<QStringList()> &arguments,
                                     const QString &expected,
                                     const QString &failure)
{
    const auto onSetup = [command, arguments](Process &process) {
        process.setCommand(command(arguments()));
        Sdk::setupHdcProcess(process);
    };
    const auto onDone = [runControl, expected, failure](const Process &process, DoneWith result) {
        if (result == DoneWith::Cancel)
            return false;
        Result<> answer = checkHdcAnswer(process.allOutput(), expected);
        if (result != DoneWith::Success)
            answer = ResultError(process.exitMessage());
        if (!answer)
            runControl->postMessage(failure.arg(answer.error()), ErrorMessageFormat);
        return bool(answer);
    };
    return ProcessTask(onSetup, onDone);
}

// The debug server the system starts in the application's context. A server ends after its
// one connection, so each run names its own socket.
class PlatformServer
{
public:
    // "aa process" runs a debug command from below /data/local/tmp/debugserver only.
    QString directory() const { return "/data/local/tmp/debugserver/qtcreator-debug"; }
    QString path() const { return directory() + "/lldb-server"; }
    QString listenCommand() const
    {
        return QString("%1 platform --listen unix-abstract://%2").arg(path(), socketName());
    }
    QString channel() const { return "unix-abstract-connect://" + socketName(); }
    QString forward() const { return "localabstract:" + socketName(); }

    QString bundle;
    QString socket;
    QElapsedTimer started;

private:
    QString socketName() const { return '/' + bundle + '/' + socket; }
};

// The ArkTS debugger of the application, which holds an application started for debugging
// until it is told to let go.
static QString arkDebuggerSocket(const QString &pid)
{
    return QString("ark:%1@Debugger").arg(pid);
}

// Where the bridge finds the ArkTS debugger. It is known before anything connects, so the
// application is let go also when the debugger cannot attach.
const char arkPortVariable[] = "QTC_HARMONYOS_ARK_PORT";

// What hdc answers a forward it made.
const char forwardAnswer[] = "Forwardport result:OK";

static int freeLocalPort()
{
    QTcpServer server;
    return server.listen(QHostAddress::LocalHost) ? server.serverPort() : 0;
}

static ExecutableItem freeLocalPortTask(RunControl *runControl, const Storage<int> &portStorage)
{
    return QSyncTask([runControl, portStorage] {
        *portStorage = freeLocalPort();
        if (*portStorage == 0) {
            runControl->postMessage(Tr::tr("Could not find a free local port."),
                                    ErrorMessageFormat);
        }
        return *portStorage != 0;
    });
}

// Started as DevEco Studio starts it, the application waits before any of its code runs,
// and the system starts a debug server beside it. On a user build of the system only the
// server of the SDK may trace it. Only arm64 devices are debugged this way.
static bool usesPlatformDebugStart(const FilePath &platformServer, const Abi &abi,
                                   bool gateRequested)
{
    return !gateRequested && !platformServer.isEmpty() && ohosAbiName(abi) == "arm64-v8a";
}

bool usesPlatformDebugStart(const Kit *kit)
{
    return usesPlatformDebugStart(
        Sdk::platformDebugServer(settings().sdkLocation()),
        ToolchainKitAspect::targetAbi(kit),
        Utils::qtcEnvironmentVariableIsSet("QTC_HARMONYOS_GATE_DEBUG"));
}

// Holds a connection to the forward open a moment, so that hdc gets to connect it on the
// device before it is closed. hdc closes it at once while nothing listens there.
static Group heldConnectionTask(const Storage<int> &portStorage)
{
    const auto onConnectSetup = [portStorage](QTcpSocketWrapper &socket) {
        socket.setAddress(QHostAddress(QHostAddress::LocalHost));
        socket.setPort(*portStorage);
    };
    return Group {
        parallel,
        stopOnSuccessOrError,
        timeoutTask(500ms, DoneResult::Success),
        QTcpSocketWrapperTask(onConnectSetup)
    };
}

// Nothing but a connection ends a server, not even the end of the application, so every
// run that started one gives it one. A server that served the debugger is gone already.
static Group endUnusedServerRecipe(RunControl *runControl,
                                   const HdcCommand &command,
                                   const Storage<PlatformServer> &serverStorage)
{
    const Storage<int> portStorage;

    const auto onForwardSetup = [command, serverStorage, portStorage](Process &process) {
        process.setCommand(command({"fport", QString("tcp:%1").arg(*portStorage),
                                    serverStorage->forward()}));
        Sdk::setupHdcProcess(process);
    };
    const auto onForwardDone = [](const Process &process) {
        return bool(checkHdcAnswer(process.allOutput(), forwardAnswer));
    };
    // A server started a moment ago may not listen yet.
    const auto isLate = [serverStorage] { return serverStorage->started.hasExpired(2000); };

    return Group {
        portStorage,
        onGroupSetup([serverStorage] {
            return serverStorage->socket.isEmpty() ? SetupResult::StopWithSuccess
                                                   : SetupResult::Continue;
        }),
        freeLocalPortTask(runControl, portStorage),
        ProcessTask(onForwardSetup, onForwardDone),
        Forever {
            stopOnSuccess,
            heldConnectionTask(portStorage),
            QSyncTask(isLate),
            timeoutTask(250ms)
        },
        onGroupDone([command, serverStorage, portStorage] {
            if (*portStorage != 0) {
                Process::startDetached(command({"fport", "rm",
                                                QString("tcp:%1").arg(*portStorage),
                                                serverStorage->forward()}));
            }
        })
    } || successItem;
}

// "aa dump -a" lists an application that waits for its debugger with a mission whose
// ability is in state INITIAL.
static bool isHeldForDebugger(const QString &dump, const QString &bundle)
{
    const QString mission = QString("mission name #[#%1:").arg(bundle);
    bool inMission = false;
    for (const QString &line : dump.split('\n')) {
        const QString field = line.trimmed();
        if (field.startsWith("Mission ID #") || field.startsWith('}'))
            inMission = field.contains(mission);
        else if (inMission && field.startsWith("state #"))
            return field.startsWith("state #INITIAL ");
    }
    return false;
}

// Only the debugger lets the application go, so one that ends before it does, killed or
// crashed, leaves the application waiting without a window.
static Group stopHeldApplicationRecipe(RunControl *runControl,
                                       const HdcCommand &command,
                                       const QString &bundle)
{
    const auto onDumpSetup = [command](Process &process) {
        process.setCommand(command({"shell", "aa", "dump", "-a"}));
        Sdk::setupHdcProcess(process);
    };
    const auto onDumpDone = [bundle](const Process &process) {
        return !isHeldForDebugger(process.cleanedStdOut(), bundle);
    };
    const auto onStopped = [runControl] {
        runControl->postMessage(Tr::tr("The debugger ended before the application started "
                                       "running. The application was stopped."),
                                ErrorMessageFormat);
    };

    // One that was let go a moment ago is still on its way out of the wait, so the last look
    // decides, and a look that fails stops nothing.
    return Group {
        Forever {
            stopOnSuccess,
            ProcessTask(onDumpSetup, onDumpDone),
            timeoutTask(500ms)
        }.withTimeout(3s) || ProcessTask(onDumpSetup, onDumpDone) || Group {
            forceStopTask(command, bundle),
            QSyncTask(onStopped),
            errorItem
        }
    }.withCancel(runControl->canceler(), {forceStopTask(command, bundle)});
}

// The platform's own debug start: "aa start -D" holds the application in its ArkTS runtime,
// before Qt is loaded, "aa process -D" starts the server in its context, and the debugger
// lets the application go through the ArkTS debugger once it is attached.
static Group platformDebugRecipe(RunControl *runControl,
                                 const HdcCommand &command,
                                 const QString &serial,
                                 const QString &bundle,
                                 const FilePath &localServer)
{
    const Storage<PlatformServer> serverStorage(bundle);
    const Storage<QString> pidStorage;
    const Storage<int> arkPortStorage;

    const QString copyFailure = Tr::tr("Could not copy the debug server to the device: %1");
    const auto makeDirectory = [serverStorage] {
        return QStringList{"shell", "mkdir", "-p", serverStorage->directory(),
                           "&&", "rm", "-f", serverStorage->path()};
    };
    const auto sendServer = [serverStorage, localServer] {
        return QStringList{"file", "send", localServer.nativePath(), serverStorage->path()};
    };
    const auto makeExecutable = [serverStorage] {
        return QStringList{"shell", "chmod", "755", serverStorage->path()};
    };

    const auto startForDebugging = [bundle] {
        return QStringList{"shell", "aa", "start",
                           "-a", Constants::HARMONYOS_ABILITY_NAME,
                           "-b", bundle,
                           "-m", Constants::HARMONYOS_MODULE_NAME,
                           "-D"};
    };

    const auto startServer = [serverStorage] {
        serverStorage->started.start();
        serverStorage->socket = QString("qtc-%1.sock").arg(QDateTime::currentMSecsSinceEpoch());
        return QStringList{"shell", "aa", "process",
                           "-a", Constants::HARMONYOS_ABILITY_NAME,
                           "-b", serverStorage->bundle,
                           "-m", Constants::HARMONYOS_MODULE_NAME,
                           // hdc quotes an argument that has spaces.
                           "-D", serverStorage->listenCommand()};
    };

    const auto forwardArk = [arkPortStorage, pidStorage] {
        return QStringList{"fport", QString("tcp:%1").arg(*arkPortStorage),
                           arkDebuggerSocket(*pidStorage)};
    };

    DebuggerRunParameters rp = debuggerRunParameters(runControl);
    if (!serial.isEmpty())
        rp.modifyDebuggerEnvironment({{"HDC_UTID", serial}});
    const auto modifier = [serverStorage, pidStorage, arkPortStorage](
                              DebuggerRunParameters &parameters) {
        parameters.setAttachPid(ProcessHandle(pidStorage->toLongLong()));
        parameters.setRemoteChannel(serverStorage->channel());
        parameters.modifyDebuggerEnvironment(
            {{arkPortVariable, QString::number(*arkPortStorage)}});
    };

    return Group {
        serverStorage,
        pidStorage,
        arkPortStorage,
        Group {
            continueOnError,
            Group {
                Group {
                    // A leftover gate would hold a debug build that carries the library for it.
                    dropStaleGateRecipe(command),
                    // An application that still runs is brought to the front rather than
                    // started again.
                    forceStopTask(command, bundle),
                    checkedHdcTask(runControl, command, makeDirectory, {}, copyFailure),
                    checkedHdcTask(runControl, command, sendServer, "FileTransfer finish",
                                   copyFailure),
                    checkedHdcTask(runControl, command, makeExecutable, {}, copyFailure),
                    checkedHdcTask(runControl, command, startForDebugging,
                                   "start ability successfully",
                                   Tr::tr("Could not start the application for debugging: %1")),
                    Group {
                        waitForPidTask(command, bundle, pidStorage),
                        onGroupDone([runControl] {
                            runControl->postMessage(Tr::tr("The application did not start."),
                                                    ErrorMessageFormat);
                        }, CallDoneFlag::OnError)
                    },
                    checkedHdcTask(runControl, command, startServer,
                                   "start native process successfully",
                                   Tr::tr("Could not start the debug server on the device: %1")),
                    freeLocalPortTask(runControl, arkPortStorage),
                    checkedHdcTask(runControl, command, forwardArk, forwardAnswer,
                                   Tr::tr("Could not forward the ArkTS debugger: %1"))
                }.withCancel(runControl->canceler()),
                watchedDebuggerRecipe(
                    runControl,
                    command,
                    bundle,
                    pidStorage,
                    debuggerRecipe(runControl, rp, modifier)),
                onGroupDone([command, pidStorage, arkPortStorage] {
                    if (*arkPortStorage != 0) {
                        Process::startDetached(command({"fport", "rm",
                                                        QString("tcp:%1").arg(*arkPortStorage),
                                                        arkDebuggerSocket(*pidStorage)}));
                    }
                })
            },
            endUnusedServerRecipe(runControl, command, serverStorage)
        } || Group {
            forceStopTask(command, bundle),
            errorItem
        },
        stopHeldApplicationRecipe(runControl, command, bundle),
        keepsRunningRecipe(runControl, command, bundle, pidStorage)
    };
}

class HarmonyOsDebugWorkerFactory final : public RunWorkerFactory
{
public:
    HarmonyOsDebugWorkerFactory()
    {
        setId("HarmonyOsDebugWorkerFactory");
        setRecipeProducer([](RunControl *runControl) -> Group {
            const FilePath hdc = Sdk::hdcCommand(settings().sdkLocation());
            if (hdc.isEmpty()) {
                return runControl->errorTask(
                    Tr::tr("No HarmonyOS SDK is configured; cannot debug on the device."));
            }

            QString serial;
            if (auto device = std::dynamic_pointer_cast<const HarmonyOsDevice>(runControl->device()))
                serial = device->serialNumber();

            const auto command = [hdc, serial](const QStringList &args) {
                CommandLine cmd{hdc};
                if (!serial.isEmpty())
                    cmd.addArgs({"-t", serial});
                cmd.addArgs(args);
                return cmd;
            };

            if (settings().runWithoutInstalling())
                return runnerDebugRecipe(runControl, command);

            BuildConfiguration * const bc = runControl->buildConfiguration();
            QTC_ASSERT(bc, return runControl->errorTask(
                                Tr::tr("No build configuration; cannot debug on the device.")));
            const QString bundle = bundleName(bc->buildDirectory(), bc->activeBuildKey());
            if (bundle.isEmpty()) {
                return runControl->errorTask(
                    Tr::tr("Could not determine the application bundle name. "
                           "Build and deploy the package first."));
            }

            // The start through the application's own library stays available to compare.
            const bool gateRequested
                = Utils::qtcEnvironmentVariableIsSet("QTC_HARMONYOS_GATE_DEBUG");
            const FilePath platformServer = Sdk::platformDebugServer(settings().sdkLocation());
            if (usesPlatformDebugStart(platformServer,
                                       ToolchainKitAspect::targetAbi(runControl->kit()),
                                       gateRequested)) {
                return platformDebugRecipe(runControl, command, serial, bundle, platformServer);
            }

            const DeployConfiguration *dc = bc->activeDeployConfiguration();
            const BuildStep *packageStep = dc ? dc->stepList()->firstStepWithId(
                                                    Constants::HARMONYOS_PACKAGE_HAP_STEP_ID)
                                              : nullptr;
            if (bc->buildType() == BuildConfiguration::Debug && packageStep
                && packageStep->stepEnabled()) {
                const QString problem = gateDebugServerProblem(
                    Sdk::lldbServerForDevice(settings().sdkLocation()),
                    generatedProjectDir(bc->buildDirectory(), bc->activeBuildKey()));
                if (!problem.isEmpty())
                    return runControl->errorTask(problem);
            }

            // Nothing starts the application in debug mode, and the debugger can only attach
            // once it runs and has started the server, so this launches it and waits for it.
            const Storage<QString> pidStorage;
            // How a launch is told it is being debugged. The library a debug build carries
            // asks the device's own loopback, because nothing reaches an application this
            // early: the framework passes no environment and the parameter store is
            // root-only. A reverse forward puts this server on the device's loopback, so a
            // connect that succeeds there is the answer.
            const Storage<std::unique_ptr<QTcpServer>> gateStorage;

            const auto openGate = [gateStorage] {
                auto server = std::make_unique<QTcpServer>();
                if (!server->listen(QHostAddress::LocalHost))
                    return false;
                QTcpServer * const gate = server.get();
                QObject::connect(gate, &QTcpServer::newConnection,
                                 gate, [gate] {
                    // The connect is the whole message; nothing is sent over it.
                    while (QTcpSocket * const socket = gate->nextPendingConnection())
                        socket->deleteLater();
                });
                *gateStorage = std::move(server);
                return true;
            };
            const auto onGateForwardSetup = [command, gateStorage](Process &process) {
                if (!*gateStorage)
                    return SetupResult::StopWithSuccess;
                process.setCommand(command({"rport",
                                            QString("tcp:%1").arg(Constants::HARMONYOS_GATE_PORT),
                                            QString("tcp:%1").arg((*gateStorage)->serverPort())}));
                Sdk::setupHdcProcess(process);
                return SetupResult::Continue;
            };
            const auto onGateForwardDone = [runControl](const Process &process) {
                // Without the gate the application does not wait, which only means that
                // the debugger arrives after it has started.
                if (process.allOutput().contains("[Fail]")) {
                    runControl->postMessage(
                        Tr::tr("Could not notify the device that the application is being "
                               "debugged: %1").arg(process.allOutput().trimmed()), ErrorMessageFormat);
                }
            };

            const auto onStartSetup = [command, bundle](Process &process) {
                const QString spec = QString("%1:%2").arg(Constants::HARMONYOS_DEBUG_PLUGIN)
                                         .arg(Constants::HARMONYOS_DEBUG_PORT);
                process.setCommand(command({"shell", "aa", "start",
                                            "-a", Constants::HARMONYOS_ABILITY_NAME,
                                            "-b", bundle,
                                            "-m", Constants::HARMONYOS_MODULE_NAME,
                                            "--ps", "io.qt.appArgsJson",
                                            // hdc runs this through a shell on the device,
                                            // which would eat the quotes JSON needs.
                                            QString(R"('["-plugin","%1"]')").arg(spec)}));
                Sdk::setupHdcProcess(process);
            };

            // The application starts the platform a little after its own process appears, and
            // attaching before it listens fails, so the port is waited for, not the process.
            const auto onListeningSetup = [command](Process &process) {
                process.setCommand(command({"shell", "netstat", "-ln"}));
                Sdk::setupHdcProcess(process);
            };
            const auto onListeningDone = [](const Process &process) {
                const QString port = QString(":%1").arg(Constants::HARMONYOS_DEBUG_PORT);
                const QStringList lines = process.cleanedStdOut().split('\n', Qt::SkipEmptyParts);
                for (const QString &line : lines) {
                    if (line.contains(port) && line.contains("LISTEN"))
                        return toDoneResult(true);
                }
                return toDoneResult(false);
            };

            const QString forward = QString("tcp:%1").arg(Constants::HARMONYOS_DEBUG_PORT);
            const auto onForwardSetup = [command, forward](Process &process) {
                process.setCommand(command({"fport", forward, forward}));
                Sdk::setupHdcProcess(process);
            };
            const auto onForwardDone = [runControl](const Process &process) {
                // hdc reports a refused forward in its output, not in its exit code.
                if (process.allOutput().contains("[Fail]")) {
                    runControl->postMessage(process.allOutput().trimmed(), ErrorMessageFormat);
                    return false;
                }
                return true;
            };

            // The engine attaches to a process, so it needs the pid the launch produced.
            const auto setAttachPid = [pidStorage](DebuggerRunParameters &rp) {
                rp.setAttachPid(ProcessHandle(pidStorage->toLongLong()));
            };

            const QString gate = QString("tcp:%1").arg(Constants::HARMONYOS_GATE_PORT);

            return Group {
                pidStorage,
                gateStorage,
                Group {
                    Group {
                        finishAllAndSuccess,
                        QSyncTask(openGate),
                        dropStaleGateRecipe(command),
                        ProcessTask(onGateForwardSetup, onGateForwardDone)
                    },
                    // An application that still runs is brought to the front rather than started
                    // again, and the debugger would attach to one that passed main() long ago.
                    forceStopTask(command, bundle),
                    ProcessTask(onStartSetup),
                    waitForPidTask(command, bundle, pidStorage),
                    Group {
                        Forever {
                            stopOnSuccess,
                            ProcessTask(onListeningSetup, onListeningDone),
                            timeoutTask(500ms)
                        }.withTimeout(30s),
                        onGroupDone([runControl](DoneWith result) {
                            if (result != DoneWith::Success) {
                                runControl->postMessage(
                                    Tr::tr("The application did not start a debug server on "
                                           "port %1.").arg(Constants::HARMONYOS_DEBUG_PORT),
                                    ErrorMessageFormat);
                            }
                        })
                    },
                    ProcessTask(onForwardSetup, onForwardDone),
                    watchedDebuggerRecipe(
                        runControl,
                        command,
                        bundle,
                        pidStorage,
                        debuggerRecipe(
                            runControl, debuggerRunParameters(runControl), setAttachPid)),
                    onGroupDone([command, forward, gate, gateStorage] {
                        Process::startDetached(command({"fport", "rm", forward, forward}));
                        if (*gateStorage) {
                            Process::startDetached(command(
                                {"fport", "rm", gate,
                                 QString("tcp:%1").arg((*gateStorage)->serverPort())}));
                        }
                    })
                } || (forceStopTask(command, bundle) && DoneResult::Error),
                keepsRunningRecipe(runControl, command, bundle, pidStorage)
            };
        });
        addSupportedRunMode(ProjectExplorer::Constants::DEBUG_RUN_MODE);
        addSupportedRunConfig(Constants::HARMONYOS_RUNCONFIG_ID);
        addSupportedDeviceType(Constants::HARMONYOS_DEVICE_TYPE);
    }
};

// A binary a project on the device built cannot be debugged where it runs: the terminal
// application that compiles it may not be traced at all, and Qt Creator may not execute a
// file it wrote itself. Inside Qt Creator's own application both are allowed, so a program
// from its package maps that binary into itself, and the server that traces it is started
// there as well.
class HostGate
{
public:
    std::unique_ptr<QTcpServer> server;
    std::unique_ptr<QTcpSocket> socket;
    QByteArray report;
    qint64 pid = 0;
    QString slide;
};

static Group hostRecipe(const QStoredBarrier &barrier, RunControl *runControl,
                        const Storage<HostGate> &gateStorage)
{
    const auto onGateSetup = [gateStorage, barrier, runControl] {
        HostGate * const gate = gateStorage.activeStorage();
        QBarrier * const reported = barrier.activeStorage();

        auto listener = new QTcpServer;
        gate->server.reset(listener);
        QObject::connect(listener, &QTcpServer::newConnection, listener,
                         [listener, gate, reported, runControl] {
            QTcpSocket * const socket = listener->nextPendingConnection();
            QTC_ASSERT(socket, return);
            listener->close();
            gate->socket.reset(socket);
            // Written once the debugger holds the process, which is when breakpoints in it
            // can be hit; until then the program waits on this connection.
            QObject::connect(runControl, &RunControl::started, socket, [gate] {
                gate->socket->write("g");
                gate->socket->flush();
            });
            QObject::connect(socket, &QIODevice::readyRead, socket, [gate, reported] {
                gate->report += gate->socket->readAll();
                if (!gate->report.contains('\n'))
                    return;
                static const QRegularExpression report("pid (\\d+) slide (0x[0-9a-f]+)");
                const QRegularExpressionMatch match = report.match(QString::fromLatin1(gate->report));
                if (!match.hasMatch())
                    return;
                gate->pid = match.captured(1).toLongLong();
                gate->slide = match.captured(2);
                reported->advance();
            });
        });
        // Any free port: the program is told which one, so nothing has to agree on it
        // beforehand, and two runs on one device do not collide.
        if (!listener->listen(QHostAddress::LocalHost)) {
            runControl->postMessage(
                Tr::tr("Cannot listen for the hosted binary: %1").arg(listener->errorString()),
                ErrorMessageFormat);
            return false;
        }
        listener->setMaxPendingConnections(1);
        return true;
    };

    const auto onServerSetup = [](Process &process) {
        // Without "--server" the server serves a single connection and exits, and the
        // probe below that waits for it to listen is that connection.
        process.setCommand({FilePath::fromString(Constants::HARMONYOS_DEBUG_SERVER_PATH),
                            {"platform", "--server", "--listen",
                             QString("*:%1").arg(Constants::HARMONYOS_DEBUG_PORT)}});
    };
    const auto onServerDone = [runControl](const Process &process) {
        runControl->postMessage(Tr::tr("The debug server stopped: %1")
                                    .arg(process.exitMessage()), ErrorMessageFormat);
    };

    // Attaching before the server listens fails, and it says nothing when it is ready.
    const auto isListening = [] {
        QTcpSocket socket;
        socket.connectToHost(QHostAddress::LocalHost, Constants::HARMONYOS_DEBUG_PORT);
        return socket.waitForConnected(50);
    };

    const auto onHostSetup = [runControl, gateStorage](Process &process) {
        setupHostedProcess(process, runControl, gateStorage->server->serverPort());
    };

    return Group {
        QSyncTask(onGateSetup),
        Group {
            parallel,
            ProcessTask(onServerSetup, onServerDone, CallDoneFlag::OnError),
            Group {
                Forever {
                    stopOnSuccess,
                    QSyncTask(isListening),
                    timeoutTask(100ms)
                }.withTimeout(10s),
                runControl->processTaskWithModifier(onHostSetup)
            }
        }
    };
}

static DebuggerRunParameters hostDebuggerRunParameters(RunControl *runControl)
{
    DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl);
    rp.setStartMode(AttachToRemoteServer);
    rp.setSkipDebugServer(true);
    rp.setCloseMode(KillAtClose);
    rp.setLldbPlatform("remote-ohos");
    rp.setUseContinueInsteadOfRun(true);
    rp.setRestartByRerun(true);
    rp.setContinueAfterAttach(false);
    rp.setRemoteChannel(QString("127.0.0.1:%1").arg(Constants::HARMONYOS_DEBUG_PORT));
    // The debugger runs where the terminal that built the binary does, which is not where
    // the process is, so the path is what both see and not a device path.
    rp.setSymbolFile(FilePath::fromString(rp.inferior().command.executable().path()));
    return rp;
}

// What the device built for the platform is a module, and only the runner gives it the
// application it needs to show a window. The runner shares the device's loopback, so its
// server needs no forward, and it reports the hold once that server listens.
static std::optional<Group> buildDeviceRunnerDebugRecipe(RunControl *runControl)
{
    if (!buildDeviceRunRecipe(runControl, {}))
        return {};
    const Storage<RunnerHold> hold;

    DebuggerRunParameters rp = debuggerRunParameters(runControl);
    rp.setCloseMode(KillAtClose);
    const auto modifier = [hold](DebuggerRunParameters &rp) {
        rp.setAttachPid(ProcessHandle(hold->pid));
        QStringList commands;
        for (const auto &[file, slide] : std::as_const(hold->slides))
            commands.append(placeModuleCommand(file, slide));
        rp.setCommandsAfterConnect(commands.join('\n'));
    };
    const auto kicker = [runControl, hold](const QStoredBarrier &held) {
        if (const std::optional<Group> recipe
            = buildDeviceRunRecipe(runControl, RunnerDebugging{hold, held})) {
            return *recipe;
        }
        return runControl->errorTask(Tr::tr("The application cannot be started for debugging."));
    };

    return Group {
        hold,
        When (kicker, WorkflowPolicy::StopOnSuccessOrError) >> Do {
            debuggerRecipe(runControl, rp, modifier),
            runOnAfterRelease(runControl, hold)
        }
    };
}

class GateLine
{
public:
    enum Kind { Unknown, Hello, Ready, Released, Error };

    Kind kind = Unknown;
    qint64 pid = 0;
    uint uid = 0;
    QString name;
    QString text;
};

static GateLine parseGateLine(const QByteArray &line)
{
    static const QRegularExpression hello("^hello pid (\\d+) uid (\\d+)(?: name (\\S+))?$");
    const QString text = QString::fromUtf8(line).trimmed();
    GateLine result;
    if (const QRegularExpressionMatch match = hello.match(text); match.hasMatch()) {
        result.kind = GateLine::Hello;
        result.pid = match.captured(1).toLongLong();
        result.uid = match.captured(2).toUInt();
        result.name = match.captured(3);
    } else if (text == "ready" || text.startsWith("ready ")) {
        result.kind = GateLine::Ready;
    } else if (text == "released") {
        result.kind = GateLine::Released;
    } else if (text.startsWith("error ")) {
        result.kind = GateLine::Error;
        result.text = text.mid(6);
    }
    return result;
}

static QList<QByteArray> takeGateLines(QByteArray &buffer)
{
    QList<QByteArray> lines;
    for (qsizetype end = buffer.indexOf('\n'); end >= 0; end = buffer.indexOf('\n')) {
        lines.append(buffer.left(end));
        buffer.remove(0, end + 1);
    }
    return lines;
}

static bool holdsLaunch(const GateLine &hello, uint ownUid, const QString &bundle, bool holding)
{
    return hello.kind == GateLine::Hello && hello.uid != ownUid && hello.name == bundle && !holding;
}

class GateEvents
{
public:
    std::function<void(qint64 pid)> held;
    std::function<void()> ready;
    std::function<void(const QString &text)> failed;
    std::function<void()> released;
};

class InstalledGate
{
public:
    Result<> open(quint16 port, uint ownUid, const QString &bundle, const GateEvents &events)
    {
        auto listener = new QTcpServer;
        server.reset(listener);
        QObject::connect(listener, &QTcpServer::newConnection, listener,
                         [this, listener, ownUid, bundle, events] {
            while (QTcpSocket * const socket = listener->nextPendingConnection())
                serve(socket, ownUid, bundle, events);
        });
        if (!listener->listen(QHostAddress::LocalHost, port)) {
            return ResultError(Tr::tr("Cannot listen on port %1 for the application: %2")
                                   .arg(port).arg(listener->errorString()));
        }
        return ResultOk;
    }

    std::unique_ptr<QTcpServer> server;
    QPointer<QTcpSocket> held;
    bool holding = false;
    bool ready = false;
    bool failed = false;
    bool canceled = false;

private:
    void post(const std::function<void()> &event)
    {
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [listener = QPointer<QTcpServer>(server.get()), event] {
                if (listener)
                    event();
            },
            Qt::QueuedConnection);
    }

    void serve(QTcpSocket *socket, uint ownUid, const QString &bundle, const GateEvents &events)
    {
        auto buffer = std::make_shared<QByteArray>();
        QObject::connect(socket, &QIODevice::readyRead, socket,
                         [this, socket, buffer, ownUid, bundle, events] {
            constexpr qsizetype maxLine = 4096;
            *buffer += socket->readAll();
            for (const QByteArray &text : takeGateLines(*buffer)) {
                const GateLine line = parseGateLine(text);
                if (line.kind == GateLine::Hello) {
                    if (!holdsLaunch(line, ownUid, bundle, holding)) {
                        socket->write("go\n");
                        socket->disconnectFromHost();
                        return;
                    }
                    held = socket;
                    holding = true;
                    server->close();
                    socket->write("hold\n");
                    post([events, pid = line.pid] { events.held(pid); });
                } else if (socket != held) {
                    continue;
                } else if (line.kind == GateLine::Ready) {
                    ready = true;
                    post(events.ready);
                } else if (line.kind == GateLine::Error) {
                    failed = !ready;
                    post([events, text = line.text] { events.failed(text); });
                } else if (line.kind == GateLine::Released) {
                    post(events.released);
                }
            }
            if (buffer->size() <= maxLine)
                return;
            if (socket == held) {
                failed = !ready;
                post([events] {
                    events.failed(Tr::tr("The application sent a line that is too long."));
                });
            }
            socket->abort();
        });
    }
};

// lldb-server platform without --server ends after its one connection.
static void endUnusedServer()
{
    auto socket = new QTcpSocket;
    QObject::connect(socket, &QTcpSocket::connected, socket, &QTcpSocket::disconnectFromHost);
    QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    QObject::connect(socket, &QTcpSocket::errorOccurred, socket, &QObject::deleteLater);
    socket->connectToHost(QHostAddress::LocalHost, Constants::HARMONYOS_DEBUG_PORT);
}

static ExecutableItem endStaleServerTask(quint16 port)
{
    const auto onSetup = [port](QTcpSocketWrapper &connection) {
        connection.setAddress(QHostAddress(QHostAddress::LocalHost));
        connection.setPort(port);
        QObject::connect(
            &connection,
            &QTcpSocketWrapper::started,
            &connection,
            [&connection] {
                if (QTcpSocket *const socket = connection.socket())
                    socket->disconnectFromHost();
            },
            Qt::QueuedConnection);
    };
    return QTcpSocketWrapperTask(onSetup, [] { return DoneResult::Success; });
}

static Group installedHoldRecipe(
    RunControl *runControl,
    const Storage<QString> &bundleStorage,
    const Storage<RunnerHold> &holdStorage,
    const QStoredBarrier &barrier)
{
    const Storage<InstalledGate> gateStorage;

    const auto onGateSetup = [runControl, bundleStorage, holdStorage, barrier, gateStorage] {
        RunnerHold * const hold = holdStorage.activeStorage();
        QBarrier * const held = barrier.activeStorage();
        InstalledGate * const gate = gateStorage.activeStorage();
        const Result<uint> ownUid = directoryOwnerId(Core::ICore::userResourcePath());
        if (!ownUid) {
            runControl->postMessage(ownUid.error(), ErrorMessageFormat);
            return false;
        }
        GateEvents events;
        events.held = [hold](qint64 pid) { hold->pid = pid; };
        events.ready = [held] { held->advance(); };
        events.failed = [runControl, held, gate](const QString &text) {
            if (!gate->failed) {
                runControl->postMessage(Tr::tr("The application stopped waiting for the "
                                               "debugger: %1").arg(text), ErrorMessageFormat);
                return;
            }
            runControl->postMessage(Tr::tr("The application could not start the debug "
                                           "server: %1").arg(text), ErrorMessageFormat);
            held->stopWithResult(DoneResult::Error);
        };
        events.released = [hold] { hold->released = true; };
        const Result<> opened
            = gate->open(Constants::HARMONYOS_GATE_PORT, *ownUid, *bundleStorage, events);
        if (!opened) {
            runControl->postMessage(opened.error(), ErrorMessageFormat);
            return false;
        }
        QObject::connect(runControl, &RunControl::canceled, gate->server.get(),
                         [gate] { gate->canceled = true; });
        return true;
    };

    const auto onApplicationEnded = [runControl, barrier, gateStorage, holdStorage] {
        holdStorage->ended = true;
        if (gateStorage->ready || gateStorage->failed)
            return;
        gateStorage->failed = true;
        if (!gateStorage->canceled) {
            const QString message
                = gateStorage->holding
                      ? Tr::tr("The application ended while it waited for the debugger.")
                      : Tr::tr("The application ended before it waited for the debugger.");
            runControl->postMessage(message, ErrorMessageFormat);
        }
        barrier->stopWithResult(DoneResult::Error);
    };

    const auto onWaitTimedOut = [runControl, gateStorage] {
        const QString message
            = gateStorage->holding
                  ? Tr::tr("The application did not start its debug server in time.")
                  : Tr::tr(
                        "The application did not wait for the debugger. Deploy it again and "
                        "start debugging again.");
        runControl->postMessage(message, ErrorMessageFormat);
    };

    return Group {
        gateStorage,
        endStaleServerTask(Constants::HARMONYOS_DEBUG_PORT),
        QSyncTask(onGateSetup),
        Group {
            parallel,
            Group {
                installedRunRecipe(runControl, InstalledRun::Debugged),
                QSyncTask(onApplicationEnded)
            },
            barrierAwaiterTask(barrier).withTimeout(30s, onWaitTimedOut)
        },
        onGroupDone([gateStorage, holdStorage] {
            if (gateStorage->holding && !holdStorage->released)
                endUnusedServer();
        })
    };
}

static Group installedDebugRecipe(RunControl *runControl, const FilePath &library)
{
    DebuggerRunParameters rp = debuggerRunParameters(runControl);
    rp.setCloseMode(KillAtClose);
    rp.setInferiorExecutable(library);
    rp.setSymbolFile(library);
    FilePaths solibSearchPath = rp.solibSearchPath();
    solibSearchPath.prepend(library.parentDir());
    solibSearchPath.append(Core::ICore::userResourcePath("harmonyos"));
    FilePath::removeDuplicates(solibSearchPath);
    rp.setSolibSearchPath(solibSearchPath);

    const Storage<QString> bundle;
    const auto onCheck = [runControl, bundle] {
        const BuildConfiguration *bc = runControl->buildConfiguration();
        if (!bc) {
            runControl->postMessage(
                Tr::tr("No build configuration; cannot debug on the device."), ErrorMessageFormat);
            return false;
        }
        const Result<QString> checked = checkInstalledDebugging(bc);
        if (!checked) {
            runControl->postMessage(checked.error(), ErrorMessageFormat);
            return false;
        }
        *bundle = *checked;
        return true;
    };
    const Storage<RunnerHold> hold;
    const auto kicker = [runControl, bundle, hold](const QStoredBarrier &held) {
        return installedHoldRecipe(runControl, bundle, hold, held);
    };
    const auto modifier = [hold](DebuggerRunParameters &rp) {
        rp.setAttachPid(ProcessHandle(hold->pid));
    };

    return Group {
        bundle,
        hold,
        QSyncTask(onCheck),
        When (kicker, WorkflowPolicy::StopOnSuccessOrError) >> Do {
            debuggerRecipe(runControl, rp, modifier),
            runOnAfterRelease(runControl, hold)
        }
    };
}

class HarmonyOsBuildDeviceDebugWorkerFactory final : public RunWorkerFactory
{
public:
    HarmonyOsBuildDeviceDebugWorkerFactory()
    {
        setId("HarmonyOsBuildDeviceDebugWorkerFactory");
        setRecipeProducer([](RunControl *runControl) -> Group {
            if (BuildConfiguration *const bc = runControl->buildConfiguration();
                bc && isThisDeviceDeployment(bc)) {
                const FilePath library
                    = applicationLibrary(bc->buildDirectory(), bc->activeBuildKey());
                if (!library.isEmpty())
                    return installedDebugRecipe(runControl, library);
            }
            if (const std::optional<Group> recipe = buildDeviceRunnerDebugRecipe(runControl))
                return *recipe;

            if (const Result<> host = checkQtcHostAvailable(); !host)
                return runControl->errorTask(host.error());

            const Storage<HostGate> gateStorage;
            const auto kicker = [runControl, gateStorage](const QStoredBarrier &barrier) {
                return hostRecipe(barrier, runControl, gateStorage);
            };
            // Neither is known before the program reports where it mapped the binary.
            const auto modifier = [gateStorage](DebuggerRunParameters &rp) {
                rp.setAttachPid(ProcessHandle(gateStorage->pid));
                const FilePath binary = rp.symbolFile();
                rp.setCommandsAfterConnect(placeModuleCommand(binary, gateStorage->slide));
            };
            return Group {
                gateStorage,
                When (kicker) >> Do {
                    debuggerRecipe(runControl, hostDebuggerRunParameters(runControl), modifier)
                }
            };
        });
        addSupportedRunMode(ProjectExplorer::Constants::DEBUG_RUN_MODE);
        addSupportedRunConfig(Constants::HARMONYOS_BUILD_RUNCONFIG_ID);
        addSupportedDeviceType(Constants::HARMONYOS_BUILD_DEVICE_TYPE);
    }
};

void setupHarmonyOsDebugSupport()
{
    static HarmonyOsDebugWorkerFactory theHarmonyOsDebugWorkerFactory;
    static HarmonyOsBuildDeviceDebugWorkerFactory theHarmonyOsBuildDeviceDebugWorkerFactory;
}

#ifdef WITH_TESTS

enum class FakeDebugger {
    Succeeds,
    Fails,
    Never,
    EndsWhenStopped,
    EndsAfterDeviceLost,
    EndsAtSecondWatch
};

class HarmonyOsDebugSupportTest final : public QObject
{
    Q_OBJECT

private slots:
    void testHdcAnswer_data()
    {
        QTest::addColumn<QString>("output");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<bool>("accepted");

        const QString started = "start ability successfully";
        const QString sent = "FileTransfer finish";
        QTest::newRow("started") << "start ability successfully.\r\n" << started << true;
        QTest::newRow("not started") << "error: failed to start ability.\r\n" << started << false;
        QTest::newRow("no device") << "[Fail]ExecuteCommand need connect-key?" << started << false;
        QTest::newRow("silent") << "\r\n" << QString() << true;
        QTest::newRow("silent failed")
            << "mkdir: /data/local/tmp/debugserver: Permission denied" << QString() << false;
        QTest::newRow("sent")
            << "FileTransfer finish, Size:19892410, File count = 1, time:160ms" << sent << true;
        QTest::newRow("not sent") << "[Fail]Error opening file: no such file" << sent << false;
        QTest::newRow("forwarded") << "Forwardport result:OK" << QString(forwardAnswer) << true;
        QTest::newRow("not forwarded")
            << "[Fail]Forward parament failed" << QString(forwardAnswer) << false;
        QTest::newRow("no answer") << QString() << started << false;
    }

    void testHdcAnswer()
    {
        QFETCH(QString, output);
        QFETCH(QString, expected);
        QFETCH(bool, accepted);
        QCOMPARE(bool(checkHdcAnswer(output, expected)), accepted);
    }

    void testPlatformServer()
    {
        const PlatformServer server{"com.example.app", "qtc-1.sock"};
        QCOMPARE(server.path(), QString("/data/local/tmp/debugserver/qtcreator-debug/lldb-server"));
        QCOMPARE(
            server.listenCommand(),
            QString(
                "/data/local/tmp/debugserver/qtcreator-debug/lldb-server platform "
                "--listen unix-abstract:///com.example.app/qtc-1.sock"));
        QCOMPARE(server.channel(),
                 QString("unix-abstract-connect:///com.example.app/qtc-1.sock"));
        // Without the leading slash hdc forwards to a socket nobody listens on.
        QCOMPARE(server.forward(), QString("localabstract:/com.example.app/qtc-1.sock"));
        const PlatformServer other{"org.example.other", "qtc-1.sock"};
        QCOMPARE(other.path(), server.path());
        QVERIFY(other.channel() != server.channel());
        QVERIFY(other.forward() != server.forward());
        QCOMPARE(arkDebuggerSocket("4711"), QString("ark:4711@Debugger"));
    }

    void testHeldForDebugger_data()
    {
        QTest::addColumn<QString>("dump");
        QTest::addColumn<bool>("held");

        // As "aa dump -a" prints it.
        const auto mission = [](const QString &bundle, const QString &state) {
            return QString("    Mission ID #217  mission name #[#%1:entry:QAbility]\n"
                           "      AbilityRecord ID #356\n"
                           "        bundle name [%1]\n"
                           "        ability type [PAGE]\n"
                           "        state #%2  start time [0]\n"
                           "        app state #BEGIN\n")
                .arg(bundle, state);
        };
        const auto extension = [](const QString &bundle, const QString &state) {
            return QString("  ExtensionRecords:\n"
                           "    uri [/%1/entry/Service]\n"
                           "      AbilityRecord ID #5   state #%2   start time [8741]\n"
                           "      bundle name [%1]\n")
                .arg(bundle, state);
        };
        const QString end = " }\n";
        const QString running = "  AppRunningRecords:\n"
                                "    AppRunningRecord ID #0\n"
                                "      process name [com.example.app]\n"
                                "      state #READY\n";
        const QString app = "com.example.app";
        const QString other = "com.example.other";
        QTest::newRow("held") << mission(app, "INITIAL") + end << true;
        QTest::newRow("running") << mission(app, "FOREGROUND") + end << false;
        QTest::newRow("in the background") << mission(app, "BACKGROUND") + end << false;
        QTest::newRow("another one held")
            << mission(other, "INITIAL") + mission(app, "FOREGROUND") + end << false;
        QTest::newRow("another one with a longer name held")
            << mission(app + "s", "INITIAL") + mission(app, "FOREGROUND") + end << false;
        QTest::newRow("held after another one")
            << mission(other, "FOREGROUND") + mission(app, "INITIAL") + end << true;
        QTest::newRow("only an extension")
            << mission(other, "FOREGROUND") + end + extension(app, "INITIAL") + running << false;
        QTest::newRow("extension before another one held")
            << end + extension(app, "ACTIVE") + extension(other, "INITIAL") << false;
        QTest::newRow("not running") << end + running << false;
        QTest::newRow("no answer") << QString() << false;
    }

    void testHeldForDebugger()
    {
        QFETCH(QString, dump);
        QFETCH(bool, held);
        QCOMPARE(isHeldForDebugger(dump, "com.example.app"), held);
    }

    void testHeldConnection_data()
    {
        QTest::addColumn<bool>("closedAtOnce");
        QTest::addColumn<bool>("held");

        QTest::newRow("held open") << false << true;
        QTest::newRow("closed at once") << true << false;
    }

    void testHeldConnection()
    {
        QFETCH(bool, closedAtOnce);
        QFETCH(bool, held);

        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&server, closedAtOnce] {
            QTcpSocket * const socket = server.nextPendingConnection();
            if (closedAtOnce)
                socket->close();
        });
        const Storage<int> portStorage;
        const Group recipe {
            portStorage,
            onGroupSetup([portStorage, &server] { *portStorage = server.serverPort(); }),
            heldConnectionTask(portStorage)
        };
        QCOMPARE(QTaskTree::runBlocking(recipe) == DoneWith::Success, held);
    }

    void testEndingWithApplication_data()
    {
        QTest::addColumn<FakeDebugger>("debugger");
        QTest::addColumn<bool>("stopRequested");
        QTest::addColumn<QList<ApplicationState>>("watches");
        QTest::addColumn<ApplicationState>("secondAnswer");
        QTest::addColumn<std::chrono::milliseconds>("grace");
        QTest::addColumn<std::chrono::milliseconds>("stopTimeout");
        QTest::addColumn<DoneWith>("result");
        QTest::addColumn<DoneWith>("debuggerResult");
        QTest::addColumn<int>("ended");
        QTest::addColumn<int>("watchCount");
        QTest::addColumn<bool>("stopForced");

        const ApplicationState gone = ApplicationState::Ended;
        const ApplicationState running = ApplicationState::Running;
        const ApplicationState lost = ApplicationState::Unknown;
        const std::chrono::milliseconds late = 1h;
        QTest::newRow("gone while paused, stopped")
            << FakeDebugger::EndsWhenStopped << false << QList{gone} << gone << 0ms << late
            << DoneWith::Success << DoneWith::Success << 1 << 1 << false;
        QTest::newRow("gone while paused, stop hangs")
            << FakeDebugger::Never << false << QList{gone} << gone << 0ms << 0ms
            << DoneWith::Success << DoneWith::Cancel << 1 << 1 << false;
        QTest::newRow("gone after a stop request")
            << FakeDebugger::Never << true << QList{gone} << gone << 0ms << 0ms
            << DoneWith::Success << DoneWith::Cancel << 0 << 1 << false;
        QTest::newRow("detached or ended")
            << FakeDebugger::Succeeds << false << QList{running} << gone << 0ms << 0ms
            << DoneWith::Success << DoneWith::Success << 0 << 1 << false;
        QTest::newRow("debugger failed")
            << FakeDebugger::Fails << false << QList{running} << gone << 0ms << 0ms
            << DoneWith::Error << DoneWith::Error << 0 << 1 << false;
        QTest::newRow("debugger saw the end")
            << FakeDebugger::Fails << false << QList{gone} << gone << late << 0ms
            << DoneWith::Error << DoneWith::Error << 0 << 1 << false;
        QTest::newRow("device lost")
            << FakeDebugger::EndsAfterDeviceLost << false << QList{lost} << lost << 0ms << 0ms
            << DoneWith::Success << DoneWith::Success << 0 << 1 << false;
        QTest::newRow("stopped while the device is lost")
            << FakeDebugger::Never << true << QList{lost} << lost << 0ms << 0ms
            << DoneWith::Error << DoneWith::Cancel << 0 << 1 << true;
        QTest::newRow("device back, application gone")
            << FakeDebugger::EndsWhenStopped << false << QList{lost} << gone << 0ms << late
            << DoneWith::Success << DoneWith::Success << 1 << 1 << false;
        QTest::newRow("still running at the second answer")
            << FakeDebugger::EndsAtSecondWatch << false << QList{gone, running} << running << 0ms
            << 0ms << DoneWith::Success << DoneWith::Success << 0 << 2 << false;
        QTest::newRow("stopped after the device is back")
            << FakeDebugger::EndsAtSecondWatch << true << QList{lost, running} << running << 0ms
            << 0ms << DoneWith::Success << DoneWith::Success << 0 << 2 << false;
    }

    void testEndingWithApplication()
    {
        QFETCH(FakeDebugger, debugger);
        QFETCH(bool, stopRequested);
        QFETCH(QList<ApplicationState>, watches);
        QFETCH(ApplicationState, secondAnswer);
        QFETCH(std::chrono::milliseconds, grace);
        QFETCH(std::chrono::milliseconds, stopTimeout);
        QFETCH(DoneWith, result);
        QFETCH(DoneWith, debuggerResult);
        QFETCH(int, ended);
        QFETCH(int, watchCount);
        QFETCH(bool, stopForced);

        QBarrier *debuggerBarrier = nullptr;
        std::optional<DoneWith> debuggerDone;
        int endedCount = 0;
        int endedWhenDebuggerDone = -1;
        int watchesStarted = 0;
        int forcedStops = 0;
        std::optional<DoneWith> done;

        const auto endDebugger = [&debuggerBarrier] {
            QMetaObject::invokeMethod(debuggerBarrier, &QBarrier::advance, Qt::QueuedConnection);
        };
        const auto fakeDebugger = [&]() -> ExecutableItem {
            if (debugger == FakeDebugger::Succeeds)
                return timeoutTask(0ms, DoneResult::Success);
            if (debugger == FakeDebugger::Fails)
                return timeoutTask(0ms, DoneResult::Error);
            return QBarrierTask(
                [&debuggerBarrier](QBarrier &barrier) { debuggerBarrier = &barrier; });
        };
        const auto onDebuggerDone = [&](DoneWith doneWith) {
            debuggerDone = doneWith;
            endedWhenDebuggerDone = endedCount;
        };
        const auto onWatchSetup = [&](QBarrier &) {
            if (debugger == FakeDebugger::EndsAtSecondWatch && watchesStarted == 1)
                endDebugger();
            switch (watches.value(watchesStarted++, ApplicationState::Running)) {
            case ApplicationState::Ended:
                return SetupResult::StopWithSuccess;
            case ApplicationState::Unknown:
                if (debugger == FakeDebugger::EndsAfterDeviceLost)
                    endDebugger();
                return SetupResult::StopWithError;
            case ApplicationState::Running:
                break;
            }
            return SetupResult::Continue;
        };
        RunControl runControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
        const auto onEnded = [&] {
            ++endedCount;
            runControl.initiateStop();
            if (debugger == FakeDebugger::EndsWhenStopped)
                endDebugger();
        };

        QTest::failOnWarning(QRegularExpression("Nested execution of handlers"));
        QTaskTree taskTree(endingWithApplicationRecipe(
            Group {fakeDebugger(), onGroupDone(onDebuggerDone)},
            stopRequested ? ExecutableItem(QSyncTask([] {})) : stopRequestTask(&runControl),
            QBarrierTask(onWatchSetup),
            QSyncTask([secondAnswer] { return secondAnswer != ApplicationState::Unknown; }),
            QSyncTask([secondAnswer] { return secondAnswer == ApplicationState::Ended; }),
            onEnded,
            [&forcedStops] { ++forcedStops; },
            grace,
            stopTimeout));
        QObject::connect(&taskTree, &QTaskTree::done, &taskTree, [&done](DoneWith doneWith) {
            done = doneWith;
        });
        taskTree.start();

        QTRY_VERIFY(done);
        QCOMPARE(*done, result);
        QVERIFY(debuggerDone);
        QCOMPARE(*debuggerDone, debuggerResult);
        QCOMPARE(endedCount, ended);
        QCOMPARE(endedWhenDebuggerDone, ended);
        QCOMPARE(watchesStarted, watchCount);
        QCOMPARE(forcedStops, stopForced ? 1 : 0);
    }

    void testPlatformDebugStartSelection()
    {
        const FilePath server = FilePath::fromString(
            "/sdk/default/hms/native/lldb/aarch64-linux-ohos/lldb-server");
        const Abi arm64(Abi::ArmArchitecture, Abi::LinuxOS, Abi::OpenHarmonyLinuxFlavor,
                        Abi::ElfFormat, 64);
        const Abi x86_64(Abi::X86Architecture, Abi::LinuxOS, Abi::OpenHarmonyLinuxFlavor,
                         Abi::ElfFormat, 64);
        QVERIFY(usesPlatformDebugStart(server, arm64, false));
        QVERIFY(!usesPlatformDebugStart(server, arm64, true));
        QVERIFY(!usesPlatformDebugStart({}, arm64, false));
        QVERIFY(!usesPlatformDebugStart(server, x86_64, false));
    }

    void testGateLine_data()
    {
        QTest::addColumn<QByteArray>("line");
        QTest::addColumn<int>("kind");
        QTest::addColumn<qint64>("pid");
        QTest::addColumn<uint>("uid");
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("text");

        QTest::newRow("hello") << QByteArray("hello pid 4711 uid 20020200 name com.example.app")
                               << int(GateLine::Hello) << qint64(4711) << 20020200u
                               << QString("com.example.app") << QString();
        QTest::newRow("hello without name")
            << QByteArray("hello pid 4711 uid 20020200") << int(GateLine::Hello) << qint64(4711)
            << 20020200u << QString() << QString();
        QTest::newRow("hello with return") << QByteArray("hello pid 1 uid 2 name b\r")
                                           << int(GateLine::Hello) << qint64(1) << 2u
                                           << QString("b") << QString();
        QTest::newRow("hello without uid") << QByteArray("hello pid 1") << int(GateLine::Unknown)
                                           << qint64(0) << 0u << QString() << QString();
        QTest::newRow("ready") << QByteArray("ready") << int(GateLine::Ready) << qint64(0) << 0u
                               << QString() << QString();
        QTest::newRow("ready with server")
            << QByteArray("ready /lib/libqtclldbserver.so") << int(GateLine::Ready) << qint64(0)
            << 0u << QString() << QString();
        QTest::newRow("released") << QByteArray("released") << int(GateLine::Released)
                                  << qint64(0) << 0u << QString() << QString();
        QTest::newRow("error") << QByteArray("error timed out") << int(GateLine::Error)
                               << qint64(0) << 0u << QString() << QString("timed out");
        QTest::newRow("other") << QByteArray("readyish") << int(GateLine::Unknown) << qint64(0)
                               << 0u << QString() << QString();
    }

    void testGateLine()
    {
        QFETCH(QByteArray, line);
        QFETCH(int, kind);
        QFETCH(qint64, pid);
        QFETCH(uint, uid);
        QFETCH(QString, name);
        QFETCH(QString, text);

        const GateLine parsed = parseGateLine(line);
        QCOMPARE(int(parsed.kind), kind);
        QCOMPARE(parsed.pid, pid);
        QCOMPARE(parsed.uid, uid);
        QCOMPARE(parsed.name, name);
        QCOMPARE(parsed.text, text);
    }

    void testTakeGateLines()
    {
        QByteArray buffer = "hello pid 1 ui";
        QVERIFY(takeGateLines(buffer).isEmpty());
        QCOMPARE(buffer, QByteArray("hello pid 1 ui"));

        buffer += "d 2\nready\nrel";
        QCOMPARE(takeGateLines(buffer), QList<QByteArray>({"hello pid 1 uid 2", "ready"}));
        QCOMPARE(buffer, QByteArray("rel"));
    }

    void testHoldsLaunch()
    {
        const QString bundle = "com.example.app";
        const GateLine hello = parseGateLine("hello pid 42 uid 20020200 name com.example.app");
        QVERIFY(holdsLaunch(hello, 20020181, bundle, false));
        QVERIFY(!holdsLaunch(hello, 20020200, bundle, false));
        QVERIFY(!holdsLaunch(hello, 20020181, bundle, true));
        QVERIFY(!holdsLaunch(hello, 20020181, "com.example.other", false));
        QVERIFY(!holdsLaunch(parseGateLine("hello pid 42 uid 20020200"), 20020181, bundle, false));
        QVERIFY(!holdsLaunch(parseGateLine("ready"), 20020181, bundle, false));
    }

    void testInstalledGate()
    {
        const uint ownUid = 20020181;
        InstalledGate gate;
        qint64 heldPid = 0;
        int ready = 0;
        int released = 0;
        QStringList failures;
        GateEvents events;
        events.held = [&heldPid](qint64 pid) { heldPid = pid; };
        events.ready = [&ready] { ++ready; };
        events.failed = [&failures](const QString &text) { failures.append(text); };
        events.released = [&released] { ++released; };
        QVERIFY(gate.open(0, ownUid, "com.example.app", events));
        const quint16 port = gate.server->serverPort();

        QTcpSocket own;
        own.connectToHost(QHostAddress::LocalHost, port);
        own.write("hello pid 7 uid 20020181 name com.example.app\n");
        QTRY_COMPARE(own.state(), QAbstractSocket::UnconnectedState);
        QCOMPARE(own.readAll(), QByteArray("go\n"));

        QTcpSocket other;
        other.connectToHost(QHostAddress::LocalHost, port);
        other.write("hello pid 8 uid 20020300 name com.example.other\n");
        QTRY_COMPARE(other.state(), QAbstractSocket::UnconnectedState);
        QCOMPARE(other.readAll(), QByteArray("go\n"));
        QCOMPARE(heldPid, 0);

        QTcpSocket application;
        application.connectToHost(QHostAddress::LocalHost, port);
        application.write("hello pid 42 uid 20020200 name com.example.app\n");
        QTRY_COMPARE(heldPid, 42);
        QTRY_COMPARE(application.bytesAvailable(), qint64(5));
        QCOMPARE(application.readAll(), QByteArray("hold\n"));
        QVERIFY(!gate.server->isListening());

        application.write("ready /lib/libqtclldbserver.so\n");
        QTRY_COMPARE(ready, 1);
        QVERIFY(gate.ready);
        application.write("error timed out\nreleased\n");
        QTRY_COMPARE(released, 1);
        QCOMPARE(failures, QStringList({"timed out"}));
        QVERIFY(!gate.failed);
        QCOMPARE(application.state(), QAbstractSocket::ConnectedState);
    }

    void testInstalledGateWithoutServer()
    {
        InstalledGate gate;
        QStringList failures;
        GateEvents events;
        events.held = [](qint64) {};
        events.ready = [] {};
        events.failed = [&failures](const QString &text) { failures.append(text); };
        events.released = [] {};
        QVERIFY(gate.open(0, 20020181, "b", events));

        QTcpSocket application;
        application.connectToHost(QHostAddress::LocalHost, gate.server->serverPort());
        application.write("hello pid 42 uid 20020200 name b\nerror the debug server did not "
                          "start listening\n");
        QTRY_COMPARE(failures, QStringList({"the debug server did not start listening"}));
        QVERIFY(gate.failed);
        QVERIFY(!gate.ready);
    }

    void testInstalledGateWithTooLongLine()
    {
        InstalledGate gate;
        QStringList failures;
        GateEvents events;
        events.held = [](qint64) {};
        events.ready = [] {};
        events.failed = [&failures](const QString &text) { failures.append(text); };
        events.released = [] {};
        QVERIFY(gate.open(0, 20020181, "b", events));

        QTcpSocket application;
        application.connectToHost(QHostAddress::LocalHost, gate.server->serverPort());
        application.write("hello pid 42 uid 20020200 name b\n" + QByteArray(5000, 'x'));
        QTRY_COMPARE(failures.size(), 1);
        QVERIFY(gate.failed);
        QTRY_COMPARE(application.state(), QAbstractSocket::UnconnectedState);
    }

    void testInstalledGateEndedByItsEvents_data()
    {
        QTest::addColumn<QByteArray>("lines");

        QTest::newRow("ready") << QByteArray("ready /lib/libqtclldbserver.so\n");
        QTest::newRow("failed") << QByteArray("error the debug server did not start\n");
    }

    void testInstalledGateEndedByItsEvents()
    {
        QFETCH(QByteArray, lines);

        auto gate = std::make_unique<InstalledGate>();
        int ended = 0;
        const auto end = [&gate, &ended] {
            gate.reset();
            ++ended;
        };
        GateEvents events;
        events.held = [](qint64) {};
        events.ready = end;
        events.failed = [end](const QString &) { end(); };
        events.released = [] {};
        QVERIFY(gate->open(0, 20020181, "b", events));

        QTcpSocket application;
        application.connectToHost(QHostAddress::LocalHost, gate->server->serverPort());
        application.write("hello pid 42 uid 20020200 name b\n" + lines + "released\n");
        QTRY_COMPARE(ended, 1);
        QVERIFY(!gate);
        QTRY_COMPARE(application.state(), QAbstractSocket::UnconnectedState);
    }

    void testEndStaleServer()
    {
        QTcpServer stale;
        QVERIFY(stale.listen(QHostAddress::LocalHost));
        QCOMPARE(QTaskTree::runBlocking(Group{endStaleServerTask(stale.serverPort())}),
                 DoneWith::Success);
        QTRY_VERIFY(stale.hasPendingConnections());
        QTcpSocket *const connection = stale.nextPendingConnection();
        QTRY_COMPARE(connection->state(), QAbstractSocket::UnconnectedState);

        const quint16 port = stale.serverPort();
        stale.close();
        QCOMPARE(QTaskTree::runBlocking(Group{endStaleServerTask(port)}), DoneWith::Success);
    }
};

QObject *createHarmonyOsDebugSupportTest()
{
    return new HarmonyOsDebugSupportTest;
}

#endif // WITH_TESTS

} // namespace HarmonyOs::Internal

#ifdef WITH_TESTS
#include "harmonyosdebugsupport.moc"
#endif
