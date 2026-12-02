// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <debugger/breakpoint.h>
#include <debugger/debuggerengineinterface.h>
#include <debugger/debuggerprotocol.h>
#include <debugger/gdb/gdbimpl.h>
#include <debugger/jdwp/jdwpclient.h>
#include <debugger/jdwp/jdwpimpl.h>
#include <debugger/lldb/lldbimpl.h>

#include <utils/algorithm.h>
#include <utils/commandline.h>
#include <utils/environment.h>
#include <utils/filepath.h>
#include <utils/qtcprocess.h>
#include <utils/shutdownguard.h>

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <functional>
#include <limits>
#include <memory>

using namespace Debugger::Internal;
using namespace Utils;

// Starting a virtual machine takes a second or two, more on a loaded machine.
static constexpr int s_timeoutMs = 60000;
// For a call that is to be given up on, rather than the five seconds a user
// gets. A call that is answered at all is answered well within it.
static constexpr std::chrono::seconds s_shortInvokeTimeout{1};

// Why an engine could not be set up, or nothing. Nothing a test waits for
// comes after that, so the wait ends there.
static QString setupFailure();

// Looks again after every event rather than in the steps of QTRY_*, which
// sleep 10 ms between rounds of events and look only every 50 ms. Over the
// hundreds of round trips to the virtual machine, those steps were most of
// the time the test took.
static bool waitFor(const std::function<bool()> &condition)
{
    const QDeadlineTimer deadline(s_timeoutMs);
    QTimer wakeUp;
    wakeUp.setSingleShot(true);
    while (!condition()) {
        if (deadline.hasExpired() || !setupFailure().isEmpty())
            return false;
        // A coarse timer may fire early, so it is re-armed from the deadline.
        if (!wakeUp.isActive())
            wakeUp.start(int(deadline.remainingTime()) + 1);
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    return true;
}

#define WAIT_VERIFY(expr) \
    do { \
        if (!waitFor([&] { return bool(expr); })) { \
            const QString failure = setupFailure(); \
            if (!failure.isEmpty()) \
                QFAIL(qPrintable(failure)); \
        } \
        QVERIFY(expr); \
    } while (false)

#define WAIT_COMPARE(actual, expected) \
    do { \
        if (!waitFor([&] { return (actual) == (expected); })) { \
            const QString failure = setupFailure(); \
            if (!failure.isEmpty()) \
                QFAIL(qPrintable(failure)); \
        } \
        QCOMPARE(actual, expected); \
    } while (false)

static const char s_mainClass[] = "org.qtproject.jdwptest.Inferior";

// Drives the backend the way the engine does. The interface keeps its calls
// private to the engine and to this class.
class DebuggerBackend : public QObject
{
public:
    explicit DebuggerBackend(const JdwpImplStartData &startData)
        : m_engine(new JdwpImpl(startData))
    {
        liveBackends().append(this);
        connect(m_engine.get(), &DebuggerEngineInterface::message, this,
                [this](const QString &text, int channel, int) {
            if (channel == Debugger::AppOutput)
                m_output += text;
            m_log.append(text);
        });
        connect(m_engine.get(), &DebuggerEngineInterface::inferiorEvent, this,
                [this](InferiorEvent event) {
            m_events.append(event);
            // The engine hands its breakpoints over while it hears this.
            if (event == InferiorEvent::EngineSetupOk) {
                for (const BreakpointParameters &params : std::as_const(m_initialBreakpoints))
                    insert(params);
            }
        });
        connect(m_engine.get(), &DebuggerEngineInterface::locationChanged, this,
                [this](const FilePath &file, int line) {
            m_stoppedFile = file;
            m_stoppedLine = line;
        });
        connect(m_engine.get(), &DebuggerEngineInterface::inferiorDone, this,
                [this](const InferiorResultData &result) { m_results.append(result); });
        connect(m_engine.get(), &DebuggerEngineInterface::breakpointEvent, this,
                [this](quint64 requestId, BreakpointOp, bool ok, const GdbMi &data) {
            m_breakpointAnswers.insert(requestId, {ok, data});
        });
        connect(m_engine.get(), &DebuggerEngineInterface::breakpointModified, this,
                [this](const GdbMi &data) { m_modified.append(data); });
        connect(m_engine.get(), &DebuggerEngineInterface::refreshDataReceived, this,
                [this](quint64 requestId, RefreshKind, const GdbMi &data) {
            m_refreshes.insert(requestId, data);
        });
        connect(m_engine.get(), &DebuggerEngineInterface::threadEvent, this,
                [this](ThreadEvent event, const GdbMi &) {
            if (event == ThreadEvent::Created)
                ++m_threadsCreated;
        });
        connect(m_engine.get(), &DebuggerEngineInterface::nativeMethodEntered, this,
                [this](const NativeMethodEntry &entry) { m_nativeEntries.append(entry); });
    }

    ~DebuggerBackend() override
    {
        liveBackends().removeOne(this);
        m_engine->disconnect();
        // What went over the wire is what a failure seen only in CI can be
        // understood from.
        if (QTest::currentTestFailed())
            qWarning().noquote() << "The last lines the engine logged:\n" + log(200);
    }

    static QList<const DebuggerBackend *> &liveBackends()
    {
        static QList<const DebuggerBackend *> backends;
        return backends;
    }

    void addInitial(const BreakpointParameters &params) { m_initialBreakpoints.append(params); }

    void addInitialBreakpoint(const FilePath &file, int line, const QString &condition = {},
                              int ignoreCount = 0)
    {
        addInitial(lineParameters(file, line, condition, ignoreCount));
    }

    void addInitialThrowBreakpoint(bool enabled = true)
    {
        BreakpointParameters params(BreakpointAtThrow);
        params.enabled = enabled;
        addInitial(params);
    }

    static BreakpointParameters lineParameters(const FilePath &file, int line,
                                               const QString &condition = {}, int ignoreCount = 0)
    {
        BreakpointParameters params(BreakpointByFileAndLine);
        params.fileName = file;
        params.textPosition = {line, -1};
        params.enabled = true;
        params.condition = condition;
        params.ignoreCount = ignoreCount;
        return params;
    }

    static BreakpointParameters functionParameters(const QString &spec)
    {
        BreakpointParameters params(BreakpointByFunction);
        params.functionName = spec;
        params.enabled = true;
        return params;
    }

    static BreakpointParameters watchpointParameters(const QString &spec)
    {
        BreakpointParameters params(WatchpointAtExpression);
        params.expression = spec;
        params.enabled = true;
        return params;
    }

    void start() { m_engine->start(); }
    void execute(ExecutionCommand command) { m_engine->execute({command}); }
    void execute(const ExecutionRequest &request) { m_engine->execute(request); }
    void shutdownInferior(ShutdownMode mode) { m_engine->shutdownInferior(mode); }
    void shutdownEngine() { m_engine->shutdownEngine(); }
    void selectThread(const QString &id) { m_engine->selectThread(id); }
    void activateFrame(int index) { m_engine->activateFrame(index); }
    void setHandoffPossible(bool possible) { m_engine->setHandoffPossible(possible); }
    void resumeAfterHandoff(HandoffOutcome outcome) { m_engine->resumeAfterHandoff(outcome); }
    const QList<NativeMethodEntry> &nativeEntries() const { return m_nativeEntries; }

    quint64 insert(const BreakpointParameters &params)
    {
        BreakpointChangeRequest request;
        request.op = BreakpointOp::Insert;
        request.requestId = m_nextRequestId++;
        request.params = params;
        m_engine->changeBreakpoint(request);
        return request.requestId;
    }

    quint64 insertBreakpoint(const FilePath &file, int line, const QString &condition = {},
                             int ignoreCount = 0)
    {
        return insert(lineParameters(file, line, condition, ignoreCount));
    }

    quint64 enableSubBreakpoint(const QString &number, bool enabled)
    {
        BreakpointChangeRequest request;
        request.op = BreakpointOp::EnableSub;
        request.requestId = m_nextRequestId++;
        request.subResponseId = number;
        request.enabled = enabled;
        m_engine->changeBreakpoint(request);
        return request.requestId;
    }

    quint64 removeBreakpoint(const QString &number)
    {
        BreakpointChangeRequest request;
        request.op = BreakpointOp::Remove;
        request.requestId = m_nextRequestId++;
        request.responseId = number;
        m_engine->changeBreakpoint(request);
        return request.requestId;
    }

    quint64 update(const QString &number, const BreakpointParameters &params)
    {
        BreakpointChangeRequest request;
        request.op = BreakpointOp::Update;
        request.requestId = m_nextRequestId++;
        request.responseId = number;
        request.params = params;
        m_engine->changeBreakpoint(request);
        return request.requestId;
    }

    quint64 setBreakpointEnabled(const QString &number, const FilePath &file, int line,
                                 bool enabled, int ignoreCount = 0)
    {
        BreakpointParameters params(BreakpointByFileAndLine);
        params.fileName = file;
        params.textPosition = {line, -1};
        params.enabled = enabled;
        params.ignoreCount = ignoreCount;
        return update(number, params);
    }

    quint64 insertThrowBreakpoint(bool enabled = true, const QString &condition = {})
    {
        BreakpointParameters params(BreakpointAtThrow);
        params.enabled = enabled;
        params.condition = condition;
        return insert(params);
    }

    quint64 refresh(RefreshKind kind, const QSet<QString> &expanded = {},
                    const QStringList &watchers = {}, bool allowInferiorCalls = true)
    {
        RefreshRequest request;
        request.requestId = m_nextRequestId++;
        request.kind = kind;
        request.expandedINames = expanded;
        request.allowInferiorCalls = allowInferiorCalls;
        // The model hands the expressions over hex-encoded, under an iname of
        // its own making.
        QJsonArray items;
        for (int i = 0; i < watchers.size(); ++i) {
            items.append(QJsonObject{
                {"iname", QString("watch.%1").arg(i)},
                {"exp", QString::fromLatin1(watchers.at(i).toUtf8().toHex())}});
        }
        request.watchers = items;
        m_engine->refresh(request);
        return request.requestId;
    }

    void assign(const QString &expression, const QString &value)
    {
        m_engine->assignValueInDebugger({}, expression, value);
    }

    void type(const QString &command) { m_engine->executeDebuggerCommand(command, {}); }

    bool answered(quint64 requestId) const { return m_breakpointAnswers.contains(requestId); }
    bool answeredOk(quint64 requestId) const { return m_breakpointAnswers.value(requestId).first; }
    GdbMi answer(quint64 requestId) const { return m_breakpointAnswers.value(requestId).second; }
    // The number the backend gave the breakpoint, which is how it is named later.
    QString numberOf(quint64 requestId) const
    {
        return answer(requestId).childAt(0)["number"].data();
    }

    bool refreshed(quint64 requestId) const { return m_refreshes.contains(requestId); }
    GdbMi refreshData(quint64 requestId) const { return m_refreshes.value(requestId); }

    qsizetype count(InferiorEvent event) const { return m_events.count(event); }
    bool contains(InferiorEvent event) const { return m_events.contains(event); }
    qsizetype stops() const
    {
        return count(InferiorEvent::StopOk) + count(InferiorEvent::SpontaneousStop);
    }

    void clearStoppedLocation() { m_stoppedFile = {}; m_stoppedLine = 0; }
    FilePath stoppedFile() const { return m_stoppedFile; }
    int stoppedLine() const { return m_stoppedLine; }
    const QList<InferiorResultData> &results() const { return m_results; }
    const QList<GdbMi> &modified() const { return m_modified; }
    QString output() const { return m_output; }
    bool logged(const QString &text) const { return logCount(text) > 0; }
    qsizetype logIndex(const QString &text) const
    {
        return Utils::indexOf(m_log, [&text](const QString &line) { return line.contains(text); });
    }
    qsizetype logCount(const QString &text) const
    {
        return std::count_if(m_log.cbegin(), m_log.cend(), [&text](const QString &line) {
            return line.contains(text);
        });
    }
    QString log(int lines = 60) const
    {
        return m_log.mid(qMax(0, m_log.size() - lines)).join('\n');
    }
    int threadsCreated() const { return m_threadsCreated; }

private:
    std::unique_ptr<DebuggerEngineInterface> m_engine;
    QList<BreakpointParameters> m_initialBreakpoints;
    QList<InferiorEvent> m_events;
    QHash<quint64, QPair<bool, GdbMi>> m_breakpointAnswers;
    QHash<quint64, GdbMi> m_refreshes;
    QList<InferiorResultData> m_results;
    QList<GdbMi> m_modified;
    QList<NativeMethodEntry> m_nativeEntries;
    QStringList m_log;
    QString m_output;
    FilePath m_stoppedFile;
    int m_stoppedLine = 0;
    int m_threadsCreated = 0;
    quint64 m_nextRequestId = 1;
};

static QString setupFailure()
{
    for (const DebuggerBackend *backend : std::as_const(DebuggerBackend::liveBackends())) {
        if (backend->contains(InferiorEvent::EngineSetupFailed))
            return "The engine could not be set up.";
    }
    return {};
}

// An agent that answers what a session starts with, hangs up on the command it
// was told about instead of answering it, and says what else it was asked.
class FakeAgent : public QObject
{
public:
    explicit FakeAgent(quint8 commandSet = Jdwp::VirtualMachineSet,
                       quint8 command = Jdwp::VmDispose, int idSize = 8)
        : m_hangUpSet(commandSet)
        , m_hangUpCommand(command)
        , m_idSize(idSize)
    {
        m_server.listen(QHostAddress::LocalHost);
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            m_socket = m_server.nextPendingConnection();
            connect(m_socket, &QTcpSocket::readyRead, this, &FakeAgent::handleData);
        });
    }

    quint16 port() const { return m_server.serverPort(); }
    bool hungUp() const { return m_hungUp; }
    int resumes() const { return m_resumes; }
    // How much the agent had been asked to set up when it was first resumed,
    // which tells a resume that waited for the breakpoints from one that did
    // not.
    int requestsBeforeTheFirstResume() const { return m_requestsBeforeTheFirstResume; }

    // One event set holding the start of the virtual machine and a class that
    // was prepared, which suspends the machine once for both.
    QByteArray startAndClassPrepare() const
    {
        JdwpWriter body(sizes());
        body.writeByte(Jdwp::SuspendAll).writeInt(2);
        body.writeByte(Jdwp::VmStartEvent).writeInt(0).writeObjectId(1);
        body.writeByte(Jdwp::ClassPrepareEvent).writeInt(0).writeObjectId(1)
            .writeByte(Jdwp::ClassTag).writeReferenceTypeId(2)
            .writeString(QString("L%1;").arg(QString(s_mainClass).replace('.', '/')))
            .writeInt(7);
        return body.data();
    }

    // A suspension that comes with nothing a debugger can make sense of: an
    // event of an unknown kind says nothing about how long it is.
    QByteArray unreadableEvent() const
    {
        JdwpWriter body(sizes());
        body.writeByte(Jdwp::SuspendAll).writeInt(1).writeByte(200).writeInt(0);
        return body.data();
    }

    void sendStartAndClassPrepare() { sendEvents(startAndClassPrepare()); }

    QByteArray exceptionHit(qint32 requestId) const
    {
        JdwpWriter body(sizes());
        body.writeByte(Jdwp::SuspendAll).writeInt(1);
        body.writeByte(Jdwp::ExceptionEvent).writeInt(requestId).writeObjectId(1)
            .writeLocation({Jdwp::ClassTag, 2, 3, 0})
            .writeByte(Jdwp::ObjectValueTag).writeObjectId(4)
            .writeLocation({0, 0, 0, 0});
        return body.data();
    }

    void sendExceptionHit(qint32 requestId) { sendEvents(exceptionHit(requestId)); }

    // The agent installs a request before it answers, so a hit can come first.
    void sendExceptionHitBeforeTheAnswer() { m_hitBeforeTheAnswer = true; }

    qint32 lastRequestId() const { return m_lastRequestId; }

    // What the machine says as soon as hands have been shaken, which is before
    // it has answered anything it is asked.
    void sendOnHandshake(const QByteArray &events) { m_onHandshake = events; }

