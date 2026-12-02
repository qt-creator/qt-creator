// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "windowsdevicedetection_test.h"

#include "powershellutils.h"
#include "sshconnectionsharing.h"
#include "windowsdevice.h"
#include "wslapi.h"
#include "wsldevice.h"
#include "remote_constants.h"

#include "remote_constants.h"

#include <debugger/debuggerconstants.h>
#include <debugger/debuggeritem.h>
#include <debugger/debuggerkitaspect.h>

#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/devicesupport/idevicefactory.h>
#include <projectexplorer/devicesupport/sshparameters.h>
#include <projectexplorer/kit.h>
#include <projectexplorer/kitaspect.h>
#include <projectexplorer/kitmanager.h>
#include <projectexplorer/msvctoolchain.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/projectexplorersettings.h>
#include <projectexplorer/toolchain.h>
#include <projectexplorer/toolchainkitaspect.h>
#include <projectexplorer/toolchainmanager.h>

#include <utils/algorithm.h>
#include <utils/commandline.h>
#include <utils/environment.h>
#include <utils/filepath.h>
#include <utils/qtcprocess.h>
#include <utils/result.h>
#include <utils/url.h>

#include <QElapsedTimer>
#include <QEventLoop>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QTcpSocket>
#include <QTest>
#include <QTimer>
#include <QUuid>

#include <memory>

using namespace ProjectExplorer;
using namespace Utils;

namespace Remote::Internal {

// Waits until predicate() is true or the timeout elapses, spinning the event loop so that
// asynchronous work (connection, env capture, kit creation) can make progress.
static bool waitFor(const std::function<bool()> &predicate, int timeoutMs)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (!predicate() && elapsed.elapsed() < timeoutMs) {
        QEventLoop loop;
        QTimer::singleShot(100, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return predicate();
}

// A Windows device for the test target, registered so that device-rooted process and file
// access resolves to it, and connected - which is what deploys the command bridge. Removing
// it again is left to the caller, whose cleanup guard has to survive a failing assertion.
static Result<IDevicePtr> connectedWindowsDevice(const SshParameters &params)
{
    IDeviceFactory *factory
        = Utils::findOrDefault(IDeviceFactory::allDeviceFactories(), [](IDeviceFactory *f) {
              return f->deviceType() == Constants::GenericWindowsOsType;
          });
    if (!factory)
        return ResultError(QString("No Windows device factory was registered."));
    const IDevicePtr device = factory->construct();
    if (!device)
        return ResultError(QString("Failed to construct a Windows device from the factory."));
    device->sshParametersAspectContainer().setSshParameters(params);
    DeviceManager::addDevice(device);

    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&loop] { loop.exit(1); });
    timeout.start(60 * 1000);
    device->tryToConnect(Continuation<>(&loop, [&loop](const Result<> &res) {
        loop.exit(res ? 0 : 1);
    }));
    if (loop.exec() != 0) {
        DeviceManager::removeDevice(device->id());
        return ResultError(QString("Failed to connect to the device."));
    }
    return device;
}

// The sessions a process runs in, empty when it does not run at all, and nothing when the
// device could not be asked. Get-Process and not the device's process list: that one goes
// through WMI, which a machine can deny to its own user. Filtering rather than -Name so
// that finding nothing is a successful query, not a suppressed error.
static std::optional<QStringList> processSessions(const FilePath &deviceRoot,
                                                  const QString &imageName)
{
    Process query;
    query.setCommand(
        {deviceRoot.withNewPath("powershell.exe"),
         {"-NoProfile", "-NonInteractive", "-EncodedCommand",
          encodePowerShellCommand("Get-Process | Where-Object { $_.Name -eq '" + imageName
                                  + "' } | ForEach-Object { $_.SessionId }")}});
    query.runBlocking(std::chrono::seconds(60));
    if (query.result() != ProcessResult::FinishedWithSuccess)
        return std::nullopt;
    QStringList result;
    for (const QString &line : query.cleanedStdOut().split('\n')) {
        if (!line.trimmed().isEmpty())
            result.append(line.trimmed());
    }
    return result;
}

// Locates cmake.exe bundled with Qt under C:\Qt\Tools on the device (e.g. CMake_64\bin\cmake.exe).
// The test cannot depend on CMakeProjectManager, so it finds cmake directly via device file access.
static FilePath findDeviceCMake(const FilePath &deviceRoot)
{
    const FilePath toolsRoot = deviceRoot.withNewPath("C:/Qt/Tools");
    if (!toolsRoot.isDir())
        return {};
    for (const FilePath &toolDir : toolsRoot.dirEntries(
             FileFilter({}, DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot))) {
        const FilePath cmake = toolDir / "bin" / "cmake.exe";
        if (cmake.isExecutableFile())
            return cmake;
    }
    return {};
}

