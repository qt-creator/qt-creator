// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "remoterun_test.h"

#include "linuxdevice.h"
#include "remote_constants.h"

#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/sshparameters.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/runcontrol.h>

#include <utils/environment.h>
#include <utils/outputformat.h>
#include <utils/qtcprocess.h>
#include <utils/result.h>

#include <QElapsedTimer>
#include <QHostInfo>
#include <QNetworkInterface>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>

using namespace ProjectExplorer;
using namespace Utils;

namespace Remote::Internal {

enum { Timeout = 30000 };

void RemoteRunTest::initTestCase()
{
    const SshParameters params = SshTest::getParameters();
    if (!SshTest::checkParameters(params)) {
        SshTest::printSetupHelp();
        QSKIP("Set the QTC_SSH_TEST_* variables to a reachable Linux host, or follow the "
              "setup help above.");
    }

    const LinuxDevice::Ptr device = LinuxDevice::create();
    device->setupId(IDevice::ManuallyAdded);
    device->setType(Constants::GenericLinuxOsType);
    device->setDisplayName("Remote run test device");
    device->sshParametersAspectContainer().setSshParameters(params);
    DeviceManager::addDevice(device);
    m_device = device;
    m_linuxDevice = device;

    bool done = false;
    QString error;
    device->tryToConnect(Continuation<>(this, [&done, &error](const Result<> &res) {
        if (!res)
            error = res.error();
        done = true;
    }));
    QTRY_VERIFY_WITH_TIMEOUT(done, Timeout);
    QVERIFY2(error.isEmpty(), qPrintable(error));
}

void RemoteRunTest::cleanupTestCase()
{
    if (m_device)
        DeviceManager::removeDevice(m_device->id());
    m_linuxDevice.reset();
}

// A device that refuses to make some of the ports of a run reachable.
class RefusingLinuxDevice final : public LinuxDevice
{
public:
    static std::shared_ptr<RefusingLinuxDevice> create()
    {
        return std::shared_ptr<RefusingLinuxDevice>(new RefusingLinuxDevice);
    }

    std::optional<QUrl> makeToolPortReachable(const QUrl &channel) const final
    {
        asked.append(channel.port());
        if (asked.size() <= refuseFirst)
            return {};
        return channel;
    }

    int refuseFirst = 0;
    mutable QList<int> asked;

private:
    RefusingLinuxDevice() = default;
};

static std::shared_ptr<RefusingLinuxDevice> connectedRefusingDevice(int refuseFirst, QString *error)
{
    const auto device = RefusingLinuxDevice::create();
    device->setupId(IDevice::ManuallyAdded);
    device->setType(Constants::GenericLinuxOsType);
    device->setDisplayName("Refusing remote run test device");
    device->sshParametersAspectContainer().setSshParameters(SshTest::getParameters());
    device->refuseFirst = refuseFirst;
    DeviceManager::addDevice(device);

    bool done = false;
    device->tryToConnect(Continuation<>(device.get(), [&done, error](const Result<> &res) {
        if (!res)
            *error = res.error();
        done = true;
    }));
    QElapsedTimer timer;
    timer.start();
    while (!done && timer.elapsed() < Timeout)
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 10);
    if (!done)
        *error = "Timeout while connecting";
    return device;
}

static void startRun(RunControl &runControl, const IDeviceConstPtr &device, QString *messages)
{
    runControl.setDeviceForTest(device);
    runControl.requestQmlChannel();
    runControl.setCommandLine({device->filePath("/bin/cat"), {}});
    runControl.setRunRecipe(runControl.processRecipe(runControl.processTask()));
    QObject::connect(&runControl, &RunControl::appendMessage,
                     [messages](const QString &msg, OutputFormat) { *messages += msg; });
}