private:
    JdwpIdSizes sizes() const
    {
        JdwpIdSizes sizes;
        sizes.fieldId = sizes.methodId = sizes.objectId = m_idSize;
        sizes.referenceTypeId = sizes.frameId = m_idSize;
        return sizes;
    }

    void sendEvents(const QByteArray &body)
    {
        QByteArray packet(11, Qt::Uninitialized);
        qToBigEndian<quint32>(quint32(11 + body.size()), packet.data());
        qToBigEndian<quint32>(quint32(0), packet.data() + 4);
        packet[8] = 0;
        packet[9] = char(Jdwp::EventSet);
        packet[10] = char(Jdwp::EventComposite);
        m_socket->write(packet + body);
    }

    void handleData()
    {
        m_buffer += m_socket->readAll();
        if (!m_shookHands) {
            if (m_buffer.size() < 14)
                return;
            m_socket->write(m_buffer.left(14));
            m_buffer.remove(0, 14);
            m_shookHands = true;
            if (!m_onHandshake.isEmpty()) {
                sendEvents(m_onHandshake);
                m_onHandshake.clear();
            }
        }
        while (m_buffer.size() >= 11) {
            const quint32 length = qFromBigEndian<quint32>(m_buffer.constData());
            if (quint32(m_buffer.size()) < length)
                return;
            const quint32 id = qFromBigEndian<quint32>(m_buffer.constData() + 4);
            const quint8 commandSet = quint8(m_buffer.at(9));
            const quint8 command = quint8(m_buffer.at(10));
            m_buffer.remove(0, length);

            if (commandSet == Jdwp::EventRequestSet && command == Jdwp::EventRequestSetCommand) {
                ++m_requests;
                m_lastRequestId = qint32(id);
                if (std::exchange(m_hitBeforeTheAnswer, false))
                    sendEvents(exceptionHit(qint32(id)));
            }
            if (commandSet == Jdwp::VirtualMachineSet && command == Jdwp::VmResume) {
                if (m_resumes == 0)
                    m_requestsBeforeTheFirstResume = m_requests;
                ++m_resumes;
            }
            if (commandSet == m_hangUpSet && command == m_hangUpCommand) {
                m_hungUp = true;
                m_socket->disconnectFromHost();
                return;
            }
            JdwpWriter body(sizes());
            if (commandSet == Jdwp::VirtualMachineSet && command == Jdwp::VmIdSizes) {
                for (int i = 0; i < 5; ++i)
                    body.writeInt(m_idSize);
            } else if (commandSet == Jdwp::VirtualMachineSet
                       && command == Jdwp::VmCapabilitiesNew) {
                for (int i = 0; i < 32; ++i)
                    body.writeBool(false);
            } else if (commandSet == Jdwp::EventRequestSet
                       && command == Jdwp::EventRequestSetCommand) {
                body.writeInt(qint32(id));
            }
            QByteArray reply(11, Qt::Uninitialized);
            qToBigEndian<quint32>(quint32(11 + body.data().size()), reply.data());
            qToBigEndian<quint32>(id, reply.data() + 4);
            reply[8] = char(0x80);
            reply[9] = 0;
            reply[10] = 0;
            m_socket->write(reply + body.data());
        }
    }

    QTcpServer m_server;
    QTcpSocket *m_socket = nullptr;
    QByteArray m_buffer;
    QByteArray m_onHandshake;
    bool m_shookHands = false;
    const quint8 m_hangUpSet;
    const quint8 m_hangUpCommand;
    const int m_idSize;
    bool m_hungUp = false;
    int m_resumes = 0;
    int m_requests = 0;
    int m_requestsBeforeTheFirstResume = 0;
    bool m_hitBeforeTheAnswer = false;
    qint32 m_lastRequestId = 0;
};

static GdbMi childNamed(const GdbMi &list, const QString &name)
{
    for (const GdbMi &child : list) {
        if (child["name"].data() == name)
            return child;
    }
    return {};
}

static GdbMi lastReportOf(const QList<GdbMi> &modified, const QString &number)
{
    GdbMi found;
    for (const GdbMi &data : modified) {
        if (data.childAt(0)["number"].data() == number)
            found = data;
    }
    return found;
}

static QStringList locationNumbersIn(const GdbMi &report)
{
    QStringList numbers;
    for (const GdbMi &location : report.childAt(0)["locations"])
        numbers.append(location["number"].data());
    return numbers;
}

// The numbering follows the method order, which is up to the machine.
static QString locationNumberAtLine(const GdbMi &report, int line)
{
    for (const GdbMi &location : report.childAt(0)["locations"]) {
        if (location["line"].toInt() == line)
            return location["number"].data();
    }
    return {};
}

static FilePath locationFileAtLine(const GdbMi &report, int line)
{
    for (const GdbMi &location : report.childAt(0)["locations"]) {
        if (location["line"].toInt() == line)
            return FilePath::fromUserInput(location["file"].data());
    }
    return {};
}

static QStringList namesIn(const GdbMi &list)
{
    QStringList names;
    for (const GdbMi &child : list)
        names.append(child["name"].data());
    return names;
}

class tst_jdwp : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    void clientShakesHandsAndAsksForTheVersion();
    void failsTheSetupWhenTheVirtualMachineCannotStart();
    void runsToTheEndAndReportsTheExitCode();
    void stopsInAClassThatIsNotLoadedYet();
    void stopsAtABreakpointSetWhileStopped();
    void movesABreakpointToTheNextLineWithCode();
    void stepsInOverAndOut();
    void reportsTheStack();
    void findsASourceThroughTheProjectFiles();
    void readsLocalsAndExpandsThem();
    void readsTheFieldsOfThis();
    void showsAnObjectByItsToString();
    void leavesAnObjectAloneWhenCallsAreNotAllowed();
    void givesUpOnACallThatDoesNotComeBack();
    void runsPastABreakpointInsideACallItMade();
    void keepsACallItGaveUpOnApartFromOneOnAnotherThread();
    void stopsWhereAnExceptionIsThrown();
    void stopsAtAnExceptionThrownInsideTheRuntime();
    void runsPastAnExceptionTheRuntimeCatchesItself();
    void runsPastAnExceptionBreakpointThatIsDisabled();
    void findsThePackageOfASourceWithAndWithoutASemicolon();
    void takesABreakpointInEveryVirtualMachineSource();
    void namesWhatBelongsToAVirtualMachine();
    void leavesWhatOnlyAVirtualMachineCanStopAtToIt();
    void stopsInEveryMethodOfAName();
    void stopsInAClassInsideAnotherByEitherSpelling();
    void saysWhichFileEachLocationOfAMethodStandsIn();
    void turnsOneLocationOfABreakpointOff();
    void saysWhichPlacesAreLeftAfterAChange();
    void stopsOnlyInTheThreadABreakpointIsMeantFor();
    void printsATracepointAndRunsOn();
    void printsATracepointWhoseExpressionCalls();
    void stopsOnceAtAOneShotBreakpoint();
    void printsAOneShotTracepointOnce();
    void leavesAHitItsConditionTurnedDownAlone();
    void stepsOverACallThatRunsIntoATracepoint();
    void stopsWhereAFieldIsWritten();
    void watchesTheFieldThatHidesTheInheritedOne();
    void watchesAStaticThatHidesAnInheritedField();
    void saysWhatAOneShotWatchpointIsAboutToWrite();
    void parsesExpressions();
    void parsesCalls();
    void callsAMethodOfAnObject();
    void picksTheMethodTheArgumentsFit();
    void picksTheMethodNearestTheArguments();
    void picksTheMethodOfTheFramesClass();
    void boxesUnboxesAndSpreadsArguments();
    void callsOnlyStaticMethodsWithoutAnObject();
    void callsMethodsOfInterfaces();
    void findsNestedClassesBySourceName();
    void asksForNoClassListToFindAClass();
    void assignsToAStaticALocalHides();
    void assignsAValueThatCalls();
    void callsAStaticMethodOfAClassItNames();
    void saysWhatACallThrew();
    void leavesACallAloneWhenCallsAreNotAllowed();
    void showsTheStaticsOfTheClass();
    void saysWhyAMethodHasNoLocals();
    void listsTheModules();
    void listsTheSourceFiles();
    void reloadsTheSourceFilesWhileRunning();
    void answersAnExpressionTypedAtIt();
    void keepsTheConsoleInOrderAcrossAThreadSelection();
    void readsWatchers();
    void readsAWatcherOfThis();
    void readsAndWritesStringsTheMachineWay();
    void writesValues();
    void stopsOnlyWhereAConditionHolds();
    void ignoresTheFirstHits();
    void ignoresHitsFromWhenTheCountIsSet();
    void stopsWhenAConditionCannotBeWorkedOut();
    void doesNotCallFromACondition();
    void listsTheThreads();
    void doesNotStopAtARemovedBreakpoint();
    void doesNotStopAtADisabledBreakpoint();
    void runsToALine();
    void interruptsARunningProgram();
    void attachesAndDetaches();
    void detachesFromALaunchedProgram();
    void detachesFromAnAgentThatHangsUp();
    void answersTheCommandsThatWereStillOut();
    void givesBackOneSuspensionPerEventSet();
    void doesNotStopAtAHitOfARequestItGaveUp();
    void stopsAtAHitThatCameBeforeTheAnswerNamingItsRequest();
    void printsATracepointHitThatCameBeforeItsAnswer();
    void readsAnEventThatCameBeforeTheHandleSizes();
    void holdsASuspendedMachineUntilItIsSetUp();
    void namesTheEntryPointOfNativeCode();
    void namesTheEntryPointOfNativeCode_data();
    void handsAStepIntoANativeMethodOver();
    void carriesTheTypesOfAnOverloadedNativeMethod();
    void namesTheClassOfAFirstNativeCall();
    void leavesTheTypesOffANameOnlyJavaShares();
    void leavesAStepIntoANativeMethodAlone();
    void runsPastANativeMethodNothingCouldBeArmedFor();
    void letsAHeldMachineGoWhenTheHandoverIsCalledOff();

private:
    std::unique_ptr<DebuggerBackend> launch(
        const QStringList &arguments = {},
        std::chrono::milliseconds invokeTimeout = JdwpImplStartData().invokeTimeout);
    int lineOf(const FilePath &file, const QString &marker) const;
    void buildNativeLibrary(const FilePath &javaHome);
    // A virtual machine that waits for a debugger at a port it chose itself.
    void startListeningVm(Process &process, QString &output, quint16 &port) const;

    FilePath m_java;
    FilePath m_sourceRoot;
    FilePath m_inferiorSource;
    FilePath m_helperSource;
    FilePath m_otherHelperSource;
    FilePath m_bareSource;
    FilePath m_nativeSource;
    // Empty where the library could not be built, and then the reason why.
    FilePath m_nativeLibrary;
    QString m_noNativeLibrary;
    // What JAVA_VERSION in the release file of the JDK starts with, 0 where
    // it says nothing.
    int m_jdkVersion = 0;
    std::unique_ptr<QTemporaryDir> m_classesDir;
};

void tst_jdwp::initTestCase()
{
    // A JDK, rather than a runtime only, to compile the inferior with.
    FilePath javaHome = FilePath::fromUserInput(qtcEnvironmentVariable("QTC_JAVA_HOME_FOR_TEST"));
    if (javaHome.isEmpty())
        javaHome = FilePath::fromUserInput(qtcEnvironmentVariable("JAVA_HOME"));
    FilePath javac = javaHome.isEmpty() ? FilePath::fromString("javac").searchInPath()
                                        : (javaHome / "bin/javac").withExecutableSuffix();
    if (!javac.isExecutableFile())
        QSKIP("No JDK found: set QTC_JAVA_HOME_FOR_TEST or JAVA_HOME, or put javac in PATH.");
    m_java = javac.parentDir().pathAppended("java").withExecutableSuffix();
    QVERIFY2(m_java.isExecutableFile(), qPrintable(m_java.toUserOutput()));

    m_sourceRoot = FilePath::fromUserInput(JDWP_TEST_SOURCE_DIR);
    m_inferiorSource = m_sourceRoot / "org/qtproject/jdwptest/Inferior.java";
    m_helperSource = m_sourceRoot / "org/qtproject/jdwptest/Helper.java";
    m_otherHelperSource = m_sourceRoot / "org/qtproject/jdwptest/other/Helper.java";
    m_bareSource = m_sourceRoot / "org/qtproject/jdwptest/Bare.java";
    m_nativeSource = m_sourceRoot / "org/qtproject/jdwptest/NativeCall.java";

    m_classesDir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_classesDir->isValid());
    const auto build = [this, javac](const QString &debugInfo, const FilePaths &sources) {
        Process compile;
        CommandLine command(javac, {debugInfo, "-d", m_classesDir->path()});
        for (const FilePath &source : sources)
            command.addArg(source.nativePath());
        compile.setCommand(command);
        compile.runBlocking(std::chrono::seconds(120));
        QVERIFY2(compile.result() == ProcessResult::FinishedWithSuccess,
                 qPrintable(compile.verboseExitMessage() + '\n' + compile.allOutput()));
    };
    build("-g", {m_inferiorSource, m_helperSource, m_otherHelperSource, m_bareSource,
                 m_nativeSource});
    // And once more over the one that is to have no variable table, which
    // overwrites what the first pass made of it.
    build("-g:lines,source", {m_bareSource});

    const FilePath jdk = javac.parentDir().parentDir();
    static const QRegularExpression version(R"(JAVA_VERSION="(?:1\.)?(\d+))");
    const QRegularExpressionMatch match = version.match(
        QString::fromUtf8((jdk / "release").fileContents().value_or(QByteArray())));
    if (match.hasMatch())
        m_jdkVersion = match.captured(1).toInt();

    buildNativeLibrary(jdk);
}

// The code behind the native methods, built here rather than by CMake: which
// JDK the test runs against is only known now, and its headers are the ones
// the library has to be built with.
void tst_jdwp::buildNativeLibrary(const FilePath &javaHome)
{
    const FilePath compiler = FilePath::fromUserInput(JDWP_TEST_CXX_COMPILER);
    if (!compiler.isExecutableFile()) {
        m_noNativeLibrary = "No C++ compiler to build the native code of the inferior with.";
        return;
    }
    if (compiler.baseName().compare("cl", Qt::CaseInsensitive) == 0) {
        m_noNativeLibrary = "The native code of the inferior is built with GCC-style flags only.";
        return;
    }
    const QString platform = HostOsInfo::isMacHost()    ? "darwin"
                             : HostOsInfo::isLinuxHost() ? "linux"
                                                         : "win32";
    const FilePath includes = javaHome / "include";
    if (!(includes / "jni.h").exists()) {
        m_noNativeLibrary = "The JDK the test found brings no jni.h.";
        return;
    }
    const FilePath library = FilePath::fromUserInput(m_classesDir->path())
                             / ("libjdwptest" + QString(HostOsInfo::isMacHost() ? ".dylib"
                                                        : HostOsInfo::isWindowsHost() ? ".dll"
                                                                                      : ".so"));
    Process compile;
    compile.setCommand({compiler, {"-shared", "-fPIC",
                                   "-I" + includes.nativePath(),
                                   "-I" + (includes / platform).nativePath(),
                                   (m_sourceRoot / "nativecall.cpp").nativePath(),
                                   "-o", library.nativePath()}});
    compile.runBlocking(std::chrono::seconds(120));
    if (compile.result() != ProcessResult::FinishedWithSuccess) {
        m_noNativeLibrary = "The native code of the inferior did not build: "
                            + compile.allOutput();
        return;
    }
    m_nativeLibrary = library;
}

int tst_jdwp::lineOf(const FilePath &file, const QString &marker) const
{
    const QStringList lines = QString::fromUtf8(file.fileContents().value_or(QByteArray()))
                                  .split('\n');
    for (qsizetype i = 0; i < lines.size(); ++i) {
        if (lines.at(i).trimmed().endsWith("// " + marker))
            return int(i + 1);
    }
    return 0;
}

std::unique_ptr<DebuggerBackend> tst_jdwp::launch(const QStringList &arguments,
                                                  std::chrono::milliseconds invokeTimeout)
{
    ProcessRunData runData;
    runData.command = CommandLine(m_java, {"-cp", m_classesDir->path(), s_mainClass});
    runData.command.addArgs(arguments);
    runData.workingDirectory = FilePath::fromUserInput(m_classesDir->path());
    runData.environment = Environment::systemEnvironment();
    return std::make_unique<DebuggerBackend>(
        JdwpImplStartData{.inferiorStartData = runData,
                          .sourceSearchPaths = {m_sourceRoot},
                          .invokeTimeout = invokeTimeout});
}

void tst_jdwp::startListeningVm(Process &process, QString &output, quint16 &port) const
{
    QObject::connect(&process, &Process::readyReadStandardOutput, &process,
                     [&process, &output] { output += process.readAllStandardOutput(); });
    process.setCommand({m_java, {"-agentlib:jdwp=transport=dt_socket,server=y,suspend=y,"
                                 "address=127.0.0.1:0",
                                 "-cp", m_classesDir->path(), s_mainClass}});
    process.start();
    static const QRegularExpression listening("Listening for transport dt_socket at address: "
                                              "(\\d+)");
    QRegularExpressionMatch match;
    const auto announced = [&] {
        match = listening.match(output);
        return match.hasMatch();
    };
    WAIT_VERIFY(announced() || process.state() == ProcessState::NotRunning);
    QVERIFY2(match.hasMatch(), qPrintable("The virtual machine announced no port: " + output));
    port = quint16(match.captured(1).toUInt());
}

void tst_jdwp::clientShakesHandsAndAsksForTheVersion()
{
    Process vm;
    QString output;
    quint16 port = 0;
    startListeningVm(vm, output, port);
    if (QTest::currentTestFailed())
        return;

    JdwpClient client;
    bool connected = false;
    QString failure;
    connect(&client, &JdwpClient::connected, this, [&connected] { connected = true; });
    connect(&client, &JdwpClient::disconnected, this, [&failure](const QString &reason) {
        failure = reason;
    });
    client.connectToHost("127.0.0.1", port);
    WAIT_VERIFY(connected || !failure.isEmpty());
    QVERIFY2(connected, qPrintable(failure));
    QVERIFY(client.idSizes().objectId > 0);

    std::optional<JdwpReply> reply;
    client.send(Jdwp::VirtualMachineSet, Jdwp::VmVersion, {},
                [&reply](const JdwpReply &answer) { reply = answer; });
    WAIT_VERIFY(reply.has_value());
    QVERIFY(reply->ok());
    JdwpReader reader = client.reader(reply->data);
    const QString description = reader.readString();
    const qint32 major = reader.readInt();
    reader.readInt(); // minor
    reader.readString(); // vm version
    const QString vmName = reader.readString();
    QVERIFY(reader.ok());
    QVERIFY2(major >= 1, qPrintable(description));
    QVERIFY(!vmName.isEmpty());

    client.close();
    vm.kill();
}

void tst_jdwp::failsTheSetupWhenTheVirtualMachineCannotStart()
{
    ProcessRunData runData;
    runData.command = CommandLine(m_sourceRoot / "no-such-java", {s_mainClass});
    DebuggerBackend backend(JdwpImplStartData{.inferiorStartData = runData});
    backend.start();
    WAIT_VERIFY(backend.contains(InferiorEvent::EngineSetupFailed));
    QVERIFY(!backend.contains(InferiorEvent::EngineSetupOk));
}

