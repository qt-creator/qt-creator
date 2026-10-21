// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "dockerdebuggertest.h"

#include <debugger/debuggerrunconfigurationaspect.h>

#include "dockerapi.h"
#include "dockerdevice.h"
#include "dockersettings.h"

#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/kit.h>
#include <projectexplorer/kitmanager.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/runcontrol.h>

#include <utils/aspects.h>
#include <utils/portlist.h>
#include <utils/qtcprocess.h>

#include <QtTaskTree/QTaskTree>

#include <QLoggingCategory>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>

#include <memory>

using namespace ProjectExplorer;
using namespace QtTaskTree;
using namespace Utils;

namespace Docker::Internal {

// Verifies the fix for QTCREATORBUG-34093, part 2:
// DebuggerRunWorkerFactory now calls requestQmlChannel() for Docker devices
// when QML debugging is enabled. Before the fix no QML channel port was ever
// allocated and the application waited indefinitely for the debugger.

class DockerQmlChannelTest : public QObject
{
    Q_OBJECT

private:
    // Build AspectContainerData with QML debugging enabled and C++/Python disabled.
    static AspectContainerData makeQmlOnlyAspectData()
    {
        AspectContainerData data;
        data.append(Debugger::DebuggerRunConfigurationAspect::Data::createQmlTestData());
        return data;
    }

    // Build AspectContainerData with both C++ and QML debugging enabled.
    static AspectContainerData makeCppAndQmlAspectData()
    {
        AspectContainerData data;
        data.append(Debugger::DebuggerRunConfigurationAspect::Data::createCppAndQmlTestData());
        return data;
    }

private slots:
    void cleanupTestCase()
    {
        for (Kit *k : std::as_const(m_kits))
            KitManager::deregisterKit(k);
        m_kits.clear();
    }

    // Test 1: Docker device + QML debugging -> requestQmlChannel() must be called.
    void testDockerQmlDebuggingRequestsQmlChannel()
    {
        auto device = DockerDevice::create(&dockerSettings());

        Kit *kit = KitManager::registerKit([](Kit *k) {
            k->setUnexpandedDisplayName("Docker_DockerDebuggerTest");
        });
        QVERIFY(kit);
        m_kits.append(kit);

        auto *rc = new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
        // setKit() sets d->data.kit and calls setDevice(RunDeviceKitAspect::device(kit)).
        // The kit has no device, so setDevice(nullptr) is called first, then
        // setDeviceForTest() overrides it with the Docker device.
        rc->setKit(kit);
        rc->setDeviceForTest(device);
        rc->setRunConfigIdForTest(ProjectExplorer::Constants::CMAKE_RUNCONFIG_ID);
        rc->setAspectDataForTest(makeQmlOnlyAspectData());

        // createRecipe() finds DebuggerRunWorkerFactory and calls its recipe producer.
        // The producer calls requestQmlChannel() as a side effect when the device
        // is DockerDeviceType and isQmlDebugging() is true.
        rc->createRecipe(ProjectExplorer::Constants::DEBUG_RUN_MODE);

        QVERIFY(rc->usesQmlChannel());
        delete rc;
    }

    // Test 2: Docker device + C++ and QML debugging -> requestQmlChannel() must be called.
    // Regression test for QTCREATORBUG-34093: debugging both languages must also trigger
    // requestQmlChannel() so that a QML channel port is allocated before
    // fixupParameters() looks at m_qmlServer.
    void testDockerCppAndQmlDebuggingRequestsQmlChannel()
    {
        auto device = DockerDevice::create(&dockerSettings());

        Kit *kit = KitManager::registerKit([](Kit *k) {
            k->setUnexpandedDisplayName("Docker_CppAndQmlDebuggerTest");
        });
        QVERIFY(kit);
        m_kits.append(kit);

        auto *rc = new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
        rc->setKit(kit);
        rc->setDeviceForTest(device);
        rc->setRunConfigIdForTest(ProjectExplorer::Constants::CMAKE_RUNCONFIG_ID);
        rc->setAspectDataForTest(makeCppAndQmlAspectData());

        rc->createRecipe(ProjectExplorer::Constants::DEBUG_RUN_MODE);

        QVERIFY(rc->usesQmlChannel());
        delete rc;
    }

