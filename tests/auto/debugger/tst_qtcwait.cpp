// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#ifdef Q_OS_LINUX
#include <cerrno>
#include <csignal>
#endif

// The wait library of HarmonyOS applications, built for this host into a program whose
// constructor talks with a listener the test plays. SIGUSR1 stands for the debugger that
// clears qtc_waitForDebugger, and a script stands for lldb-server.
class tst_qtcwait : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();

    void runsOnWhenNothingListens();
    void goesOnWhenTold();
    void holdsUntilReleased();
    void holdsWhenTheGateClosesBeforeAnAnswer();
    void endsTheHoldWhenTheGateClosesAfterReady();
    void reportsAServerThatDoesNotListen();
    void startsTheFirstServerThatExists_data();
    void startsTheFirstServerThatExists();
    void replacesAnInheritedServerPath();
    void reportsThatNoServerCanBeStarted();
    void namesALongProcessInFull();

private:
    enum class Server { Listening, Silent, Broken };

    QString buildProbe(const QString &name, int waitTimeoutMs, int serverTimeoutMs);
    void writeServer(const QString &path, Server server);
    void startProbe(const QString &probe, const QString &inheritedServerPath = {});
    QTcpSocket *acceptGate();
    QByteArray readLine(QTcpSocket *socket);
    qint64 serverPid() const;
    QStringList serverRecord() const;
    void release();

    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_compiler;
    QString m_main;
    QString m_probe;
    QString m_shortProbe;
    QString m_silentServerProbe;
    QString m_server;
    QString m_packagedServer;
    QString m_serverPidFile;
    QString m_serverRecordFile;
    quint16 m_gatePort = 0;
    QTcpServer m_gate;
    QProcess m_process;
    qint64 m_probePid = 0;
    QByteArray m_probeName;
};

static const char probeMain[] = R"(
#include <csignal>
#include <cstdio>

extern "C" volatile bool qtc_waitForDebugger;
extern "C" char qtc_launchDump[];

static void release(int)
{
    qtc_waitForDebugger = false;
}

__attribute__((constructor(101))) static void handleRelease()
{
    struct sigaction action = {};
    action.sa_handler = release;
    sigaction(SIGUSR1, &action, nullptr);
}

int main()
{
    std::fputs(qtc_launchDump, stdout);
    return 0;
}
)";

void tst_qtcwait::initTestCase()
{
#ifndef Q_OS_LINUX
    QSKIP("The wait library is built for Linux-like systems only.");
#else
    m_compiler = QTCWAIT_TEST_CXX_COMPILER;
    if (!QFileInfo(m_compiler).isExecutable())
        QSKIP("No C++ compiler to build the wait library with.");

    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    m_main = m_dir->filePath("main.cpp");
    QFile mainFile(m_main);
    QVERIFY(mainFile.open(QIODevice::WriteOnly));
    mainFile.write(probeMain);
    mainFile.close();

    QTcpServer freePort;
    QVERIFY(freePort.listen(QHostAddress::LocalHost));
    m_gatePort = freePort.serverPort();
    freePort.close();

    m_server = m_dir->filePath("lldb-server");
    m_packagedServer = m_dir->filePath("libs/libqtclldbserver.so");
    QVERIFY(QDir(m_dir->path()).mkpath("libs"));
    m_serverPidFile = m_dir->filePath("server.pid");
    m_serverRecordFile = m_dir->filePath("server.record");
    m_probe = buildProbe("probe", 20000, 10000);
    QVERIFY(!m_probe.isEmpty());
    m_shortProbe = buildProbe("short-probe", 1000, 10000);
    QVERIFY(!m_shortProbe.isEmpty());
    m_silentServerProbe = buildProbe("silent-server-probe", 20000, 1000);
    QVERIFY(!m_silentServerProbe.isEmpty());
#endif
}

QString tst_qtcwait::buildProbe(const QString &name, int waitTimeoutMs, int serverTimeoutMs)
{
    const QString probe = m_dir->filePath(name);
    QProcess compile;
    compile.setProcessChannelMode(QProcess::MergedChannels);
    compile.start(
        m_compiler,
        {"-std=c++17",
         QString("-DQTC_GATE_PORT=%1").arg(m_gatePort),
         "-DQTC_SERVER_PORT=0",
         QString("-DQTC_SERVER_PATH=\"%1\"").arg(m_server),
         QString("-DQTC_PACKAGED_SERVER_PATH=\"%1\"").arg(m_packagedServer),
         QString("-DQTC_SOCKET_FOLDERS=\"%1\"").arg(m_dir->path()),
         QString("-DQTC_WAIT_TIMEOUT_MS=%1").arg(waitTimeoutMs),
         "-DQTC_ANSWER_TIMEOUT_MS=5000",
         QString("-DQTC_SERVER_TIMEOUT_MS=%1").arg(serverTimeoutMs),
         QTCWAIT_SOURCE,
         m_main,
         "-o",
         probe});
    if (!compile.waitForFinished(120000) || compile.exitStatus() != QProcess::NormalExit
        || compile.exitCode() != 0) {
        qWarning().noquote() << compile.readAll();
        return {};
    }
    return probe;
}