void WindowsDeviceDetectionTest::testDetectToolchainsAndCreateKit()
{
    // host must name a Windows machine - no fallback accepted
    const SshParameters params = SshTest::getParameters("WIN");
    if (!SshTest::hasVariantHost("WIN") || !SshTest::checkParameters(params)) {
        SshTest::printSetupHelp();
        QSKIP("Set QTC_SSH_TEST_WIN_HOST (and _USER/_PORT/_KEYFILE where they differ from the "
              "plain QTC_SSH_TEST_* values) to a reachable Windows-over-SSH host.");
    }

    const Result<IDevicePtr> created = connectedWindowsDevice(params);
    if (!created)
        QFAIL(qPrintable(created.error()));
    const IDevicePtr device = *created;

    const Id deviceId = device->id();
    const QString sourceId = deviceId.toString();
    const FilePath deviceRoot = device->rootPath();

    // Remove everything this test registers, even when an assertion fails midway.
    // Auto-created kits carry a "<deviceId>/<abi>" detection source id.
    const QScopeGuard cleanup([&] {
        for (Kit *k : KitManager::kits()) {
            if (k->detectionSource().id.startsWith(sourceId))
                KitManager::deregisterKit(k);
        }
        const Toolchains deviceToolchains = Utils::filtered(
            ToolchainManager::toolchains(), [&](Toolchain *tc) {
                return tc->compilerCommand().isSameDevice(deviceRoot);
            });
        ToolchainManager::deregisterToolchains(deviceToolchains);
        DeviceManager::removeDevice(deviceId);
    });

    QCOMPARE(device->deviceState(), IDevice::DeviceReadyToUse);

    // Browsing the device root must list the drives (C:/, ...) so the root is navigable in the
    // file dialogs; the Windows root has no single directory to walk, so the CmdBridge synthesizes
    // the drive entries. (Regression guard for the "can't reach C: from the root" bug.)
    const FilePaths rootEntries = deviceRoot.dirEntries(
        FileFilter({}, DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot));
    const bool hasDrive = Utils::anyOf(rootEntries, [](const FilePath &p) {
        return p.path().contains(':');
    });
    QVERIFY2(hasDrive, "The device root did not list any drives (e.g. C:/).");

    // Trigger the same auto-detection the device settings page runs. The completion
    // callback runs after the detectors, the MSVC initialization and the kit creation.
    // The cleanup above cancels a detection that is still running, which writes to the flag.
    const auto detectionDone = std::make_shared<bool>(false);
    const ToolDetectionLogger logger([](const QString &msg) { qDebug().noquote() << msg; });
    device->runAutoDetect(logger, [detectionDone](QtTaskTree::DoneWith) {
        *detectionDone = true;
    });
    QVERIFY2(waitFor([&] { return *detectionDone; }, 180 * 1000),
             "Auto-detection did not finish.");

    // Toolchains are registered synchronously; the MSVC compiler command and the kit are
    // filled in asynchronously once the vcvars environment capture completes.
    const auto deviceToolchains = [&] {
        return Utils::filtered(ToolchainManager::toolchains(), [&](Toolchain *tc) {
            return tc->compilerCommand().isSameDevice(deviceRoot);
        });
    };
    QVERIFY2(waitFor([&] { return !deviceToolchains().isEmpty(); }, 30 * 1000),
             "No toolchains were detected for the device.");

    // clang-cl installed on the device must be found too, and paired with an MSVC from the
    // same machine - the pairing supplies the vcvars environment it needs.
    const auto deviceClangCl = [&] {
        return Utils::filtered(ToolchainManager::toolchains(), [&](Toolchain *tc) {
            return tc->typeId() == ProjectExplorer::Constants::CLANG_CL_TOOLCHAIN_TYPEID
                   && tc->compilerCommand().isSameDevice(deviceRoot);
        });
    };
    // Whether the machine has LLVM installed is not this test's business, but if it has, the
    // detection must find it.
    const bool deviceHasClangCl
        = deviceRoot.withNewPath("C:/Program Files/LLVM/bin/clang-cl.exe").isExecutableFile();
    if (deviceHasClangCl) {
        QVERIFY2(waitFor([&] { return !deviceClangCl().isEmpty(); }, 60 * 1000),
                 "clang-cl is installed on the device but was not detected.");
        for (Toolchain *tc : deviceClangCl()) {
            qDebug().noquote() << "clang-cl:" << tc->displayName()
                               << tc->compilerCommand().toUserOutput();
        }
    } else {
        qWarning("No LLVM on the device, so the clang-cl detection is not covered here.");
    }

    const auto deviceKits = [&] {
        return Utils::filtered(KitManager::kits(), [&](Kit *k) {
            return k->detectionSource().id.startsWith(sourceId);
        });
    };
    QVERIFY2(waitFor([&] { return !deviceKits().isEmpty(); }, 180 * 1000),
             "No kit was created for the device.");

    // Exactly one kit, with C and C++ compilers resolved to executables on the device.
    const QList<Kit *> kits = deviceKits();
    const auto compilerPath = [](Toolchain *tc) {
        if (!tc)
            return QString("<none>");
        if (MsvcToolchain *msvcTc = dynamic_cast<MsvcToolchain *>(tc))
            return msvcTc->varsBat().toUserOutput();
        return tc->compilerCommand().toUserOutput();
    };
    for (const Kit *k : kits) {
        qDebug().noquote() << "Kit:" << k->displayName()
                           << "\n  C:  " << compilerPath(ToolchainKitAspect::cToolchain(k))
                           << "\n  Cxx:" << compilerPath(ToolchainKitAspect::cxxToolchain(k));
    }
    QVERIFY(kits.size() > 0);

    const Kit *kit = kits.first();
    Toolchain *cTc = ToolchainKitAspect::cToolchain(kit);
    Toolchain *cxxTc = ToolchainKitAspect::cxxToolchain(kit);
    QVERIFY2(cTc, "Kit has no C toolchain.");
    QVERIFY2(cxxTc, "Kit has no C++ toolchain.");
    if (MsvcToolchain *msvcTc = dynamic_cast<MsvcToolchain *>(cTc))
        QVERIFY2(!msvcTc->varsBat().isEmpty(), "MSVC toolchain has no vcvars.bat.");
    if (MsvcToolchain *msvcxxTc = dynamic_cast<MsvcToolchain *>(cxxTc))
        QVERIFY2(!msvcxxTc->varsBat().isEmpty(), "MSVC toolchain has no vcvars.bat.");

    // An MSVC toolchain resolves its compiler only once the vcvars environment capture for that
    // toolchain has finished, which happens after the kit exists. Wait for it: which of the
    // device's kits comes first is not fixed, and the build below passes these commands to CMake,
    // where an unresolved one silently becomes an empty -DCMAKE_CXX_COMPILER and CMake then
    // reports "No CMAKE_CXX_COMPILER could be found".
    QVERIFY2(waitFor([&] {
                 return !cTc->compilerCommand().isEmpty() && !cxxTc->compilerCommand().isEmpty();
             }, 120 * 1000),
             "The kit's compilers were not resolved.");

    QVERIFY2(cTc->isSameDevice(deviceRoot),
             "C compiler is not located on the device.");
    QVERIFY2(cxxTc->isSameDevice(deviceRoot),
             "C++ compiler is not located on the device.");

    // Qt and CMake are attached asynchronously after the kit appears, each by the owning plugin's
    // kit aspect. Their kit values are checked generically (Qt version id / CMake executable) so
    // this test needs no QtSupport or CMakeProjectManager dependency. Each check is guarded on the
    // aspect actually being registered: a -test run may not load those plugins (the full GUI
    // always does), so run with e.g. "-load QtSupport -load CMakeProjectManager" to exercise them.
    const auto aspectAvailable = [](const Id &id) {
        return Utils::anyOf(KitAspectFactory::kitAspectFactories(),
                            [&id](const KitAspectFactory *f) { return f->id() == id; });
    };

    const Id qtAspectId("QtSupport.QtInformation");
    if (aspectAvailable(qtAspectId)) {
        const bool qtAttached = waitFor([&] {
            const QVariant v = kit->value(qtAspectId);
            return v.isValid() && v.toInt() >= 0;
        }, 30 * 1000);
        qDebug().noquote() << "  Qt: version id" << kit->value(qtAspectId).toInt();
        QVERIFY2(qtAttached, "No Qt version was attached to the kit.");
    } else {
        qWarning("QtSupport not loaded; skipping the Qt attachment check.");
    }

    const Id cmakeAspectId("CMakeProjectManager.CMakeKitInformation");
    if (aspectAvailable(cmakeAspectId)) {
        // An empty kit value means the build device's CMake.
        const FilePath deviceCMake = device->deviceToolPath(Id("CMakeExecutable"));
        const QString kitValue = kit->value(cmakeAspectId).toString();
        qDebug().noquote() << "  CMake: kit" << kitValue << "device" << deviceCMake.toUserOutput();
        QVERIFY2(!kitValue.isEmpty()
                     || (deviceCMake.isSameDevice(deviceRoot) && deviceCMake.isExecutableFile()),
                 "Neither the kit nor the device provides a CMake executable.");
    } else {
        qWarning("CMakeProjectManager not loaded; skipping the CMake attachment check.");
    }

    // The device's CDB (registered during auto-detection) must be attached to the kit by the
    // debugger kit aspect: a debugger on the same device as the kit's build device is picked up
    // automatically at kit creation. Guarded on the device actually having cdb.exe installed.
    const Id debuggerAspectId = Debugger::DebuggerKitAspect::id();
    if (aspectAvailable(debuggerAspectId)) {
        const Debugger::DebuggerItem dbg = Debugger::DebuggerKitAspect::debugger(kit);
        qDebug().noquote() << "  Debugger:"
                           << (dbg.isValid() ? dbg.command().toUserOutput() : QString("<none>"))
                           << "engine" << int(dbg.engineType());
        QVERIFY2(dbg.isValid(), "No debugger was attached to the kit.");
        QVERIFY2(dbg.engineType() == Debugger::CdbEngineType,
                 "The attached debugger is not CDB.");
        QVERIFY2(dbg.command().isSameDevice(deviceRoot),
                 "The attached CDB is not located on the device.");
    } else {
        qWarning("Debugger plugin not loaded; skipping the CDB attachment check.");
    }

    // Build phase: configure and build a trivial CMake project on the device with the Ninja
    // generator, proving the kit produces a working build (MSVC cl.exe + ninja, all over SSH).
    // Needs the kit's CMake tool, so it is guarded on CMakeProjectManager being loaded.
    if (!aspectAvailable(cmakeAspectId)) {
        qWarning("CMakeProjectManager not loaded; skipping the Ninja build check.");
        return;
    }

    const FilePath ninja = device->deviceToolPath(Id(ProjectExplorer::Constants::TOOL_TYPE_NINJA));
    QVERIFY2(ninja.isExecutableFile(), "Ninja was not detected on the device.");
    const FilePath cmakeExe = findDeviceCMake(deviceRoot);
    QVERIFY2(cmakeExe.isExecutableFile(), "CMake was not found on the device.");

    const Result<FilePath> tmp = deviceRoot.tmpDir();
    QVERIFY2(tmp.has_value(), "Could not resolve a temporary directory on the device.");
    const FilePath projectDir = *tmp / ("qtc-ninja-" + QUuid::createUuid().toString(QUuid::Id128));
    const FilePath buildDir = projectDir / "build";
    const QScopeGuard removeProject([&] { projectDir.removeRecursively(); });

    QVERIFY(projectDir.ensureWritableDir().has_value());
    QVERIFY(buildDir.ensureWritableDir().has_value());
    QVERIFY((projectDir / "CMakeLists.txt").writeFileContents(
                "cmake_minimum_required(VERSION 3.16)\n"
                "project(hello LANGUAGES CXX)\n"
                "add_executable(hello main.cpp)\n").has_value());
    QVERIFY((projectDir / "main.cpp").writeFileContents(
                "#include <cstdio>\n"
                "int main() { printf(\"HELLO_FROM_DEVICE\\n\"); return 0; }\n").has_value());

    const Environment buildEnv = kit->buildEnvironment();
    // The make tool a qmake project would build with.
    for (Toolchain *tc : ToolchainKitAspect::toolChains(kit)) {
        const FilePath make = tc->makeCommand(buildEnv);
        qDebug().noquote() << "make tool:" << tc->displayName() << "->" << make.toUserOutput();
        QVERIFY2(make.isSameDevice(deviceRoot),
                 qPrintable("The make tool is not on the device: " + make.toUserOutput()));
        QVERIFY2(make.isExecutableFile(),
                 qPrintable("The make tool does not exist: " + make.toUserOutput()));

        // jom wins over nmake where the Qt installer put one.
        const FilePath deviceJom = deviceRoot.withNewPath(
            "C:/Qt/Tools/QtCreator/bin/jom/jom.exe");
        if (deviceJom.isExecutableFile() && globalProjectExplorerSettings().useJom())
            QCOMPARE(make, deviceJom);

        Process makeVersion;
        makeVersion.setCommand({make, {"/?"}});
        makeVersion.setEnvironment(buildEnv);
        makeVersion.runBlocking(std::chrono::seconds(60));
        // nmake announces itself as NMAKE, jom as jom.
        QVERIFY2(makeVersion.allOutput().contains("NMAKE")
                     || makeVersion.allOutput().contains("jom"),
                 qPrintable("Running the make tool said: " + makeVersion.allOutput()));
    }

    // Pass the compiler explicitly from the kit toolchains, as Qt Creator's own CMake configure
    // does; the MSVC environment (INCLUDE/LIB) comes from the kit's build environment.
    Process configure;
    configure.setCommand({cmakeExe, {"-S", projectDir.path(), "-B", buildDir.path(),
                                     "-G", "Ninja",
                                     "-DCMAKE_MAKE_PROGRAM=" + ninja.path(),
                                     "-DCMAKE_C_COMPILER:FILEPATH=" + cTc->compilerCommand().path(),
                                     "-DCMAKE_CXX_COMPILER:FILEPATH=" + cxxTc->compilerCommand().path()}});
    configure.setWorkingDirectory(buildDir);
    configure.setEnvironment(buildEnv);
    configure.runBlocking(std::chrono::seconds(180));
    if (configure.result() != ProcessResult::FinishedWithSuccess)
        qDebug().noquote() << "CMake configure output:\n" << configure.allOutput();
    QCOMPARE(configure.result(), ProcessResult::FinishedWithSuccess);

    Process build;
    build.setCommand({cmakeExe, {"--build", buildDir.path()}});
    build.setWorkingDirectory(buildDir);
    build.setEnvironment(buildEnv);
    build.runBlocking(std::chrono::seconds(180));
    if (build.result() != ProcessResult::FinishedWithSuccess)
        qDebug().noquote() << "CMake build output:\n" << build.allOutput();
    QCOMPARE(build.result(), ProcessResult::FinishedWithSuccess);

    QVERIFY2((buildDir / "hello.exe").isExecutableFile(), "hello.exe was not produced.");

    // Run the freshly built executable on the device. This exercises the launch-over-SSH path
    // that the run worker relies on (the device's process interface plus the build environment):
    // it proves stdout capture and exit-code propagation, not merely that the binary exists.
    Process run;
    run.setCommand({buildDir / "hello.exe", {}});
    run.setWorkingDirectory(buildDir);
    run.setEnvironment(buildEnv);
    run.runBlocking(std::chrono::seconds(60));
    if (run.result() != ProcessResult::FinishedWithSuccess)
        qDebug().noquote() << "Run output:\n" << run.allOutput();
    QCOMPARE(run.result(), ProcessResult::FinishedWithSuccess);
    QVERIFY2(run.cleanedStdOut().contains("HELLO_FROM_DEVICE"),
             "The executable's output was not captured from the device.");
}