    // Test 3: Non-Docker device (no device) + QML debugging -> no requestQmlChannel().
    void testNonDockerQmlDebuggingDoesNotRequestQmlChannel()
    {
        Kit *kit = KitManager::registerKit([](Kit *k) {
            k->setUnexpandedDisplayName("Docker_NonDockerDebuggerTest");
        });
        QVERIFY(kit);
        m_kits.append(kit);

        auto *rc = new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
        rc->setKit(kit);
        // No device set -> condition "device && type != DESKTOP" is false.
        rc->setRunConfigIdForTest(ProjectExplorer::Constants::CMAKE_RUNCONFIG_ID);
        rc->setAspectDataForTest(makeQmlOnlyAspectData());
        rc->createRecipe(ProjectExplorer::Constants::DEBUG_RUN_MODE);

        QVERIFY(!rc->usesQmlChannel());
        delete rc;
    }

private:
    QList<Kit *> m_kits;
};

QObject *createDockerQmlChannelTest()
{
    return new DockerQmlChannelTest;
}

// DockerPortsGatheringTest
//
// QTCREATORBUG-34093, part 1:
// portsGatheringRecipe() reads /proc/net/tcp and /proc/net/tcp6 directly via
// docker exec, bypassing the isReadableDir("/proc/net") probe that returned
// false through the Docker file-access bridge.
//
// Requires a running Docker daemon and alpine:latest; skipped automatically
// when either is unavailable.

class DockerPortsGatheringTest : public QObject
{
    Q_OBJECT

private:
    DockerDevice::Ptr m_device;

private slots:
    void initTestCase()
    {
        if (!DockerApi::instance()->canConnect())
            QSKIP("Docker daemon is not reachable");

        const FilePath dockerBin = dockerSettings().binaryPath.effectiveBinary();
        Process imageCheck;
        imageCheck.setCommand({dockerBin, {"image", "inspect", "alpine:latest",
                                           "--format", "{{.Id}}"}});
        imageCheck.runBlocking();
        if (imageCheck.result() != ProcessResult::FinishedWithSuccess)
            QSKIP("alpine:latest not available; run: docker pull alpine:latest");

        m_device = DockerDevice::create(&dockerSettings());
        m_device->repo.setValue("alpine");
        m_device->tag.setValue("latest");
        m_device->imageId.setValue(imageCheck.stdOut().trimmed());

        DeviceManager::addDevice(m_device);

        const Result<> r = m_device->updateContainerAccess();
        if (!r)
            QSKIP(qPrintable("Failed to start Docker container: " + r.error()));
    }

    void cleanupTestCase()
    {
        // When the container is killed, the bridge process exits with code -1.
        // The CmdBridgeClient logs expected errors during this forced teardown.
        // Suppress the category for cleanup so they do not pollute test output.
        QLoggingCategory::setFilterRules("qtc.cmdbridge.client=false");
        if (m_device) {
            DeviceManager::removeDevice(m_device->id());
            m_device->shutdown();
        }
        m_device.reset();
        QLoggingCategory::setFilterRules("");
    }

    // Runs first: the other tests replace the device's free ports.
    // Verifies that the ports offered for QML debugging are reachable from the
    // host under the address the tools connect to.
    void testFreePortIsReachableFromHost()
    {
        PortList ports = m_device->freePorts();
        QVERIFY(ports.count() > 0);
        const quint16 port = ports.getNextFreePort({}).number();
        const QString host = m_device->toolControlChannel(IDevice::QmlControlChannel).host();
        // The ports are published on 127.0.0.1 only. A name can resolve to ::1 first,
        // which Windows takes seconds to refuse.
        QCOMPARE(host, "127.0.0.1");

        Process server;
        server.setCommand(CommandLine{
            m_device->filePath("/bin/sh"),
            {"-c", QString("while true; do echo reachable | nc -l -p %1; done").arg(port)}});
        server.start();
        // Closing it earlier would have no process ID to signal yet.
        QVERIFY(server.waitForStarted());

        // The connection is refused until the container side listens. QTRY_* evaluates
        // its condition once more after it first holds, so remember the answer.
        QByteArray received;
        const auto probe = [&received, &host, port] {
            QTcpSocket socket;
            socket.connectToHost(host, port);
            if (socket.waitForConnected(1000) && socket.waitForReadyRead(3000))
                received = socket.readAll();
            return !received.isEmpty();
        };
        QTRY_VERIFY2_WITH_TIMEOUT(
            !received.isEmpty() || probe(),
            qPrintable(QString("server running: %1, port %2").arg(server.isRunning()).arg(port)),
            30000);
        QCOMPARE(received.trimmed(), QByteArray("reachable"));
        server.close();
    }

    // Verifies that portsGatheringRecipe() succeeds inside a Docker container.
    void testPortsGatheringRecipeSucceeds()
    {
        m_device->setFreePorts(PortList::fromString("10000-10099"));

        // Capture the result inside the tree: storage data is freed when the tree
        // is destroyed on return from runBlocking(), so it must not be accessed after.
        bool portsValid = false;
        QString portsError;
        const Storage<PortsOutputData> output;
        const auto onDone = [&portsValid, &portsError, output] {
            portsValid = bool(*output);
            if (!portsValid)
                portsError = (*output).error();
        };

        const DoneWith doneWith = QTaskTree::runBlocking(
            Group{output, m_device->portsGatheringRecipe(output), onGroupDone(onDone)});

        QCOMPARE(doneWith, DoneWith::Success);
        QVERIFY2(portsValid, qPrintable(portsError));
    }