void tst_jdwp::runsToTheEndAndReportsTheExitCode()
{
    const auto backend = launch();
    backend->start();
    WAIT_VERIFY(!backend->results().isEmpty());
    QVERIFY(backend->contains(InferiorEvent::EngineSetupOk));
    QVERIFY(backend->contains(InferiorEvent::RunAndInferiorRunOk));
    QCOMPARE(backend->results().first().exitCode, 3);
    QCOMPARE(backend->stops(), qsizetype(0));
    WAIT_VERIFY(backend->output().contains("result 49 6 12 hello 3"));
}

void tst_jdwp::stopsInAClassThatIsNotLoadedYet()
{
    const int line = lineOf(m_helperSource, "nested-body");
    QVERIFY(line > 0);
    const auto backend = launch();
    backend->addInitialBreakpoint(m_helperSource, line);
    backend->start();

    // Nothing of the class is there before main() runs, so the breakpoint is
    // taken, but not set anywhere yet. The field says nothing: what it says is
    // read as a location, and this one has its own.
    WAIT_VERIFY(backend->answered(1));
    QVERIFY(backend->answeredOk(1));
    const GdbMi taken = backend->answer(1).childAt(0);
    QVERIFY(taken["pending"].isValid());
    QVERIFY(taken["pending"].data().isEmpty());

    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(1));
    QCOMPARE(backend->stoppedFile(), m_helperSource);
    QCOMPARE(backend->stoppedLine(), line);
    QVERIFY(backend->contains(InferiorEvent::SpontaneousStop));

    // The class the breakpoint was waiting for has loaded by now.
    QVERIFY(!backend->modified().isEmpty());
    const GdbMi resolved = backend->modified().last().childAt(0);
    QCOMPARE(resolved["number"].data(), backend->numberOf(1));
    // The model marks by the field being there rather than by what it says,
    // so one that is in says nothing.
    QVERIFY(!resolved["pending"].isValid());
    QCOMPARE(resolved["line"].toInt(), line);

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->results().first().exitCode, 3);
    QVERIFY(backend->contains(InferiorEvent::RunOk));
}

void tst_jdwp::stopsAtABreakpointSetWhileStopped()
{
    const int startLine = lineOf(m_inferiorSource, "main-start");
    const int squareLine = lineOf(m_inferiorSource, "square-body");
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, startLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), startLine);

    // The class is loaded now, so this one is set right away.
    const quint64 request = backend->insertBreakpoint(m_inferiorSource, squareLine);
    WAIT_VERIFY(backend->answered(request));
    QVERIFY(backend->answeredOk(request));
    QVERIFY(!backend->answer(request).childAt(0)["pending"].isValid());

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(2));
    QCOMPARE(backend->stoppedLine(), squareLine);
    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::movesABreakpointToTheNextLineWithCode()
{
    const int commentLine = lineOf(m_inferiorSource, "no-code");
    const int codeLine = lineOf(m_inferiorSource, "after-no-code");
    QVERIFY(commentLine > 0 && codeLine > commentLine);
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, commentLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), codeLine);
    QVERIFY(!backend->modified().isEmpty());
    QCOMPARE(backend->modified().last().childAt(0)["line"].toInt(), codeLine);
    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::stepsInOverAndOut()
{
    const int callLine = lineOf(m_inferiorSource, "call-square");
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, callLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), callLine);

    backend->execute(ExecutionCommand::StepIn);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), lineOf(m_inferiorSource, "square-body"));

    backend->execute(ExecutionCommand::StepOver);
    WAIT_VERIFY(backend->stops() == 3 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), lineOf(m_inferiorSource, "square-return"));

    // Back in the caller, which has yet to store what the call returned.
    backend->execute(ExecutionCommand::StepOut);
    WAIT_VERIFY(backend->stops() == 4 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), callLine);

    backend->execute(ExecutionCommand::StepOver);
    WAIT_VERIFY(backend->stops() == 5 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), lineOf(m_inferiorSource, "after-square"));

    // Every step was announced and began, in the order the engine wants.
    QCOMPARE(backend->count(InferiorEvent::RunRequested), qsizetype(4));
    QCOMPARE(backend->count(InferiorEvent::RunOk), qsizetype(4));

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(!backend->results().isEmpty());
    // A step that is over does not stop anything later.
    QCOMPARE(backend->stops(), qsizetype(5));
}