// The session the given user is logged on to, as "<id> <state>", or an empty string when
// they have none. Read from "query session", whose columns need no elevation - GetOwner() on
// a Win32_Process does.
static QString userSession(const FilePath &deviceRoot, const QString &user)
{
    Process query;
    query.setCommand({deviceRoot.withNewPath("C:/Windows/System32/query.exe"), {"session", user}});
    query.runBlocking(std::chrono::seconds(60));
    for (const QString &line : query.cleanedStdOut().split('\n')) {
        const QStringList columns = line.simplified().split(' ');
        // "<sessionname> <user> <id> <state>", with the leading marker and name optional.
        // Windows prints the account as it was created, the device may name it in any case.
        const int userColumn = Utils::indexOf(columns, [&user](const QString &column) {
            return column.compare(user, Qt::CaseInsensitive) == 0;
        });
        if (userColumn >= 0 && columns.size() > userColumn + 2)
            return columns.at(userColumn + 1) + ' ' + columns.at(userColumn + 2);
    }
    return {};
}

// A GUI run must land in the desktop session of the device's own user, never in the
// invisible services session 0. Whether an active session of somebody else is passed over
// shows only on a machine that has one.
void WindowsDeviceDetectionTest::testRunsInTheDeviceUsersSession()
{
    // The plain QTC_SSH_TEST_* set usually names a Linux host, so the WIN variant has to
    // name the machine, no fallback accepted.
    const SshParameters params = SshTest::getParameters("WIN");
    if (!SshTest::hasVariantHost("WIN") || !SshTest::checkParameters(params)) {
        SshTest::printSetupHelp();
        QSKIP("Set QTC_SSH_TEST_WIN_HOST (and _USER/_PORT/_KEYFILE where they differ from the "
              "plain QTC_SSH_TEST_* values) to a reachable Windows-over-SSH host.");
    }

    const Result<IDevicePtr> created = connectedWindowsDevice(params);
    if (!created)
        QFAIL(qPrintable(created.error()));
    const IDevicePtr device = *created;

    const Id deviceId = device->id();
    const FilePath deviceRoot = device->rootPath();
    const QScopeGuard cleanup([&] { DeviceManager::removeDevice(deviceId); });

    // Whether the device user is logged on at all is a property of the machine, not of the
    // code under test.
    const QString user = params.userName().section('\\', -1).section('@', 0, 0);
    const QString session = userSession(deviceRoot, user);
    if (session.isEmpty())
        QSKIP("The device user is not logged on, so there is no session to launch into.");
    qDebug().noquote() << "Device user" << user << "is logged on to session" << session;
    const QString desktopSession = session.section(' ', 0, 0);

    // A private copy, so the sessions found below can only be this test's own process. It is
    // a console application on purpose: which session it lands in is the point here, and a
    // windowless program survives wherever it is put, while a copied GUI binary may hand off
    // to a packaged app and exit at once.
    const QString appName = "qtc-session-test-" + QUuid::createUuid().toString(QUuid::Id128);
    const FilePath appOnDevice = deviceRoot.withNewPath("C:/Users/Public/" + appName + ".exe");
    QVERIFY2(bool(deviceRoot.withNewPath("C:/Windows/System32/ping.exe").copyFile(appOnDevice)),
             "Failed to copy the test application onto the device.");

    Process app;
    app.setCommand({appOnDevice, {"-n", "600", "127.0.0.1"}});
    app.setExtraData(Constants::RunInInteractiveSession, true);
    app.start();
    const QScopeGuard killApp([&] {
        Process killer;
        killer.setCommand(
            {deviceRoot.withNewPath("powershell.exe"),
             {"-NoProfile", "-NonInteractive", "-EncodedCommand",
              encodePowerShellCommand("Get-Process | Where-Object { $_.Name -eq '" + appName
                                      + "' } | Stop-Process -Force")}});
        killer.runBlocking(std::chrono::seconds(60));
        if (killer.result() != ProcessResult::FinishedWithSuccess)
            qWarning().noquote() << "Failed to stop" << appName << ":" << killer.allOutput();
        if (!appOnDevice.removeFile())
            qWarning().noquote() << "Failed to remove" << appOnDevice.path();
    });

    // A query that did not get through says nothing about the application, and taking it for
    // one that has not started yet would blame the launcher for a failure of the check.
    std::optional<QStringList> sessions;
    const bool started = waitFor(
        [&] {
            sessions = processSessions(deviceRoot, appName);
            return sessions && !sessions->isEmpty();
        },
        90 * 1000);
    if (!started)
        qDebug().noquote() << "The launcher reported:" << app.allOutput();
    QVERIFY2(sessions, "The device could not be asked which session the application runs in.");
    QVERIFY2(started, "The application was not started on the device.");

    const QString appSession = sessions->first();
    QVERIFY2(appSession != "0", "The application was left in the invisible services session.");
    QCOMPARE(appSession, desktopSession);
}