void tst_qtcwait::init()
{
    QFile::remove(m_serverPidFile);
    QFile::remove(m_serverRecordFile);
    QFile::remove(m_dir->filePath("qtcwait-server"));
    QFile::remove(m_packagedServer);
    writeServer(m_server, Server::Listening);
    QVERIFY(m_gate.listen(QHostAddress::LocalHost, m_gatePort));
    m_probePid = 0;
    m_probeName.clear();
}

void tst_qtcwait::cleanup()
{
    m_gate.close();
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
        m_process.waitForFinished();
    }
#ifdef Q_OS_LINUX
    if (const qint64 pid = serverPid())
        ::kill(pid_t(pid), SIGKILL);
#endif
}

void tst_qtcwait::writeServer(const QString &path, Server server)
{
    QFile script(path);
    QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
    if (server == Server::Broken) {
        script.write("not a program\n");
        script.close();
        QVERIFY(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        return;
    }
    script.write(QString(
                     "#!/bin/sh\n"
                     "echo $$ > '%1'\n"
                     "printf '%s\\n%s\\n' \"$0\" \"$LLDB_DEBUGSERVER_PATH\" > '%2'\n"
                     "PATH=/usr/bin:/bin\n")
                     .arg(m_serverPidFile, m_serverRecordFile)
                     .toUtf8());
    if (server == Server::Listening) {
        script.write(
            "while [ $# -gt 0 ]; do\n"
            "    [ \"$1\" = --socket-file ] && echo listening > \"$2\"\n"
            "    shift\n"
            "done\n");
    }
    script.write("exec sleep 30\n");
    script.close();
    QVERIFY(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
}

void tst_qtcwait::startProbe(const QString &probe, const QString &inheritedServerPath)
{
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("PATH", m_dir->filePath("no-programs"));
    environment.remove("LLDB_DEBUGSERVER_PATH");
    if (!inheritedServerPath.isEmpty())
        environment.insert("LLDB_DEBUGSERVER_PATH", inheritedServerPath);
    m_process.setProcessEnvironment(environment);
    m_process.start(probe, {});
    QVERIFY(m_process.waitForStarted());
}

QTcpSocket *tst_qtcwait::acceptGate()
{
    if (!m_gate.hasPendingConnections() && !m_gate.waitForNewConnection(10000))
        return nullptr;
    QTcpSocket *socket = m_gate.nextPendingConnection();
    const QByteArray hello = readLine(socket);
    const QList<QByteArray> words = hello.split(' ');
    if (words.size() == 7 && words.at(0) == "hello" && words.at(1) == "pid"
        && words.at(5) == "name") {
        m_probePid = words.at(2).toLongLong();
        m_probeName = words.at(6);
    }
    return socket;
}

QByteArray tst_qtcwait::readLine(QTcpSocket *socket)
{
    while (!socket->canReadLine()) {
        if (!socket->waitForReadyRead(10000))
            return {};
    }
    return socket->readLine().trimmed();
}

qint64 tst_qtcwait::serverPid() const
{
    QFile file(m_serverPidFile);
    if (!file.open(QIODevice::ReadOnly))
        return 0;
    return file.readAll().trimmed().toLongLong();
}

QStringList tst_qtcwait::serverRecord() const
{
    QFile file(m_serverRecordFile);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts);
}

void tst_qtcwait::release()
{
#ifdef Q_OS_LINUX
    QVERIFY(m_probePid > 0);
    QCOMPARE(::kill(pid_t(m_probePid), SIGUSR1), 0);
#endif
}

void tst_qtcwait::runsOnWhenNothingListens()
{
    m_gate.close();
    startProbe(m_probe);

    QVERIFY(m_process.waitForFinished(10000));
    QVERIFY(m_process.readAllStandardOutput().contains("verdict: ordinary launch"));
    QCOMPARE(serverPid(), 0);
}

void tst_qtcwait::goesOnWhenTold()
{
    startProbe(m_probe);
    QTcpSocket *gate = acceptGate();
    QVERIFY(gate);
    QCOMPARE(m_probePid, m_process.processId());
    QCOMPARE(m_probeName, m_probe.toUtf8());
    gate->write("go\n");
    QVERIFY(gate->waitForBytesWritten());

    QVERIFY(m_process.waitForFinished(10000));
    QVERIFY(m_process.readAllStandardOutput().contains("verdict: told to go on"));
    QCOMPARE(serverPid(), 0);
}

void tst_qtcwait::holdsUntilReleased()
{
    startProbe(m_probe);
    QTcpSocket *gate = acceptGate();
    QVERIFY(gate);
    gate->write("hold\n");
    QCOMPARE(readLine(gate), "ready " + m_server.toUtf8());
    QVERIFY(serverPid() > 0);
    QVERIFY(!QFile::exists(m_dir->filePath("qtcwait-server")));
    QCOMPARE(m_process.state(), QProcess::Running);

    release();
    QCOMPARE(readLine(gate), QByteArray("released"));
    QVERIFY(m_process.waitForFinished(10000));
    QVERIFY(m_process.readAllStandardOutput().contains("verdict: released"));
}

void tst_qtcwait::holdsWhenTheGateClosesBeforeAnAnswer()
{
    startProbe(m_shortProbe);
    QTcpSocket *gate = acceptGate();
    QVERIFY(gate);
    gate->abort();

    QVERIFY(m_process.waitForFinished(10000));
    QVERIFY(m_process.readAllStandardOutput().contains("verdict: timed out"));
    QVERIFY(serverPid() > 0);
}

void tst_qtcwait::endsTheHoldWhenTheGateClosesAfterReady()
{
    startProbe(m_probe);
    QTcpSocket *gate = acceptGate();
    QVERIFY(gate);
    gate->write("hold\n");
    QCOMPARE(readLine(gate), "ready " + m_server.toUtf8());
    gate->abort();

    QVERIFY(m_process.waitForFinished(10000));
    QVERIFY(m_process.readAllStandardOutput().contains("verdict: the gate closed"));
}

void tst_qtcwait::reportsAServerThatDoesNotListen()
{
    writeServer(m_server, Server::Silent);
    startProbe(m_silentServerProbe);
    QTcpSocket *gate = acceptGate();
    QVERIFY(gate);
    gate->write("hold\n");
    QCOMPARE(readLine(gate), QByteArray("error the debug server did not start listening"));

    QVERIFY(m_process.waitForFinished(10000));
    QVERIFY(m_process.readAllStandardOutput().contains("verdict: no server"));
#ifdef Q_OS_LINUX
    const qint64 server = serverPid();
    QVERIFY(server > 0);
    errno = 0;
    QCOMPARE(::kill(pid_t(server), 0), -1);
    QCOMPARE(errno, ESRCH);
#endif
}

void tst_qtcwait::startsTheFirstServerThatExists_data()
{
    QTest::addColumn<int>("native");
    QTest::addColumn<bool>("packaged");
    QTest::addColumn<bool>("startsNative");

    const int missing = -1;
    const int listening = int(Server::Listening);
    const int broken = int(Server::Broken);
    QTest::newRow("only the native package's") << listening << false << true;
    QTest::newRow("only the package's own") << missing << true << false;
    QTest::newRow("both") << listening << true << true;
    QTest::newRow("the native package's does not execute") << broken << true << false;
}

void tst_qtcwait::startsTheFirstServerThatExists()
{
    QFETCH(int, native);
    QFETCH(bool, packaged);
    QFETCH(bool, startsNative);

    if (native < 0)
        QVERIFY(QFile::remove(m_server));
    else
        writeServer(m_server, Server(native));
    if (packaged)
        writeServer(m_packagedServer, Server::Listening);
    const QString started = startsNative ? m_server : m_packagedServer;

    startProbe(m_probe);
    QTcpSocket *gate = acceptGate();
    QVERIFY(gate);
    gate->write("hold\n");
    QCOMPARE(readLine(gate), "ready " + started.toUtf8());
    QCOMPARE(serverRecord(), QStringList({started, started}));

    release();
    QCOMPARE(readLine(gate), QByteArray("released"));
    QVERIFY(m_process.waitForFinished(10000));
}

void tst_qtcwait::replacesAnInheritedServerPath()
{
    startProbe(m_probe, m_dir->filePath("elsewhere/lldb-server"));
    QTcpSocket *gate = acceptGate();
    QVERIFY(gate);
    gate->write("hold\n");
    QCOMPARE(readLine(gate), "ready " + m_server.toUtf8());
    QCOMPARE(serverRecord(), QStringList({m_server, m_server}));

    release();
    QCOMPARE(readLine(gate), QByteArray("released"));
    QVERIFY(m_process.waitForFinished(10000));
}

void tst_qtcwait::reportsThatNoServerCanBeStarted()
{
    QVERIFY(QFile::remove(m_server));
    startProbe(m_probe);
    QTcpSocket *gate = acceptGate();
    QVERIFY(gate);
    gate->write("hold\n");
    QCOMPARE(readLine(gate), QByteArray("error no debug server could be started"));

    QVERIFY(m_process.waitForFinished(10000));
    QVERIFY(m_process.readAllStandardOutput().contains("verdict: no server"));
}

void tst_qtcwait::namesALongProcessInFull()
{
    const QString longName = m_dir->filePath(QString(qMax(1, 250 - int(m_dir->path().size())), 'p'));
    QVERIFY(QFile::link(m_probe, longName));
    startProbe(longName);
    QTcpSocket *gate = acceptGate();
    QVERIFY(gate);
    QCOMPARE(m_probeName, longName.toUtf8());
    gate->write("go\n");
    QVERIFY(gate->waitForBytesWritten());
    QVERIFY(m_process.waitForFinished(10000));
}

QTEST_GUILESS_MAIN(tst_qtcwait)

#include "tst_qtcwait.moc"