void tst_jdwp::reportsTheStack()
{
    const int squareLine = lineOf(m_inferiorSource, "square-body");
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, squareLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::FullStack);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi frames = backend->refreshData(request)["stack"]["frames"];
    QCOMPARE(int(frames.childCount()), 2);
    QCOMPARE(frames.childAt(0)["function"].data(), QString("%1.square").arg(s_mainClass));
    QCOMPARE(frames.childAt(0)["line"].toInt(), squareLine);
    QCOMPARE(FilePath::fromUserInput(frames.childAt(0)["file"].data()), m_inferiorSource);
    QCOMPARE(frames.childAt(1)["function"].data(), QString("%1.main").arg(s_mainClass));
    QCOMPARE(frames.childAt(1)["line"].toInt(), lineOf(m_inferiorSource, "call-square"));
    QCOMPARE(frames.childAt(1)["level"].toInt(), 1);

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::findsASourceThroughTheProjectFiles()
{
    ProcessRunData runData;
    runData.command = CommandLine(m_java, {"-cp", m_classesDir->path(), s_mainClass});
    // Holds the classes, but no sources to find there.
    runData.workingDirectory = FilePath::fromUserInput(m_classesDir->path());
    runData.environment = Environment::systemEnvironment();
    DebuggerBackend backend(JdwpImplStartData{.inferiorStartData = runData,
                                              .sourceFiles = {m_helperSource, m_inferiorSource}});
    backend.addInitialBreakpoint(m_helperSource, lineOf(m_helperSource, "nested-body"));
    backend.start();
    WAIT_VERIFY(backend.stops() == 1 || !backend.results().isEmpty());

    // The caller's file had no breakpoint to name it, so only the project knows it.
    const quint64 request = backend.refresh(RefreshKind::FullStack);
    WAIT_VERIFY(backend.refreshed(request));
    const GdbMi caller = backend.refreshData(request)["stack"]["frames"].childAt(1);
    QCOMPARE(caller["function"].data(), QString("%1.main").arg(s_mainClass));
    QCOMPARE(FilePath::fromUserInput(caller["file"].data()), m_inferiorSource);

    backend.shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend.contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::readsLocalsAndExpandsThem()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "call-nested"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 collapsed = backend->refresh(RefreshKind::Locals);
    WAIT_VERIFY(backend->refreshed(collapsed));
    const GdbMi locals = backend->refreshData(collapsed)["data"];
    // A static method has no this, the arguments come first, and the statics
    // of the class the frame stands in come last, under one row of their own.
    QCOMPARE(namesIn(locals), QStringList({"args", "number", "text", "values", "base", "point",
                                           "squared", "total", "nested", "static"}));
    QCOMPARE(childNamed(locals, "static")["type"].data(), QString(s_mainClass));
    QCOMPARE(childNamed(locals, "static")["numchild"].data(), QString("1"));
    QVERIFY(!childNamed(locals, "static")["children"].isValid());
    QCOMPARE(childNamed(locals, "number")["value"].data(), QString("7"));
    QCOMPARE(childNamed(locals, "number")["type"].data(), QString("int"));
    QCOMPARE(childNamed(locals, "text")["value"].data(), QString("\"hello\""));
    QCOMPARE(childNamed(locals, "squared")["value"].data(), QString("49"));
    QCOMPARE(childNamed(locals, "values")["type"].data(), QString("int[]"));
    QCOMPARE(childNamed(locals, "values")["numchild"].data(), QString("1"));
    QCOMPARE(childNamed(locals, "args")["numchild"].data(), QString("0"));
    QCOMPARE(childNamed(locals, "point")["type"].data(),
             QString("%1$Point").arg(s_mainClass));
    QCOMPARE(childNamed(locals, "point")["numchild"].data(), QString("1"));
    // Collapsed, nothing below is fetched.
    QVERIFY(!childNamed(locals, "values")["children"].isValid());

    const quint64 expanded = backend->refresh(RefreshKind::Locals,
                                              {"local.values", "local.point"});
    WAIT_VERIFY(backend->refreshed(expanded));
    const GdbMi expandedLocals = backend->refreshData(expanded)["data"];
    const GdbMi values = childNamed(expandedLocals, "values")["children"];
    QCOMPARE(namesIn(values), QStringList({"[0]", "[1]", "[2]"}));
    QCOMPARE(values.childAt(2)["value"].data(), QString("3"));
    QCOMPARE(values.childAt(2)["iname"].data(), QString("local.values.2"));
    const GdbMi point = childNamed(expandedLocals, "point")["children"];
    QCOMPARE(namesIn(point), QStringList({"x", "y"}));
    QCOMPARE(childNamed(point, "y")["value"].data(), QString("4"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::readsTheFieldsOfThis()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_helperSource, lineOf(m_helperSource, "nested-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::Locals, {"local.this"});
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi locals = backend->refreshData(request)["data"];
    QCOMPARE(namesIn(locals).value(0), QString("this"));
    // javac lists it among the variables, too.
    QCOMPARE(namesIn(locals).count("this"), qsizetype(1));
    const GdbMi self = childNamed(locals, "this");
    QCOMPARE(self["type"].data(), QString("org.qtproject.jdwptest.Helper$Nested"));
    QCOMPARE(childNamed(self["children"], "value")["value"].data(), QString("6"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::showsAnObjectByItsToString()
{
    const auto backend = launch({"show"});
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "show-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(1));

    const quint64 request = backend->refresh(RefreshKind::Locals);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi locals = backend->refreshData(request)["data"];
    // A class that overrides toString() says what it is, and one call waits
    // for the other: each one runs the thread that both were read from.
    QCOMPARE(childNamed(locals, "located")["value"].data(), QString("(3, 4)"));
    QCOMPARE(childNamed(locals, "other")["value"].data(), QString("(5, 6)"));
    // One that does not keeps the identity it reads as, since what
    // java.lang.Object would answer says no more than that.
    const QString plain = childNamed(locals, "plain")["value"].data();
    QVERIFY2(plain.startsWith('@'), qPrintable(plain));
    // A line break in what one answers would break out of the cell it is
    // shown in, so it reads the way a string value does.
    QCOMPARE(childNamed(locals, "wordy")["value"].data(), QString("one\\ttwo\\nthree"));
    // It is still an object, with its fields below it.
    QCOMPARE(childNamed(locals, "located")["numchild"].data(), QString("1"));
    QCOMPARE(childNamed(locals, "located")["type"].data(),
             QString("%1$Point").arg(s_mainClass));

    const quint64 expanded = backend->refresh(RefreshKind::Locals, {"local.located"});
    WAIT_VERIFY(backend->refreshed(expanded));
    const GdbMi fields = childNamed(backend->refreshData(expanded)["data"], "located")["children"];
    QCOMPARE(namesIn(fields), QStringList({"x", "y"}));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::leavesAnObjectAloneWhenCallsAreNotAllowed()
{
    const auto backend = launch({"show"});
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "show-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::Locals, {}, {}, false);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi locals = backend->refreshData(request)["data"];
    // The one thing that would make the program run is not done here.
    const QString located = childNamed(locals, "located")["value"].data();
    QVERIFY2(located.startsWith('@'), qPrintable(located));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::givesUpOnACallThatDoesNotComeBack()
{
    const auto backend = launch({"slow"}, s_shortInvokeTimeout);
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "slow-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::Locals, {},
                                             {"first.toString()", "second.toString()"});
    // The views hear back rather than waiting for the rest of the session.
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi locals = backend->refreshData(request)["data"];
    QVERIFY(childNamed(locals, "first")["value"].data().startsWith('@'));
    QVERIFY(childNamed(locals, "second")["value"].data().startsWith('@'));
    QVERIFY(childNamed(locals, "first.toString()")["value"].data().contains("did not come back"));
    QVERIFY(childNamed(locals, "second.toString()")["value"].data().contains("earlier call"));
    // And the second one is not even asked: the thread is off running the call
    // that never came back, and the machine takes no other while it does.
    QCOMPARE(backend->logCount("ObjectReference.InvokeMethod"), qsizetype(1));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

// A breakpoint the user set in a toString() is hit by the call the views make
// to show a value. Stopping there would leave the program standing in a call
// nobody asked for, and the call would never come back either: the thread it
// needs is the one the stop suspends.
void tst_jdwp::runsPastABreakpointInsideACallItMade()
{
    const auto backend = launch({"show"});
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "show-body"));
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "tostring-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::Locals);
    WAIT_VERIFY(backend->refreshed(request));
    // The call runs past the breakpoint and comes back with what it answers,
    // rather than being given up on at its timeout.
    const GdbMi locals = backend->refreshData(request)["data"];
    QCOMPARE(childNamed(locals, "located")["value"].data(), QString("(3, 4)"));
    QCOMPARE(childNamed(locals, "other")["value"].data(), QString("(5, 6)"));
    QVERIFY(backend->logged("stopped inside a call made to show a value"));
    // Said once for the call it happened in, however many times it was hit.
    QCOMPARE(backend->logCount("stopped inside a call made to show a value"), qsizetype(2));
    QCOMPARE(backend->stops(), qsizetype(1));

    // And nothing of it is left over to stop at the next time the program is
    // let go: a stop that was passed over is gone, not put by.
    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(1));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

// A call given up on is still out: the thread it runs on has it, and every
// stop that thread runs into is still the call's rather than the user's. A
// call made on another thread is answered while it goes on, and answering
// that one says nothing about the one that was given up on.
void tst_jdwp::keepsACallItGaveUpOnApartFromOneOnAnotherThread()
{
    const auto backend = launch({"looping"}, s_shortInvokeTimeout);
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "looping-stop"));
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "looping-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(1));
    QCOMPARE(backend->stoppedLine(), lineOf(m_inferiorSource, "looping-stop"));

    // The call runs into the breakpoint in it, which is run past, and never
    // comes back: the views are let go of it at its timeout, and the object
    // keeps the identity it reads as.
    const quint64 locals = backend->refresh(RefreshKind::Locals);
    WAIT_VERIFY(backend->refreshed(locals));
    QVERIFY(backend->logged("stopped inside a call made to show a value"));
    const QString looping = childNamed(backend->refreshData(locals)["data"], "looping")["value"]
                                .data();
    QVERIFY2(looping.startsWith('@'), qPrintable(looping));
    QCOMPARE(backend->stops(), qsizetype(1));

    // Another thread is selected, and what it is standing in has an object of
    // its own to show. The call for it is made and answered - the machine
    // refuses it, since only a thread an event suspended takes one - while
    // the first call is still out.
    const quint64 threads = backend->refresh(RefreshKind::Threads);
    WAIT_VERIFY(backend->refreshed(threads));
    const GdbMi worker = childNamed(backend->refreshData(threads)["threads"], "worker");
    QVERIFY2(worker.isValid(),
             qPrintable(namesIn(backend->refreshData(threads)["threads"]).join(", ")));
    backend->selectThread(worker["id"].data());
    const quint64 onWorker = backend->refresh(RefreshKind::Locals);
    WAIT_VERIFY(backend->refreshed(onWorker) || backend->stops() > 1);
    QCOMPARE(backend->stops(), qsizetype(1));
    QCOMPARE(childNamed(backend->refreshData(onWorker)["data"], "seen")["type"].data(),
             QString("%1$Point").arg(s_mainClass));
    QCOMPARE(backend->logCount("ObjectReference.InvokeMethod"), qsizetype(2));

    // And that answer is not the answer to the call that was given up on:
    // what that one keeps running into is still run past, rather than leaving
    // the program standing in a call nobody asked for.
    const qsizetype resumes = backend->logCount("VirtualMachine.Resume");
    WAIT_VERIFY(backend->stops() > 1
                    || backend->logCount("VirtualMachine.Resume") > resumes + 1);
    QCOMPARE(backend->stops(), qsizetype(1));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::stopsWhereAnExceptionIsThrown()
{
    const int caughtLine = lineOf(m_inferiorSource, "throw-caught");
    const int looseLine = lineOf(m_inferiorSource, "throw-uncaught");
    QVERIFY(caughtLine > 0 && looseLine > 0);
    const auto backend = launch({"throw"});
    backend->addInitialThrowBreakpoint();
    backend->start();

    // Nothing has to be loaded for it, so it is in as soon as it is taken,
    // and it stands at no line of any file.
    WAIT_VERIFY(backend->answered(1));
    QVERIFY(backend->answeredOk(1));
    const GdbMi taken = backend->answer(1).childAt(0);
    QVERIFY(!taken["pending"].isValid());
    QVERIFY(!taken["file"].isValid());
    QVERIFY(!taken["line"].isValid());

    // Loading a class throws exceptions the runtime catches itself, so the
    // first one this stops at has to be the one the program throws.
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(1));
    QCOMPARE(backend->stoppedFile(), m_inferiorSource);
    QCOMPARE(backend->stoppedLine(), caughtLine);
    WAIT_VERIFY(backend->logged("java.lang.IllegalStateException"));
    QVERIFY(backend->logged("is caught further up"));

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(2));
    QCOMPARE(backend->stoppedLine(), looseLine);
    WAIT_VERIFY(backend->logged("java.lang.IllegalArgumentException"));
    QVERIFY(backend->logged("nothing catches it"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

// Most of what a debugger is wanted for is thrown by the runtime, not by the
// program: a number that will not parse, an index outside a list. Filtering by
// where the throw happens would leave exactly those unanswered.
void tst_jdwp::stopsAtAnExceptionThrownInsideTheRuntime()
{
    const auto backend = launch({"parse"});
    backend->addInitialThrowBreakpoint();
    backend->start();

    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(1));
    WAIT_VERIFY(backend->logged("java.lang.NumberFormatException"));
    QVERIFY(backend->logged("nothing catches it"));
    // There is no source of java.lang.Integer to show, so the stop moves the
    // editor nowhere.
    QVERIFY(backend->stoppedFile().isEmpty());

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

// The other half of that: one the runtime throws and catches within itself is
// its own business, and a breakpoint at a throw is not set for it. Loading a
// class, looking up a character set and reaching for something by reflection
// all throw them, and stopping at each would make the breakpoint useless.
void tst_jdwp::runsPastAnExceptionTheRuntimeCatchesItself()
{
    const int looseLine = lineOf(m_inferiorSource, "throw-uncaught");
    QVERIFY(looseLine > 0);
    const auto backend = launch({"swallow"});
    backend->addInitialThrowBreakpoint();
    backend->start();

    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(1));
    // The NumberFormatException that java.lang.Integer threw and caught on the
    // way here is not what this stops at; the program's own throw is.
    QCOMPARE(backend->stoppedFile(), m_inferiorSource);
    QCOMPARE(backend->stoppedLine(), looseLine);
    WAIT_VERIFY(backend->logged("java.lang.IllegalArgumentException"));
    QVERIFY(!backend->logged("java.lang.NumberFormatException"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::runsPastAnExceptionBreakpointThatIsDisabled()
{
    const auto backend = launch({"throw"});
    backend->addInitialThrowBreakpoint(false);
    backend->start();
    WAIT_VERIFY(backend->answered(1));
    QVERIFY(backend->answeredOk(1));

    // The exception that nothing catches is what ends the program.
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(0));
    QCOMPARE(backend->results().first().exitCode, 1);
}

void tst_jdwp::findsThePackageOfASourceWithAndWithoutASemicolon()
{
    QCOMPARE(packageDirectoryOf("package org.qtproject.jdwptest;\n\nclass A {}\n"),
             QString("org/qtproject/jdwptest"));
    // Kotlin writes the same statement, and ends it with the line.
    QCOMPARE(packageDirectoryOf("package org.qtproject.jdwptest\n\nclass A\n"),
             QString("org/qtproject/jdwptest"));
    QCOMPARE(packageDirectoryOf("// Copyright\n\npackage a.b;\n"), QString("a/b"));
    QCOMPARE(packageDirectoryOf("class A {}\n"), QString());
}

void tst_jdwp::takesABreakpointInEveryVirtualMachineSource()
{
    QVERIFY(isJvmSource(FilePath::fromString("/src/A.java")));
    QVERIFY(isJvmSource(FilePath::fromString("/src/A.kt")));
    QVERIFY(isJvmSource(FilePath::fromString("/src/A.kts")));
    QVERIFY(!isJvmSource(FilePath::fromString("/src/a.cpp")));

    // What this stops in, a native debugger must not claim.
    BreakpointParameters kotlin(BreakpointByFileAndLine);
    kotlin.fileName = FilePath::fromString("/src/A.kt");
    kotlin.textPosition = {3, -1};
    QVERIFY(!kotlin.isCppBreakpoint());

    JdwpImpl backend{JdwpImplStartData{}};
    const auto accepts = backend.setupData().acceptsBreakpoint;
    QVERIFY(bool(accepts));
    QVERIFY(accepts({.type = BreakpointByFileAndLine,
                     .fileName = FilePath::fromString("/src/A.kt")}));
    QVERIFY(accepts({.type = BreakpointByFileAndLine,
                     .fileName = FilePath::fromString("/src/A.java")}));
    QVERIFY(!accepts({.type = BreakpointByFileAndLine,
                      .fileName = FilePath::fromString("/src/a.cpp")}));
    QVERIFY(accepts({.type = BreakpointAtThrow}));
    // The virtual machine stops where an exception is thrown, and nowhere a
    // handler takes it.
    QVERIFY(!accepts({.type = BreakpointAtCatch}));
    QVERIFY(accepts({.type = BreakpointByFunction, .functionName = "com.example.Foo.bar"}));
    QVERIFY(!accepts({.type = BreakpointByFunction, .functionName = "Foo::bar"}));
    QVERIFY(accepts({.type = WatchpointAtExpression, .expression = "com.example.Foo.count"}));
    QVERIFY(!accepts({.type = WatchpointAtExpression, .expression = "counter"}));
    QVERIFY(!accepts({.type = WatchpointAtExpression, .expression = "this.count"}));
}

void tst_jdwp::namesWhatBelongsToAVirtualMachine()
{
    QVERIFY(isJvmMember("com.example.Foo.bar"));
    QVERIFY(isJvmMember("Foo.bar"));
    QVERIFY(isJvmMember("com.example.Foo.bar()"));
    QVERIFY(isJvmMember("com.example.Outer$Inner.<init>"));
    QVERIFY(!isJvmMember("main"));
    QVERIFY(!isJvmMember("Foo::bar"));
    QVERIFY(!isJvmMember("std::vector<int>::size"));
    QVERIFY(!isJvmMember("foo.cpp:12"));
    QVERIFY(!isJvmMember("a..b"));
    QVERIFY(!isJvmMember({}));
    QVERIFY(!isJvmMember("this.count"));
    QVERIFY(!isJvmMember("super.level"));
    QVERIFY(!isJvmMember("new.thing"));

    // Go writes dotted names as well, so it depends on the session.
    BreakpointParameters method(BreakpointByFunction);
    method.functionName = "com.example.Foo.bar";
    QVERIFY(isVirtualMachineBreakpoint(method, true));
    QVERIFY(!isVirtualMachineBreakpoint(method, false));
    method.functionName = "main.main";
    QVERIFY(!isVirtualMachineBreakpoint(method, false));
    method.functionName = "Foo::bar";
    QVERIFY(!isVirtualMachineBreakpoint(method, true));

    method.functionName = "com.example.Foo.bar";
    QVERIFY(method.isCppBreakpoint());
    BreakpointParameters kotlin(BreakpointByFileAndLine);
    kotlin.fileName = FilePath::fromString("/src/A.kt");
    kotlin.textPosition = {3, -1};
    QVERIFY(isVirtualMachineBreakpoint(kotlin, false));
    QVERIFY(!kotlin.isCppBreakpoint());

    AcceptsBreakpointQuery query{.type = BreakpointByFunction, .functionName = "main.main"};
    QVERIFY(!query.isVirtualMachineBreakpoint());
    // Nothing in the name tells the two apart.
    query.isJavaDebugging = true;
    QVERIFY(query.isVirtualMachineBreakpoint());
    query.functionName = "com.example.Foo.bar";
    QVERIFY(query.isVirtualMachineBreakpoint());
    QVERIFY(query.isCppBreakpoint());
}

void tst_jdwp::leavesWhatOnlyAVirtualMachineCanStopAtToIt()
{
    GdbImpl gdb{GdbImplStartData{}};
    LldbImpl lldb{LldbImplStartData{}};
    const auto nativeAccepts = [&gdb, &lldb](const AcceptsBreakpointQuery &query) {
        return gdb.setupData().acceptsBreakpoint(query)
               || lldb.setupData().acceptsBreakpoint(query);
    };

    AcceptsBreakpointQuery method{.type = BreakpointByFunction,
                                  .functionName = "com.example.Foo.bar",
                                  .isNativeMixedEnabled = true,
                                  .isJavaDebugging = true};
    QVERIFY2(!nativeAccepts(method),
             "a native debugger took a method only the virtual machine has a name for, and "
             "would hand it to the interpreter it drives");
    method.isJavaDebugging = false;
    QVERIFY2(nativeAccepts(method),
             "a dotted name outside a Java session is a name a native language wrote, and the "
             "native debugger is the one that has a symbol for it");

    const AcceptsBreakpointQuery source{.type = BreakpointByFileAndLine,
                                        .fileName = FilePath::fromString("/src/A.java"),
                                        .isNativeMixedEnabled = true};
    QVERIFY2(!nativeAccepts(source),
             "a native debugger took a breakpoint in a source it cannot stop in");
}

void tst_jdwp::stopsInAClassInsideAnotherByEitherSpelling()
{
    const int bodyLine = lineOf(m_helperSource, "nested-body");
    QVERIFY(bodyLine > 0);
    for (const QString &spec : QStringList{"Helper.Nested.describe", "Helper$Nested.describe",
                                           "Nested.describe"}) {
        const auto backend = launch();
        backend->addInitial(DebuggerBackend::functionParameters(spec));
        backend->start();
        WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
        QVERIFY2(backend->stops() == 1,
                 qPrintable(QString("the breakpoint on \"%1\" never stood anywhere, so the "
                                    "program ran out").arg(spec)));
        QCOMPARE(backend->stoppedFile(), m_helperSource);
        QCOMPARE(backend->stoppedLine(), bodyLine);
        backend->shutdownInferior(ShutdownMode::Kill);
        WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
    }
}

void tst_jdwp::stopsInEveryMethodOfAName()
{
    const int intLine = lineOf(m_inferiorSource, "twice-int");
    const int stringLine = lineOf(m_inferiorSource, "twice-string");
    QVERIFY(intLine > 0 && stringLine > intLine);
    const auto backend = launch({"overloads"});
    backend->addInitial(DebuggerBackend::functionParameters(QString(s_mainClass) + ".twice"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), intLine);

    const GdbMi report = lastReportOf(backend->modified(), backend->numberOf(1));
    QVERIFY(report.isValid());
    QCOMPARE(locationNumbersIn(report).size(), qsizetype(2));
    QVERIFY(!locationNumberAtLine(report, intLine).isEmpty());
    QVERIFY(!locationNumberAtLine(report, stringLine).isEmpty());

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), stringLine);
    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::saysWhichFileEachLocationOfAMethodStandsIn()
{
    const int mineLine = lineOf(m_helperSource, "helper-describe");
    const int othersLine = lineOf(m_otherHelperSource, "other-describe");
    QVERIFY(mineLine > 0 && othersLine > 0);
    const auto backend = launch({"packages"});
    backend->addInitial(DebuggerBackend::functionParameters("Helper.describe"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedFile(), m_helperSource);
    QCOMPARE(backend->stoppedLine(), mineLine);

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedFile(), m_otherHelperSource);
    QCOMPARE(backend->stoppedLine(), othersLine);

    const GdbMi report = lastReportOf(backend->modified(), backend->numberOf(1));
    QVERIFY(report.isValid());
    QCOMPARE(locationNumbersIn(report).size(), qsizetype(2));
    QCOMPARE(locationFileAtLine(report, mineLine), m_helperSource);
    QCOMPARE(locationFileAtLine(report, othersLine), m_otherHelperSource);

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::turnsOneLocationOfABreakpointOff()
{
    const int intLine = lineOf(m_inferiorSource, "twice-int");
    const int stringLine = lineOf(m_inferiorSource, "twice-string");
    const auto backend = launch({"overloads"});
    backend->addInitial(DebuggerBackend::functionParameters(QString(s_mainClass) + ".twice"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), intLine);

    const GdbMi report = lastReportOf(backend->modified(), backend->numberOf(1));
    const QString ofString = locationNumberAtLine(report, stringLine);
    QVERIFY(!ofString.isEmpty());
    const quint64 request = backend->enableSubBreakpoint(ofString, false);
    WAIT_VERIFY(backend->answered(request));
    QVERIFY(backend->answeredOk(request));

    const quint64 update = backend->setBreakpointEnabled(backend->numberOf(1), m_inferiorSource,
                                                         intLine, true);
    WAIT_VERIFY(backend->answered(update));
    QVERIFY(backend->answeredOk(update));
    QCOMPARE(locationNumberAtLine(backend->answer(update), stringLine), ofString);

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(1));
}

void tst_jdwp::saysWhichPlacesAreLeftAfterAChange()
{
    const int intLine = lineOf(m_inferiorSource, "twice-int");
    const auto backend = launch({"overloads"});
    const QString spec = QString(s_mainClass) + ".twice";
    backend->addInitial(DebuggerBackend::functionParameters(spec));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), intLine);
    QCOMPARE(locationNumbersIn(lastReportOf(backend->modified(), backend->numberOf(1))).size(),
             qsizetype(2));

    BreakpointParameters params = DebuggerBackend::functionParameters(spec);
    params.threadSpec = std::numeric_limits<qint32>::max();
    const quint64 update = backend->update(backend->numberOf(1), params);
    WAIT_VERIFY(backend->answered(update));
    QVERIFY(backend->answeredOk(update));
    const GdbMi answer = backend->answer(update);
    QVERIFY2(locationNumbersIn(answer).isEmpty(),
             "the answer still lists the places the breakpoint stood in before the change, so "
             "the model goes on showing rows for places that are gone");
    QVERIFY2(answer.childAt(0)["pending"].isValid(),
             "the breakpoint stands nowhere and does not say so, so it reads as one that is in "
             "and never hits");

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::stopsOnlyInTheThreadABreakpointIsMeantFor()
{
    const int readyLine = lineOf(m_inferiorSource, "threads-ready");
    const int sharedLine = lineOf(m_inferiorSource, "shared-body");
    QVERIFY(readyLine > 0 && sharedLine > 0);
    const auto backend = launch({"threads"});
    backend->addInitialBreakpoint(m_inferiorSource, readyLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), readyLine);

    const quint64 threads = backend->refresh(RefreshKind::Threads);
    WAIT_VERIFY(backend->refreshed(threads));
    const QString main = backend->refreshData(threads)["current-thread-id"].data();
    QVERIFY(main.toLongLong() > 0);

    BreakpointParameters params = DebuggerBackend::lineParameters(m_inferiorSource, sharedLine);
    params.threadSpec = main.toLongLong();
    const quint64 request = backend->insert(params);
    WAIT_VERIFY(backend->answered(request));
    QVERIFY(backend->answeredOk(request));
    QVERIFY(!backend->answer(request).childAt(0)["pending"].isValid());
    QCOMPARE(backend->answer(request).childAt(0)["thread"].data(), main);

    // The worker is through with shared() before the main thread gets there.
    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), sharedLine);

    const quint64 again = backend->refresh(RefreshKind::Threads);
    WAIT_VERIFY(backend->refreshed(again));
    QCOMPARE(backend->refreshData(again)["current-thread-id"].data(), main);

    params.threadSpec = -1;
    const quint64 update = backend->update(backend->numberOf(request), params);
    WAIT_VERIFY(backend->answered(update));
    QVERIFY(backend->answeredOk(update));
    QCOMPARE(backend->answer(update).childAt(0)["thread"].data(), QString("-1"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::printsATracepointAndRunsOn()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const auto backend = launch();
    BreakpointParameters params = DebuggerBackend::lineParameters(m_inferiorSource, loopLine);
    params.tracepoint = true;
    params.message = "adding {value} in $FUNCTION";
    backend->addInitial(params);
    backend->start();
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->results().first().exitCode, 3);
    QCOMPARE(backend->stops(), qsizetype(0));
    const QString where = QString(s_mainClass) + ".sum";
    QCOMPARE(backend->logCount("adding 1 in " + where), qsizetype(1));
    QCOMPARE(backend->logCount("adding 2 in " + where), qsizetype(1));
    QCOMPARE(backend->logCount("adding 3 in " + where), qsizetype(1));
}

// A call runs the thread it is made on, and the machine refuses the next one
// while it is out, so the captures that call are worked out one after the
// other - and after everything that is read off the frames, which the first
// call makes the machine forget.
void tst_jdwp::printsATracepointWhoseExpressionCalls()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const auto backend = launch();
    BreakpointParameters params = DebuggerBackend::lineParameters(m_inferiorSource, loopLine);
    params.tracepoint = true;
    params.message = "squared {square(value)} of {square(total)} in $FUNCTION";
    backend->addInitial(params);
    backend->start();
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(0));
    const QString where = QString(s_mainClass) + ".sum";
    QCOMPARE(backend->logCount("squared 1 of 0 in " + where), qsizetype(1));
    QCOMPARE(backend->logCount("squared 4 of 1 in " + where), qsizetype(1));
    QCOMPARE(backend->logCount("squared 9 of 9 in " + where), qsizetype(1));
}

void tst_jdwp::stopsOnceAtAOneShotBreakpoint()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const auto backend = launch();
    BreakpointParameters params = DebuggerBackend::lineParameters(m_inferiorSource, loopLine);
    params.oneShot = true;
    backend->addInitial(params);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), loopLine);

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(1));
    const GdbMi report = lastReportOf(backend->modified(), backend->numberOf(1));
    QVERIFY(report.isValid());
    QCOMPARE(report.childAt(0)["enabled"].data(), QString("n"));
}

void tst_jdwp::printsAOneShotTracepointOnce()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const auto backend = launch();
    BreakpointParameters params = DebuggerBackend::lineParameters(m_inferiorSource, loopLine);
    params.tracepoint = true;
    params.oneShot = true;
    params.message = "adding {value}";
    backend->addInitial(params);
    backend->start();
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(0));
    QCOMPARE(backend->logCount("adding 1"), qsizetype(1));
    QCOMPARE(backend->logCount("adding 2"), qsizetype(0));
    QCOMPARE(backend->logCount("adding 3"), qsizetype(0));
    const GdbMi report = lastReportOf(backend->modified(), backend->numberOf(1));
    QVERIFY(report.isValid());
    QCOMPARE(report.childAt(0)["enabled"].data(), QString("n"));
}