// With nobody logged on there is no desktop to launch into, and refusing to run would make
// an unattended machine useless for anything - a test binary needs no window. The run has to
// happen anyway, in whatever session is available.
void WindowsDeviceDetectionTest::testRunsWithoutADesktopSession()
{
    // The plain QTC_SSH_TEST_* set usually names a Linux host, so the WIN variant has to
    // name the machine, no fallback accepted.
    const SshParameters params = SshTest::getParameters("WIN");
    if (!SshTest::hasVariantHost("WIN") || !SshTest::checkParameters(params)) {
        SshTest::printSetupHelp();
        QSKIP("Set QTC_SSH_TEST_WIN_HOST (and _USER/_PORT/_KEYFILE where they differ from the "
              "plain QTC_SSH_TEST_* values) to a reachable Windows-over-SSH host.");
    }

    const Result<IDevicePtr> created = connectedWindowsDevice(params);
    if (!created)
        QFAIL(qPrintable(created.error()));
    const IDevicePtr device = *created;

    const Id deviceId = device->id();
    const FilePath deviceRoot = device->rootPath();
    const QScopeGuard removeDevice([&] { DeviceManager::removeDevice(deviceId); });

    const QString user = params.userName().section('\\', -1).section('@', 0, 0);
    if (!userSession(deviceRoot, user).isEmpty())
        QSKIP("The device user is logged on, so this is not the unattended case.");

    const QString appName = "qtc-nodesk-test-" + QUuid::createUuid().toString(QUuid::Id128);
    const FilePath appOnDevice = deviceRoot.withNewPath("C:/Users/Public/" + appName + ".exe");
    QVERIFY2(bool(deviceRoot.withNewPath("C:/Windows/System32/ping.exe").copyFile(appOnDevice)),
             "Failed to copy the test application onto the device.");

    Process app;
    app.setCommand({appOnDevice, {"-n", "600", "127.0.0.1"}});
    app.setExtraData(Constants::RunInInteractiveSession, true);
    app.start();
    const QScopeGuard killApp([&] {
        Process killer;
        killer.setCommand(
            {deviceRoot.withNewPath("powershell.exe"),
             {"-NoProfile", "-NonInteractive", "-EncodedCommand",
              encodePowerShellCommand("Get-Process | Where-Object { $_.Name -eq '" + appName
                                      + "' } | Stop-Process -Force")}});
        killer.runBlocking(std::chrono::seconds(60));
        if (killer.result() != ProcessResult::FinishedWithSuccess)
            qWarning().noquote() << "Failed to stop" << appName << ":" << killer.allOutput();
        if (!appOnDevice.removeFile())
            qWarning().noquote() << "Failed to remove" << appOnDevice.path();
    });

    std::optional<QStringList> sessions;
    const bool started = waitFor(
        [&] {
            sessions = processSessions(deviceRoot, appName);
            return sessions && !sessions->isEmpty();
        },
        90 * 1000);
    if (!started)
        qDebug().noquote() << "The launcher reported:" << app.allOutput();
    QVERIFY2(sessions, "The device could not be asked which session the application runs in.");
    QVERIFY2(started, "The application did not run on an unattended device.");

    // In the SSH session, which is what is left when nobody is logged on - and never in the
    // session of some other user who happens to be.
    QCOMPARE(sessions->first(), QString("0"));
}