    // Verifies that a port actively listened on inside the container is detected.
    void testPortsGatheringRecipeFindsListeningPort()
    {
        constexpr quint16 testPort = 10003;
        m_device->setFreePorts(PortList::fromString("10000-10099"));

        // Start nc in the background and poll /proc/net/tcp until the port
        // appears. The shell returns only once the socket is confirmed bound,
        // so no fixed sleep is needed on the host side.
        const QString portHex = QString("%1").arg(testPort, 4, 16, QChar('0')).toUpper();
        Process plant;
        plant.setCommand(CommandLine{
            m_device->filePath("/bin/sh"),
            {"-c", QString("nc -l -p %1 & "
                           "until grep -q ':%2 ' /proc/net/tcp /proc/net/tcp6 2>/dev/null; "
                           "do :; done").arg(testPort).arg(portHex)}});
        plant.runBlocking();

        QList<Port> foundPorts;
        QString portsError;
        const Storage<PortsOutputData> output;
        const auto onDone = [&foundPorts, &portsError, output] {
            if (*output)
                foundPorts = **output;
            else
                portsError = (*output).error();
        };

        const DoneWith doneWith = QTaskTree::runBlocking(
            Group{output, m_device->portsGatheringRecipe(output), onGroupDone(onDone)});

        QCOMPARE(doneWith, DoneWith::Success);
        QVERIFY2(portsError.isEmpty(), qPrintable(portsError));
        QVERIFY2(foundPorts.contains(Port(testPort)),
                 qPrintable(QString("Port %1 not found in /proc/net/tcp output").arg(testPort)));
    }

    void testProcessEnvironment()
    {
        emit m_device->environment.fetchRequested();
        const std::optional<Environment> captured = m_device->environment.remoteEnvironment();
        QVERIFY(captured);
        const EnvironmentChanges oldChanges = m_device->environment.value();
        const QScopeGuard restore([&] {
            m_device->environment.setValue(oldChanges);
            m_device->environment.setRemoteEnvironment(*captured);
        });
        Environment fromEntryPoint = *captured;
        fromEntryPoint.set("QTC_TEST_ENTRYPOINT", "e");
        fromEntryPoint.set("BASH_FUNC_f%%", "() {  :\n}");
        m_device->environment.setRemoteEnvironment(fromEntryPoint);
        m_device->environment.setValue(
            EnvironmentChanges({EnvironmentItem("QTC_TEST_DEVICE", "d")}));

        const auto runEnv = [this](const Environment &env) {
            Process proc;
            proc.setCommand({m_device->filePath("/usr/bin/env"), {}});
            proc.setWorkingDirectory(m_device->filePath("/tmp"));
            proc.setEnvironment(env);
            proc.runBlocking();
            return Environment(proc.cleanedStdOut().split('\n', Qt::SkipEmptyParts),
                               OsTypeLinux);
        };

        const Result<Environment> deviceEnv = m_device->systemEnvironmentWithError();
        if (!deviceEnv)
            QFAIL(qPrintable(deviceEnv.error()));
        QVERIFY(deviceEnv->hasKey("PATH"));
        Environment env = *deviceEnv;
        env.set("QTC_TEST_ADDED", "a b");
        env.unset("PATH");
        env.unset("BASH_FUNC_f%%");
        Environment changed = runEnv(env);
        QCOMPARE(changed.value("PWD"), "/tmp");
        QCOMPARE(changed.value("QTC_TEST_ADDED"), "a b");
        QCOMPARE(changed.value("QTC_TEST_DEVICE"), "d");
        QCOMPARE(changed.value("QTC_TEST_ENTRYPOINT"), "e");
        QVERIFY(!changed.hasKey("PATH"));

        Environment clean{NameValueDictionary(OsTypeLinux)};
        clean.set("QTC_TEST_ADDED", "1");
        changed = runEnv(clean);
        QCOMPARE(changed.value("QTC_TEST_ADDED"), "1");
        QVERIFY(!changed.hasKey("PATH"));

        Environment listChanges(OsTypeLinux);
        listChanges.prependOrSet("PATH", "/qtc-pre");
        listChanges.appendOrSet("PATH", "/qtc-post");
        listChanges.set("QTC_TEST_ADDED", "2");
        changed = runEnv(listChanges);
        const QString path = changed.value("PATH");
        QVERIFY2(path.startsWith("/qtc-pre:") && path.endsWith(":/qtc-post")
                     && path.contains("/usr/bin"),
                 qPrintable(path));
        QCOMPARE(changed.value("QTC_TEST_ADDED"), "2");
    }
};

QObject *createDockerPortsGatheringTest()
{
    return new DockerPortsGatheringTest;
}

// DockerTunneledPortsTest
//
// With "Tunnel debugging ports", the ports offered for QML debugging are not
// published with the container but forwarded through the command bridge.
//
// Requires a running Docker daemon and alpine:latest; skipped automatically
// when either is unavailable.

class DockerTunneledPortsTest : public QObject
{
    Q_OBJECT

private:
    DockerDevice::Ptr m_device;
    QString m_imageId;