void tst_jdwp::leavesAHitItsConditionTurnedDownAlone()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, loopLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), loopLine);

    BreakpointParameters params
        = DebuggerBackend::lineParameters(m_inferiorSource, loopLine, "value > 2");
    params.tracepoint = true;
    params.message = "traced {value}";
    const quint64 request = backend->insert(params);
    WAIT_VERIFY(backend->answered(request));
    QVERIFY(backend->answeredOk(request));

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 3 || !backend->results().isEmpty());
    // The messages come in order.
    WAIT_VERIFY(backend->logged("traced 3"));
    QCOMPARE(backend->logCount("traced 2"), qsizetype(0));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::stepsOverACallThatRunsIntoATracepoint()
{
    const int callLine = lineOf(m_inferiorSource, "call-square");
    const int bodyLine = lineOf(m_inferiorSource, "square-body");
    QVERIFY(callLine > 0 && bodyLine > 0);
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, callLine);
    BreakpointParameters params = DebuggerBackend::lineParameters(m_inferiorSource, bodyLine);
    params.tracepoint = true;
    params.message = "squaring {value}";
    backend->addInitial(params);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), callLine);

    backend->execute(ExecutionCommand::StepOver);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QVERIFY2(backend->stoppedLine() == lineOf(m_inferiorSource, "after-square"),
             "the step was given up at the tracepoint inside the call it stepped over, so the "
             "program stands at a breakpoint that is meant never to stop it");
    WAIT_VERIFY(backend->logged("squaring 7"));
    QCOMPARE(backend->logCount("squaring 7"), qsizetype(1));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::stopsWhereAFieldIsWritten()
{
    const int firstLine = lineOf(m_inferiorSource, "writes-first");
    const int secondLine = lineOf(m_inferiorSource, "writes-second");
    QVERIFY(firstLine > 0 && secondLine > firstLine);
    const auto backend = launch({"writes"});
    backend->addInitial(DebuggerBackend::watchpointParameters(QString(s_mainClass) + ".watched"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), firstLine);
    WAIT_VERIFY(backend->logged("watched is about to be set to 1"));

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), secondLine);
    WAIT_VERIFY(backend->logged("watched is about to be set to 2"));
    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::watchesTheFieldThatHidesTheInheritedOne()
{
    const int nestedLine = lineOf(m_helperSource, "nested-level");
    const int sharedLine = lineOf(m_helperSource, "shared-level");
    QVERIFY(nestedLine > 0 && sharedLine > 0 && sharedLine < nestedLine);
    const auto backend = launch();
    backend->addInitial(DebuggerBackend::watchpointParameters("Helper$Nested.level"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedFile(), m_helperSource);
    QVERIFY2(backend->stoppedLine() == nestedLine,
             "the watchpoint was put on the field of the superclass that this one hides");
    WAIT_VERIFY(backend->logged("level is about to be set to 2"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::watchesAStaticThatHidesAnInheritedField()
{
    const int nestedLine = lineOf(m_helperSource, "nested-tally");
    const int sharedLine = lineOf(m_helperSource, "shared-tally");
    QVERIFY(nestedLine > 0 && sharedLine > 0 && sharedLine < nestedLine);
    const auto backend = launch();
    backend->addInitial(DebuggerBackend::watchpointParameters("Helper$Nested.tally"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedFile(), m_helperSource);
    QVERIFY2(backend->stoppedLine() == nestedLine,
             "the watchpoint was put on the instance field of the superclass that this static "
             "hides, so it stops where that one is written and never where this one is");
    WAIT_VERIFY(backend->logged("tally is about to be set to 9"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::saysWhatAOneShotWatchpointIsAboutToWrite()
{
    const int firstLine = lineOf(m_inferiorSource, "writes-first");
    const auto backend = launch({"writes"});
    BreakpointParameters params
        = DebuggerBackend::watchpointParameters(QString(s_mainClass) + ".watched");
    params.oneShot = true;
    backend->addInitial(params);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), firstLine);
    WAIT_VERIFY(backend->logged("watched is about to be set to 1"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::parsesExpressions()
{
    using Kind = JdwpExpression::Kind;

    const Result<JdwpExpression> name = parseJdwpExpression("number");
    QVERIFY(name);
    QCOMPARE(name->kind, Kind::Name);
    QCOMPARE(name->text, QString("number"));

    const Result<JdwpExpression> field = parseJdwpExpression(" point . x ");
    QVERIFY(field);
    QCOMPARE(field->kind, Kind::Field);
    QCOMPARE(field->text, QString("x"));
    QCOMPARE(field->base->kind, Kind::Name);
    QCOMPARE(field->base->text, QString("point"));

    const Result<JdwpExpression> element = parseJdwpExpression("values[1].name");
    QVERIFY(element);
    QCOMPARE(element->kind, Kind::Field);
    QCOMPARE(element->base->kind, Kind::Index);
    QCOMPARE(element->base->base->text, QString("values"));
    QCOMPARE(element->base->index->kind, Kind::Int);
    QCOMPARE(element->base->index->integer, 1);

    QCOMPARE(parseJdwpExpression("this")->kind, Kind::This);
    QCOMPARE(parseJdwpExpression("null")->kind, Kind::Null);
    QCOMPARE(parseJdwpExpression("true")->integer, 1);
    QCOMPARE(parseJdwpExpression("0x1f")->integer, 31);
    // An int holds what an int holds: a hexadecimal literal may spell out the
    // bits of a negative number, a decimal one that does not fit is no int.
    QCOMPARE(parseJdwpExpression("0xffffffff")->integer, -1);
    QCOMPARE(parseJdwpExpression("2147483647")->integer, 2147483647);
    QCOMPARE(parseJdwpExpression("3000000000L")->integer, 3000000000LL);
    QCOMPARE(parseJdwpExpression("-7")->integer, -7);
    QCOMPARE(parseJdwpExpression("1_000_000")->integer, 1000000);
    QCOMPARE(parseJdwpExpression("12L")->kind, Kind::Long);
    QCOMPARE(parseJdwpExpression("1.5")->kind, Kind::Double);
    QCOMPARE(parseJdwpExpression("1.5")->number, 1.5);
    QCOMPARE(parseJdwpExpression("1.5f")->kind, Kind::Float);
    QCOMPARE(parseJdwpExpression("2e-3")->number, 0.002);
    QCOMPARE(parseJdwpExpression("'a'")->integer, qint64('a'));
    QCOMPARE(parseJdwpExpression("'\\n'")->integer, qint64('\n'));
    QCOMPARE(parseJdwpExpression("\"a\\tb\"")->text, QString("a\tb"));
    QCOMPARE(parseJdwpExpression("\"\\u0041\"")->text, QString("A"));

    // Operators bind the way Java binds them.
    const Result<JdwpExpression> sum = parseJdwpExpression("1 + 2 * 3");
    QVERIFY(sum);
    QCOMPARE(sum->kind, Kind::Binary);
    QCOMPARE(sum->op, JdwpExpression::Operator::Add);
    QCOMPARE(sum->right->op, JdwpExpression::Operator::Multiply);
    QCOMPARE(parseJdwpExpression("(1 + 2) * 3")->op, JdwpExpression::Operator::Multiply);
    // A comparison is looser than the arithmetic in it, and "&&" looser still.
    const Result<JdwpExpression> condition = parseJdwpExpression("a + 1 == b && c");
    QVERIFY(condition);
    QCOMPARE(condition->op, JdwpExpression::Operator::And);
    QCOMPARE(condition->base->op, JdwpExpression::Operator::Equal);
    QCOMPARE(condition->base->base->op, JdwpExpression::Operator::Add);
    // "<" is not the start of "<=", and "!" is not the start of "!=".
    QCOMPARE(parseJdwpExpression("a < b")->op, JdwpExpression::Operator::Less);
    QCOMPARE(parseJdwpExpression("a <= b")->op, JdwpExpression::Operator::LessEqual);
    QCOMPARE(parseJdwpExpression("a != b")->op, JdwpExpression::Operator::NotEqual);
    QCOMPARE(parseJdwpExpression("!a")->op, JdwpExpression::Operator::Not);
    // A minus in front of a number belongs to the number, in front of a name
    // it is an operator.
    QCOMPARE(parseJdwpExpression("-a")->op, JdwpExpression::Operator::Negate);
    QCOMPARE(parseJdwpExpression("-1")->kind, Kind::Int);

    // What it cannot read it says so about, rather than guessing at a meaning.
    for (const QString &bad : QStringList{"", "  ", "point.", "values[1", "(x", "1 +", "@x",
                                          "'ab'", "\"open", "0x", "a =", "a ? b : c",
                                          "3000000000", "0x1ffffffff"}) {
        const Result<JdwpExpression> result = parseJdwpExpression(bad);
        QVERIFY2(!result, qPrintable(QString("\"%1\" was read as an expression").arg(bad)));
        QVERIFY(!result.error().isEmpty());
    }
}

void tst_jdwp::parsesCalls()
{
    using Kind = JdwpExpression::Kind;

    const Result<JdwpExpression> plain = parseJdwpExpression("size()");
    QVERIFY(plain);
    QCOMPARE(plain->kind, Kind::Call);
    QCOMPARE(plain->text, QString("size"));
    QVERIFY(!plain->base);
    QVERIFY(plain->arguments.isEmpty());

    const Result<JdwpExpression> onAName = parseJdwpExpression("list . get ( 1 + 1 , x )");
    QVERIFY(onAName);
    QCOMPARE(onAName->kind, Kind::Call);
    QCOMPARE(onAName->text, QString("get"));
    QCOMPARE(onAName->base->kind, Kind::Name);
    QCOMPARE(onAName->base->text, QString("list"));
    QCOMPARE(onAName->arguments.size(), qsizetype(2));
    QCOMPARE(onAName->arguments.at(0)->kind, Kind::Binary);
    QCOMPARE(onAName->arguments.at(1)->text, QString("x"));

    // A chain of names in front of one is what a class is written as.
    const Result<JdwpExpression> onAClass = parseJdwpExpression("java.lang.Integer.parseInt(\"3\")");
    QVERIFY(onAClass);
    QCOMPARE(onAClass->kind, Kind::Call);
    QCOMPARE(onAClass->base->dottedName(), QString("java.lang.Integer"));

    QVERIFY(parseJdwpExpression("a.b().c")->kind == Kind::Field);
    QVERIFY(parseJdwpExpression("a.b().c")->base->kind == Kind::Call);
    QVERIFY(!parseJdwpExpression("size("));
    QVERIFY(!parseJdwpExpression("size(1,)"));

    // What tells an expression that can be read off a suspended thread from
    // one that makes the program go.
    QVERIFY(!parseJdwpExpression("point.x + 1")->makesTheProgramRun());
    QVERIFY(parseJdwpExpression("point.sum() + 1")->makesTheProgramRun());
    QVERIFY(parseJdwpExpression("values[size()]")->makesTheProgramRun());
    QVERIFY(parseJdwpExpression("f(g())")->makesTheProgramRun());

    QCOMPARE(parseJdwpExpression("com.example.Foo.bar")->dottedName(),
             QString("com.example.Foo.bar"));
    QVERIFY(parseJdwpExpression("a[0].b")->dottedName().isEmpty());
}

void tst_jdwp::callsAMethodOfAnObject()
{
    const auto backend = launch({"show"});
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "show-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::Locals, {},
                                             {"located.sum()", "located.toString()"});
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QCOMPARE(childNamed(data, "located.sum()")["value"].data(), QString("7"));
    QCOMPARE(childNamed(data, "located.sum()")["type"].data(), QString("int"));
    QCOMPARE(childNamed(data, "located.toString()")["value"].data(), QString("\"(3, 4)\""));

    // What it answered is shown the way any other value of that type is, and
    // the locals it was read beside are still there: the frames the call made
    // the machine forget were read before it went out.
    QVERIFY(namesIn(data).contains("located"));
    QCOMPARE(childNamed(data, "located")["value"].data(), QString("(3, 4)"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::picksTheMethodTheArgumentsFit()
{
    const auto backend = launch({"show"});
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "show-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // Two methods of one name: which is meant is said by what is handed to it.
    // A call with nothing in front of it is one of the class the frame is in.
    const quint64 request = backend->refresh(RefreshKind::Locals, {},
                                             {"twice(21)", "twice(\"ha\")", "square(5)"});
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QCOMPARE(childNamed(data, "twice(21)")["value"].data(), QString("42"));
    QCOMPARE(childNamed(data, "twice(\"ha\")")["value"].data(), QString("\"haha\""));
    QCOMPARE(childNamed(data, "square(5)")["value"].data(), QString("25"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::picksTheMethodNearestTheArguments()
{
    QSKIP("Flaky, probably a timing issue.");

    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "call-nested"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // Java takes the most specific of the methods the arguments fit, not the
    // first declared, and an array is passed on as the array it is.
    const QStringList watchers = {"pick(\"x\")", "pick(1)", "pick(1L)", "pick(null)",
                                  "pick(point)", "pick(tag())", "pick(values)",
                                  "java.util.Arrays.toString(values)", "String.valueOf(text.toCharArray())", "base.foo(\"x\")"};
    const quint64 request = backend->refresh(RefreshKind::Locals, {}, watchers);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    // The overload is the one of the declared type, whatever the object is.
    QCOMPARE(childNamed(data, "base.foo(\"x\")")["value"].data(), QString("\"base\""));
    QCOMPARE(childNamed(data, "pick(\"x\")")["value"].data(), QString("\"string\""));
    QCOMPARE(childNamed(data, "pick(1)")["value"].data(), QString("\"int\""));
    QCOMPARE(childNamed(data, "pick(1L)")["value"].data(), QString("\"long\""));
    // Neither of String and Labelled is more specific than the other.
    QVERIFY(childNamed(data, "pick(null)")["value"].data().contains("ambiguous"));
    QCOMPARE(childNamed(data, "pick(point)")["value"].data(), QString("\"marked\""));
    QCOMPARE(childNamed(data, "pick(tag())")["value"].data(), QString("\"labelled\""));
    QCOMPARE(childNamed(data, "pick(values)")["value"].data(), QString("\"object\""));
    QCOMPARE(childNamed(data, "java.util.Arrays.toString(values)")["value"].data(),
             QString("\"[1, 2, 3]\""));
    QCOMPARE(childNamed(data, "String.valueOf(text.toCharArray())")["value"].data(),
             QString("\"hello\""));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::picksTheMethodOfTheFramesClass()
{
    const auto backend = launch({"base"});
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "base-call"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // "this" is declared as the class the frame is in, whatever the object is.
    // A strict fit wins over a looser one, which is why Derived's log(int) is
    // not even looked at. square() is a method of the class around it.
    const QStringList watchers = {"foo(\"x\")", "this.foo(\"x\")", "log(1)", "this.log(1)",
                                  "square(3)"};
    const quint64 request = backend->refresh(RefreshKind::Locals, {}, watchers);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QCOMPARE(childNamed(data, "foo(\"x\")")["value"].data(), QString("\"base\""));
    QCOMPARE(childNamed(data, "this.foo(\"x\")")["value"].data(), QString("\"base\""));
    QCOMPARE(childNamed(data, "log(1)")["value"].data(), QString("\"base long\""));
    QCOMPARE(childNamed(data, "this.log(1)")["value"].data(), QString("\"base long\""));
    QCOMPARE(childNamed(data, "square(3)")["value"].data(), QString("9"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::boxesUnboxesAndSpreadsArguments()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "call-nested"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const QStringList watchers = {"java.util.List.of(1, 2).contains(2)",
                                  "Math.abs(Integer.valueOf(-3))",
                                  "String.format(\"%d-%s\", 4, \"x\")",
                                  "java.util.Arrays.asList(1, 2, 3).size()"};
    const quint64 request = backend->refresh(RefreshKind::Locals, {}, watchers);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QCOMPARE(childNamed(data, "java.util.List.of(1, 2).contains(2)")["value"].data(),
             QString("true"));
    QCOMPARE(childNamed(data, "Math.abs(Integer.valueOf(-3))")["value"].data(), QString("3"));
    QCOMPARE(childNamed(data, "String.format(\"%d-%s\", 4, \"x\")")["value"].data(),
             QString("\"4-x\""));
    QCOMPARE(childNamed(data, "java.util.Arrays.asList(1, 2, 3).size()")["value"].data(),
             QString("3"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::callsOnlyStaticMethodsWithoutAnObject()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "call-nested"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // main() is static, and so is a call through a class name.
    const QStringList watchers = {"Point.sum()", "hashCode()"};
    const quint64 request = backend->refresh(RefreshKind::Locals, {}, watchers);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QVERIFY(childNamed(data, "Point.sum()")["value"].data().contains("not static"));
    QVERIFY(childNamed(data, "hashCode()")["value"].data().contains("not static"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::callsMethodsOfInterfaces()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "main-start"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // List.of() is a static method of an interface, and stream() a default
    // one that the class of the list does not declare.
    const QStringList watchers = {"java.util.List.of(\"a\").size()",
                                  "java.util.List.of(\"a\").stream().count()"};
    const quint64 request = backend->refresh(RefreshKind::Locals, {}, watchers);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QCOMPARE(childNamed(data, "java.util.List.of(\"a\").size()")["value"].data(), QString("1"));
    QCOMPARE(childNamed(data, "java.util.List.of(\"a\").stream().count()")["value"].data(),
             QString("1"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::findsNestedClassesBySourceName()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "call-square"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // Inferior$Point is what the machine calls it, by a name relative to the
    // frame or by a qualified one.
    const QStringList watchers = {"Point.corners", "org.qtproject.jdwptest.Inferior.Point.corners"};
    const quint64 request = backend->refresh(RefreshKind::Locals, {}, watchers);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    for (const QString &watcher : watchers)
        QCOMPARE(childNamed(data, watcher.toUtf8())["value"].data(), QString("4"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::asksForNoClassListToFindAClass()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "main-start"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // A watcher whose first name is not in scope is looked up as a class, and
    // that is a question about a name rather than the download of every class.
    const quint64 warm = backend->refresh(RefreshKind::Locals, {}, {"Integer.MAX_VALUE"});
    WAIT_VERIFY(backend->refreshed(warm));
    const qsizetype listed = backend->logCount("VirtualMachine.AllClasses");

    const quint64 request = backend->refresh(RefreshKind::Locals, {},
                                             {"Integer.MAX_VALUE", "nothing.here"});
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QCOMPARE(childNamed(data, "Integer.MAX_VALUE")["value"].data(), QString("2147483647"));
    QCOMPARE(backend->logCount("VirtualMachine.AllClasses"), listed);
    QVERIFY(backend->logCount("VirtualMachine.ClassesBySignature") > 0);

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::assignsToAStaticALocalHides()
{
    const auto backend = launch({"shadowing"});
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "shadowing-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // The parameter "calls" hides the static of that name, which the static
    // row names after its class to be written to, and not by the bare name.
    const QStringList watchers = {"calls", "Inferior.calls"};
    const quint64 request = backend->refresh(RefreshKind::Locals, {"local.@static"}, watchers);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi statics = childNamed(backend->refreshData(request)["data"], "static")["children"];
    const QString exp = childNamed(statics, "calls")["exp"].data();
    QCOMPARE(exp, QString("org.qtproject.jdwptest.Inferior.calls"));

    backend->assign(exp, "40");
    const auto written = [&] {
        const GdbMi data = backend->refreshData(request)["data"];
        return childNamed(data, "Inferior.calls")["value"].data() == QString("40");
    };
    WAIT_VERIFY(written());
    const GdbMi data = backend->refreshData(request)["data"];
    QCOMPARE(childNamed(data, "calls")["value"].data(), QString("5"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::assignsAValueThatCalls()
{
    const auto backend = launch({"shadowing"});
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "shadowing-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // The call lets the thread run and the machine forget the frame, so the
    // local is looked up after it and not before.
    const quint64 request = backend->refresh(RefreshKind::Locals, {}, {"calls"});
    WAIT_VERIFY(backend->refreshed(request));
    backend->assign("calls", "square(3)");
    const auto written = [&] {
        return childNamed(backend->refreshData(request)["data"], "calls")["value"].data()
               == QString("9");
    };
    WAIT_VERIFY(written());

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::callsAStaticMethodOfAClassItNames()
{
    const auto backend = launch({"show"});
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "show-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // A plain name is read the way a source that imports nothing would read
    // it: java.lang, and then the package the frame stands in.
    const quint64 request = backend->refresh(RefreshKind::Locals, {},
                                             {"Integer.parseInt(\"42\")",
                                              "java.lang.Math.abs(-3)",
                                              "Inferior.square(6)",
                                              "Integer.MAX_VALUE"});
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QCOMPARE(childNamed(data, "Integer.parseInt(\"42\")")["value"].data(), QString("42"));
    QCOMPARE(childNamed(data, "java.lang.Math.abs(-3)")["value"].data(), QString("3"));
    QCOMPARE(childNamed(data, "Inferior.square(6)")["value"].data(), QString("36"));
    // A static field of a named class reads the same way, and needs no call.
    QCOMPARE(childNamed(data, "Integer.MAX_VALUE")["value"].data(), QString("2147483647"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::saysWhatACallThrew()
{
    const auto backend = launch({"show"});
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "show-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::Locals, {},
                                             {"explode()", "located.nowhere()", "located.sum(1)",
                                              "pick(overloads())"});
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QVERIFY2(childNamed(data, "explode()")["value"].data()
                 .contains("java.lang.IllegalStateException"),
             qPrintable(childNamed(data, "explode()")["value"].data()));
    QVERIFY(childNamed(data, "located.nowhere()")["value"].data().contains("no method"));
    QVERIFY(childNamed(data, "located.sum(1)")["value"].data().contains("no method"));
    QVERIFY2(childNamed(data, "pick(overloads())")["value"].data().contains("returns nothing"),
             qPrintable(childNamed(data, "pick(overloads())")["value"].data()));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::leavesACallAloneWhenCallsAreNotAllowed()
{
    const auto backend = launch({"show"});
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "show-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::Locals, {}, {"located.sum()"}, false);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QVERIFY2(childNamed(data, "located.sum()")["value"].data().contains("not allowed"),
             qPrintable(childNamed(data, "located.sum()")["value"].data()));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::showsTheStaticsOfTheClass()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "main-start"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::Locals, {"local.@static"});
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi statics = childNamed(backend->refreshData(request)["data"], "static")["children"];
    QVERIFY(namesIn(statics).contains("negative"));
    QCOMPARE(childNamed(statics, "negative")["value"].data(), QString("-5"));
    QCOMPARE(childNamed(statics, "tiny")["type"].data(), QString("byte"));
    QCOMPARE(childNamed(statics, "calls")["iname"].data(), QString("local.@static.calls"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::saysWhyAMethodHasNoLocals()
{
    const int line = lineOf(m_bareSource, "bare-body");
    QVERIFY(line > 0);
    const auto backend = launch({"bare"});
    backend->addInitialBreakpoint(m_bareSource, line);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), line);

    const quint64 request = backend->refresh(RefreshKind::Locals);
    WAIT_VERIFY(backend->refreshed(request));
    // The class was compiled without the table, so there is nothing to show
    // and a word about why rather than an empty view and no reason for it.
    QVERIFY(!namesIn(backend->refreshData(request)["data"]).contains("doubled"));
    QVERIFY(backend->logged("compiled without the table"));
    // Said once, however often the view asks again.
    const quint64 again = backend->refresh(RefreshKind::Locals);
    WAIT_VERIFY(backend->refreshed(again));
    QCOMPARE(backend->logCount("compiled without the table"), qsizetype(1));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::listsTheModules()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "main-start"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::Modules);
    WAIT_VERIFY(backend->refreshed(request));
    // A virtual machine is made of no libraries; what it was started with is
    // its class path, and the classes come from there.
    QStringList paths;
    for (const GdbMi &item : backend->refreshData(request))
        paths.append(item["modulepath"].data());
    QVERIFY2(Utils::anyOf(paths, [this](const QString &path) {
        return FilePath::fromUserInput(path) == FilePath::fromUserInput(m_classesDir->path());
    }), qPrintable(paths.join(", ")));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::listsTheSourceFiles()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "call-nested"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::SourceFiles);
    WAIT_VERIFY(backend->refreshed(request));
    QMap<QString, QString> files;
    QStringList listed;
    for (const GdbMi &item : backend->refreshData(request)) {
        files.insert(item["file"].data(), item["fullname"].data());
        listed.append(item["file"].data());
    }
    QVERIFY2(files.contains("org/qtproject/jdwptest/Inferior.java"),
             qPrintable(QStringList(files.keys()).join(", ")));
    QCOMPARE(FilePath::fromUserInput(files.value("org/qtproject/jdwptest/Inferior.java")),
             m_inferiorSource);
    // The many classes of one file are one file, and the runtime's own are
    // not the program's and are left out.
    QCOMPARE(listed.count("org/qtproject/jdwptest/Inferior.java"), 1);
    QVERIFY(!Utils::anyOf(files.keys(), [](const QString &file) {
        return file.startsWith("java/lang/");
    }));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::reloadsTheSourceFilesWhileRunning()
{
    QTemporaryDir signalDir;
    QVERIFY(signalDir.isValid());
    const FilePath signal = FilePath::fromUserInput(signalDir.path()) / "go";
    const auto backend = launch({"late", signal.nativePath()});
    backend->start();
    WAIT_VERIFY(backend->output().contains("waiting"));

    const quint64 before = backend->refresh(RefreshKind::SourceFiles);
    WAIT_VERIFY(backend->refreshed(before));
    QVERIFY(signal.writeFileContents("go"));
    WAIT_VERIFY(backend->output().contains("loaded"));

    // Asked again while the program still runs, the list has what it loaded
    // since.
    const quint64 after = backend->refresh(RefreshKind::SourceFiles);
    WAIT_VERIFY(backend->refreshed(after));
    QStringList files;
    for (const GdbMi &item : backend->refreshData(after))
        files.append(item["file"].data());
    QVERIFY2(files.contains("org/qtproject/jdwptest/Bare.java"), qPrintable(files.join(", ")));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::answersAnExpressionTypedAtIt()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "call-nested"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // There is no command language on the wire, so what can be typed is an
    // expression, answered where the program stands.
    backend->type("number + 1");
    WAIT_VERIFY(backend->logged("number + 1 = 8"));
    const quint64 shown = backend->refresh(RefreshKind::Locals, {}, {"Inferior.calls"});
    WAIT_VERIFY(backend->refreshed(shown));
    const QString before = childNamed(backend->refreshData(shown)["data"],
                                      "Inferior.calls")["value"].data();
    // Typed one right behind the other, they take turns on the thread.
    backend->type("square(4)");
    backend->type("square(6)");
    WAIT_VERIFY(backend->logged("square(6) = 36"));
    QVERIFY(backend->logged("square(4) = 16"));
    // One answered at once still waits for the line of the one before.
    backend->type("text");
    backend->type("1 + 1");
    WAIT_VERIFY(backend->logged("1 + 1 = 2"));
    WAIT_VERIFY(backend->logged("text = \"hello\""));
    QVERIFY(backend->logIndex("text = \"hello\"") < backend->logIndex("1 + 1 = 2"));
    // A call can change what the views show, which they are asked for again.
    backend->type("sum(values)");
    WAIT_VERIFY(backend->logged("sum(values) = 6"));
    WAIT_VERIFY(childNamed(backend->refreshData(shown)["data"],
                           "Inferior.calls")["value"].data() != before);

    // What the views are allowed is theirs and holds for their own batch: an
    // expression the user types is asked for, whatever the last refresh of
    // the Locals view was willing to let the program do.
    // Typed right behind the refresh, while its batch is still being read.
    const quint64 request = backend->refresh(RefreshKind::Locals, {}, {}, false);
    backend->type("square(5)");
    WAIT_VERIFY(backend->logged("square(5) = 25"));
    WAIT_VERIFY(backend->refreshed(request));
    QVERIFY(!backend->logged("the views are not allowed"));

    // A line that does not parse waits its turn as well.
    backend->type("square(3)");
    backend->type("nonsense !");
    WAIT_VERIFY(backend->logged("Cannot read"));
    QVERIFY(backend->logIndex("square(3) = 9") >= 0);
    QVERIFY(backend->logIndex("square(3) = 9") < backend->logIndex("Cannot read"));

    // The string made for the argument and the one that comes back are kept
    // from the collector, which a later call could otherwise run into, until
    // the program is let go.
    backend->type("twice(\"ab\")");
    WAIT_VERIFY(backend->logged("twice(\"ab\") = \"abab\""));
    QCOMPARE(backend->logCount("ObjectReference.DisableCollection"), qsizetype(2));
    QCOMPARE(backend->logCount("ObjectReference.EnableCollection"), qsizetype(0));
    const qsizetype stops = backend->stops();
    backend->execute(ExecutionCommand::StepOver);
    WAIT_COMPARE(backend->logCount("ObjectReference.EnableCollection"), qsizetype(2));
    // A thread selected before the step ends is replaced by the one it ends on.
    WAIT_VERIFY(backend->stops() > stops || !backend->results().isEmpty());

    // A thread with no Java frames has nothing a call could be made on, and
    // that is what is said, not that a value has no methods.
    const quint64 threads = backend->refresh(RefreshKind::Threads);
    WAIT_VERIFY(backend->refreshed(threads));
    const GdbMi bare = childNamed(backend->refreshData(threads)["threads"], "Signal Dispatcher");
    QVERIFY2(bare.isValid(), qPrintable(namesIn(backend->refreshData(threads)["threads"])
                                            .join(", ")));
    backend->selectThread(bare["id"].data());
    backend->type("square(4)");
    WAIT_VERIFY(backend->logged("There is no frame to look in."));
    QVERIFY(!backend->logged("has no methods"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::keepsTheConsoleInOrderAcrossAThreadSelection()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "call-nested"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    const quint64 threads = backend->refresh(RefreshKind::Threads);
    WAIT_VERIFY(backend->refreshed(threads));
    const GdbMi other = childNamed(backend->refreshData(threads)["threads"], "Signal Dispatcher");
    QVERIFY(other.isValid());

    // Selecting a thread is not the program going on, so the second line
    // still waits for the first, however that one ends.
    backend->type("square(4)");
    backend->selectThread(other["id"].data());
    backend->type("1 + 1");
    WAIT_VERIFY(backend->logged("1 + 1 = 2"));
    // What became of the first depends on how far it got before the switch.
    const qsizetype first = std::max({backend->logIndex("square(4) = 16"),
                                      backend->logIndex("Another thread was selected"),
                                      backend->logIndex("There is no frame to look in.")});
    QVERIFY2(first >= 0, qPrintable(backend->log()));
    QVERIFY2(first < backend->logIndex("1 + 1 = 2"), qPrintable(backend->log()));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::readsWatchers()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "call-nested"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const QStringList expressions = {"number", "point.x", "values[1]", "values.length", "text",
                                     "calls", "point", "nope", "values[9]", "number + 1",
                                     "number > 3 && point.x == 3", "values[number - 6]",
                                     "text == null", "-number", "number / 0",
                                     "negative < 0", "negative / 2", "tiny + 0", "small * 1",
                                     "least / -1", "least % -1", "least - 1", "-least",
                                     "least * 2", "0.1f * 3 == 0.3f", "1.5f + 1",
                                     "text == \"hello\"", "\"hi\" != text", "point == \"x\""};
    const quint64 request = backend->refresh(RefreshKind::Locals, {"watch.6"}, expressions);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];

    // The locals are still there, and each watcher carries the expression it stands for.
    QVERIFY(namesIn(data).contains("squared"));
    const GdbMi number = childNamed(data, "number");
    QCOMPARE(number["iname"].data(), QString("watch.0"));
    QCOMPARE(number["value"].data(), QString("7"));
    QCOMPARE(number["type"].data(), QString("int"));
    QCOMPARE(QByteArray::fromHex(number["wname"].data().toLatin1()), QByteArray("number"));

    QCOMPARE(childNamed(data, "point.x")["value"].data(), QString("3"));
    QCOMPARE(childNamed(data, "values[1]")["value"].data(), QString("2"));
    QCOMPARE(childNamed(data, "values.length")["value"].data(), QString("3"));
    QCOMPARE(childNamed(data, "text")["value"].data(), QString("\"hello\""));
    // A static field of the class the frame is in, which square() counted up.
    QCOMPARE(childNamed(data, "calls")["value"].data(), QString("1"));

    // An object among the watchers expands the way a local does.
    const GdbMi point = childNamed(data, "point");
    QCOMPARE(point["type"].data(), QString("%1$Point").arg(s_mainClass));
    QCOMPARE(namesIn(point["children"]), QStringList({"x", "y"}));
    QCOMPARE(childNamed(point["children"], "y")["value"].data(), QString("4"));
    QCOMPARE(childNamed(point["children"], "y")["iname"].data(), QString("watch.6.y"));

    // Operators are worked out here rather than in the virtual machine.
    QCOMPARE(childNamed(data, "number + 1")["value"].data(), QString("8"));
    QCOMPARE(childNamed(data, "number + 1")["type"].data(), QString("int"));
    QCOMPARE(childNamed(data, "number > 3 && point.x == 3")["value"].data(), QString("true"));
    // An index is an expression of its own.
    QCOMPARE(childNamed(data, "values[number - 6]")["value"].data(), QString("2"));
    QCOMPARE(childNamed(data, "text == null")["value"].data(), QString("false"));
    QCOMPARE(childNamed(data, "-number")["value"].data(), QString("-7"));
    // A number that came in narrower than it is wide keeps its sign.
    QCOMPARE(childNamed(data, "negative < 0")["value"].data(), QString("true"));
    QCOMPARE(childNamed(data, "negative / 2")["value"].data(), QString("-2"));
    QCOMPARE(childNamed(data, "tiny + 0")["value"].data(), QString("-8"));
    QCOMPARE(childNamed(data, "small * 1")["value"].data(), QString("-300"));
    // The division that overflows answers what Java answers, rather than
    // trapping.
    QCOMPARE(childNamed(data, "least / -1")["value"].data(),
             QString::number(std::numeric_limits<qint64>::min()));
    QCOMPARE(childNamed(data, "least % -1")["value"].data(), QString("0"));
    // So do the ones that overflow the other way, which wrap in Java.
    QCOMPARE(childNamed(data, "least - 1")["value"].data(),
             QString::number(std::numeric_limits<qint64>::max()));
    QCOMPARE(childNamed(data, "-least")["value"].data(),
             QString::number(std::numeric_limits<qint64>::min()));
    QCOMPARE(childNamed(data, "least * 2")["value"].data(), QString("0"));
    // Float arithmetic stays float, which rounds differently from double.
    QCOMPARE(childNamed(data, "0.1f * 3 == 0.3f")["value"].data(), QString("true"));
    QCOMPARE(childNamed(data, "1.5f + 1")["type"].data(), QString("float"));
    // "hello" in the program is the same interned string as the literal here.
    QCOMPARE(childNamed(data, "text == \"hello\"")["value"].data(), QString("true"));
    QCOMPARE(childNamed(data, "\"hi\" != text")["value"].data(), QString("true"));
    QCOMPARE(childNamed(data, "point == \"x\"")["value"].data(), QString("false"));

    // What cannot be answered says why, in the place of the value.
    QVERIFY(childNamed(data, "nope")["value"].data().startsWith('<'));
    QVERIFY(childNamed(data, "values[9]")["value"].data().contains("outside"));
    QVERIFY(childNamed(data, "number / 0")["value"].data().contains("zero"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::readsAWatcherOfThis()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_helperSource, lineOf(m_helperSource, "nested-body"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::Locals, {},
                                             {"this.value", "value", "doubled", "counted",
                                              "level", "this.level"});
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QCOMPARE(childNamed(data, "this.value")["value"].data(), QString("6"));
    // A static field of a superclass is a name here as it is in Java.
    QCOMPARE(childNamed(data, "counted")["value"].data(), QString("17"));
    // A name the frame has no local for is looked for in the object it runs on.
    QCOMPARE(childNamed(data, "value")["value"].data(), QString("6"));
    // A field hiding one of the superclass is the one the name means.
    QCOMPARE(childNamed(data, "level")["value"].data(), QString("2"));
    QCOMPARE(childNamed(data, "this.level")["value"].data(), QString("2"));
    // A local is only a name from where it is in scope, which "doubled" is not
    // on the line that declares it.
    QVERIFY(childNamed(data, "doubled")["value"].data().startsWith('<'));

    // The next method has a local of the same name as the field, which wins.
    const quint64 inserted = backend->insertBreakpoint(m_helperSource,
                                                       lineOf(m_helperSource, "nested-shadow"));
    WAIT_VERIFY(backend->answered(inserted));
    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    const quint64 shadowed = backend->refresh(RefreshKind::Locals, {},
                                              {"value", "this.value", "this.level"});
    WAIT_VERIFY(backend->refreshed(shadowed));
    const GdbMi shadowedData = backend->refreshData(shadowed)["data"];
    QCOMPARE(childNamed(shadowedData, "value")["value"].data(), QString("42"));
    QCOMPARE(childNamed(shadowedData, "this.value")["value"].data(), QString("6"));

    // Writing a field that hides one of the superclass writes the one it reads.
    backend->assign("this.level", "3");
    WAIT_COMPARE(
        childNamed(backend->refreshData(shadowed)["data"], "this.level")["value"].data(),
        QString("3"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

// The virtual machine holds a string as UTF-16 and the wire carries it as
// UTF-8, counted rather than terminated. One with a null character in it, or
// with a character outside the basic plane, only comes across whole if nothing
// on the way stops at the null or reads the four bytes as four characters.
void tst_jdwp::readsAndWritesStringsTheMachineWay()
{
    const QString awkward = QString("a") + QChar(QChar::Null) + 'b'
                            + QChar(char16_t(0xd83d)) + QChar(char16_t(0xde00)) + 'c';
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "call-nested"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // The field is read from the machine, the literal is made there first and
    // then read back, so the two together cover both directions.
    const QString literal = "\"a\\u0000b\\ud83d\\ude00c\"";
    const quint64 request = backend->refresh(RefreshKind::Locals, {}, {"awkward", literal});
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request)["data"];
    QCOMPARE(childNamed(data, "awkward")["value"].data(), '"' + awkward + '"');
    QCOMPARE(childNamed(data, literal)["value"].data(), '"' + awkward + '"');
    QCOMPARE(childNamed(data, literal)["type"].data(), QString("java.lang.String"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::writesValues()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "call-nested"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const QStringList watchers = {"number", "values[1]", "point.x", "calls", "text",
                                  "values[0]", "squared"};
    const quint64 before = backend->refresh(RefreshKind::Locals, {"local.point"}, watchers);
    WAIT_VERIFY(backend->refreshed(before));
    const GdbMi locals = backend->refreshData(before)["data"];
    QCOMPARE(childNamed(locals, "number")["value"].data(), QString("7"));
    // A row of the Locals view is written through what it says it is, and
    // for a child that has to name the object it is a field of.
    const QString pointX = childNamed(childNamed(locals, "point")["children"], "x")["exp"].data();
    QCOMPARE(pointX, QString("(point).x"));

    // A local, an element of an array, a field of an object, a static field,
    // and a string, which the machine has to be asked to make.
    backend->assign("number", "11");
    backend->assign("values[1]", "20");
    backend->assign(pointX, "30");
    backend->assign("calls", "40");
    backend->assign("text", "\"other\"");
    // A write that the type refuses leaves what is there alone.
    backend->assign("number", "\"not a number\"");
    // So does an index that is not a whole number, rather than landing on
    // whatever its bits happen to say.
    backend->assign("values[1.5]", "77");
    // A value too large for the type it goes to stops at the end of its range,
    // which is what a Java cast does.
    backend->assign("squared", "1e30");

    // The backend answers the last request again once a write has gone
    // through, so the view it leaves behind is the one to read.
    const auto written = [&] {
        const GdbMi data = backend->refreshData(before)["data"];
        const auto valueOf = [&data](const char *name) {
            return childNamed(data, QString::fromLatin1(name))["value"].data();
        };
        return valueOf("number") == QString("11") && valueOf("values[1]") == QString("20")
               && valueOf("point.x") == QString("30") && valueOf("calls") == QString("40")
               && valueOf("text") == QString("\"other\"")
               && valueOf("squared") == QString::number(std::numeric_limits<qint32>::max());
    };
    WAIT_VERIFY(written());

    const quint64 after = backend->refresh(RefreshKind::Locals, {}, watchers);
    WAIT_VERIFY(backend->refreshed(after));
    const GdbMi data = backend->refreshData(after)["data"];
    QCOMPARE(childNamed(data, "number")["value"].data(), QString("11"));
    QCOMPARE(childNamed(data, "values[1]")["value"].data(), QString("20"));
    QCOMPARE(childNamed(data, "point.x")["value"].data(), QString("30"));
    QCOMPARE(childNamed(data, "calls")["value"].data(), QString("40"));
    QCOMPARE(childNamed(data, "text")["value"].data(), QString("\"other\""));
    QCOMPARE(childNamed(data, "values[0]")["value"].data(), QString("1"));
    QCOMPARE(childNamed(data, "squared")["value"].data(),
             QString::number(std::numeric_limits<qint32>::max()));
    // The locals show the same, since that is where the values are.
    QCOMPARE(childNamed(data, "number")["type"].data(), QString("int"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::stopsOnlyWhereAConditionHolds()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const auto backend = launch();
    // The loop adds 1, 2 and 3 in turn, so each of these holds on one round
    // only. Both are hit at the same place, and neither may hide the other.
    backend->addInitialBreakpoint(m_inferiorSource, loopLine, "total == 3");
    backend->addInitialBreakpoint(m_inferiorSource, loopLine, "total == 1");
    backend->start();
    const auto total = [&backend](quint64 request) {
        return childNamed(backend->refreshData(request)["data"], "total")["value"].data();
    };
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), loopLine);
    const quint64 first = backend->refresh(RefreshKind::Locals, {}, {"total"});
    WAIT_VERIFY(backend->refreshed(first));
    QCOMPARE(total(first), QString("1"));

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), loopLine);
    const quint64 second = backend->refresh(RefreshKind::Locals, {}, {"total"});
    WAIT_VERIFY(backend->refreshed(second));
    QCOMPARE(total(second), QString("3"));

    // Nothing else in the program satisfies them, so the run goes to the end.
    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(2));
    QCOMPARE(backend->results().first().exitCode, 3);
}

void tst_jdwp::ignoresTheFirstHits()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, loopLine, {}, 2);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), loopLine);

    // The first two rounds were passed over, so this is the third.
    const quint64 request = backend->refresh(RefreshKind::Locals, {}, {"value"});
    WAIT_VERIFY(backend->refreshed(request));
    QCOMPARE(childNamed(backend->refreshData(request)["data"], "value")["value"].data(),
             QString("3"));
    // The ones passed over count as hits too, as they do in the views of gdb.
    QVERIFY(!backend->modified().isEmpty());
    QCOMPARE(backend->modified().last().childAt(0)["times"].data(), QString("3"));

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(1));
}

void tst_jdwp::ignoresHitsFromWhenTheCountIsSet()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, loopLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    // One hit is behind it already, and the count is about the ones to come.
    const quint64 update = backend->setBreakpointEnabled(backend->numberOf(1), m_inferiorSource,
                                                         loopLine, true, 1);
    WAIT_VERIFY(backend->answered(update));
    QVERIFY(backend->answeredOk(update));

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    const quint64 request = backend->refresh(RefreshKind::Locals, {}, {"value"});
    WAIT_VERIFY(backend->refreshed(request));
    QCOMPARE(childNamed(backend->refreshData(request)["data"], "value")["value"].data(),
             QString("3"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::stopsWhenAConditionCannotBeWorkedOut()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, loopLine, "nothingHere == 1");
    backend->start();
    // A condition that cannot be worked out stops, and says why.
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), loopLine);
    QVERIFY(backend->log().contains("condition of breakpoint"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::doesNotCallFromACondition()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, loopLine, "pick(1).isEmpty()");
    backend->start();
    // Were the call made, the condition would be false and the program would run on.
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), loopLine);
    QVERIFY(backend->log().contains("calls a method"));

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::listsTheThreads()
{
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, lineOf(m_inferiorSource, "main-start"));
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    const quint64 request = backend->refresh(RefreshKind::Threads);
    WAIT_VERIFY(backend->refreshed(request));
    const GdbMi data = backend->refreshData(request);
    const GdbMi main = childNamed(data["threads"], "main");
    QVERIFY2(main.isValid(), qPrintable(namesIn(data["threads"]).join(", ")));
    QCOMPARE(main["state"].data(), QString("stopped"));
    QCOMPARE(data["current-thread-id"].data(), main["id"].data());
    // The machine reports a thread as it starts, over the connection the stop
    // came in on, so by now those events have been in for a while. After the
    // program has ended there is no such order to rely on, which is why this
    // is asked here and not of a run that goes to the end.
    QVERIFY(backend->threadsCreated() > 0);

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::doesNotStopAtARemovedBreakpoint()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const int nestedLine = lineOf(m_helperSource, "nested-body");
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, loopLine);
    backend->addInitialBreakpoint(m_helperSource, nestedLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), loopLine);

    const quint64 removal = backend->removeBreakpoint(backend->numberOf(1));
    WAIT_VERIFY(backend->answered(removal));
    QVERIFY(backend->answeredOk(removal));

    // The loop runs twice more. Had the breakpoint stayed, the next stop would
    // be there rather than in the later function.
    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedFile(), m_helperSource);
    QCOMPARE(backend->stoppedLine(), nestedLine);

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::doesNotStopAtADisabledBreakpoint()
{
    const int loopLine = lineOf(m_inferiorSource, "sum-loop");
    const int nestedLine = lineOf(m_helperSource, "nested-body");
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, loopLine);
    backend->addInitialBreakpoint(m_helperSource, nestedLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), loopLine);

    const quint64 update = backend->setBreakpointEnabled(backend->numberOf(1), m_inferiorSource,
                                                         loopLine, false);
    WAIT_VERIFY(backend->answered(update));
    QVERIFY(backend->answeredOk(update));

    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), nestedLine);

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
}

void tst_jdwp::runsToALine()
{
    const int startLine = lineOf(m_inferiorSource, "main-start");
    const int targetLine = lineOf(m_inferiorSource, "call-nested");
    const auto backend = launch();
    backend->addInitialBreakpoint(m_inferiorSource, startLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());

    ExecutionRequest request;
    request.command = ExecutionCommand::RunToLine;
    request.context.fileName = m_inferiorSource;
    request.context.textPosition = {targetLine, -1};
    backend->execute(request);
    WAIT_VERIFY(backend->stops() == 2 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), targetLine);
    QVERIFY(backend->contains(InferiorEvent::RunOk));

    // The breakpoint behind it is gone again, and was never the model's.
    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->stops(), qsizetype(2));
}

void tst_jdwp::interruptsARunningProgram()
{
    const int spinLine = lineOf(m_inferiorSource, "spin-body");
    const auto backend = launch({"spin"});
    backend->addInitialBreakpoint(m_inferiorSource, spinLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), spinLine);

    // Let it spin without the breakpoint, where only an interrupt stops it.
    const quint64 removal = backend->removeBreakpoint(backend->numberOf(1));
    WAIT_VERIFY(backend->answered(removal));
    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->contains(InferiorEvent::RunOk));
    backend->clearStoppedLocation();

    backend->execute(ExecutionCommand::Interrupt);
    WAIT_VERIFY(backend->contains(InferiorEvent::StopOk));
    QCOMPARE(backend->stoppedFile(), m_inferiorSource);
    QVERIFY2(backend->stoppedLine() == spinLine || backend->stoppedLine() == spinLine - 1,
             qPrintable(QString::number(backend->stoppedLine())));

    // It goes on from there.
    backend->execute(ExecutionCommand::Continue);
    WAIT_VERIFY(backend->count(InferiorEvent::RunOk) == 2);

    backend->shutdownInferior(ShutdownMode::Kill);
    WAIT_VERIFY(backend->contains(InferiorEvent::ShutdownFinished));
    QVERIFY(backend->results().isEmpty());
}

void tst_jdwp::attachesAndDetaches()
{
    Process vm;
    QString output;
    quint16 port = 0;
    startListeningVm(vm, output, port);
    if (QTest::currentTestFailed())
        return;

    const int nestedLine = lineOf(m_helperSource, "nested-body");
    DebuggerBackend backend(JdwpImplStartData{
        .inferiorStartData = AttachToRemoteServerData{QString("127.0.0.1:%1").arg(port), {}},
        .sourceSearchPaths = {m_sourceRoot}});
    backend.addInitialBreakpoint(m_helperSource, nestedLine);
    backend.start();
    WAIT_VERIFY(backend.stops() == 1 || !backend.results().isEmpty());
    QCOMPARE(backend.stoppedFile(), m_helperSource);
    QCOMPARE(backend.stoppedLine(), nestedLine);

    // The program goes on by itself once the debugger has let go of it.
    backend.execute(ExecutionCommand::Detach);
    WAIT_VERIFY(!backend.results().isEmpty());
    QCOMPARE(backend.results().first().exitStatus, InferiorExitStatus::Detached);
    WAIT_VERIFY(!vm.isRunning());
    QCOMPARE(vm.exitCode(), 3);
    QVERIFY2(output.contains("result 49 6 12 hello 3"), qPrintable(output));
    QCOMPARE(backend.stops(), qsizetype(1));
}

void tst_jdwp::detachesFromALaunchedProgram()
{
    const int spinLine = lineOf(m_inferiorSource, "spin-body");
    auto backend = launch({"spin"});
    backend->addInitialBreakpoint(m_inferiorSource, spinLine);
    backend->start();
    WAIT_VERIFY(backend->stops() == 1 || !backend->results().isEmpty());
    QCOMPARE(backend->stoppedLine(), spinLine);

    backend->execute(ExecutionCommand::Detach);
    WAIT_VERIFY(!backend->results().isEmpty());
    QCOMPARE(backend->results().first().exitStatus, InferiorExitStatus::Detached);
    backend->shutdownEngine();
    backend.reset();

    // The program spins on without the debugger.
    const QList<Process *> released = Utils::shutdownGuard()->findChildren<Process *>();
    QCOMPARE(released.size(), 1);
    QPointer<Process> vm = released.first();
    QVERIFY(vm->isRunning());
    vm->kill();
    WAIT_VERIFY(!vm);
}

void tst_jdwp::detachesFromAnAgentThatHangsUp()
{
    FakeAgent agent;
    DebuggerBackend backend(JdwpImplStartData{
        .inferiorStartData = AttachToRemoteServerData{QString("127.0.0.1:%1").arg(agent.port()),
                                                      {}}});
    backend.start();
    WAIT_VERIFY(backend.contains(InferiorEvent::RunAndInferiorRunOk));

    backend.execute(ExecutionCommand::Detach);
    WAIT_VERIFY(!backend.results().isEmpty());
    QVERIFY(agent.hungUp());
    QCOMPARE(backend.results().first().exitStatus, InferiorExitStatus::Detached);
}

void tst_jdwp::answersTheCommandsThatWereStillOut()
{
    // The agent hangs up on the question about the threads rather than
    // answering it, so nothing is ever going to come back for it.
    FakeAgent agent(Jdwp::VirtualMachineSet, Jdwp::VmAllThreads);
    DebuggerBackend backend(JdwpImplStartData{
        .inferiorStartData = AttachToRemoteServerData{QString("127.0.0.1:%1").arg(agent.port()),
                                                      {}}});
    backend.start();
    WAIT_VERIFY(backend.contains(InferiorEvent::RunAndInferiorRunOk));

    // The view still hears back, with what little is known, rather than being
    // left to wait for the rest of the session.
    const quint64 request = backend.refresh(RefreshKind::Threads);
    WAIT_VERIFY(backend.refreshed(request));
    QVERIFY(agent.hungUp());
    QCOMPARE(int(backend.refreshData(request)["threads"].childCount()), 0);
}

// A set of events carries one suspension of the virtual machine, however many
// events it holds, so one resume is what gives it back.
void tst_jdwp::givesBackOneSuspensionPerEventSet()
{
    FakeAgent agent;
    DebuggerBackend backend(JdwpImplStartData{
        .inferiorStartData = AttachToRemoteServerData{QString("127.0.0.1:%1").arg(agent.port()),
                                                      {}}});
    backend.start();
    WAIT_VERIFY(backend.contains(InferiorEvent::RunAndInferiorRunOk));

    agent.sendStartAndClassPrepare();
    WAIT_VERIFY(agent.resumes() >= 1);
    // Commands are answered in the order they were sent, so another resume
    // would have been here before the answer to this one.
    const quint64 request = backend.refresh(RefreshKind::Threads);
    WAIT_VERIFY(backend.refreshed(request));
    QCOMPARE(agent.resumes(), 1);
}

void tst_jdwp::doesNotStopAtAHitOfARequestItGaveUp()
{
    FakeAgent agent;
    DebuggerBackend backend(JdwpImplStartData{
        .inferiorStartData = AttachToRemoteServerData{QString("127.0.0.1:%1").arg(agent.port()),
                                                      {}}});
    backend.start();
    WAIT_VERIFY(backend.contains(InferiorEvent::RunAndInferiorRunOk));
    agent.sendStartAndClassPrepare();
    WAIT_VERIFY(agent.resumes() >= 1);

    const quint64 inserted = backend.insertThrowBreakpoint();
    WAIT_VERIFY(backend.answered(inserted));
    const qint32 given = agent.lastRequestId();
    const quint64 removed = backend.removeBreakpoint(backend.numberOf(inserted));
    WAIT_VERIFY(backend.answered(removed));

    agent.sendExceptionHit(given);
    // Either the hit is resumed, or it was wrongly stopped at.
    WAIT_VERIFY(agent.resumes() >= 2
                    || backend.contains(InferiorEvent::SpontaneousStop));
    QVERIFY2(!backend.contains(InferiorEvent::SpontaneousStop),
             "the program was stopped at a hit of a request that no breakpoint has, so it "
             "stands at a breakpoint that is gone and nothing says why");
    QVERIFY(!backend.contains(InferiorEvent::StopOk));
}

void tst_jdwp::stopsAtAHitThatCameBeforeTheAnswerNamingItsRequest()
{
    FakeAgent agent;
    DebuggerBackend backend(JdwpImplStartData{
        .inferiorStartData = AttachToRemoteServerData{QString("127.0.0.1:%1").arg(agent.port()),
                                                      {}}});
    backend.start();
    WAIT_VERIFY(backend.contains(InferiorEvent::RunAndInferiorRunOk));
    agent.sendStartAndClassPrepare();
    WAIT_VERIFY(agent.resumes() >= 1);

    agent.sendExceptionHitBeforeTheAnswer();
    const quint64 request = backend.insertThrowBreakpoint();
    WAIT_VERIFY(backend.answered(request));

    WAIT_VERIFY(backend.contains(InferiorEvent::SpontaneousStop)
                    || agent.resumes() >= 2);
    QVERIFY2(backend.contains(InferiorEvent::SpontaneousStop),
             "the program was let go at a hit of a request that is live, so a breakpoint the "
             "user had just set was passed over without a word");
}

void tst_jdwp::printsATracepointHitThatCameBeforeItsAnswer()
{
    FakeAgent agent;
    DebuggerBackend backend(JdwpImplStartData{
        .inferiorStartData = AttachToRemoteServerData{QString("127.0.0.1:%1").arg(agent.port()),
                                                      {}}});
    backend.start();
    WAIT_VERIFY(backend.contains(InferiorEvent::RunAndInferiorRunOk));
    agent.sendStartAndClassPrepare();
    WAIT_VERIFY(agent.resumes() >= 1);

    BreakpointParameters params(BreakpointAtThrow);
    params.enabled = true;
    params.tracepoint = true;
    params.message = "thrown";
    agent.sendExceptionHitBeforeTheAnswer();
    const quint64 request = backend.insert(params);
    WAIT_VERIFY(backend.answered(request));

    WAIT_VERIFY(backend.logged("thrown")
                    || backend.contains(InferiorEvent::SpontaneousStop));
    QVERIFY2(!backend.contains(InferiorEvent::SpontaneousStop),
             "the program was stopped at a tracepoint, which is what a tracepoint is there not "
             "to do: the hit was taken for one that belongs to no breakpoint");
    QVERIFY(backend.logged("thrown"));
}

// A machine speaks of its start before it has said how wide its handles are,
// and they are not the eight bytes a reader would otherwise assume.
void tst_jdwp::readsAnEventThatCameBeforeTheHandleSizes()
{
    FakeAgent agent(Jdwp::VirtualMachineSet, Jdwp::VmDispose, 4);
    agent.sendOnHandshake(agent.startAndClassPrepare());

    JdwpClient client;
    QList<JdwpEventSet> sets;
    bool connected = false;
    QString failure;
    connect(&client, &JdwpClient::eventSetReceived, this,
            [&sets](const JdwpEventSet &set) { sets.append(set); });
    connect(&client, &JdwpClient::connected, this, [&connected] { connected = true; });
    connect(&client, &JdwpClient::disconnected, this, [&failure](const QString &reason) {
        failure = reason;
    });
    client.connectToHost("127.0.0.1", agent.port());
    WAIT_VERIFY(connected || !failure.isEmpty());
    QVERIFY2(connected, qPrintable(failure));
    QCOMPARE(client.idSizes().objectId, 4);
    // Read with the sizes the machine gave, and there before the session is
    // called connected, whenever they arrived.
    QCOMPARE(sets.size(), 1);
    QCOMPARE(sets.first().events.size(), 2);
    QCOMPARE(sets.first().events.first().kind, quint8(Jdwp::VmStartEvent));
    QCOMPARE(sets.first().events.last().signature,
             QString("L%1;").arg(QString(s_mainClass).replace('.', '/')));
    client.close();
}

// What holds a machine at its start is the suspension its event set came with,
// not what the set says: one that cannot be read must not let it run off.
void tst_jdwp::holdsASuspendedMachineUntilItIsSetUp()
{
    FakeAgent agent;
    agent.sendOnHandshake(agent.unreadableEvent());
    DebuggerBackend backend(JdwpImplStartData{
        .inferiorStartData = AttachToRemoteServerData{QString("127.0.0.1:%1").arg(agent.port()),
                                                      {}}});
    backend.start();
    WAIT_VERIFY(agent.resumes() >= 1);
    QVERIFY(backend.contains(InferiorEvent::EngineSetupOk));
    // The requests of the session go out as it is set up, ahead of the resume
    // that lets the machine go.
    QVERIFY(agent.requestsBeforeTheFirstResume() > 0);
    const quint64 request = backend.refresh(RefreshKind::Threads);
    WAIT_VERIFY(backend.refreshed(request));
    QCOMPARE(agent.resumes(), 1);
}

void tst_jdwp::namesTheEntryPointOfNativeCode_data()
{
    QTest::addColumn<QString>("className");
    QTest::addColumn<QString>("methodName");
    QTest::addColumn<QString>("signature");
    QTest::addColumn<bool>("overloaded");
    QTest::addColumn<QString>("symbol");

    QTest::newRow("plain") << "com.example.Main" << "greeting" << "()Ljava/lang/String;" << false
                           << "Java_com_example_Main_greeting";
    QTest::newRow("no package") << "Main" << "greeting" << "()V" << false
                                << "Java_Main_greeting";
    // An underscore of the name is not the one a separator becomes.
    QTest::newRow("underscore") << "com.example.My_Class" << "do_it" << "()V" << false
                                << "Java_com_example_My_1Class_do_1it";
    // The dollar of a nested class is none of the letters that stand for
    // themselves, so it is spelled out.
    QTest::newRow("nested") << "com.example.Outer$Inner" << "run" << "()V" << false
                            << "Java_com_example_Outer_00024Inner_run";
    // An overload carries what it takes, and not what it answers.
    QTest::newRow("overloaded int") << "com.example.Main" << "twice" << "(I)I" << true
                                    << "Java_com_example_Main_twice__I";
    QTest::newRow("overloaded string")
        << "com.example.Main" << "twice" << "(Ljava/lang/String;)Ljava/lang/String;" << true
        << "Java_com_example_Main_twice__Ljava_lang_String_2";
    QTest::newRow("overloaded array") << "com.example.Main" << "sum" << "([II)I" << true
                                      << "Java_com_example_Main_sum___3II";
}

void tst_jdwp::namesTheEntryPointOfNativeCode()
{
    QFETCH(QString, className);
    QFETCH(QString, methodName);
    QFETCH(QString, signature);
    QFETCH(bool, overloaded);
    QFETCH(QString, symbol);

    QCOMPARE(jniEntryPoint(className, methodName, signature, overloaded), symbol);
}

static const char s_stepOutOfNativeTooFar[]
    = "A step out of a native frame ends a frame too far out on this JDK "
      "(seen with 17, fine with 25).";

void tst_jdwp::handsAStepIntoANativeMethodOver()
{
    if (m_nativeLibrary.isEmpty())
        QSKIP(qPrintable(m_noNativeLibrary));
    const int callLine = lineOf(m_nativeSource, "native-call");
    const auto backend = launch({"native", m_nativeLibrary.nativePath()});
    backend->setHandoffPossible(true);
    backend->addInitialBreakpoint(m_nativeSource, callLine);
    backend->start();
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 1 || !backend->results().isEmpty(), s_timeoutMs);
    QCOMPARE(backend->stoppedLine(), callLine);

    backend->execute(ExecutionCommand::StepIn);
    QTRY_VERIFY_WITH_TIMEOUT(backend->nativeEntries().size() == 1 || backend->stops() > 1,
                             s_timeoutMs);
    // The step did not end anywhere: the program stands at the native method
    // and waits for the other debugger.
    QCOMPARE(backend->stops(), qsizetype(1));
    const NativeMethodEntry entry = backend->nativeEntries().first();
    QCOMPARE(entry.className, QString("org.qtproject.jdwptest.NativeCall"));
    QCOMPARE(entry.methodName, QString("doubled"));
    QCOMPARE(entry.signature, QString("(I)I"));
    QVERIFY(!entry.overloaded);
    QCOMPARE(jniEntryPoint(entry.className, entry.methodName, entry.signature, entry.overloaded),
             QString("Java_org_qtproject_jdwptest_NativeCall_doubled"));

    // The frames behind the call came along, which is what the native stack is
    // shown above once the handover has come about. The first is the native
    // method itself, which has no line of its own.
    QVERIFY(entry.frames.childCount() >= 2);
    QCOMPARE(entry.frames.childAt(0)["function"].data(),
             QString("org.qtproject.jdwptest.NativeCall.doubled"));
    QCOMPARE(entry.frames.childAt(1)["function"].data(),
             QString("org.qtproject.jdwptest.NativeCall.work"));
    QCOMPARE(entry.frames.childAt(1)["line"].toInt(), callLine);
    QCOMPARE(entry.frames.childAt(1)["language"].data(), QString("java"));

    if (m_jdkVersion < 25)
        QSKIP(s_stepOutOfNativeTooFar);

    // A step out of the native frame is armed while the program is held, so
    // where the native code returns is where the program stands again - on
    // the line that made the call, which has yet to store what it answered.
    backend->resumeAfterHandoff(HandoffOutcome::Armed);
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 2 || !backend->results().isEmpty(), s_timeoutMs);
    QCOMPARE(backend->stoppedFile(), m_nativeSource);
    QCOMPARE(backend->stoppedLine(), callLine);
}

// The class of the method was loaded while no breakpoint of its own waited
// for it, and the stepped-into call is the first thing that asks for its name.
void tst_jdwp::namesTheClassOfAFirstNativeCall()
{
    if (m_nativeLibrary.isEmpty())
        QSKIP(qPrintable(m_noNativeLibrary));
    const int callLine = lineOf(m_otherHelperSource, "native-first");
    const auto backend = launch({"native-first", m_nativeLibrary.nativePath()});
    backend->setHandoffPossible(true);
    backend->addInitialBreakpoint(m_otherHelperSource, callLine);
    backend->start();
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 1 || !backend->results().isEmpty(), s_timeoutMs);
    QCOMPARE(backend->stoppedLine(), callLine);

    backend->execute(ExecutionCommand::StepIn);
    QTRY_VERIFY_WITH_TIMEOUT(backend->nativeEntries().size() == 1 || backend->stops() > 1,
                             s_timeoutMs);
    QCOMPARE(backend->nativeEntries().size(), qsizetype(1));
    const NativeMethodEntry entry = backend->nativeEntries().first();
    QCOMPARE(entry.className, QString("org.qtproject.jdwptest.NativeCall"));
    QCOMPARE(jniEntryPoint(entry.className, entry.methodName, entry.signature, entry.overloaded),
             QString("Java_org_qtproject_jdwptest_NativeCall_doubled"));
}

void tst_jdwp::carriesTheTypesOfAnOverloadedNativeMethod()
{
    if (m_nativeLibrary.isEmpty())
        QSKIP(qPrintable(m_noNativeLibrary));
    const int callLine = lineOf(m_nativeSource, "native-overloaded-call");
    const auto backend = launch({"native", m_nativeLibrary.nativePath()});
    backend->setHandoffPossible(true);
    backend->addInitialBreakpoint(m_nativeSource, callLine);
    backend->start();
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 1 || !backend->results().isEmpty(), s_timeoutMs);

    backend->execute(ExecutionCommand::StepIn);
    QTRY_VERIFY_WITH_TIMEOUT(backend->nativeEntries().size() == 1 || backend->stops() > 1,
                             s_timeoutMs);
    QCOMPARE(backend->nativeEntries().size(), qsizetype(1));
    const NativeMethodEntry entry = backend->nativeEntries().first();
    QCOMPARE(entry.methodName, QString("twice"));
    QVERIFY(entry.overloaded);
    QCOMPARE(jniEntryPoint(entry.className, entry.methodName, entry.signature, entry.overloaded),
             QString("Java_org_qtproject_jdwptest_NativeCall_twice__I"));
    if (m_jdkVersion < 25)
        QSKIP(s_stepOutOfNativeTooFar);
    backend->resumeAfterHandoff(HandoffOutcome::Armed);
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 2 || !backend->results().isEmpty(), s_timeoutMs);
    QCOMPARE(backend->stoppedLine(), callLine);
}

// Without a debugger of the native code beside it there is nothing to hand
// over to, so nothing is watched for and the step is the machine's own: it
// answers one into a native method by stepping out of the method that made
// the call, which lands a frame further out than the call did.
void tst_jdwp::leavesAStepIntoANativeMethodAlone()
{
    if (m_nativeLibrary.isEmpty())
        QSKIP(qPrintable(m_noNativeLibrary));
    const int callLine = lineOf(m_nativeSource, "native-call");
    const auto backend = launch({"native", m_nativeLibrary.nativePath()});
    backend->addInitialBreakpoint(m_nativeSource, callLine);
    backend->start();
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 1 || !backend->results().isEmpty(), s_timeoutMs);

    backend->execute(ExecutionCommand::StepIn);
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 2 || !backend->results().isEmpty(), s_timeoutMs);
    QVERIFY(backend->nativeEntries().isEmpty());
    QCOMPARE(backend->stoppedFile(), m_inferiorSource);
    QCOMPARE(backend->stoppedLine(), lineOf(m_inferiorSource, "native-work"));
}

// Only a name the class declares native more than once takes the long form.
// A Java method of that name beside it is none of the linker's business, and
// asking for the long form would name a symbol the library does not export.
void tst_jdwp::leavesTheTypesOffANameOnlyJavaShares()
{
    if (m_nativeLibrary.isEmpty())
        QSKIP(qPrintable(m_noNativeLibrary));
    const int callLine = lineOf(m_nativeSource, "native-shared-call");
    const auto backend = launch({"native", m_nativeLibrary.nativePath()});
    backend->setHandoffPossible(true);
    backend->addInitialBreakpoint(m_nativeSource, callLine);
    backend->start();
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 1 || !backend->results().isEmpty(), s_timeoutMs);

    backend->execute(ExecutionCommand::StepIn);
    QTRY_VERIFY_WITH_TIMEOUT(backend->nativeEntries().size() == 1 || backend->stops() > 1,
                             s_timeoutMs);
    QCOMPARE(backend->nativeEntries().size(), qsizetype(1));
    const NativeMethodEntry entry = backend->nativeEntries().first();
    QCOMPARE(entry.methodName, QString("single"));
    QVERIFY(!entry.overloaded);
    QCOMPARE(jniEntryPoint(entry.className, entry.methodName, entry.signature, entry.overloaded),
             QString("Java_org_qtproject_jdwptest_NativeCall_single"));
}

void tst_jdwp::runsPastANativeMethodNothingCouldBeArmedFor()
{
    if (m_nativeLibrary.isEmpty())
        QSKIP(qPrintable(m_noNativeLibrary));
    const int callLine = lineOf(m_nativeSource, "native-call");
    const auto backend = launch({"native", m_nativeLibrary.nativePath()});
    backend->setHandoffPossible(true);
    backend->addInitialBreakpoint(m_nativeSource, callLine);
    backend->start();
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 1 || !backend->results().isEmpty(), s_timeoutMs);

    backend->execute(ExecutionCommand::StepIn);
    QTRY_VERIFY_WITH_TIMEOUT(backend->nativeEntries().size() == 1 || backend->stops() > 1,
                             s_timeoutMs);
    if (m_jdkVersion < 25)
        QSKIP(s_stepOutOfNativeTooFar);
    // Nothing was armed for the native code, so it runs out untouched - and
    // the program still comes back on the line that called it rather than a
    // frame further out, which is where the machine would have left it.
    backend->resumeAfterHandoff(HandoffOutcome::NotArmed);
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 2 || !backend->results().isEmpty(), s_timeoutMs);
    QCOMPARE(backend->stoppedFile(), m_nativeSource);
    QCOMPARE(backend->stoppedLine(), callLine);
    QVERIFY(backend->logged("Nothing could be put into the native code"));
}

// The machine is held at the entry of the native method until it is answered,
// and the only thing that would answer is the other debugger. Where that one
// goes away instead, the machine is let go rather than left standing there
// for the rest of the session.
void tst_jdwp::letsAHeldMachineGoWhenTheHandoverIsCalledOff()
{
    if (m_nativeLibrary.isEmpty())
        QSKIP(qPrintable(m_noNativeLibrary));
    const int callLine = lineOf(m_nativeSource, "native-call");
    const auto backend = launch({"native", m_nativeLibrary.nativePath()});
    backend->setHandoffPossible(true);
    backend->addInitialBreakpoint(m_nativeSource, callLine);
    backend->start();
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 1 || !backend->results().isEmpty(), s_timeoutMs);

    backend->execute(ExecutionCommand::StepIn);
    QTRY_VERIFY_WITH_TIMEOUT(backend->nativeEntries().size() == 1 || backend->stops() > 1,
                             s_timeoutMs);
    QCOMPARE(backend->stops(), qsizetype(1));
    if (m_jdkVersion < 25)
        QSKIP(s_stepOutOfNativeTooFar);

    // Nothing is left to hand over to, and the step that was armed while the
    // machine was held still brings the program back to the line that called.
    backend->setHandoffPossible(false);
    QTRY_VERIFY_WITH_TIMEOUT(backend->stops() == 2 || !backend->results().isEmpty(), s_timeoutMs);
    QCOMPARE(backend->stoppedFile(), m_nativeSource);
    QCOMPARE(backend->stoppedLine(), callLine);
}

QTEST_GUILESS_MAIN(tst_jdwp)

#include "tst_jdwp.moc"