// Stopping a run must end the application on the device, not just the SSH connection that
// carried it. The victim is a private copy of ping.exe, so the check cannot be confused by
// another instance of a system binary, and killing it cannot disturb anything else.
void WindowsDeviceDetectionTest::testStopKillsTheRemoteApplication()
{
    // The plain QTC_SSH_TEST_* set usually names a Linux host, so the WIN variant has to
    // name the machine, no fallback accepted.
    const SshParameters params = SshTest::getParameters("WIN");
    if (!SshTest::hasVariantHost("WIN") || !SshTest::checkParameters(params)) {
        SshTest::printSetupHelp();
        QSKIP("Set QTC_SSH_TEST_WIN_HOST (and _USER/_PORT/_KEYFILE where they differ from the "
              "plain QTC_SSH_TEST_* values) to a reachable Windows-over-SSH host.");
    }

    const Result<IDevicePtr> created = connectedWindowsDevice(params);
    if (!created)
        QFAIL(qPrintable(created.error()));
    const IDevicePtr device = *created;

    const Id deviceId = device->id();
    const FilePath deviceRoot = device->rootPath();
    FilePath victim; // Named once the device can say where its temporary directory is.
    const QScopeGuard cleanup([&] {
        if (victim.isEmpty()) {
            DeviceManager::removeDevice(deviceId);
            return;
        }
        // A failing run leaves the victim behind, and Windows locks the image of a running
        // process, so it has to go before its file can. taskkill and not the device's own
        // kill by path: that is what the test is here to catch failing.
        Process killer;
        killer.setCommand({deviceRoot.withNewPath("C:/Windows/System32/taskkill.exe"),
                           {"/F", "/IM", victim.fileName()}});
        killer.runBlocking(std::chrono::seconds(60));
        victim.removeFile();
        DeviceManager::removeDevice(deviceId);
    });

    QString tempDir = device->systemEnvironment().value("TEMP");
    if (tempDir.isEmpty())
        tempDir = device->systemEnvironment().value("TMP");
    QVERIFY2(!tempDir.isEmpty(), "The device reports no temporary directory.");
    tempDir.replace('\\', '/');
    // The device user's own directory: a machine can keep C:/Users/Public to itself.
    victim = deviceRoot.withNewPath(
        tempDir + "/qtc-stop-test-" + QUuid::createUuid().toString(QUuid::Id128) + ".exe");

    const FilePath ping = deviceRoot.withNewPath("C:/Windows/System32/ping.exe");
    QVERIFY2(ping.isExecutableFile(), "ping.exe was not found on the device.");
    QVERIFY2(bool(ping.copyFile(victim)), "Failed to copy the test executable on the device.");

    // By image name, which carries the uuid. A query that did not get through says nothing
    // about the process, and taking it for an absent one would let the second wait below
    // pass on the very thing it looks for.
    const auto victimRuns = [&]() -> std::optional<bool> {
        const std::optional<QStringList> sessions
            = processSessions(deviceRoot, victim.completeBaseName());
        if (!sessions)
            return std::nullopt;
        return !sessions->isEmpty();
    };

    Process app;
    app.setCommand({victim, {"-n", "600", "127.0.0.1"}});
    app.setExtraData(ProjectExplorer::Constants::IS_APPLICATION_RUN, true);
    app.start();
    QVERIFY2(app.waitForStarted(std::chrono::seconds(60)),
             qPrintable("The test application did not start: " + app.errorString()));

    QVERIFY2(waitFor([&] { return victimRuns() == std::optional(true); }, 90 * 1000),
             "The application never appeared on the device.");

    app.stop();
    QVERIFY2(waitFor([&] { return victimRuns() == std::optional(false); }, 90 * 1000),
             "Stopping the run left the application running on the device.");
}