// A port the device refuses is skipped and the next one taken.
void RemoteRunTest::testRefusedPortsAreSkipped()
{
    QString error;
    const auto device = connectedRefusingDevice(3, &error);
    const auto cleanup = qScopeGuard([&device] { DeviceManager::removeDevice(device->id()); });
    QVERIFY2(error.isEmpty(), qPrintable(error));

    RunControl runControl(ProjectExplorer::Constants::NORMAL_RUN_MODE);
    QString messages;
    startRun(runControl, device, &messages);
    QSignalSpy startedSpy(&runControl, &RunControl::started);
    runControl.initiateStart();
    QTRY_VERIFY2_WITH_TIMEOUT(!startedSpy.isEmpty(), qPrintable(messages), Timeout);

    QCOMPARE(device->asked.size(), 4);
    QCOMPARE(runControl.qmlChannel().port(), device->asked.last());
    runControl.initiateStop();
}

// When the device refuses every port the run stops with a message instead of
// starting the application on a port nothing can reach.
void RemoteRunTest::testNoReachablePortStopsTheRun()
{
    QString error;
    const auto device = connectedRefusingDevice(1000000, &error);
    const auto cleanup = qScopeGuard([&device] { DeviceManager::removeDevice(device->id()); });
    QVERIFY2(error.isEmpty(), qPrintable(error));

    RunControl runControl(ProjectExplorer::Constants::NORMAL_RUN_MODE);
    QString messages;
    startRun(runControl, device, &messages);
    QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
    runControl.initiateStart();
    QTRY_VERIFY2_WITH_TIMEOUT(!stoppedSpy.isEmpty(), qPrintable(messages), Timeout);
    QVERIFY2(messages.contains("Not enough free ports"), qPrintable(messages));
}

static bool deviceIsThisMachine()
{
    const QString host = SshTest::getParameters().host();
    const QList<QHostAddress> local = QNetworkInterface::allAddresses();
    for (const QHostAddress &address : QHostInfo::fromName(host).addresses()) {
        if (address.isLoopback() || local.contains(address))
            return true;
    }
    return false;
}

// With "Tunnel debugging ports" the port a run is given is reachable on
// 127.0.0.1 of this machine and leads to the same port of the device.
void RemoteRunTest::testTunneledChannelReachesTheDevice()
{
    QVERIFY(m_linuxDevice);
    // The connection is closed on every way out of this test, not only after
    // the check at the end.
    auto closeAtExit = qScopeGuard([this] { m_linuxDevice->closeConnection(true); });

    // A device that is this machine needs no tunnel, and the tunnel would
    // connect to itself: the channel is passed on as it is.
    if (deviceIsThisMachine()) {
        m_linuxDevice->tunnelPorts.setValue(true);
        const auto restoreLocal = qScopeGuard(
            [this] { m_linuxDevice->tunnelPorts.setValue(false); });
        QUrl channel;
        channel.setScheme("tcp");
        channel.setHost(m_device->sshParameters().host());
        channel.setPort(10000);
        const std::optional<QUrl> reachable = m_device->makeToolPortReachable(channel);
        QVERIFY(reachable);
        QCOMPARE(*reachable, channel);
        return;
    }

    Process nc;
    nc.setCommand({m_device->filePath("/bin/sh"), {"-c", "command -v nc"}});
    nc.runBlocking();
    if (nc.exitCode() != 0)
        QSKIP("nc is not available on the device.");

    m_linuxDevice->tunnelPorts.setValue(true);
    const auto restore = qScopeGuard([this] { m_linuxDevice->tunnelPorts.setValue(false); });

    RunControl runControl(ProjectExplorer::Constants::NORMAL_RUN_MODE);
    QString messages;
    startRun(runControl, m_device, &messages);
    QSignalSpy startedSpy(&runControl, &RunControl::started);
    runControl.initiateStart();
    QTRY_VERIFY2_WITH_TIMEOUT(!startedSpy.isEmpty(), qPrintable(messages), Timeout);

    const QUrl channel = runControl.qmlChannel();
    QCOMPARE(channel.host(), QString("127.0.0.1"));
    const quint16 port = channel.port();
    QVERIFY(port > 0);

    Process server;
    server.setCommand({m_device->filePath("/bin/sh"),
                       {"-c",
                        QString("while true; do echo reachable | nc -l -p %1; done").arg(port)}});
    server.start();
    const auto stopServerAtExit = qScopeGuard([&server] { server.close(); });

    // The tunnel is served by this thread, so the client must not block it.
    QByteArray received;
    QElapsedTimer waited;
    waited.start();
    while (received.isEmpty() && waited.elapsed() < Timeout) {
        QTcpSocket socket;
        socket.connectToHost(QHostAddress::LocalHost, port);
        QTRY_VERIFY_WITH_TIMEOUT(
            socket.bytesAvailable() > 0 || socket.state() == QAbstractSocket::UnconnectedState,
            5000);
        received = socket.readAll();
    }
    QCOMPARE(received.trimmed(), QByteArray("reachable"));
    server.close();

    // Closing the connection to the device ends the tunnel.
    closeAtExit.dismiss();
    m_linuxDevice->closeConnection(true);
    // QTRY_* evaluates its condition once more after it first holds.
    QTcpServer free;
    bool released = false;
    QTRY_VERIFY2_WITH_TIMEOUT(released || (released = free.listen(QHostAddress::LocalHost, port)),
                              "The port is still held after the connection was closed", Timeout);

    runControl.initiateStop();
}