    static bool isBoundOnHost(int port)
    {
        QTcpServer probe;
        return !probe.listen(QHostAddress::LocalHost, port);
    }

    // The tunnels are started once the bridge is up, which the first file
    // access in the main thread does.
    Result<> startContainer()
    {
        if (const Result<> r = m_device->updateContainerAccess(); !r)
            return r;
        if (!m_device->fileAccess())
            return ResultError(QString("No file access"));
        return ResultOk;
    }

    void verifyReachable(int port)
    {
        Process server;
        server.setCommand(CommandLine{
            m_device->filePath("/bin/sh"),
            {"-c", QString("while true; do echo reachable | nc -l -p %1; done").arg(port)}});
        server.start();

        // The tunnel accepts at once, but closes the connection again until the
        // application in the container listens. It runs in this thread, so the
        // socket must not be waited for with the event loop blocked.
        QByteArray received;
        std::unique_ptr<QTcpSocket> socket;
        const auto probe = [&received, &socket, port] {
            if (socket)
                received += socket->readAll();
            if (!received.isEmpty())
                return true;
            if (!socket || socket->state() == QAbstractSocket::UnconnectedState) {
                socket = std::make_unique<QTcpSocket>();
                socket->connectToHost(QHostAddress::LocalHost, port);
            }
            return false;
        };
        QTRY_VERIFY2_WITH_TIMEOUT(
            probe(),
            qPrintable(QString("server running: %1, port %2").arg(server.isRunning()).arg(port)),
            30000);
        QCOMPARE(received.trimmed(), QByteArray("reachable"));
        server.close();
    }

private slots:
    void initTestCase()
    {
        if (!DockerApi::instance()->canConnect())
            QSKIP("Docker daemon is not reachable");

        const FilePath dockerBin = dockerSettings().binaryPath.effectiveBinary();
        Process imageCheck;
        imageCheck.setCommand({dockerBin, {"image", "inspect", "alpine:latest",
                                           "--format", "{{.Id}}"}});
        imageCheck.runBlocking();
        if (imageCheck.result() != ProcessResult::FinishedWithSuccess)
            QSKIP("alpine:latest not available; run: docker pull alpine:latest");

        m_device = DockerDevice::create(&dockerSettings());
        m_device->repo.setValue("alpine");
        m_device->tag.setValue("latest");
        m_device->imageId.setValue(imageCheck.stdOut().trimmed());
        m_device->tunnelPorts.setValue(true);

        DeviceManager::addDevice(m_device);

        if (const Result<> r = startContainer(); !r)
            QSKIP(qPrintable("Failed to start Docker container: " + r.error()));
    }

    void cleanupTestCase()
    {
        QLoggingCategory::setFilterRules("qtc.cmdbridge.client=false");
        if (m_device) {
            DeviceManager::removeDevice(m_device->id());
            m_device->shutdown();
        }
        m_device.reset();
        QLoggingCategory::setFilterRules("");
    }

    // Every offered port is held by a tunnel on the host and reaches the
    // application in the container.
    void testOfferedPortsAreTunneled()
    {
        const PortList ports = m_device->freePorts();
        QVERIFY(ports.count() > 0);
        PortList remaining = ports;
        while (remaining.hasMore()) {
            const int port = remaining.getNext().number();
            QVERIFY2(isBoundOnHost(port), qPrintable(QString("port %1").arg(port)));
        }
        verifyReachable(PortList(ports).getNext().number());
    }

    // Stopping the container releases the tunnels, and starting it again
    // brings them back.
    void testRestartReplacesTunnels()
    {
        const int port = m_device->freePorts().getNextFreePort({}).number();
        QVERIFY(isBoundOnHost(port));

        emit m_device->applied(); // Stops the container.
        QVERIFY(!isBoundOnHost(port));

        if (const Result<> r = startContainer(); !r)
            QFAIL(qPrintable(r.error()));
        QVERIFY(m_device->freePorts().count() > 0);
        verifyReachable(m_device->freePorts().getNextFreePort({}).number());
    }
};

QObject *createDockerTunneledPortsTest()
{
    return new DockerTunneledPortsTest;
}

} // namespace Docker::Internal

#include "dockerdebuggertest.moc"