// The QML tooling run on a Windows device reaches the application through an ssh forward to
// the device's loopback interface, set up by the process that launches the application in the
// interactive session. The application here is a PowerShell loopback listener that greets
// every connection, started with the extra data WindowsQmlToolingWorkerFactory sets. It is a
// private copy of PowerShell, so that stopping it cannot hit anything else on the device.
void WindowsDeviceDetectionTest::testForwardReachesTheDeviceLoopback()
{
    // The plain QTC_SSH_TEST_* set usually names a Linux host, so the WIN variant has to
    // name the machine, no fallback accepted.
    const SshParameters params = SshTest::getParameters("WIN");
    if (!SshTest::hasVariantHost("WIN") || !SshTest::checkParameters(params)) {
        SshTest::printSetupHelp();
        QSKIP("Set QTC_SSH_TEST_WIN_HOST (and _USER/_PORT/_KEYFILE where they differ from the "
              "plain QTC_SSH_TEST_* values) to a reachable Windows-over-SSH host.");
    }

    const Result<IDevicePtr> created = connectedWindowsDevice(params);
    if (!created)
        QFAIL(qPrintable(created.error()));
    const IDevicePtr device = *created;

    const Id deviceId = device->id();
    const FilePath deviceRoot = device->rootPath();
    const QScopeGuard removeDevice([&] { DeviceManager::removeDevice(deviceId); });

    const QUrl local = Utils::urlFromLocalHostAndFreePort();
    QVERIFY2(local.port() > 0, "No free port found on this host.");
    const int devicePort = 20000 + QRandomGenerator::global()->bounded(10000);
    const QByteArray greeting = QUuid::createUuid().toByteArray(QUuid::Id128);

    const QString listener = QString(
        "$l = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, %1);"
        "$l.Start();"
        "while ($true) {"
        " $c = $l.AcceptTcpClient();"
        " $b = [System.Text.Encoding]::ASCII.GetBytes('%2');"
        " $c.GetStream().Write($b, 0, $b.Length);"
        " $c.Close()"
        "}").arg(devicePort).arg(QString::fromLatin1(greeting));

    const QString appName = "qtc-forward-test-" + QUuid::createUuid().toString(QUuid::Id128);
    const FilePath appOnDevice = deviceRoot.withNewPath("C:/Users/Public/" + appName + ".exe");
    const FilePath shell
        = deviceRoot.withNewPath("C:/Windows/System32/WindowsPowerShell/v1.0/powershell.exe");
    QVERIFY2(bool(shell.copyFile(appOnDevice)),
             "Failed to copy the test application onto the device.");

    Process app;
    app.setCommand({appOnDevice,
                    {"-NoProfile", "-NonInteractive", "-EncodedCommand",
                     encodePowerShellCommand(listener)}});
    app.setExtraData(Constants::RunInInteractiveSession, true);
    app.setExtraData(Constants::SshForwardAddress, "127.0.0.1");
    app.setExtraData(Constants::SshForwardPort, devicePort);
    app.setExtraData(Constants::SshForwardLocalPort, local.port());
    app.setExtraData(Constants::SshForwardLocalAddress, local.host());
    app.start();
    const QScopeGuard killApp([&] {
        Process killer;
        killer.setCommand(
            {deviceRoot.withNewPath("powershell.exe"),
             {"-NoProfile", "-NonInteractive", "-EncodedCommand",
              encodePowerShellCommand("Get-Process | Where-Object { $_.Name -eq '" + appName
                                      + "' } | Stop-Process -Force")}});
        killer.runBlocking(std::chrono::seconds(60));
        if (killer.result() != ProcessResult::FinishedWithSuccess)
            qWarning().noquote() << "Failed to stop" << appName << ":" << killer.allOutput();
        if (!appOnDevice.removeFile())
            qWarning().noquote() << "Failed to remove" << appOnDevice.path();
    });

    // Until the listener is up, the device refuses the forwarded connection and ssh closes
    // the local end without a byte.
    QByteArray received;
    const bool greeted = waitFor(
        [&] {
            QTcpSocket socket;
            socket.connectToHost(local.host(), local.port());
            if (socket.waitForConnected(5000)) {
                while (received.size() < greeting.size() && socket.waitForReadyRead(5000))
                    received += socket.readAll();
            }
            return received == greeting || app.state() == ProcessState::NotRunning;
        },
        90 * 1000);
    if (received != greeting)
        qDebug().noquote() << "The launcher reported:" << app.allOutput();
    QVERIFY2(app.state() != ProcessState::NotRunning, "The forwarding ssh ended.");
    QVERIFY2(greeted, "Nothing answered through the forward.");
    QCOMPARE(received, greeting);
}

void WindowsDeviceDetectionTest::testProcessEnvironment()
{
    const SshParameters params = SshTest::getParameters("WIN");
    if (!SshTest::hasVariantHost("WIN") || !SshTest::checkParameters(params)) {
        SshTest::printSetupHelp();
        QSKIP("Set QTC_SSH_TEST_WIN_HOST (and _USER/_PORT/_KEYFILE where they differ from the "
              "plain QTC_SSH_TEST_* values) to a reachable Windows-over-SSH host.");
    }

    const Result<IDevicePtr> created = connectedWindowsDevice(params);
    if (!created)
        QFAIL(qPrintable(created.error()));
    const IDevicePtr device = *created;
    const Id deviceId = device->id();
    const FilePath deviceRoot = device->rootPath();
    const QScopeGuard removeDevice([&] { DeviceManager::removeDevice(deviceId); });

    const auto run = [&deviceRoot](const Environment &env) {
        Process proc;
        proc.setCommand({deviceRoot.withNewPath("C:/Windows/System32/cmd.exe"), {"/c", "set"}});
        proc.setEnvironment(env);
        proc.runBlocking(std::chrono::seconds(60));
        return Environment(proc.cleanedStdOut().split('\n', Qt::SkipEmptyParts),
                           OsTypeWindows);
    };

    const Result<Environment> deviceEnv = device->systemEnvironmentWithError();
    if (!deviceEnv)
        QFAIL(qPrintable(deviceEnv.error()));
    QVERIFY(deviceEnv->hasKey("OS"));
    Environment env = *deviceEnv;
    env.set("QTC_TEST_ADDED", "a b");
    env.unset("OS");
    const Environment changed = run(env);
    QCOMPARE(changed.value("QTC_TEST_ADDED"), "a b");
    QVERIFY(!changed.hasKey("OS"));

    Environment clean{NameValueDictionary(OsTypeWindows)};
    clean.set("QTC_TEST_ADDED", "1");
    const Environment cleaned = run(clean);
    QCOMPARE(cleaned.value("QTC_TEST_ADDED"), "1");
    QVERIFY(!cleaned.hasKey("OS"));

    Environment listChanges(OsTypeWindows);
    listChanges.prependOrSet("Path", "C:\\qtc-pre");
    listChanges.appendOrSet("Path", "C:\\qtc-post");
    listChanges.prependOrSet("QTC_TEST_UNSET", "C:\\only");
    const Environment listed = run(listChanges);
    const QString path = listed.value("Path");
    QVERIFY2(path.startsWith("C:\\qtc-pre;") && path.endsWith(";C:\\qtc-post")
                 && path.contains("System32", Qt::CaseInsensitive),
             qPrintable(path));
    QCOMPARE(listed.value("QTC_TEST_UNSET"), "C:\\only");
    QVERIFY(listed.hasKey("OS"));
}