// Writing to the application's standard input has to survive the trip through the SSH
// client: what is written here reaches the remote command, and closing the write channel
// gives it an EOF rather than leaving it hanging.
void RemoteRunTest::testStandardInput()
{
    QVERIFY(m_device);

    RunControl runControl(ProjectExplorer::Constants::NORMAL_RUN_MODE);
    runControl.setDeviceForTest(m_device);
    runControl.setCommandLine({m_device->filePath("/bin/cat"), {}});
    runControl.setRunRecipe(runControl.processRecipe(runControl.processTask()));

    QString output;
    QString messages;
    connect(&runControl, &RunControl::appendMessage,
            [&output, &messages](const QString &msg, OutputFormat format) {
        messages += msg;
        if (format == StdOutFormat)
            output += msg;
    });

    QSignalSpy startedSpy(&runControl, &RunControl::started);
    QSignalSpy stoppedSpy(&runControl, &RunControl::stopped);
    runControl.initiateStart();
    QTRY_VERIFY2_WITH_TIMEOUT(!startedSpy.isEmpty(), qPrintable(messages), Timeout);
    QVERIFY(runControl.acceptsStandardInput());

    runControl.writeStandardInput("hello\n");
    QTRY_VERIFY2_WITH_TIMEOUT(output.contains("hello"), qPrintable(messages), Timeout);
    QVERIFY(runControl.acceptsStandardInput());

    runControl.closeStandardInput();
    QVERIFY(!runControl.acceptsStandardInput());
    QTRY_VERIFY2_WITH_TIMEOUT(!stoppedSpy.isEmpty(), qPrintable(messages), Timeout);
}

// A process started with an environment that holds only changes still gets the variables
// it inherits on the device. Prepends and appends extend the inherited values.
void RemoteRunTest::testEnvironmentListChanges()
{
    QVERIFY(m_device);

    Environment changes(OsTypeLinux);
    changes.prependOrSet("PATH", "/qtc-pre");
    changes.appendOrSet("PATH", "/qtc-post");
    changes.prependOrSet("QTC_TEST_UNSET", "/only");
    changes.set("QTC_TEST_SET", "/x");
    changes.prependOrSet("QTC_TEST_SET", "/p");

    Process proc;
    proc.setCommand({m_device->filePath("/bin/sh"),
                     {"-c", "echo \"$PATH|$QTC_TEST_UNSET|$QTC_TEST_SET|$HOME\""}});
    proc.setEnvironment(changes);
    proc.runBlocking(std::chrono::seconds(30));
    QVERIFY2(proc.result() == ProcessResult::FinishedWithSuccess,
             qPrintable(proc.verboseExitMessage()));

    const QStringList parts = proc.cleanedStdOut().trimmed().split('|');
    QCOMPARE(parts.size(), 4);
    const QString path = parts.at(0);
    QVERIFY2(path.startsWith("/qtc-pre:") && path.endsWith(":/qtc-post")
                 && path.contains("/usr/bin"),
             qPrintable(path));
    QCOMPARE(parts.at(1), "/only");
    QCOMPARE(parts.at(2), "/p:/x");
    QVERIFY(!parts.at(3).isEmpty());
}

} // Remote::Internal