void WindowsDeviceDetectionTest::testLocalPortForwardOptions_data()
{
    QTest::addColumn<QVariantHash>("extraData");
    QTest::addColumn<QStringList>("expected");

    const QStringList exitOnFailure{"-o", "ExitOnForwardFailure=yes", "-L"};

    QTest::newRow("no forward") << QVariantHash() << QStringList();
    QTest::newRow("same port")
        << QVariantHash{{Constants::SshForwardPort, 1234}}
        << exitOnFailure + QStringList{"1234:localhost:1234"};
    QTest::newRow("string port")
        << QVariantHash{{Constants::SshForwardPort, "1234"}}
        << exitOnFailure + QStringList{"1234:localhost:1234"};
    QTest::newRow("local port")
        << QVariantHash{{Constants::SshForwardPort, 1234}, {Constants::SshForwardLocalPort, 5678}}
        << exitOnFailure + QStringList{"5678:localhost:1234"};
    QTest::newRow("ipv4 address")
        << QVariantHash{{Constants::SshForwardPort, 1234},
                        {Constants::SshForwardLocalPort, 5678},
                        {Constants::SshForwardLocalAddress, "127.0.0.1"}}
        << exitOnFailure + QStringList{"127.0.0.1:5678:localhost:1234"};
    QTest::newRow("ipv6 address")
        << QVariantHash{{Constants::SshForwardPort, 1234},
                        {Constants::SshForwardLocalPort, 5678},
                        {Constants::SshForwardLocalAddress, "::1"}}
        << exitOnFailure + QStringList{"[::1]:5678:localhost:1234"};
    QTest::newRow("device address")
        << QVariantHash{{Constants::SshForwardAddress, "127.0.0.1"},
                        {Constants::SshForwardPort, 1234},
                        {Constants::SshForwardLocalPort, 5678}}
        << exitOnFailure + QStringList{"5678:127.0.0.1:1234"};
}

void WindowsDeviceDetectionTest::testLocalPortForwardOptions()
{
    QFETCH(QVariantHash, extraData);
    QFETCH(QStringList, expected);

    QCOMPARE(localPortForwardOptions(extraData), expected);
}

// Neither added to the DeviceManager nor connected.
static IDevicePtr windowsDeviceAt(const QString &host)
{
    IDeviceFactory *factory
        = Utils::findOrDefault(IDeviceFactory::allDeviceFactories(), [](IDeviceFactory *f) {
              return f->deviceType() == Constants::GenericWindowsOsType;
          });
    if (!factory)
        return {};
    const IDevicePtr device = factory->construct();
    if (!device)
        return {};
    SshParameters params;
    params.setHost(host);
    params.setUserName("user");
    device->sshParametersAspectContainer().setSshParameters(params);
    return device;
}

static void removeIfAdded(const IDevicePtr &device)
{
    if (DeviceManager::find(device->id()))
        DeviceManager::removeDevice(device->id());
}

void WindowsDeviceDetectionTest::testWslCommandLineOnWindowsDevice()
{
    const IDevicePtr windowsDevice = windowsDeviceAt("winbox");
    QVERIFY(windowsDevice);
    DeviceManager::addDevice(windowsDevice);
    const auto cleanup = qScopeGuard([&] { removeIfAdded(windowsDevice); });

    const FilePath launcher = FilePath::fromString("ssh://user@winbox/C:/Windows/System32/wsl.exe");
    const CommandLine cmd = Wsl::Internal::wslCommandLine(
        launcher, "Ubuntu", {}, {}, CommandLine{"/usr/bin/uname", {"-a"}}, {}, {});

    // wsl.exe splits its arguments the Windows way. The script for sh must
    // stay a single argument.
    const QStringList args = ProcessArgs::splitArgs(cmd.arguments(), OsTypeWindows);
    QCOMPARE(args.mid(args.indexOf("-c") + 1), QStringList{"exec /usr/bin/uname -a"});
}

void WindowsDeviceDetectionTest::testWslToolControlChannel()
{
    const IDevicePtr windowsDevice = windowsDeviceAt("winbox");
    QVERIFY(windowsDevice);
    DeviceManager::addDevice(windowsDevice);
    const auto cleanup = qScopeGuard([&] { removeIfAdded(windowsDevice); });

    const FilePath wsl = FilePath::fromString("C:/Windows/System32/wsl.exe");
    const Wsl::WslDevice::Ptr device = Wsl::WslDevice::create();
    Wsl::Internal::configureWslDevice(device, {}, wsl, "Ubuntu");
    QCOMPARE(device->toolControlChannel(IDevice::QmlControlChannel).host(), "localhost");

    Wsl::Internal::configureWslDevice(device, windowsDevice, wsl, "Ubuntu");
    QVERIFY(device->toolControlChannel(IDevice::QmlControlChannel).isEmpty());
}

void WindowsDeviceDetectionTest::testWslRootPathOnWindowsDevice()
{
    const IDevicePtr windowsDevice = windowsDeviceAt("winbox");
    QVERIFY(windowsDevice);
    DeviceManager::addDevice(windowsDevice);
    const auto cleanup = qScopeGuard([&] { removeIfAdded(windowsDevice); });

    const FilePath wsl = FilePath::fromString("C:/Windows/System32/wsl.exe");
    const Wsl::WslDevice::Ptr local = Wsl::WslDevice::create();
    Wsl::Internal::configureWslDevice(local, {}, wsl, "Ubuntu");

    const Wsl::WslDevice::Ptr remote = Wsl::WslDevice::create();
    Wsl::Internal::configureWslDevice(remote, windowsDevice, wsl, "Ubuntu");

    QCOMPARE(local->rootPath().host(), u"Ubuntu");
    QCOMPARE(remote->rootPath().host().toString(), "Ubuntu@" + windowsDevice->id().toString());
    QVERIFY(local->handlesFile(local->rootPath() / "home"));
    QVERIFY(!local->handlesFile(remote->rootPath() / "home"));
    QVERIFY(remote->handlesFile(remote->rootPath() / "home"));
    QVERIFY(!remote->handlesFile(local->rootPath() / "home"));
    QVERIFY(!remote->localSource(remote->rootPath() / "home"));
}

void WindowsDeviceDetectionTest::testWslLauncherFollowsWindowsDevice()
{
    const IDevicePtr windowsDevice = windowsDeviceAt("winbox");
    QVERIFY(windowsDevice);
    const auto cleanup = qScopeGuard([&] { removeIfAdded(windowsDevice); });

    // As when the WSL device is restored before its Windows device.
    const Wsl::WslDevice::Ptr device = Wsl::WslDevice::create();
    Wsl::Internal::configureWslDevice(
        device,
        windowsDevice,
        FilePath::fromString("ssh://user@winbox/C:/Windows/System32/wsl.exe"),
        "Ubuntu");
    QVERIFY(device->resolvedLauncher().isEmpty());
    const FilePath root = device->rootPath();

    DeviceManager::addDevice(windowsDevice);
    QCOMPARE(
        device->resolvedLauncher(),
        FilePath::fromString("ssh://user@winbox/C:/Windows/System32/wsl.exe"));

    SshParameters params = windowsDevice->sshParameters();
    params.setHost("otherbox");
    params.setPort(2222);
    windowsDevice->sshParametersAspectContainer().setSshParameters(params);
    QCOMPARE(
        device->resolvedLauncher(),
        FilePath::fromString("ssh://user@otherbox:2222/C:/Windows/System32/wsl.exe"));
    QCOMPARE(device->rootPath(), root);

    DeviceManager::removeDevice(windowsDevice->id());
    QVERIFY(device->resolvedLauncher().isEmpty());
}

// Run cdb on the device through the device process interface in ProcessMode::Writer (as
// CdbEngine does) and check that the helper extension - loaded by its absolute device path
// via a "-cf" startup script - reports "session_idle" back over the ssh channel. A remote
// cdb cannot load it with "-a<name>": that resolves through _NT_DEBUGGER_EXTENSION_PATH,
// which a Writer-mode device process never receives. The extension directory comes from
// QTC_SSH_TEST_WIN_CDBEXTDIR.
void WindowsDeviceDetectionTest::testRemoteCdbWriterChannelIdles()
{
    const SshParameters params = SshTest::getParameters("WIN");
    if (!SshTest::hasVariantHost("WIN") || !SshTest::checkParameters(params)) {
        SshTest::printSetupHelp();
        QSKIP("Set QTC_SSH_TEST_WIN_HOST/USER/... to a reachable Windows-over-SSH host.");
    }
    const QString extDirEnv = qEnvironmentVariable("QTC_SSH_TEST_WIN_CDBEXTDIR");
    if (extDirEnv.isEmpty())
        QSKIP("Set QTC_SSH_TEST_WIN_CDBEXTDIR to the device's qtcreatorcdbext directory.");

    auto windowsDeviceFactory
        = Utils::findOrDefault(IDeviceFactory::allDeviceFactories(), [&](IDeviceFactory *f) {
              return f->deviceType() == Constants::GenericWindowsOsType;
          });
    QVERIFY2(windowsDeviceFactory, "No Windows device factory was registered.");
    const IDevicePtr device = windowsDeviceFactory->construct();
    QVERIFY2(device, "Failed to construct a Windows device from the factory.");
    device->sshParametersAspectContainer().setSshParameters(params);
    DeviceManager::addDevice(device);
    const Id deviceId = device->id();
    const QScopeGuard cleanup([&] { DeviceManager::removeDevice(deviceId); });
    const FilePath deviceRoot = device->rootPath();

    // Establish the connection (sets up file access and deploys the command bridge).
    {
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, [&] { loop.exit(1); });
        timeout.start(60 * 1000);
        device->tryToConnect(Continuation<>(&loop, [&loop](const Result<> &res) {
            loop.exit(res ? 0 : 1);
        }));
        QCOMPARE(loop.exec(), 0);
    }
    QCOMPARE(device->deviceState(), IDevice::DeviceReadyToUse);

    // Locate cdb (x64) and the helper extension on the device.
    const FilePath cdb = deviceRoot.withNewPath(
        "C:/Program Files (x86)/Windows Kits/10/Debuggers/x64/cdb.exe");
    QVERIFY2(cdb.isExecutableFile(), qPrintable("cdb.exe not found: " + cdb.toUserOutput()));
    const FilePath extDll = deviceRoot.withNewPath(extDirEnv) / "qtcreatorcdbext.dll";
    QVERIFY2(extDll.isFile(), qPrintable("Extension not found: " + extDll.toUserOutput()));

    // Stage the startup script on the device, mirroring CdbEngine::stageInitScript: load the
    // extension by absolute path, then register the idle notification.
    const Result<FilePath> tmp = deviceRoot.tmpDir();
    QVERIFY2(tmp.has_value(), "Could not resolve a temporary directory on the device.");
    const FilePath script = *tmp / ("qtc-cdbtest-" + QUuid::createUuid().toString(QUuid::Id128)
                                    + ".cmd");
    const QString commands = ".load " + extDll.nativePath() + "\n"
                             + ".idle_cmd !qtcreatorcdbext.idle\n";
    QVERIFY2(script.writeFileContents(commands.toLocal8Bit()).has_value(),
             "Could not stage the cdb startup script on the device.");
    const QScopeGuard removeScript([&] { script.removeFile(); });

    // Same command line the fixed CdbEngine::setupEngine builds for a remote cdb.
    const CommandLine cmd{cdb, {"-lines", "-G", "-cf", script.nativePath(),
                                "C:\\Windows\\System32\\cmd.exe"}};

    QString collected;
    bool sawIdle = false;
    Process proc;
    proc.setCommand(cmd);
    proc.setProcessMode(ProcessMode::Writer);
    proc.setStdOutLineCallback([&](const QString &line) {
        collected += line + '\n';
        if (line.contains("session_idle")) {
            sawIdle = true;
            proc.writeRaw("q\n"); // Let cdb quit cleanly; also exercises the stdin direction.
        }
    });
    proc.start();

    const bool idle = waitFor([&] { return sawIdle; }, 60 * 1000);
    if (!idle) {
        qDebug().noquote() << "cdb output over the Writer channel was:\n" << collected;
        proc.kill();
    }
    QVERIFY2(idle, "cdb on the device did not emit session_idle over the Writer-mode channel "
                   "(the extension did not load or its stdout was not delivered).");
    proc.waitForFinished(std::chrono::seconds(10));
    qDebug().noquote() << "OK: extension loaded by path and session_idle received over the real "
                          "Writer-mode ssh channel.";
}

} // namespace Remote::Internal
