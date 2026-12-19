// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "acpclienttest.h"
#include "acpaiprovider.h"

#include "acpchatcontroller.h"
#include "acpchattab.h"
#include "acpchatwidget.h"
#include "acpclientconstants.h"
#include "acpclienttr.h"
#include "acpclientobject.h"
#include "acpfilesystemhandler.h"
#include "acpmessageview.h"
#include "acppermissionhandler.h"
#include "acpserverconsole.h"
#include "acpsettings.h"
#include "acpstdiotransport.h"
#include "acptermswidget.h"
#include "acptransport.h"
#include "agentoverview.h"
#include "agentprojectwizard.h"
#include "chatfontscale.h"
#include "chatinputedit.h"
#include "chatpanel.h"
#include "collapsibleframe.h"
#include "contextitem.h"
#include "configselectpopup.h"
#include "scheduledtasks.h"
#include "sessionpickerwidget.h"
#include "toolcalldetailwidget.h"

#include <acp/acp.h>
#include <acp/acpregistry.h>
#include <acp/acpv2.h>

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/command.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/icontext.h>
#include <coreplugin/icore.h>
#include <coreplugin/idocument.h>
#include <coreplugin/iwizardfactory.h>
#include <coreplugin/rightpane.h>

#include <coreplugin/mcp/mcpmanager.h>

#include <extensionsystem/pluginmanager.h>

#include <mcp/server/toolregistry.h>
#include <extensionsystem/pluginspec.h>

#include <projectexplorer/projectexplorer.h>
#include <projectexplorer/projectexplorerconstants.h>

#include <texteditor/fontsettings.h>
#include <texteditor/textdocument.h>
#include <texteditor/textmark.h>
#include <texteditor/texteditor.h>

#include <utils/algorithm.h>
#include <utils/commandline.h>
#include <utils/elidinglabel.h>
#include <utils/environment.h>
#include <utils/filepath.h>
#include <utils/hostosinfo.h>
#include <utils/markdownbrowser.h>
#include <utils/mimeutils.h>
#include <utils/qtcsettings.h>
#include <utils/temporarydirectory.h>
#include <utils/theme/theme.h>

#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <utils/qtdesignwidgets.h>

#include <QLabel>
#include <QLineEdit>
#include <QLibraryInfo>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QAbstractButton>
#include <QAbstractItemView>
#include <QCheckBox>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <limits>
#include <memory>

using namespace Acp;
using namespace Utils;

namespace AcpClient::Internal {

static Utils::FilePath testServerBinary()
{
    return Utils::FilePath::fromUserInput(QLatin1String(ACP_TESTSERVER_DIR))
        .pathAppended("acptestserver")
        .withExecutableSuffix();
}

// The test server links against the same Qt and Qt Creator libraries as the
// running Qt Creator; make sure it finds both.
static Utils::FilePaths testServerLibrarySearchPaths()
{
    return {Utils::FilePath::fromUserInput(QCoreApplication::applicationDirPath()),
            Utils::FilePath::fromUserInput(QLibraryInfo::path(QLibraryInfo::BinariesPath))};
}

static Utils::Environment testServerEnvironment()
{
    Utils::Environment env = Utils::Environment::systemEnvironment();
    env.prependOrSetLibrarySearchPaths(testServerLibrarySearchPaths());
    return env;
}

static InitializeRequest testInitializeRequest()
{
    InitializeRequest request;
    request.protocolVersion(1);
    request.clientInfo(Implementation().name("AcpClientTest").version("1.0"));
    return request;
}

// In-process loopback transport. start()/stop() only emit the corresponding
// signals; everything written by the client is recorded for inspection.
class TestTransport final : public AcpTransport
{
public:
    void start() override { emit started(); }
    void stop() override { emit finished(); }

    void injectData(const QByteArray &data) { parseData(data); }
    void injectMessage(const QJsonObject &message)
    {
        injectData(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
    }

    QJsonObject lastSentMessage() const
    {
        return sentMessages.isEmpty() ? QJsonObject() : sentMessages.last();
    }

    QList<QJsonObject> sentMessages;
    QByteArray sentRaw;

protected:
    void sendData(const QByteArray &data) override
    {
        sentRaw += data;
        const QList<QByteArray> lines = data.split('\n');
        for (const QByteArray &line : lines) {
            if (!line.trimmed().isEmpty())
                sentMessages.append(QJsonDocument::fromJson(line).object());
        }
    }
};

static QJsonObject makeResponse(const QJsonValue &id, const QJsonObject &result)
{
    QJsonObject message;
    message["jsonrpc"] = "2.0";
    message["id"] = id;
    message["result"] = result;
    return message;
}

static QJsonObject makeErrorResponse(const QJsonValue &id, int code, const QString &errorMessage)
{
    QJsonObject message;
    message["jsonrpc"] = "2.0";
    message["id"] = id;
    message["error"] = toJson(Error().code(code).message(errorMessage));
    return message;
}

static QJsonObject makeRequest(const QJsonValue &id, const QString &method,
                               const QJsonObject &params)
{
    QJsonObject message;
    message["jsonrpc"] = "2.0";
    message["id"] = id;
    message["method"] = method;
    message["params"] = params;
    return message;
}

static QJsonObject makeNotification(const QString &method, const QJsonObject &params)
{
    QJsonObject message;
    message["jsonrpc"] = "2.0";
    message["method"] = method;
    message["params"] = params;
    return message;
}

static QJsonObject permissionRequestParams(const QString &sessionId)
{
    return toJson(RequestPermissionRequest()
                      .sessionId(sessionId)
                      .toolCall(ToolCallUpdate().toolCallId("tool-1").title("Test tool"))
                      .addOption(PermissionOption()
                                     .optionId("allow")
                                     .name("Allow")
                                     .kind(PermissionOptionKind::allow_once))
                      .addOption(PermissionOption()
                                     .optionId("reject")
                                     .name("Reject")
                                     .kind(PermissionOptionKind::reject_once)));
}

// Fixture for tests driving AcpClientObject against a real acptestserver
// process over stdio.
class ServerFixture
{
public:
    ServerFixture()
        : client(&transport)
    {
        QObject::connect(&transport, &AcpTransport::errorOccurred, &client,
                         [this](const QString &error) { transportErrors << error; });
        QObject::connect(&transport, &AcpTransport::finished, &client,
                         [this] { ++finishedCount; });
        QObject::connect(&transport, &AcpTransport::consoleOutput, &client,
                         [this](const QByteArray &data) { consoleOutput.append(data); });
        QObject::connect(&client, &AcpClientObject::sessionUpdate, &client,
                         [this](const QString &sessionId, const SessionUpdate &update) {
                             updates.append({sessionId, update});
                         });
        QObject::connect(&client, &AcpClientObject::initializeResult, &client,
                         [this](const InitializeResponse &response) {
                             initializeResponse = response;
                         });
    }

    ~ServerFixture() { transport.stop(); }

    // Starts the server and runs the initialize handshake. Callers must bail
    // out with QTest::currentTestFailed() afterwards.
    void start(const QStringList &arguments)
    {
        startProcess(arguments);
        if (QTest::currentTestFailed())
            return;
        handshake();
    }

    // The server process alone, before a single protocol message has crossed
    // in either direction.
    void startProcess(const QStringList &arguments)
    {
        const Utils::FilePath binary = testServerBinary();
        QVERIFY2(binary.isExecutableFile(),
                 qPrintable(QString("acptestserver not found: %1").arg(binary.toUserOutput())));

        transport.setCommandLine(Utils::CommandLine(binary, arguments));
        transport.setEnvironment(testServerEnvironment());
        transport.start();
        // Bail out quickly with the actual error text if the server fails to
        // come up, instead of running into the timeout.
        QTRY_VERIFY_WITH_TIMEOUT(client.state() == AcpClientObject::State::Connecting
                                     || !transportErrors.isEmpty(),
                                 15000);
        QVERIFY2(transportErrors.isEmpty(), qPrintable(transportErrors.join("; ")));
    }

    void handshake()
    {
        bool initialized = false;
        std::optional<Error> initializeError;
        client.initialize(testInitializeRequest(),
                          [&](const QJsonObject &, const std::optional<Error> &error) {
                              initialized = true;
                              initializeError = error;
                          });
        QTRY_VERIFY_WITH_TIMEOUT(initialized || !transportErrors.isEmpty(), 15000);
        QVERIFY2(transportErrors.isEmpty(), qPrintable(transportErrors.join("; ")));
        QVERIFY(initialized);
        QVERIFY(!initializeError);
        QCOMPARE(client.state(), AcpClientObject::State::Initialized);
        QVERIFY(initializeResponse);
    }

    QString newSession()
    {
        QString sessionId;
        bool done = false;
        client.newSession(NewSessionRequest().cwd(QDir::currentPath()),
                          [&](const QJsonObject &result, const std::optional<Error> &error) {
                              done = true;
                              if (!error) {
                                  if (const auto response = fromJson<NewSessionResponse>(
                                          QJsonValue(result)))
                                      sessionId = response->sessionId();
                              }
                          });
        [&] { QTRY_VERIFY(done); }();
        return sessionId;
    }

    AcpStdioTransport transport;
    AcpClientObject client;
    QStringList transportErrors;
    QByteArray consoleOutput;
    int finishedCount = 0;
    QList<std::pair<QString, SessionUpdate>> updates;
    std::optional<InitializeResponse> initializeResponse;
};

#define START_SERVER(fixture, ...) \
    do { \
        (fixture).start(QStringList(__VA_ARGS__)); \
        if (QTest::currentTestFailed()) \
            return; \
    } while (false)

// Fixture for tests driving the AcpChatController workflows end-to-end, the
// same way AcpChatTab does.
class ControllerFixture
{
public:
    ControllerFixture()
    {
        QObject::connect(&controller, &AcpChatController::connectionStateChanged, &controller,
                         [this](AcpClientObject::State state) { states.append(state); });
        QObject::connect(&controller, &AcpChatController::agentInfoReceived, &controller,
                         [this](const QString &name, const QString &version, const QString &) {
                             agentName = name;
                             agentVersion = version;
                         });
        QObject::connect(&controller, &AcpChatController::sessionSelectionRequired, &controller,
                         [this] { ++sessionSelectionRequiredCount; });
        QObject::connect(&controller, &AcpChatController::sessionCreated, &controller,
                         [this](const QString &sessionId) { createdSessions.append(sessionId); });
        QObject::connect(&controller, &AcpChatController::sessionLoaded, &controller,
                         [this](const QString &sessionId) { loadedSessions.append(sessionId); });
        QObject::connect(&controller, &AcpChatController::replayFinished, &controller,
                         [this](const QString &sessionId) {
                             replayedSessions.append(sessionId);
                             replayFinishedBeforeLoad = loadedSessions.isEmpty();
                         });
        QObject::connect(&controller, &AcpChatController::sessionsListed, &controller,
                         [this](const QList<V2::SessionInfo> &sessions,
                                const std::optional<QString> &nextCursor) {
                             listedSessions.append(sessions);
                             lastCursor = nextCursor;
                             ++listCount;
                         });
        QObject::connect(&controller, &AcpChatController::sessionDeleted, &controller,
                         [this](const QString &sessionId) { deletedSessions.append(sessionId); });
        QObject::connect(&controller, &AcpChatController::sessionClosed, &controller,
                         [this](const QString &sessionId) { closedSessions.append(sessionId); });
        QObject::connect(&controller, &AcpChatController::configOptionsReceived, &controller,
                         [this](const QList<V2::SessionConfigOption> &options) {
                             configOptions = options;
                         });
        QObject::connect(&controller, &AcpChatController::sessionUpdate, &controller,
                         [this](const QString &sessionId, const V2::SessionUpdate &update) {
                             updates.append(update);
                             updateSessionIds.append(sessionId);
                         });
        QObject::connect(&controller, &AcpChatController::promptFinished, &controller,
                         [this](const std::optional<QString> &stopReason) {
                             ++promptFinishedCount;
                             stopReasons.append(stopReason);
                             updateCountsAtPromptFinished.append(updates.size());
                         });
        QObject::connect(&controller, &AcpChatController::promptFailed, &controller,
                         [this](const QString &error, bool retryable) {
                             promptFailures.append({error, retryable});
                         });
        QObject::connect(&controller, &AcpChatController::availableCommandsReceived,
                         &controller, [this](const QList<V2::AvailableCommand> &commands) {
                             availableCommands = commands;
                         });
        QObject::connect(&controller, &AcpChatController::authenticationRequired, &controller,
                         [this](const QList<V2::AuthMethod> &methods) { authMethods = methods; });
        QObject::connect(&controller, &AcpChatController::authenticationFailed, &controller,
                         [this](const QString &error) { authErrors.append(error); });
        QObject::connect(&controller, &AcpChatController::permissionRequested, &controller,
                         [this](const QJsonValue &id, const V2::RequestPermissionRequest &request) {
                             permissionIds.append(id);
                             permissionRequests.append(request);
                         });
        QObject::connect(&controller, &AcpChatController::permissionCancelledByAgent, &controller,
                         [this](const QJsonValue &id) { cancelledPermissionIds.append(id); });
        QObject::connect(&controller, &AcpChatController::elicitationRequested, &controller,
                         [this](const QJsonValue &id, const ElicitationRequest &request) {
                             elicitationIds.append(id);
                             elicitationRequests.append(request);
                         });
        QObject::connect(&controller, &AcpChatController::elicitationCancelledByAgent,
                         &controller,
                         [this](const QJsonValue &id) { cancelledElicitationIds.append(id); });
        QObject::connect(&controller, &AcpChatController::elicitationCompletedByAgent,
                         &controller,
                         [this](const QJsonValue &id) { completedElicitationIds.append(id); });
        QObject::connect(&controller, &AcpChatController::errorOccurred, &controller,
                         [this](const QString &error) { errors.append(error); });
    }

    ~ControllerFixture()
    {
        // Shut down while the fixture is fully alive and flush the deferred
        // deletion of the controller's helper objects, so that the controller
        // destructor does not hard-delete children that still have pending
        // deleteLater() events.
        controller.disconnectFromServer();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    // Connects to acptestserver and waits until the initialize handshake is
    // done. Callers must bail out with QTest::currentTestFailed() afterwards.
    void connectToServer(const QStringList &arguments)
    {
        AcpSettings::ServerInfo info = serverInfo(arguments);
        if (QTest::currentTestFailed())
            return;
        info.systemPrompt = systemPrompt;
        info.systemPromptOverride = systemPromptOverride;
        controller.connectToServer(info);
        // Bail out quickly with the actual error text if the server fails to
        // come up, instead of running into the timeout.
        QTRY_VERIFY_WITH_TIMEOUT(controller.isInitialized() || !errors.isEmpty(), 15000);
        QVERIFY2(errors.isEmpty(), qPrintable(errors.join("; ")));
        QTRY_VERIFY(sessionSelectionRequiredCount > 0);
    }

    // Connects to acptestserver and waits for the handshake to be rejected.
    void connectExpectingFailure(const QStringList &arguments)
    {
        AcpSettings::ServerInfo info = serverInfo(arguments);
        if (QTest::currentTestFailed())
            return;
        controller.connectToServer(info);
        QTRY_VERIFY_WITH_TIMEOUT(!errors.isEmpty() || controller.isInitialized(), 15000);
    }

    static AcpSettings::ServerInfo serverInfo(const QStringList &arguments)
    {
        AcpSettings::ServerInfo info;
        const Utils::FilePath binary = testServerBinary();
        if (!binary.isExecutableFile()) {
            // QVERIFY2 cannot be used in a function that returns a value.
            QTest::qFail(qPrintable(QString("acptestserver not found: %1")
                                        .arg(binary.toUserOutput())),
                         __FILE__, __LINE__);
            return info;
        }

        info.id = "acptestserver";
        info.name = "AcpTestServer";
        info.launchCommand = Utils::CommandLine(binary, arguments);
        const QString libraryPathVariable = Utils::HostOsInfo::isWindowsHost()
                                                ? QString("PATH")
                                                : Utils::HostOsInfo::isMacHost()
                                                      ? QString("DYLD_LIBRARY_PATH")
                                                      : QString("LD_LIBRARY_PATH");
        Utils::EnvironmentItems items;
        for (const Utils::FilePath &path : testServerLibrarySearchPaths()) {
            items.append(Utils::EnvironmentItem(libraryPathVariable, path.nativePath(),
                                                Utils::EnvironmentItem::Prepend));
        }
        info.envChanges = Utils::EnvironmentChanges(items);
        return info;
    }

    // The synthesized select option the v1 adapter represents session modes with.
    QString currentModeValue() const
    {
        for (const V2::SessionConfigOption &option : configOptions) {
            if (option.configId() == QLatin1String("_v1_session_mode"))
                return option.additionalProperties().value("currentValue").toString();
        }
        return {};
    }

    AcpChatController controller;
    QList<AcpClientObject::State> states;
    QString agentName;
    QString agentVersion;
    int sessionSelectionRequiredCount = 0;
    QStringList createdSessions;
    QStringList loadedSessions;
    QStringList replayedSessions;
    bool replayFinishedBeforeLoad = false;
    QList<V2::SessionInfo> listedSessions;
    std::optional<QString> lastCursor;
    int listCount = 0;
    QStringList deletedSessions;
    QStringList closedSessions;
    QList<V2::SessionConfigOption> configOptions;
    QList<V2::SessionUpdate> updates;
    QStringList updateSessionIds; // Of each of the updates
    int promptFinishedCount = 0;
    QList<int> updateCountsAtPromptFinished;
    QList<std::pair<QString, bool>> promptFailures; // error, retryable
    QList<std::optional<QString>> stopReasons;
    QList<V2::AvailableCommand> availableCommands;
    QString systemPrompt;
    bool systemPromptOverride = false;
    QList<V2::AuthMethod> authMethods;
    QStringList authErrors;
    QList<QJsonValue> permissionIds;
    QList<V2::RequestPermissionRequest> permissionRequests;
    QList<QJsonValue> cancelledPermissionIds;
    QList<QJsonValue> elicitationIds;
    QList<ElicitationRequest> elicitationRequests;
    QList<QJsonValue> cancelledElicitationIds;
    QList<QJsonValue> completedElicitationIds;
    QStringList errors;
};

#define CONNECT_CONTROLLER(fixture, ...) \
    do { \
        (fixture).connectToServer(QStringList(__VA_ARGS__)); \
        if (QTest::currentTestFailed()) \
            return; \
    } while (false)

class AcpClientTest final : public QObject
{
    Q_OBJECT

private slots:
    void cleanupTestCase();

    // Tier 1a: newline-delimited JSON framing (AcpTransport)
    void testFramingSingleMessage();
    void testFramingChunkedData();
    void testFramingMultipleMessages();
    void testFramingCrLfAndEmptyLines();
    void testFramingMalformedJson();
    void testFramingNonObject();
    void testFramingBatchArray();
    void testFramingEmptyBatch();
    void testFramingSendFormat();

    // Tier 1b: JSON-RPC engine (AcpClientObject on a loopback transport)
    void testClientInitialize();
    void testClientStringIdResponse();
    void testClientUnknownIdResponse();
    void testClientErrorResponse();
    void testClientAgentRequestDispatch();
    void testClientWriteTextFileGoesIntoTheOpenDocument();
    void testClientWriteTextFileIntoTheOpenDocumentKeepsTheContent();
    void testClientWriteTextFileKeepsTheMarksOfUnchangedLines();
    void testClientWriteTextFileWithWindowsLineEndingsIntoTheOpenDocument();
    void testClientWriteTextFileReplacingANoBreakSpaceInTheOpenDocument();
    void testClientWriteTextFileLeavesADocumentWithAModelOfItsOwnUnsaved();
    void testClientWriteTextFileLeavesADocumentWhoseModelIsItsTextAsItWas();
    void testClientWriteTextFileWithACharacterTheOpenDocumentsEncodingLacks();
    void testClientWriteTextFileThatCannotBeWrittenLeavesTheOpenDocument();
    void testClientAgentRequestInvalidParams();
    void testClientUnknownAgentRequest();
    void testClientAgentCancelsRequest();
    void testClientSessionUpdateNotification();
    void testClientDisconnectClearsState();
    void testPermissionHandlerOutcomes();
    void testPermissionHandlerAgentCancel();

    // Tier 1c: stdio transport against the real acptestserver
    void testStdioStartStop();
    void testStdioMissingExecutable();
    void testStdioCleanServerExit();
    void testStdioStderrNoise();
    void testStdioConsoleChannel();
    void testStdioConsoleEndOfInput();
    void testStdioConsoleStdoutBanner();
    void testStdioConsoleStdoutPrompt();
    void testStderrTail();
    void testConnectingPageShowsServerConsole();
    void testConnectingPageErrorEndsWithStartup();
    void testServerConsoleMasksInput();
    void testServerConsoleDropsEscapeSequences();
    void testServerConsoleKeepsInputBelowOutput();

    // Tier 2: protocol workflows against acptestserver (AcpClientObject)
    void testE2ePromptStreaming();
    void testE2eAllUpdateKinds();
    void testE2ePermissionGranted();
    void testE2ePermissionDenied();
    void testE2ePermissionCancelledByAgent();
    void testE2eCancelPrompt();
    void testE2eAuthentication();
    void testE2eSessionManagement();
    void testE2eServerCrash();
    void testE2eInvalidResponseLine();

    // Tier 3: chat workflows against acptestserver (AcpChatController)
    void testHybridInitializeParams();
    void testInitializeDowngradeToV1();
    void testInitializeUnsupportedVersion();
    void testLaunchFallback();
    void testLaunchFallbackExhausted();
    void testLaunchFallbackInputClosed();
    void testLaunchFallbackAfterInitializeError();
    void testLaunchFallbackCancelled();
    void testRegistryLaunchCandidates();
    void testRegistryTemplateFallbacks();
    void testInitializeMissingVersion();
    void testInitializeRejectedVersion();
    void testControllerConnectAndSession();
    void testControllerPromptStreaming();
    void testControllerAuthentication();
    void testControllerCapabilityGating();
    void testControllerSessionManagement();
    void testControllerCancelPrompt();
    void testControllerServerCrash();
    void testControllerDisconnect();
    void testControllerElicitation();
    void testControllerElicitationDecline();
    void testControllerElicitationPromptCancel();
    void testControllerElicitationUrl();
    void testControllerElicitationUnknownMode();
    void testControllerElicitationUntypedSchema();
    void testControllerV1PlanAndCommands();

    // Tier 3b: v2 chat workflows against acptestserver --protocol-version 2
    void testV2InitializeNegotiation();
    void testV2PromptLifecycle();
    void testV2PromptCancel();
    void testV2PromptIdleError();
    void testV2PromptIdleUnparseable();
    void testV2PermissionRequest();
    void testV2SessionResume();
    void testV2SessionResumeUnknown();
    void testV2SessionResumeTruncated();
    void testV2UnknownSessionUpdateIgnored();
    void testV2Elicitation();
    void testV2NoticeAndCompaction();
    void testV1Plans();
    void testV1LegacyPlans();
    void testV1PromptErrorNoRetry();
    void testV2PromptRetry();
    void testV2Plans();
    void testV2Subagent();
    void testV1Subagent();
    void testV2SubagentCancel();
    void testV2CancelToolCall();
    void testV2CancelTerminal();
    void testV2BackgroundWork();
    void testV2StopReason();
    void testV2SystemPrompt();
    void testV2AvailableCommandsOnNewSession();

    // Tier 4: chat panel presentation
    void testChatPanelTurnStats();
    void testChatPanelPromptEcho();
    void testChatPanelPromptRetryEcho();
    void testChatPanelFirstTurnStats();
    void testChatPanelUnchangedUsageElapsedOnly();
    void testChatPanelLiveUsageDelta();
    void testChatPanelTokenUsageToggle();
    void testChatPanelElicitationForm();
    void testChatPanelElicitationSingleSelect();
    void testChatPanelElicitationWizard();
    void testChatPanelElicitationCustomAnswerAnswersAlone();
    void testChatPanelElicitationCustomAnswerWithoutMeta();
    void testChatPanelElicitationCustomNameWithoutChoices();
    void testChatPanelElicitationWizardQuestionOrder();
    void testChatPanelElicitationWizardStepLabelScale();
    void testChatPanelElicitationDecline();
    void testChatPanelElicitationUnsupportedRequired();
    void testMessageViewElicitationLongUrl();
    void testChatPanelElicitationNumberPrecision();
    void testChatPanelClearAnswersPendingRequests();
    void testChatPanelActivity();
    void testAgentOverviewEntries();
    void testAgentOverviewServerIcon();
    void testAgentOverviewRunningIcon();
    void testAgentOverviewPath();
    void testAgentOverviewGroups();
    void testAgentOverviewRowWidth();
    void testAgentOverviewSeparator();
    void testAgentOverviewRowFill();
    void testAgentOverviewCloseOnHover();
    void testRunningIndicator();
    void testChatPanelFontScale();
    void testChatPanelStatsScale();
    void testChatPanelSpacingScale();
    void testChatPanelSpacingBaseAfterAttach();
    void testChatPanelSpacingStepsDoNotDrift();
    void testChatPanelOptionHeightScale();
    void testChatPanelCornerRadiusScale();
    void testChatPanelWheelZoom();
    void testChatPanelZoomCommands();
    void testChatPanelModeSelector();
    void testChatPanelModelSelector();
    void testConfigSelectPopupFiltering();
    void testConfigSelectPopupFavorites();
    void testConfigSelectPopupKeepsFilterFocus();
    void testConfigSelectPopupEmptyValue();
    void testConfigSelectPopupOverridesEscapeShortcut();
    void testChatPanelSelectPopupFollowsOptions();
    void testChatPanelSelectButtonElide();
    void testMessageViewRunningToolTitleClamp();
    void testMessageViewTerminalInToolCall();
    void testMessageViewNotice();
    void testMessageViewCompaction();
    void testMessageViewPlans();
    void testMessageViewPromptError();
    void testMessageViewSubagent();
    void testMessageViewSessionMessage();
    void testMessageViewSessionReference();
    void testMessageViewToolCallLocationOpensFileAtLine();
    void testChatWidgetSubagent();
    void testChatWidgetSubagentCancel();
    void testMessageViewBackgroundToolCall();
    void testChatPanelBackgroundWork();
    void testMessageViewCancelButtons();
    void testSplitCodeBlocks_data();
    void testSplitCodeBlocks();
    void testMessageViewCodeBlockSegments();

    // Tier 5: terms and conditions, chat widget
    void testTermsWidget();
    void testChatWidgetTermsGate();
    void testChatWidgetTermsAccepted();
    void testChatWidgetStartChat();
    void testChatWidgetStartChatAfterTerms();
    void testChatWidgetStartChatDeclinedTerms();
    void testChatWidgetStartChatKeepsPrompt();
    void testAgentProjectPrompt();
    void testAgentProjectToOpen();
    void testAgentProjectWizardRegistered();
    void testSessionSwitcherButton();
    void testChatWidgetOverview();
    void testChatWidgetSessionTitle();
    void testChatWidgetServerIconClearedOnDisconnect();
    void testChatTabResponseCommands();
    void testScheduledTaskManager();
    void testScheduledTaskTools();
    void testScheduledTasksButtonDial();
    void testScheduledTasksButtonMenu();
    void testScheduledTaskRunNowOrder();
    void testScheduledTaskHeaderOnlyForBuiltinServer();
    void testChatTabRunsScheduledTask();
    void testChatTabHoldsScheduledTaskAfterFailedPrompt();
    void testChatTabRunsHeldScheduledTaskOnRunNow();
    void testChatTabRunNowGoesFirst();
    void testChatTabNewSessionEndsHold();
    void testChatTabRunNowDuringCancel();
    void testChatTabHoldsScheduledTaskAfterErrorTurn();
    void testChatTabRunsScheduledTaskAfterSurvivedError();
    void testChatWidgetOverviewHeight();
    void testChatEditorRoundTrip();
    void testChatEditorsInOverview();
    void testChatFocusSelectsCurrentChat();

    // AI assistance provider
    void testAiTargetParameters();
    void testAiPromptRequest();
    void testAiHeadlessRequest_data();
    void testAiHeadlessRequest();
    void testAiHeadlessRejectsPermissions();
    void testAiHeadlessIgnoresSubagents_data();
    void testAiHeadlessIgnoresSubagents();
    void testAiHeadlessNeedsAuthentication();
    void testAiHeadlessStopsEarly_data();
    void testAiHeadlessStopsEarly();
    void testAiInteractiveRequest_data();
    void testAiInteractiveRequest();
    void testAiInteractiveRequestInConnectedTab();
    void testUserMessageAttachments();
    void testUserMessageShowsCurrentEditor();

    // Tier 6: agent registry
    void testRegistryRememberedDenial();
    void testRegistryNoAutomaticUpdateUndecided();
    void testChatTabRegistryErrors();
    void testRegistryDialogBlockOnce();
    void testRegistryDialogAlwaysBlock();
    void testRegistryDialogCancel();
    void testRegistryBrowserAfterBlockOnce();
    void testRegistryLaunchEscapedArchive();
    void testRegistryTemplateWithoutLaunch();
};

// --- Tier 1a -----------------------------------------------------------------

// A single complete JSON line results in exactly one decoded message.
void AcpClientTest::testFramingSingleMessage()
{
    TestTransport transport;
    QList<QJsonObject> received;
    connect(&transport, &AcpTransport::messageReceived, this,
            [&](const QJsonObject &message) { received.append(message); });

    transport.injectData("{\"a\":1}\n");
    QCOMPARE(received.size(), 1);
    QCOMPARE(received.first().value("a").toInt(), 1);
}

// A message split across multiple data chunks is only delivered once the
// terminating newline arrives.
void AcpClientTest::testFramingChunkedData()
{
    TestTransport transport;
    QList<QJsonObject> received;
    connect(&transport, &AcpTransport::messageReceived, this,
            [&](const QJsonObject &message) { received.append(message); });

    transport.injectData("{\"a\"");
    QCOMPARE(received.size(), 0);
    transport.injectData(":1}");
    QCOMPARE(received.size(), 0);
    transport.injectData("\n");
    QCOMPARE(received.size(), 1);
    QCOMPARE(received.first().value("a").toInt(), 1);
}

// Multiple messages arriving in one data chunk are delivered separately, in order.
void AcpClientTest::testFramingMultipleMessages()
{
    TestTransport transport;
    QList<QJsonObject> received;
    connect(&transport, &AcpTransport::messageReceived, this,
            [&](const QJsonObject &message) { received.append(message); });

    transport.injectData("{\"a\":1}\n{\"b\":2}\n");
    QCOMPARE(received.size(), 2);
    QCOMPARE(received.at(0).value("a").toInt(), 1);
    QCOMPARE(received.at(1).value("b").toInt(), 2);
}

// CR-LF line endings and blank lines are tolerated without errors.
void AcpClientTest::testFramingCrLfAndEmptyLines()
{
    TestTransport transport;
    QList<QJsonObject> received;
    connect(&transport, &AcpTransport::messageReceived, this,
            [&](const QJsonObject &message) { received.append(message); });

    transport.injectData("{\"a\":1}\r\n\r\n\n");
    QCOMPARE(received.size(), 1);
    QCOMPARE(received.first().value("a").toInt(), 1);
}

// A malformed JSON line is reported as an error and the parser recovers:
// the next valid line is still delivered.
void AcpClientTest::testFramingMalformedJson()
{
    TestTransport transport;
    QList<QJsonObject> received;
    QStringList errors;
    connect(&transport, &AcpTransport::messageReceived, this,
            [&](const QJsonObject &message) { received.append(message); });
    connect(&transport, &AcpTransport::errorOccurred, this,
            [&](const QString &error) { errors.append(error); });

    // A first message makes this the message stream; before it a line that
    // is not JSON is console output (testStdioConsoleStdoutBanner).
    transport.injectData("{\"a\":0}\n{oops\n{\"a\":1}\n");
    QCOMPARE(errors.size(), 1);
    QCOMPARE(received.size(), 2);
    QCOMPARE(received.last().value("a").toInt(), 1);
}

// A valid JSON line that is not an object is reported as an error and dropped.
void AcpClientTest::testFramingNonObject()
{
    TestTransport transport;
    QList<QJsonObject> received;
    QStringList errors;
    connect(&transport, &AcpTransport::messageReceived, this,
            [&](const QJsonObject &message) { received.append(message); });
    connect(&transport, &AcpTransport::errorOccurred, this,
            [&](const QString &error) { errors.append(error); });

    transport.injectData("{\"a\":0}\n");
    QCOMPARE(received.size(), 1);

    transport.injectData("42\n");
    QCOMPARE(errors.size(), 1);
    QCOMPARE(received.size(), 1);

    // Batch arrays are valid, but their entries must be objects.
    transport.injectData("[1,2]\n");
    QCOMPARE(errors.size(), 3);
    QCOMPARE(received.size(), 1);
}

// A JSON-RPC 2.0 batch array on a single line delivers each entry as its own
// message (explicitly allowed on stdio by ACP v2).
void AcpClientTest::testFramingBatchArray()
{
    TestTransport transport;
    QList<QJsonObject> received;
    connect(&transport, &AcpTransport::messageReceived, this,
            [&](const QJsonObject &message) { received.append(message); });

    transport.injectData("[{\"a\":1},{\"b\":2}]\n");
    QCOMPARE(received.size(), 2);
    QCOMPARE(received.at(0).value("a").toInt(), 1);
    QCOMPARE(received.at(1).value("b").toInt(), 2);
}

// An empty batch carries no request at all, which JSON-RPC 2.0 rejects.
void AcpClientTest::testFramingEmptyBatch()
{
    TestTransport transport;
    QList<QJsonObject> received;
    QStringList errors;
    connect(&transport, &AcpTransport::messageReceived, this,
            [&](const QJsonObject &message) { received.append(message); });
    connect(&transport, &AcpTransport::errorOccurred, this,
            [&](const QString &error) { errors.append(error); });

    transport.injectData("[]\n");
    QCOMPARE(received.size(), 0);
    QCOMPARE(errors.size(), 1);
}

// send() produces compact JSON terminated by exactly one newline.
void AcpClientTest::testFramingSendFormat()
{
    TestTransport transport;
    transport.send(QJsonObject{{"jsonrpc", "2.0"}, {"method", "test"}});

    QVERIFY(transport.sentRaw.endsWith('\n'));
    QCOMPARE(transport.sentRaw.count('\n'), 1);
    const QJsonObject decoded = QJsonDocument::fromJson(transport.sentRaw.chopped(1)).object();
    QCOMPARE(decoded.value("method").toString(), "test");
}

// --- Tier 1b -----------------------------------------------------------------

// The initialize handshake walks the state machine Disconnected -> Connecting ->
// InitializeRequested -> Initialized, sends a well-formed request, and delivers
// the parsed response through both the callback and the initializeResult signal.
void AcpClientTest::testClientInitialize()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    QCOMPARE(client.state(), AcpClientObject::State::Disconnected);

    transport.start();
    QCOMPARE(client.state(), AcpClientObject::State::Connecting);

    bool callbackInvoked = false;
    std::optional<Error> callbackError;
    client.initialize(testInitializeRequest(),
                      [&](const QJsonObject &, const std::optional<Error> &error) {
                          callbackInvoked = true;
                          callbackError = error;
                      });
    QCOMPARE(client.state(), AcpClientObject::State::InitializeRequested);
    QCOMPARE(transport.sentMessages.size(), 1);
    const QJsonObject sent = transport.lastSentMessage();
    QCOMPARE(sent.value("method").toString(), "initialize");
    QVERIFY(sent.value("id").isDouble());
    QCOMPARE(sent.value("params").toObject().value("protocolVersion").toInt(), 1);

    std::optional<InitializeResponse> receivedResponse;
    connect(&client, &AcpClientObject::initializeResult, this,
            [&](const InitializeResponse &response) { receivedResponse = response; });

    InitializeResponse response;
    response.protocolVersion(1);
    response.agentInfo(Implementation().name("fake-agent").version("2.0"));
    transport.injectMessage(makeResponse(sent.value("id"), toJson(response)));

    QCOMPARE(client.state(), AcpClientObject::State::Initialized);
    QVERIFY(callbackInvoked);
    QVERIFY(!callbackError);
    QVERIFY(receivedResponse);
    QVERIFY(receivedResponse->agentInfo());
    QCOMPARE(receivedResponse->agentInfo()->name(), "fake-agent");
}

// Responses with a non-integer id are rejected; the correct integer id still
// completes the pending request afterwards.
void AcpClientTest::testClientStringIdResponse()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    transport.start();

    bool callbackInvoked = false;
    client.newSession(NewSessionRequest().cwd("/tmp"),
                      [&](const QJsonObject &, const std::optional<Error> &) {
                          callbackInvoked = true;
                      });
    const QJsonValue id = transport.lastSentMessage().value("id");

    // A response with a string id must be rejected...
    transport.injectMessage(makeResponse(QString::number(id.toDouble()), QJsonObject()));
    QVERIFY(!callbackInvoked);

    // ...while the correct integer id still completes the request.
    transport.injectMessage(makeResponse(id, toJson(NewSessionResponse().sessionId("s"))));
    QVERIFY(callbackInvoked);
}

// A response for an id that was never sent is ignored.
void AcpClientTest::testClientUnknownIdResponse()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    transport.start();

    bool callbackInvoked = false;
    client.newSession(NewSessionRequest().cwd("/tmp"),
                      [&](const QJsonObject &, const std::optional<Error> &) {
                          callbackInvoked = true;
                      });

    transport.injectMessage(makeResponse(999999, QJsonObject()));
    QVERIFY(!callbackInvoked);
}

// An error response delivers the parsed Acp::Error to the callback,
// with an empty result.
void AcpClientTest::testClientErrorResponse()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    transport.start();

    std::optional<Error> callbackError;
    QJsonObject callbackResult{{"marker", true}};
    client.newSession(NewSessionRequest().cwd("/tmp"),
                      [&](const QJsonObject &result, const std::optional<Error> &error) {
                          callbackError = error;
                          callbackResult = result;
                      });
    const QJsonValue id = transport.lastSentMessage().value("id");

    transport.injectMessage(
        makeErrorResponse(id, ErrorCode::Authentication_required, "login first"));
    QVERIFY(callbackError);
    QCOMPARE(callbackError->code(), ErrorCode::Authentication_required);
    QCOMPARE(callbackError->message(), "login first");
    QVERIFY(callbackResult.isEmpty());
}

// An agent request is dispatched as a typed signal carrying the raw id, and
// sendResponse() answers it exactly once - a second response for the same id
// is dropped.
void AcpClientTest::testClientAgentRequestDispatch()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    transport.start();

    QList<QJsonValue> requestIds;
    QList<RequestPermissionRequest> requests;
    connect(&client, &AcpClientObject::requestPermissionRequested, this,
            [&](const QJsonValue &id, const RequestPermissionRequest &request) {
                requestIds.append(id);
                requests.append(request);
            });

    transport.injectMessage(
        makeRequest(7, "session/request_permission", permissionRequestParams("session-1")));
    QCOMPARE(requestIds.size(), 1);
    QCOMPARE(requestIds.first().toInt(), 7);
    QCOMPARE(requests.first().options().size(), 2);
    QCOMPARE(requests.first().options().first().optionId(), "allow");

    // Responding twice must only produce one message on the wire.
    const int sentBefore = transport.sentMessages.size();
    client.sendResponse(requestIds.first(), QJsonObject{{"answer", 42}});
    QCOMPARE(transport.sentMessages.size(), sentBefore + 1);
    const QJsonObject sent = transport.lastSentMessage();
    QCOMPARE(sent.value("id").toInt(), 7);
    QCOMPARE(sent.value("result").toObject().value("answer").toInt(), 42);

    client.sendResponse(requestIds.first(), QJsonObject());
    QCOMPARE(transport.sentMessages.size(), sentBefore + 1);
}

// A file the agent writes that is open in an editor gets the content as one undo step and is
// saved, so the editor does not report that the file changed on disk.
void AcpClientTest::testClientWriteTextFileGoesIntoTheOpenDocument()
{
    QTemporaryDir dir;
    const FilePath file = FilePath::fromUserInput(dir.path()) / "main.cpp";
    QVERIFY(file.writeFileContents("int main() {}\n"));
    Core::IEditor *editor = Core::EditorManager::openEditor(file);
    QVERIFY(editor);
    const auto close = qScopeGuard([editor] { Core::EditorManager::closeEditors({editor}, false); });
    auto document = TextEditor::TextDocument::textDocumentForFilePath(file);
    QVERIFY(document);
    QTextCursor(document->document()).insertText("// unsaved\n");
    TestTransport transport;
    AcpClientObject client(&transport);
    AcpFilesystemHandler filesystem(&client);
    transport.start();

    transport.injectMessage(makeRequest(7, "fs/write_text_file",
                                        QJsonObject{{"sessionId", "session-1"},
                                                    {"path", file.path()},
                                                    {"content", "// unsaved\nint main() {}\n// agent\n"}}));

    QCOMPARE(document->plainText(), QString("// unsaved\nint main() {}\n// agent\n"));
    QVERIFY(!document->isModified());
    QCOMPARE(file.fileContents().value_or(QByteArray()), QByteArray("// unsaved\nint main() {}\n// agent\n"));
    document->document()->undo();
    QCOMPARE(document->plainText(), QString("// unsaved\nint main() {}\n"));
}

// What the agent writes into an open document reaches the disk as it is, without the clean-up
// that saving from the editor does.
void AcpClientTest::testClientWriteTextFileIntoTheOpenDocumentKeepsTheContent()
{
    QTemporaryDir dir;
    const FilePath file = FilePath::fromUserInput(dir.path()) / "main.cpp";
    QVERIFY(file.writeFileContents("int main() {}\n"));
    Core::IEditor *editor = Core::EditorManager::openEditor(file);
    QVERIFY(editor);
    const auto close = qScopeGuard([editor] { Core::EditorManager::closeEditors({editor}, false); });
    TestTransport transport;
    AcpClientObject client(&transport);
    AcpFilesystemHandler filesystem(&client);
    transport.start();

    transport.injectMessage(makeRequest(8, "fs/write_text_file",
                                        QJsonObject{{"sessionId", "session-1"},
                                                    {"path", file.path()},
                                                    {"content", "int main() {}   \nint x;"}}));

    QCOMPARE(file.fileContents().value_or(QByteArray()), QByteArray("int main() {}   \nint x;"));
}

// Only the lines the agent changes are replaced, so a mark such as a breakpoint on another line
// stays where it is.
void AcpClientTest::testClientWriteTextFileKeepsTheMarksOfUnchangedLines()
{
    QTemporaryDir dir;
    const FilePath file = FilePath::fromUserInput(dir.path()) / "main.cpp";
    QVERIFY(file.writeFileContents("int a;\nint b;\n"));
    Core::IEditor *editor = Core::EditorManager::openEditor(file);
    QVERIFY(editor);
    const auto close = qScopeGuard([editor] { Core::EditorManager::closeEditors({editor}, false); });
    auto document = TextEditor::TextDocument::textDocumentForFilePath(file);
    QVERIFY(document);
    TextEditor::TextMark mark(document, 1, {"Test", Utils::Id("Test.Mark")});
    TestTransport transport;
    AcpClientObject client(&transport);
    AcpFilesystemHandler filesystem(&client);
    transport.start();

    transport.injectMessage(makeRequest(10, "fs/write_text_file",
                                        QJsonObject{{"sessionId", "session-1"},
                                                    {"path", file.path()},
                                                    {"content", "int a;\nint c;\n"}}));

    QVERIFY(document->marks().contains(&mark));
    QCOMPARE(mark.lineNumber(), 1);
}

// Content with Windows line endings gives the open document the same lines.
void AcpClientTest::testClientWriteTextFileWithWindowsLineEndingsIntoTheOpenDocument()
{
    QTemporaryDir dir;
    const FilePath file = FilePath::fromUserInput(dir.path()) / "main.cpp";
    QVERIFY(file.writeFileContents("int a;\nint b;\n"));
    Core::IEditor *editor = Core::EditorManager::openEditor(file);
    QVERIFY(editor);
    const auto close = qScopeGuard([editor] { Core::EditorManager::closeEditors({editor}, false); });
    auto document = TextEditor::TextDocument::textDocumentForFilePath(file);
    QVERIFY(document);
    TestTransport transport;
    AcpClientObject client(&transport);
    AcpFilesystemHandler filesystem(&client);
    transport.start();

    transport.injectMessage(makeRequest(11, "fs/write_text_file",
                                        QJsonObject{{"sessionId", "session-1"},
                                                    {"path", file.path()},
                                                    {"content", "int x;\r\nint a;\r\nint c;\r\n"}}));

    QCOMPARE(document->plainText(), QString("int x;\nint a;\nint c;\n"));
}

// A no-break space that the agent replaces with a space is gone from the file, though the
// editor's text does not tell the two apart.
void AcpClientTest::testClientWriteTextFileReplacingANoBreakSpaceInTheOpenDocument()
{
    QTemporaryDir dir;
    const FilePath file = FilePath::fromUserInput(dir.path()) / "main.cpp";
    QVERIFY(file.writeFileContents("int\u00a0x;\n"));
    Core::IEditor *editor = Core::EditorManager::openEditor(file);
    QVERIFY(editor);
    const auto close = qScopeGuard([editor] { Core::EditorManager::closeEditors({editor}, false); });
    TestTransport transport;
    AcpClientObject client(&transport);
    AcpFilesystemHandler filesystem(&client);
    transport.start();

    transport.injectMessage(makeRequest(12, "fs/write_text_file",
                                        QJsonObject{{"sessionId", "session-1"},
                                                    {"path", file.path()},
                                                    {"content", "int x;\n"}}));

    QVERIFY(!transport.lastSentMessage().contains("error"));
    QCOMPARE(file.fileContents().value_or(QByteArray()), QByteArray("int x;\n"));
}

// A document that saves a model of its own instead of its text, as a form in Qt Designer.
class ModelDocument final : public TextEditor::TextDocument
{
public:
    QByteArray contents() const final { return "<model/>\n"; }
    bool isModified() const final { return m_modified; }

private:
    Result<> saveImpl(const FilePath &filePath, SaveOption) final
    {
        m_modified = false;
        const Result<qint64> written = filePath.writeFileContents(contents());
        return written ? ResultOk : ResultError(written.error());
    }

    bool m_modified = true;
};

// A document that saves a model of its own, which is its text when it is opened, as a form in Qt
// Designer without unsaved changes.
class OpenedModelDocument final : public TextEditor::TextDocument
{
public:
    Result<> open(const FilePath &filePath, const FilePath &realFilePath) final
    {
        const Result<> opened = TextDocument::open(filePath, realFilePath);
        m_model = plainText().toUtf8();
        return opened;
    }
    QByteArray contents() const final { return m_model; }

private:
    Result<> saveImpl(const FilePath &filePath, SaveOption) final
    {
        const Result<qint64> written = filePath.writeFileContents(m_model);
        return written ? ResultOk : ResultError(written.error());
    }

    QByteArray m_model;
};

class TestEditorFactory final : public TextEditor::TextEditorFactory
{
public:
    TestEditorFactory(Utils::Id id, const DocumentCreator &creator)
    {
        setId(id);
        setDocumentCreator(creator);
    }
};

// The unsaved changes of an open document that does not save its text are not saved by the
// agent's write, so the user is still asked about them. The agent's content is on disk.
void AcpClientTest::testClientWriteTextFileLeavesADocumentWithAModelOfItsOwnUnsaved()
{
    QTemporaryDir dir;
    const FilePath file = FilePath::fromUserInput(dir.path()) / "form.txt";
    QVERIFY(file.writeFileContents("<old/>\n"));
    TestEditorFactory factory("AcpClient.Test.ModelEditor", [] { return new ModelDocument; });
    Core::IEditor *editor = Core::EditorManager::openEditor(file, factory.id());
    QVERIFY(editor);
    const auto close = qScopeGuard([editor] { Core::EditorManager::closeEditors({editor}, false); });
    auto document = TextEditor::TextDocument::textDocumentForFilePath(file);
    QVERIFY(document);
    TestTransport transport;
    AcpClientObject client(&transport);
    AcpFilesystemHandler filesystem(&client);
    transport.start();

    transport.injectMessage(makeRequest(13, "fs/write_text_file",
                                        QJsonObject{{"sessionId", "session-1"},
                                                    {"path", file.path()},
                                                    {"content", "<agent/>\n"}}));

    QVERIFY(!transport.lastSentMessage().contains("error"));
    QCOMPARE(file.fileContents().value_or(QByteArray()), QByteArray("<agent/>\n"));
    QVERIFY(document->isModified());
    QCOMPARE(document->plainText(), QString("<old/>\n"));
}

// An open document whose model is its text until the agent's update is left as it was, with
// nothing to undo, and the agent's content is on disk.
void AcpClientTest::testClientWriteTextFileLeavesADocumentWhoseModelIsItsTextAsItWas()
{
    QTemporaryDir dir;
    const FilePath file = FilePath::fromUserInput(dir.path()) / "form.txt";
    QVERIFY(file.writeFileContents("<old/>\n"));
    TestEditorFactory factory("AcpClient.Test.OpenedModelEditor",
                              [] { return new OpenedModelDocument; });
    Core::IEditor *editor = Core::EditorManager::openEditor(file, factory.id());
    QVERIFY(editor);
    const auto close = qScopeGuard([editor] { Core::EditorManager::closeEditors({editor}, false); });
    auto document = TextEditor::TextDocument::textDocumentForFilePath(file);
    QVERIFY(document);
    TestTransport transport;
    AcpClientObject client(&transport);
    AcpFilesystemHandler filesystem(&client);
    transport.start();

    transport.injectMessage(makeRequest(15, "fs/write_text_file",
                                        QJsonObject{{"sessionId", "session-1"},
                                                    {"path", file.path()},
                                                    {"content", "<agent/>\n"}}));

    QVERIFY(!transport.lastSentMessage().contains("error"));
    QCOMPARE(file.fileContents().value_or(QByteArray()), QByteArray("<agent/>\n"));
    QCOMPARE(document->plainText(), QString("<old/>\n"));
    QVERIFY(!document->document()->isUndoAvailable());
}

// A character that the open document's encoding lacks reaches the disk as the agent sent it, in
// the locale's encoding.
void AcpClientTest::testClientWriteTextFileWithACharacterTheOpenDocumentsEncodingLacks()
{
    // The disk write uses the locale's encoding for a file without a BOM.
    const QByteArray localeEncoding = TextEncoding::encodingForLocale().name();
    TextEncoding::setEncodingForLocale("UTF-8");
    const auto restoreEncoding = qScopeGuard(
        [localeEncoding] { TextEncoding::setEncodingForLocale(localeEncoding); });
    QTemporaryDir dir;
    const FilePath file = FilePath::fromUserInput(dir.path()) / "main.cpp";
    QVERIFY(file.writeFileContents("int main() {}\n"));
    Core::IEditor *editor = Core::EditorManager::openEditor(file);
    QVERIFY(editor);
    const auto close = qScopeGuard([editor] { Core::EditorManager::closeEditors({editor}, false); });
    auto document = TextEditor::TextDocument::textDocumentForFilePath(file);
    QVERIFY(document);
    document->setEncoding(TextEncoding::Latin1);
    TestTransport transport;
    AcpClientObject client(&transport);
    AcpFilesystemHandler filesystem(&client);
    transport.start();

    transport.injectMessage(makeRequest(14, "fs/write_text_file",
                                        QJsonObject{{"sessionId", "session-1"},
                                                    {"path", file.path()},
                                                    {"content", "// \u2192\n"}}));

    QVERIFY(!transport.lastSentMessage().contains("error"));
    QCOMPARE(file.fileContents().value_or(QByteArray()), QByteArray("// \u2192\n"));
}

// A write to a file that cannot be written is answered with an error and leaves the open document
// as it was, with its marks.
void AcpClientTest::testClientWriteTextFileThatCannotBeWrittenLeavesTheOpenDocument()
{
    QTemporaryDir dir;
    const FilePath file = FilePath::fromUserInput(dir.path()) / "main.cpp";
    QVERIFY(file.writeFileContents("int main() {}\n"));
    Core::IEditor *editor = Core::EditorManager::openEditor(file);
    QVERIFY(editor);
    const auto close = qScopeGuard([editor] { Core::EditorManager::closeEditors({editor}, false); });
    auto document = TextEditor::TextDocument::textDocumentForFilePath(file);
    QVERIFY(document);
    QTextCursor(document->document()).insertText("// unsaved\n");
    TextEditor::TextMark mark(document, 2, {"Test", Utils::Id("Test.Mark")});
    QVERIFY(file.removeFile());
    QVERIFY(file.createDir());
    TestTransport transport;
    AcpClientObject client(&transport);
    AcpFilesystemHandler filesystem(&client);
    transport.start();

    transport.injectMessage(makeRequest(9, "fs/write_text_file",
                                        QJsonObject{{"sessionId", "session-1"},
                                                    {"path", file.path()},
                                                    {"content", "// agent\n"}}));

    QVERIFY(transport.lastSentMessage().contains("error"));
    QCOMPARE(document->plainText(), QString("// unsaved\nint main() {}\n"));
    QVERIFY(document->isModified());
    QVERIFY(document->marks().contains(&mark));
}

// An agent request with invalid parameters emits no signal and is automatically
// answered with an Invalid_params error.
void AcpClientTest::testClientAgentRequestInvalidParams()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    transport.start();

    int requestCount = 0;
    connect(&client, &AcpClientObject::requestPermissionRequested, this,
            [&](const QJsonValue &, const RequestPermissionRequest &) { ++requestCount; });

    transport.injectMessage(
        makeRequest(8, "session/request_permission", QJsonObject{{"bogus", true}}));
    QCOMPARE(requestCount, 0);
    const QJsonObject sent = transport.lastSentMessage();
    QCOMPARE(sent.value("id").toInt(), 8);
    QCOMPARE(sent.value("error").toObject().value("code").toInt(), ErrorCode::Invalid_params);
}

// An unknown agent request method is automatically answered with Method_not_found.
void AcpClientTest::testClientUnknownAgentRequest()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    transport.start();

    transport.injectMessage(makeRequest(9, "bogus/method", QJsonObject()));
    const QJsonObject sent = transport.lastSentMessage();
    QCOMPARE(sent.value("id").toInt(), 9);
    QCOMPARE(sent.value("error").toObject().value("code").toInt(), ErrorCode::Method_not_found);
}

// $/cancel_request for an unknown id does nothing; for a pending id it emits
// requestCancelled, auto-answers with Request_cancelled, and invalidates the id.
void AcpClientTest::testClientAgentCancelsRequest()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    transport.start();

    QList<QJsonValue> cancelledIds;
    connect(&client, &AcpClientObject::requestCancelled, this,
            [&](const QJsonValue &id) { cancelledIds.append(id); });

    transport.injectMessage(
        makeRequest(10, "session/request_permission", permissionRequestParams("session-1")));

    // Cancelling an unknown id does nothing.
    const int sentBefore = transport.sentMessages.size();
    transport.injectMessage(makeNotification(
        "$/cancel_request", toJson(CancelRequestNotification().requestId(RequestId(999)))));
    QVERIFY(cancelledIds.isEmpty());
    QCOMPARE(transport.sentMessages.size(), sentBefore);

    // Cancelling the pending id emits the signal and auto-answers with an error.
    transport.injectMessage(makeNotification(
        "$/cancel_request", toJson(CancelRequestNotification().requestId(RequestId(10)))));
    QCOMPARE(cancelledIds.size(), 1);
    QCOMPARE(cancelledIds.first().toInt(), 10);
    const QJsonObject sent = transport.lastSentMessage();
    QCOMPARE(sent.value("id").toInt(), 10);
    QCOMPARE(sent.value("error").toObject().value("code").toInt(), ErrorCode::Request_cancelled);

    // The request is gone; a later response is not sent anymore.
    client.sendResponse(cancelledIds.first(), QJsonObject());
    QCOMPARE(transport.sentMessages.size(), sentBefore + 1);
}

// A session/update notification is delivered as a sessionUpdate signal with the
// correct variant type; invalid updates emit nothing.
void AcpClientTest::testClientSessionUpdateNotification()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    transport.start();

    QList<std::pair<QString, SessionUpdate>> updates;
    connect(&client, &AcpClientObject::sessionUpdate, this,
            [&](const QString &sessionId, const SessionUpdate &update) {
                updates.append({sessionId, update});
            });

    SessionUpdate update;
    update._value = ContentChunk().content(TextContent().text("hello"));
    update._kind = "agent_message_chunk";
    transport.injectMessage(makeNotification(
        "session/update",
        toJson(SessionNotification().sessionId("session-1").update(update))));

    QCOMPARE(updates.size(), 1);
    QCOMPARE(updates.first().first, "session-1");
    QCOMPARE(updates.first().second.kind(), "agent_message_chunk");
    const auto *chunk = updates.first().second.get<ContentChunk>();
    QVERIFY(chunk);
    const auto *text = std::get_if<TextContent>(&chunk->content());
    QVERIFY(text);
    QCOMPARE(text->text(), "hello");

    // An invalid update must not emit anything.
    transport.injectMessage(makeNotification("session/update", QJsonObject{{"bogus", 1}}));
    QCOMPARE(updates.size(), 1);
}

// Stopping the transport clears all pending request state: late responses and
// late outgoing responses have no effect.
void AcpClientTest::testClientDisconnectClearsState()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    transport.start();

    bool callbackInvoked = false;
    client.newSession(NewSessionRequest().cwd("/tmp"),
                      [&](const QJsonObject &, const std::optional<Error> &) {
                          callbackInvoked = true;
                      });
    const QJsonValue requestId = transport.lastSentMessage().value("id");
    transport.injectMessage(
        makeRequest(11, "session/request_permission", permissionRequestParams("session-1")));

    transport.stop();
    QCOMPARE(client.state(), AcpClientObject::State::Disconnected);

    // Neither late responses nor late outgoing responses have any effect.
    transport.injectMessage(makeResponse(requestId, QJsonObject()));
    QVERIFY(!callbackInvoked);
    const int sentBefore = transport.sentMessages.size();
    client.sendResponse(11, QJsonObject());
    QCOMPARE(transport.sentMessages.size(), sentBefore);
}

// The permission handler encodes the selected and cancelled outcomes correctly
// on the wire.
void AcpClientTest::testPermissionHandlerOutcomes()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    AcpPermissionHandler handler(&client);
    transport.start();

    QList<QJsonValue> permissionIds;
    connect(&handler, &AcpPermissionHandler::permissionRequested, this,
            [&](const QJsonValue &id, const RequestPermissionRequest &) {
                permissionIds.append(id);
            });

    transport.injectMessage(
        makeRequest(20, "session/request_permission", permissionRequestParams("session-1")));
    QCOMPARE(permissionIds.size(), 1);

    handler.sendPermissionResponse(permissionIds.first(), "allow");
    QJsonObject outcome = transport.lastSentMessage()
                              .value("result").toObject()
                              .value("outcome").toObject();
    QCOMPARE(outcome.value("outcome").toString(), "selected");
    QCOMPARE(outcome.value("optionId").toString(), "allow");

    transport.injectMessage(
        makeRequest(21, "session/request_permission", permissionRequestParams("session-1")));
    QCOMPARE(permissionIds.size(), 2);

    handler.sendPermissionCancelled(permissionIds.last());
    outcome = transport.lastSentMessage()
                  .value("result").toObject()
                  .value("outcome").toObject();
    QCOMPARE(outcome.value("outcome").toString(), "cancelled");
}

// When the agent withdraws a pending permission request via $/cancel_request,
// the handler emits permissionCancelledByAgent with the matching id.
void AcpClientTest::testPermissionHandlerAgentCancel()
{
    TestTransport transport;
    AcpClientObject client(&transport);
    AcpPermissionHandler handler(&client);
    transport.start();

    QList<QJsonValue> permissionIds;
    QList<QJsonValue> cancelledIds;
    connect(&handler, &AcpPermissionHandler::permissionRequested, this,
            [&](const QJsonValue &id, const RequestPermissionRequest &) {
                permissionIds.append(id);
            });
    connect(&handler, &AcpPermissionHandler::permissionCancelledByAgent, this,
            [&](const QJsonValue &id) { cancelledIds.append(id); });

    transport.injectMessage(
        makeRequest(22, "session/request_permission", permissionRequestParams("session-1")));
    QCOMPARE(permissionIds.size(), 1);

    transport.injectMessage(makeNotification(
        "$/cancel_request", toJson(CancelRequestNotification().requestId(RequestId(22)))));
    QCOMPARE(cancelledIds.size(), 1);
    QCOMPARE(cancelledIds.first().toInt(), 22);
}

// --- Tier 1c -----------------------------------------------------------------

// The server starts, the initialize handshake completes, and an expected stop
// tears down without reporting errors.
void AcpClientTest::testStdioStartStop()
{
    ServerFixture fixture;
    START_SERVER(fixture);

    fixture.transport.stop();
    QCOMPARE(fixture.client.state(), AcpClientObject::State::Disconnected);
    QVERIFY2(fixture.transportErrors.isEmpty(),
             qPrintable(fixture.transportErrors.join("; ")));
}

// A nonexistent server command reports an error and finished, but never started.
void AcpClientTest::testStdioMissingExecutable()
{
    AcpStdioTransport transport;
    QStringList errors;
    int startedCount = 0;
    int finishedCount = 0;
    connect(&transport, &AcpTransport::errorOccurred, this,
            [&](const QString &error) { errors.append(error); });
    connect(&transport, &AcpTransport::started, this, [&] { ++startedCount; });
    connect(&transport, &AcpTransport::finished, this, [&] { ++finishedCount; });

    transport.setCommandLine(
        Utils::CommandLine(Utils::FilePath::fromUserInput("nonexistent-acp-server-xyz")));
    transport.start();

    QCOMPARE(errors.size(), 1);
    QVERIFY(errors.first().contains("Command not found"));
    QCOMPARE(finishedCount, 1);
    QCOMPARE(startedCount, 0);
}

// A voluntary server exit with code 0 emits finished without any error.
void AcpClientTest::testStdioCleanServerExit()
{
    ServerFixture fixture;
    START_SERVER(fixture);

    // Ask the server to quit cleanly via the test-only request.
    fixture.transport.send(makeRequest(12345, "test/quit", QJsonObject()));

    QTRY_VERIFY(fixture.finishedCount > 0);
    QVERIFY2(fixture.transportErrors.isEmpty(),
             qPrintable(fixture.transportErrors.join("; ")));
    QCOMPARE(fixture.client.state(), AcpClientObject::State::Disconnected);
}

// Server output on stderr never corrupts the protocol stream on stdout.
void AcpClientTest::testStdioStderrNoise()
{
    ServerFixture fixture;
    START_SERVER(fixture, {"--stderr-noise"});

    // The handshake in start() already proves stderr does not corrupt the
    // protocol stream; a session round-trip confirms it once more.
    const QString sessionId = fixture.newSession();
    if (QTest::currentTestFailed())
        return;
    QVERIFY(!sessionId.isEmpty());
    QVERIFY2(fixture.transportErrors.isEmpty(),
             qPrintable(fixture.transportErrors.join("; ")));
}

// The console channel carries the server's stderr out and raw input back to
// its stdin, both bypassing the protocol, and the server's first protocol
// message closes it.
void AcpClientTest::testStdioConsoleChannel()
{
    ServerFixture fixture;
    // Not START_SERVER: the channel only exists before the handshake.
    fixture.startProcess({});
    if (QTest::currentTestFailed())
        return;

    QVERIFY(fixture.transport.acceptsConsoleInput());
    fixture.transport.writeConsoleInput("not a protocol message\n");

    // The server reports a line it cannot parse on stderr, so its arrival
    // proves both directions of the channel.
    QTRY_VERIFY(fixture.consoleOutput.contains("ignoring malformed input line"));

    // The server survived the garbage: the handshake still works.
    fixture.handshake();
    if (QTest::currentTestFailed())
        return;

    // Answering it closed the channel, so the same write reaches nothing. The
    // session round-trip is what gives the server the chance to complain: it
    // is answered after anything the write could have produced.
    QVERIFY(!fixture.transport.acceptsConsoleInput());
    fixture.consoleOutput.clear();
    fixture.transport.writeConsoleInput("not a protocol message\n");
    QVERIFY(!fixture.newSession().isEmpty());
    QVERIFY(!fixture.consoleOutput.contains("ignoring malformed input line"));
    QVERIFY2(fixture.transportErrors.isEmpty(),
             qPrintable(fixture.transportErrors.join("; ")));
}

// Ctrl+D closes the server's stdin, which the protocol needs too, so the
// connection is given up rather than left waiting. A server that then exits
// cleanly, without having answered, is a failure as well.
void AcpClientTest::testStdioConsoleEndOfInput()
{
    ServerFixture fixture;
    fixture.startProcess({});
    if (QTest::currentTestFailed())
        return;

    QVERIFY(fixture.transport.acceptsConsoleInput());
    fixture.transport.closeConsoleInput();
    QVERIFY(!fixture.transport.acceptsConsoleInput());

    // The test server exits with 0 on end of input. That exit is not a second
    // failure: the connection was given up when the input closed.
    QTRY_VERIFY(fixture.finishedCount > 0);
    QVERIFY2(fixture.transportErrors.size() == 1, qPrintable(fixture.transportErrors.join("; ")));
    QVERIFY2(fixture.transportErrors.at(0).contains("input was closed"),
             qPrintable(fixture.transportErrors.at(0)));
    QVERIFY(!fixture.transport.acceptsConsoleInput());
}

// A line on stdout that is not JSON, before the server's first message, is a
// banner or a login URL for the user: it goes to the console, and it neither
// closes the console input nor counts as a malformed message.
void AcpClientTest::testStdioConsoleStdoutBanner()
{
    ServerFixture fixture;
    fixture.startProcess({"--stdout-banner"});
    if (QTest::currentTestFailed())
        return;

    QTRY_VERIFY(fixture.consoleOutput.contains("acptestserver banner"));
    QVERIFY(fixture.transport.acceptsConsoleInput());
    QVERIFY2(fixture.transportErrors.isEmpty(),
             qPrintable(fixture.transportErrors.join("; ")));

    fixture.handshake();
    if (QTest::currentTestFailed())
        return;
    QVERIFY(!fixture.transport.acceptsConsoleInput());
}

// What stderr leaves for an error message is what a terminal would show.
void AcpClientTest::testStdioConsoleStdoutPrompt()
{
    ServerFixture fixture;
    fixture.startProcess({"--prompt-on-initialize"});
    if (QTest::currentTestFailed())
        return;

    bool initialized = false;
    std::optional<Error> initializeError;
    fixture.client.initialize(testInitializeRequest(),
                              [&](const QJsonObject &, const std::optional<Error> &error) {
                                  initialized = true;
                                  initializeError = error;
                              });

    // The prompt has no newline after it, and the user has to see it to
    // answer it.
    QTRY_VERIFY2(fixture.consoleOutput.contains("acptestserver token: "),
                 fixture.consoleOutput.constData());
    QVERIFY(!initialized);

    // The response follows the answer on the prompt's line, and is still
    // taken for the response.
    fixture.transport.writeConsoleInput("hunter2\n");
    QTRY_VERIFY2(initialized, fixture.consoleOutput.constData());
    QVERIFY(!initializeError);
    QVERIFY(fixture.consoleOutput.contains("got token hunter2"));
    QVERIFY2(!fixture.consoleOutput.contains("jsonrpc"), fixture.consoleOutput.constData());
    QVERIFY2(fixture.transportErrors.isEmpty(),
             qPrintable(fixture.transportErrors.join("; ")));
}

void AcpClientTest::testStderrTail()
{
    const auto tail = [](const QStringList &chunks) {
        StderrTail stderrTail;
        for (const QString &chunk : chunks)
            stderrTail.append(chunk);
        return stderrTail.text();
    };

    // A progress line keeps its last state.
    QCOMPARE(tail({"10%\r50%\r100%\n"}), QString("100%\n"));
    // A line ending in CRLF - what a Windows program writes to stderr - is
    // kept, also when the line feed comes in the next read.
    QCOMPARE(tail({"fatal: no login\r\n"}), QString("fatal: no login\n"));
    QCOMPARE(tail({"fatal: no login\r", "\nnext\r\n"}), QString("fatal: no login\nnext\n"));
    // A carriage return at the end of a read still rewrites what follows.
    QCOMPARE(tail({"working\r", "done\n"}), QString("done\n"));
}

// --- Tier 2 ------------------------------------------------------------------

// session/prompt streams all agent_message_chunk updates in order, and all of
// them arrive before the end_turn response completes the request.
void AcpClientTest::testE2ePromptStreaming()
{
    ServerFixture fixture;
    START_SERVER(fixture);

    QVERIFY(fixture.initializeResponse->agentInfo());
    QCOMPARE(fixture.initializeResponse->agentInfo()->name(), "acptestserver");
    QCOMPARE(fixture.initializeResponse->protocolVersion(), 1);

    const QString sessionId = fixture.newSession();
    if (QTest::currentTestFailed())
        return;
    QVERIFY(!sessionId.isEmpty());

    int updatesAtFinish = -1;
    std::optional<StopReason> stopReason;
    fixture.client.prompt(
        PromptRequest().sessionId(sessionId).addPrompt(TextContent().text("hello")),
        [&](const QJsonObject &result, const std::optional<Error> &error) {
            QVERIFY(!error);
            updatesAtFinish = fixture.updates.size();
            if (const auto response = fromJson<PromptResponse>(QJsonValue(result)))
                stopReason = response->stopReason();
        });

    QTRY_VERIFY(stopReason.has_value());
    QCOMPARE(toString(*stopReason), toString(StopReason::end_turn));
    QCOMPARE(fixture.updates.size(), 3);
    QCOMPARE(updatesAtFinish, 3); // all chunks arrived before the response

    for (int i = 0; i < 3; ++i) {
        const auto &[updateSessionId, update] = fixture.updates.at(i);
        QCOMPARE(updateSessionId, sessionId);
        QCOMPARE(update.kind(), "agent_message_chunk");
        const auto *chunk = update.get<ContentChunk>();
        QVERIFY(chunk);
        const auto *text = std::get_if<TextContent>(&chunk->content());
        QVERIFY(text);
        QCOMPARE(text->text(), QString("chunk-%1:hello").arg(i + 1));
    }
}

// A prompt streaming one session/update of every kind delivers them in order,
// each deserialized to the matching variant type.
void AcpClientTest::testE2eAllUpdateKinds()
{
    ServerFixture fixture;
    START_SERVER(fixture, {"--updates-all"});

    const QString sessionId = fixture.newSession();
    if (QTest::currentTestFailed())
        return;

    bool promptDone = false;
    fixture.client.prompt(
        PromptRequest().sessionId(sessionId).addPrompt(TextContent().text("hello")),
        [&](const QJsonObject &, const std::optional<Error> &) { promptDone = true; });
    QTRY_VERIFY(promptDone);

    const QStringList expectedKinds{"plan", "tool_call", "tool_call_update",
                                    "agent_message_chunk", "available_commands_update",
                                    "usage_update"};
    QCOMPARE(fixture.updates.size(), expectedKinds.size());
    for (int i = 0; i < expectedKinds.size(); ++i)
        QCOMPARE(fixture.updates.at(i).second.kind(), expectedKinds.at(i));

    QVERIFY(fixture.updates.at(0).second.get<Plan>());
    QVERIFY(fixture.updates.at(1).second.get<ToolCall>());
    QCOMPARE(fixture.updates.at(1).second.get<ToolCall>()->toolCallId(), "tool-1");
    QVERIFY(fixture.updates.at(2).second.get<ToolCallUpdate>());
    QVERIFY(fixture.updates.at(3).second.get<ContentChunk>());
    QVERIFY(fixture.updates.at(4).second.get<AvailableCommandsUpdate>());
    QVERIFY(fixture.updates.at(5).second.get<UsageUpdate>());
    QCOMPARE(fixture.updates.at(5).second.get<UsageUpdate>()->used(), 100);
}

// A permission request during a prompt blocks the turn; selecting the allow
// option resumes streaming and finishes with end_turn.
void AcpClientTest::testE2ePermissionGranted()
{
    ServerFixture fixture;
    START_SERVER(fixture, {"--permission"});
    AcpPermissionHandler handler(&fixture.client);

    QList<QJsonValue> permissionIds;
    QList<RequestPermissionRequest> permissionRequests;
    connect(&handler, &AcpPermissionHandler::permissionRequested, &handler,
            [&](const QJsonValue &id, const RequestPermissionRequest &request) {
                permissionIds.append(id);
                permissionRequests.append(request);
            });

    const QString sessionId = fixture.newSession();
    if (QTest::currentTestFailed())
        return;

    std::optional<StopReason> stopReason;
    fixture.client.prompt(
        PromptRequest().sessionId(sessionId).addPrompt(TextContent().text("do it")),
        [&](const QJsonObject &result, const std::optional<Error> &error) {
            QVERIFY(!error);
            if (const auto response = fromJson<PromptResponse>(QJsonValue(result)))
                stopReason = response->stopReason();
        });

    QTRY_COMPARE(permissionIds.size(), 1);
    QCOMPARE(permissionRequests.first().options().size(), 2);
    QCOMPARE(permissionRequests.first().options().at(0).optionId(), "allow");
    QCOMPARE(permissionRequests.first().options().at(1).optionId(), "reject");
    QVERIFY(!stopReason); // the prompt is blocked on the permission

    handler.sendPermissionResponse(permissionIds.first(), "allow");
    QTRY_VERIFY(stopReason.has_value());
    QCOMPARE(toString(*stopReason), toString(StopReason::end_turn));
    QCOMPARE(fixture.updates.size(), 2); // chunk before and after the permission
}

// Answering a permission request with the cancelled outcome finishes the prompt
// with stopReason cancelled.
void AcpClientTest::testE2ePermissionDenied()
{
    ServerFixture fixture;
    START_SERVER(fixture, {"--permission"});
    AcpPermissionHandler handler(&fixture.client);

    QList<QJsonValue> permissionIds;
    connect(&handler, &AcpPermissionHandler::permissionRequested, &handler,
            [&](const QJsonValue &id, const RequestPermissionRequest &) {
                permissionIds.append(id);
            });

    const QString sessionId = fixture.newSession();
    if (QTest::currentTestFailed())
        return;

    std::optional<StopReason> stopReason;
    fixture.client.prompt(
        PromptRequest().sessionId(sessionId).addPrompt(TextContent().text("do it")),
        [&](const QJsonObject &result, const std::optional<Error> &error) {
            QVERIFY(!error);
            if (const auto response = fromJson<PromptResponse>(QJsonValue(result)))
                stopReason = response->stopReason();
        });

    QTRY_COMPARE(permissionIds.size(), 1);
    handler.sendPermissionCancelled(permissionIds.first());
    QTRY_VERIFY(stopReason.has_value());
    QCOMPARE(toString(*stopReason), toString(StopReason::cancelled));
}

// Cancelling the whole prompt while a permission request is pending makes the
// agent withdraw it via $/cancel_request; the client reports
// permissionCancelledByAgent and the turn ends cancelled.
void AcpClientTest::testE2ePermissionCancelledByAgent()
{
    ServerFixture fixture;
    START_SERVER(fixture, {"--permission"});
    AcpPermissionHandler handler(&fixture.client);

    QList<QJsonValue> permissionIds;
    QList<QJsonValue> cancelledIds;
    connect(&handler, &AcpPermissionHandler::permissionRequested, &handler,
            [&](const QJsonValue &id, const RequestPermissionRequest &) {
                permissionIds.append(id);
            });
    connect(&handler, &AcpPermissionHandler::permissionCancelledByAgent, &handler,
            [&](const QJsonValue &id) { cancelledIds.append(id); });

    const QString sessionId = fixture.newSession();
    if (QTest::currentTestFailed())
        return;

    std::optional<StopReason> stopReason;
    fixture.client.prompt(
        PromptRequest().sessionId(sessionId).addPrompt(TextContent().text("do it")),
        [&](const QJsonObject &result, const std::optional<Error> &error) {
            QVERIFY(!error);
            if (const auto response = fromJson<PromptResponse>(QJsonValue(result)))
                stopReason = response->stopReason();
        });

    // Cancel the whole prompt while the permission request is pending: the
    // server withdraws its permission request via $/cancel_request.
    QTRY_COMPARE(permissionIds.size(), 1);
    fixture.client.cancelSession(CancelNotification().sessionId(sessionId));

    QTRY_COMPARE(cancelledIds.size(), 1);
    QCOMPARE(cancelledIds.first(), permissionIds.first());
    QTRY_VERIFY(stopReason.has_value());
    QCOMPARE(toString(*stopReason), toString(StopReason::cancelled));
}

// session/cancel during a streaming prompt finishes the turn with
// stopReason cancelled.
void AcpClientTest::testE2eCancelPrompt()
{
    ServerFixture fixture;
    START_SERVER(fixture, {"--cancel"});

    const QString sessionId = fixture.newSession();
    if (QTest::currentTestFailed())
        return;

    std::optional<StopReason> stopReason;
    fixture.client.prompt(
        PromptRequest().sessionId(sessionId).addPrompt(TextContent().text("work")),
        [&](const QJsonObject &result, const std::optional<Error> &error) {
            QVERIFY(!error);
            if (const auto response = fromJson<PromptResponse>(QJsonValue(result)))
                stopReason = response->stopReason();
        });

    // Wait for the first streamed chunk, then cancel.
    QTRY_COMPARE(fixture.updates.size(), 1);
    QVERIFY(!stopReason);
    fixture.client.cancelSession(CancelNotification().sessionId(sessionId));

    QTRY_VERIFY(stopReason.has_value());
    QCOMPARE(toString(*stopReason), toString(StopReason::cancelled));
}

// session/new fails with Authentication_required until authenticate succeeds
// with the advertised method; a wrong method id fails.
void AcpClientTest::testE2eAuthentication()
{
    ServerFixture fixture;
    START_SERVER(fixture, {"--require-auth"});

    QVERIFY(fixture.initializeResponse->authMethods());
    QCOMPARE(fixture.initializeResponse->authMethods()->size(), 1);
    QCOMPARE(name(fixture.initializeResponse->authMethods()->first()), "Test Login");

    // session/new fails until authenticate succeeds.
    std::optional<Error> sessionError;
    bool sessionDone = false;
    fixture.client.newSession(NewSessionRequest().cwd(QDir::currentPath()),
                              [&](const QJsonObject &, const std::optional<Error> &error) {
                                  sessionDone = true;
                                  sessionError = error;
                              });
    QTRY_VERIFY(sessionDone);
    QVERIFY(sessionError);
    QCOMPARE(sessionError->code(), ErrorCode::Authentication_required);

    std::optional<Error> wrongMethodError;
    bool wrongMethodDone = false;
    fixture.client.authenticate(AuthenticateRequest().methodId("bogus"),
                                [&](const QJsonObject &, const std::optional<Error> &error) {
                                    wrongMethodDone = true;
                                    wrongMethodError = error;
                                });
    QTRY_VERIFY(wrongMethodDone);
    QVERIFY(wrongMethodError);

    std::optional<Error> authError;
    bool authDone = false;
    fixture.client.authenticate(AuthenticateRequest().methodId("test-login"),
                                [&](const QJsonObject &, const std::optional<Error> &error) {
                                    authDone = true;
                                    authError = error;
                                });
    QTRY_VERIFY(authDone);
    QVERIFY(!authError);

    const QString sessionId = fixture.newSession();
    if (QTest::currentTestFailed())
        return;
    QVERIFY(!sessionId.isEmpty());
}

// Session lifecycle against the advertised capabilities: paginated session/list,
// session/load with history replay, load failure for unknown ids,
// session/delete, and session/close.
void AcpClientTest::testE2eSessionManagement()
{
    ServerFixture fixture;
    START_SERVER(fixture, {"--sessions", "5"});

    QVERIFY(fixture.initializeResponse->agentCapabilities());
    const auto &sessionCaps = fixture.initializeResponse->agentCapabilities()
                                  ->sessionCapabilities();
    QVERIFY(sessionCaps);
    QVERIFY(sessionCaps->list());
    QVERIFY(sessionCaps->delete_());
    QVERIFY(sessionCaps->close());

    // List all pages (page size 2, 5 seeded sessions).
    QStringList sessionIds;
    std::optional<QString> cursor;
    for (int page = 0; page < 3; ++page) {
        bool listDone = false;
        std::optional<QString> nextCursor;
        fixture.client.listSessions(
            ListSessionsRequest().cursor(cursor),
            [&](const QJsonObject &result, const std::optional<Error> &error) {
                listDone = true;
                QVERIFY(!error);
                const auto response = fromJson<ListSessionsResponse>(QJsonValue(result));
                QVERIFY(response.has_value());
                for (const SessionInfo &session : response->sessions())
                    sessionIds.append(session.sessionId());
                nextCursor = response->nextCursor();
            });
        QTRY_VERIFY(listDone);
        if (QTest::currentTestFailed())
            return;
        cursor = nextCursor;
        if (!cursor)
            break;
    }
    QCOMPARE(sessionIds.size(), 5);
    QCOMPARE(sessionIds.first(), "session-1");
    QCOMPARE(sessionIds.last(), "session-5");
    QVERIFY(!cursor);

    // Loading a known session replays history.
    bool loadDone = false;
    fixture.client.loadSession(
        LoadSessionRequest().sessionId("session-3").cwd(QDir::currentPath()),
        [&](const QJsonObject &, const std::optional<Error> &error) {
            loadDone = true;
            QVERIFY(!error);
        });
    QTRY_VERIFY(loadDone);
    QCOMPARE(fixture.updates.size(), 6);
    QCOMPARE(fixture.updates.first().first, "session-3");
    QCOMPARE(fixture.updates.first().second.kind(), "agent_message_chunk");

    // Loading an unknown session fails.
    std::optional<Error> loadError;
    bool loadUnknownDone = false;
    fixture.client.loadSession(
        LoadSessionRequest().sessionId("session-99").cwd(QDir::currentPath()),
        [&](const QJsonObject &, const std::optional<Error> &error) {
            loadUnknownDone = true;
            loadError = error;
        });
    QTRY_VERIFY(loadUnknownDone);
    QVERIFY(loadError);
    QCOMPARE(loadError->code(), ErrorCode::Resource_not_found);

    // Deleting removes the session from the list.
    bool deleteDone = false;
    fixture.client.deleteSession(DeleteSessionRequest().sessionId("session-2"),
                                 [&](const QJsonObject &, const std::optional<Error> &error) {
                                     deleteDone = true;
                                     QVERIFY(!error);
                                 });
    QTRY_VERIFY(deleteDone);

    QStringList remaining;
    bool relistDone = false;
    fixture.client.listSessions(
        ListSessionsRequest(),
        [&](const QJsonObject &result, const std::optional<Error> &error) {
            relistDone = true;
            QVERIFY(!error);
            if (const auto response = fromJson<ListSessionsResponse>(QJsonValue(result))) {
                for (const SessionInfo &session : response->sessions())
                    remaining.append(session.sessionId());
            }
        });
    QTRY_VERIFY(relistDone);
    QCOMPARE(remaining, QStringList({"session-1", "session-3"})); // first page only
    QVERIFY(!remaining.contains("session-2"));

    // Closing succeeds.
    bool closeDone = false;
    fixture.client.closeSession(CloseSessionRequest().sessionId("session-3"),
                                [&](const QJsonObject &, const std::optional<Error> &error) {
                                    closeDone = true;
                                    QVERIFY(!error);
                                });
    QTRY_VERIFY(closeDone);
}

// A server crash mid-prompt surfaces the stderr text in the transport error,
// disconnects, silently drops the pending request, and later sends fail
// gracefully.
void AcpClientTest::testE2eServerCrash()
{
    ServerFixture fixture;
    START_SERVER(fixture, {"--crash-on-prompt", "--stderr-noise"});

    const QString sessionId = fixture.newSession();
    if (QTest::currentTestFailed())
        return;

    bool callbackInvoked = false;
    fixture.client.prompt(
        PromptRequest().sessionId(sessionId).addPrompt(TextContent().text("boom")),
        [&](const QJsonObject &, const std::optional<Error> &) { callbackInvoked = true; });

    QTRY_VERIFY(fixture.finishedCount > 0);
    QTRY_VERIFY(!fixture.transportErrors.isEmpty());
    QVERIFY2(fixture.transportErrors.first().contains("simulated crash"),
             qPrintable(fixture.transportErrors.join("; ")));
    QCOMPARE(fixture.client.state(), AcpClientObject::State::Disconnected);
    QVERIFY(!callbackInvoked); // pending requests are dropped silently

    // Sending after the server died reports an error instead of crashing.
    const int errorsBefore = fixture.transportErrors.size();
    fixture.client.prompt(PromptRequest().sessionId(sessionId), {});
    QTRY_COMPARE(fixture.transportErrors.size(), errorsBefore + 1);
    QVERIFY(fixture.transportErrors.last().contains("not running"));
}

// A non-JSON line in the middle of the stream is reported once as a parse error;
// the valid response after it still completes the request.
void AcpClientTest::testE2eInvalidResponseLine()
{
    ServerFixture fixture;
    START_SERVER(fixture, {"--invalid-response-on-prompt"});

    const QString sessionId = fixture.newSession();
    if (QTest::currentTestFailed())
        return;

    std::optional<StopReason> stopReason;
    fixture.client.prompt(
        PromptRequest().sessionId(sessionId).addPrompt(TextContent().text("hello")),
        [&](const QJsonObject &result, const std::optional<Error> &error) {
            QVERIFY(!error);
            if (const auto response = fromJson<PromptResponse>(QJsonValue(result)))
                stopReason = response->stopReason();
        });

    // The garbage line is reported as an error, the valid response after it
    // still completes the request.
    QTRY_VERIFY(stopReason.has_value());
    QCOMPARE(toString(*stopReason), toString(StopReason::end_turn));
    QCOMPARE(fixture.transportErrors.size(), 1);
    QVERIFY(fixture.transportErrors.first().contains("JSON parse error"));
}

// --- Tier 3 ------------------------------------------------------------------

// The initialize request negotiates protocol version 2 but stays parseable for
// v1 agents: the v2 fields (info, capabilities) and the v1 fields (clientInfo,
// clientCapabilities) are both present.
void AcpClientTest::testHybridInitializeParams()
{
    const QJsonObject params = AcpChatController::buildInitializeParams();
    QCOMPARE(params.value("protocolVersion").toInt(), 2);

    const QJsonObject info = params.value("info").toObject();
    QCOMPARE(info.value("name").toString(), "QtCreator");
    QVERIFY(!info.value("version").toString().isEmpty());
    QVERIFY(params.contains("capabilities"));

    const QJsonObject clientInfo = params.value("clientInfo").toObject();
    QCOMPARE(clientInfo.value("name").toString(), "QtCreator");
    const QJsonObject clientCaps = params.value("clientCapabilities").toObject();
    QVERIFY(clientCaps.value("terminal").toBool());
    QVERIFY(clientCaps.value("fs").toObject().value("readTextFile").toBool());
    const QJsonObject sessionCaps = clientCaps.value("session").toObject();
    QVERIFY(sessionCaps.value("compaction").isObject());
    QVERIFY(sessionCaps.value("notices").isObject());
}

// A v1-only agent answers the version-2 request with protocolVersion 1; the
// controller continues on the v1 surface.
void AcpClientTest::testInitializeDowngradeToV1()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {});

    QCOMPARE(fixture.agentName, "acptestserver");
    QVERIFY(fixture.controller.isInitialized());

    fixture.controller.createNewSession(Utils::FilePath::fromUserInput(QDir::currentPath()));
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
}

// An agent answering with a version the client does not speak is rejected, and
// the version it reported is part of the message.
void AcpClientTest::testInitializeUnsupportedVersion()
{
    ControllerFixture fixture;
    fixture.connectExpectingFailure({"--protocol-version", "99"});
    if (QTest::currentTestFailed())
        return;

    QVERIFY(!fixture.controller.isInitialized());
    QCOMPARE(fixture.errors.size(), 1);
    QVERIFY2(fixture.errors.first().contains("99"), qPrintable(fixture.errors.first()));
}

// An agent that cannot be started, or that exits before it answers, is started
// the next way the registry offers, and only the console tells about it.
void AcpClientTest::testLaunchFallback()
{
    ControllerFixture fixture;
    AcpSettings::ServerInfo info = ControllerFixture::serverInfo({"--no-such-option"});
    if (QTest::currentTestFailed())
        return;
    const Utils::FilePath binary = info.launchCommand.executable();
    info.fallbackCommands = {Utils::CommandLine(binary.parentDir() / "no-such-acp-agent", {}),
                             Utils::CommandLine(binary, {})};
    QByteArray console;
    QObject::connect(&fixture.controller, &AcpChatController::serverConsoleOutput,
                     &fixture.controller, [&console](const QByteArray &data) { console += data; });

    fixture.controller.connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(fixture.controller.isInitialized() || !fixture.errors.isEmpty(),
                             15000);
    QVERIFY2(fixture.errors.isEmpty(), qPrintable(fixture.errors.join("; ")));
    QVERIFY(fixture.controller.isInitialized());
    QVERIFY(!fixture.states.contains(AcpClientObject::State::Disconnected));
    QCOMPARE(console.count("Trying"), 2);
    QVERIFY2(console.contains("no-such-acp-agent"), console.constData());
}

// When no way to start the agent is left, the last failure is reported.
void AcpClientTest::testLaunchFallbackExhausted()
{
    ControllerFixture fixture;
    AcpSettings::ServerInfo info = ControllerFixture::serverInfo({"--no-such-option"});
    if (QTest::currentTestFailed())
        return;
    const Utils::FilePath binary = info.launchCommand.executable();
    info.fallbackCommands = {Utils::CommandLine(binary.parentDir() / "no-such-acp-agent", {})};

    fixture.controller.connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(!fixture.errors.isEmpty(), 15000);
    QVERIFY(!fixture.controller.isInitialized());
    QCOMPARE(fixture.errors.size(), 1);
    QVERIFY2(fixture.errors.first().contains("no-such-acp-agent"),
             qPrintable(fixture.errors.first()));
    QVERIFY(!fixture.states.isEmpty());
    QCOMPARE(fixture.states.last(), AcpClientObject::State::Disconnected);
}

// Closing the server's input is the user's decision, so it ends the startup
// instead of starting the agent another way.
void AcpClientTest::testLaunchFallbackInputClosed()
{
    ControllerFixture fixture;
    AcpSettings::ServerInfo info = ControllerFixture::serverInfo({});
    if (QTest::currentTestFailed())
        return;
    info.fallbackCommands = {info.launchCommand};
    QByteArray console;
    QObject::connect(&fixture.controller, &AcpChatController::serverConsoleOutput,
                     &fixture.controller, [&console](const QByteArray &data) { console += data; });
    QObject::connect(&fixture.controller, &AcpChatController::serverConsoleInputAcceptedChanged,
                     &fixture.controller, [&fixture](bool accepted) {
                         if (accepted)
                             fixture.controller.closeServerConsoleInput();
                     });

    fixture.controller.connectToServer(info);
    // The server exits on the end of its input, which is where a fallback would start.
    QTRY_VERIFY_WITH_TIMEOUT(fixture.states.contains(AcpClientObject::State::Disconnected),
                             15000);
    QVERIFY(!fixture.controller.isInitialized());
    QCOMPARE(fixture.errors.size(), 1);
    QVERIFY2(fixture.errors.first().contains("input was closed"),
             qPrintable(fixture.errors.first()));
    QVERIFY2(!console.contains("Trying"), console.constData());
}

// The host binary comes first, then npx and uvx. Without a binary for the host
// the packages are all there is.
void AcpClientTest::testRegistryLaunchCandidates()
{
    using namespace Acp::Registry;
    const binaryTarget target = binaryTarget()
                                    .archive("https://example.com/agent.zip")
                                    .cmd("./agent")
                                    .addArg("--acp");
    const binaryDistribution allPlatforms = binaryDistribution()
                                                .darwinminusaarch64(target)
                                                .darwinminusx86_64(target)
                                                .linuxminusaarch64(target)
                                                .linuxminusx86_64(target)
                                                .windowsminusaarch64(target)
                                                .windowsminusx86_64(target);
    const ACPAgent::Distribution packages
        = ACPAgent::Distribution()
              .npx(packageDistribution().package("@acme/agent@1.2.3").addArg("--acp"))
              .uvx(packageDistribution().package("acme-agent==1.2.3"));
    ACPAgent agent = ACPAgent().id("acme").name("Acme").version("1.2.3");

    agent.distribution(ACPAgent::Distribution(packages).binary(allPlatforms));
    const QList<Utils::CommandLine> withBinary = registryLaunchCandidates(agent);
    QCOMPARE(withBinary.size(), 3);
    QCOMPARE(withBinary.at(0).executable().baseName(), QString("dlwrapper"));
    QVERIFY2(withBinary.at(0).arguments().contains("--download https://example.com/agent.zip"),
             qPrintable(withBinary.at(0).arguments()));
    QVERIFY2(withBinary.at(0).arguments().contains("--version 1.2.3"),
             qPrintable(withBinary.at(0).arguments()));
    QVERIFY2(withBinary.at(0).arguments().endsWith("./agent --acp"),
             qPrintable(withBinary.at(0).arguments()));
    QCOMPARE(withBinary.at(1).executable(), Utils::FilePath::fromString("npx"));
    QCOMPARE(withBinary.at(1).arguments(), QString("@acme/agent@1.2.3 --acp"));
    QCOMPARE(withBinary.at(2).executable(), Utils::FilePath::fromString("uvx"));
    QCOMPARE(withBinary.at(2).arguments().trimmed(), QString("acme-agent==1.2.3"));

    agent.distribution(ACPAgent::Distribution(packages).binary(binaryDistribution()));
    const QList<Utils::CommandLine> withoutBinary = registryLaunchCandidates(agent);
    QCOMPARE(withoutBinary.size(), 2);
    QCOMPARE(withoutBinary.at(0).executable(), Utils::FilePath::fromString("npx"));
    QCOMPARE(withoutBinary.at(1).executable(), Utils::FilePath::fromString("uvx"));
}

// An agent that answers initialize has started, so its exit afterwards ends the
// startup instead of starting it another way.
void AcpClientTest::testLaunchFallbackAfterInitializeError()
{
    ControllerFixture fixture;
    AcpSettings::ServerInfo info = ControllerFixture::serverInfo(
        {"--reject-protocol-version", "--quit-after-initialize"});
    if (QTest::currentTestFailed())
        return;
    info.fallbackCommands = {info.launchCommand};
    QByteArray console;
    QObject::connect(&fixture.controller, &AcpChatController::serverConsoleOutput,
                     &fixture.controller, [&console](const QByteArray &data) { console += data; });

    fixture.controller.connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(fixture.states.contains(AcpClientObject::State::Disconnected),
                             15000);
    QVERIFY(!fixture.controller.isInitialized());
    QCOMPARE(fixture.errors.size(), 1);
    QVERIFY2(fixture.errors.first().contains("Supported versions: 1."),
             qPrintable(fixture.errors.first()));
    QVERIFY2(!console.contains("Trying"), console.constData());
}

// Disconnecting while the next way to start the agent is queued ends the startup,
// and the held-back disconnect is reported.
void AcpClientTest::testLaunchFallbackCancelled()
{
    ControllerFixture fixture;
    AcpSettings::ServerInfo info = ControllerFixture::serverInfo({"--no-such-option"});
    if (QTest::currentTestFailed())
        return;
    // The second note comes from a command that cannot be found, so no process
    // is torn down from within its own signal.
    const Utils::FilePath binary = info.launchCommand.executable();
    info.fallbackCommands = {Utils::CommandLine(binary.parentDir() / "no-such-acp-agent", {}),
                             info.launchCommand};
    QByteArray console;
    bool queuedCallsDone = false;
    QObject::connect(&fixture.controller, &AcpChatController::serverConsoleOutput,
                     &fixture.controller, [&](const QByteArray &data) {
                         console += data;
                         if (!data.contains("Trying") || console.count("Trying") < 2)
                             return;
                         fixture.controller.disconnectFromServer();
                         // Queued after the switch to the fallback, so it runs after it.
                         QMetaObject::invokeMethod(
                             &fixture.controller, [&queuedCallsDone] { queuedCallsDone = true; },
                             Qt::QueuedConnection);
                     });

    fixture.controller.connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(queuedCallsDone, 15000);
    QVERIFY(!fixture.controller.isInitialized());
    QVERIFY(fixture.errors.isEmpty());
    QVERIFY(!fixture.states.isEmpty());
    QCOMPARE(fixture.states.last(), AcpClientObject::State::Disconnected);
    QCOMPARE(fixture.states.count(AcpClientObject::State::Disconnected), 1);
    QCOMPARE(console.count("Trying"), 2);
}

// A stored server starts the first way the template offers and keeps the others,
// in order, without the registry. A custom server has none.
void AcpClientTest::testRegistryTemplateFallbacks()
{
    using namespace Acp::Registry;
    const binaryTarget target = binaryTarget()
                                    .archive("https://example.com/agent.zip")
                                    .cmd("./agent")
                                    .addArg("--acp");
    const binaryDistribution allPlatforms = binaryDistribution()
                                                .darwinminusaarch64(target)
                                                .darwinminusx86_64(target)
                                                .linuxminusaarch64(target)
                                                .linuxminusx86_64(target)
                                                .windowsminusaarch64(target)
                                                .windowsminusx86_64(target);
    const ACPAgent agent
        = ACPAgent().id("acme").name("Acme").version("1.2.3").distribution(
            ACPAgent::Distribution()
                .binary(allPlatforms)
                .npx(packageDistribution().package("@acme/agent@1.2.3").addArg("--acp"))
                .uvx(packageDistribution().package("acme-agent==1.2.3").addArg("--stdio")));
    const ACPAgentRegistry registry = ACPAgentRegistry().addAgent(agent);
    const QList<Utils::CommandLine> candidates = registryLaunchCandidates(agent);
    QVERIFY(candidates.size() >= 2);

    const AcpSettings::ServerInfo server = storedServerFromTemplates(registry, {"acme"});
    QCOMPARE(server.launchCommand.executable(), candidates.first().executable());
    QCOMPARE(server.launchCommand.arguments(), candidates.first().arguments());
    QCOMPARE(server.fallbackCommands.size(), candidates.size() - 1);
    for (qsizetype i = 1; i < candidates.size(); ++i) {
        QCOMPARE(server.fallbackCommands.at(i - 1).executable(), candidates.at(i).executable());
        QCOMPARE(server.fallbackCommands.at(i - 1).arguments(), candidates.at(i).arguments());
    }
    QCOMPARE(server.fallbackCommands.last().executable(), Utils::FilePath::fromString("uvx"));
    QCOMPARE(server.fallbackCommands.last().arguments(), QString("acme-agent==1.2.3 --stdio"));

    const AcpSettings::ServerInfo custom = storedServerFromTemplates(registry, {"acme", ""});
    QVERIFY(custom.fallbackCommands.isEmpty());
}

// An agent that reports no version at all gets its own message rather than one
// naming an empty version.
void AcpClientTest::testInitializeMissingVersion()
{
    ControllerFixture fixture;
    fixture.connectExpectingFailure({"--omit-protocol-version"});
    if (QTest::currentTestFailed())
        return;

    QVERIFY(!fixture.controller.isInitialized());
    QCOMPARE(fixture.errors.size(), 1);
    QVERIFY2(!fixture.errors.first().endsWith(": "), qPrintable(fixture.errors.first()));
    QVERIFY2(fixture.errors.first().contains("did not report"),
             qPrintable(fixture.errors.first()));
}

// An agent rejecting the requested version names the ones it supports, and
// the message lists them.
void AcpClientTest::testInitializeRejectedVersion()
{
    ControllerFixture fixture;
    fixture.connectExpectingFailure({"--reject-protocol-version"});
    if (QTest::currentTestFailed())
        return;

    QVERIFY(!fixture.controller.isInitialized());
    QCOMPARE(fixture.errors.size(), 1);
    QVERIFY2(fixture.errors.first().contains("Supported versions: 1."),
             qPrintable(fixture.errors.first()));
}

// Connecting emits agent info and asks for session selection; creating a session
// reports its id, config options, and modes; mode and config changes round-trip
// through the server.
void AcpClientTest::testControllerConnectAndSession()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--config-options", "--modes"});

    QCOMPARE(fixture.agentName, "acptestserver");
    QCOMPARE(fixture.agentVersion, "1.0");
    QCOMPARE(fixture.sessionSelectionRequiredCount, 1);

    fixture.controller.createNewSession(Utils::FilePath::fromUserInput(QDir::currentPath()));
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    QCOMPARE(fixture.controller.sessionId(), fixture.createdSessions.first());

    // The v1 session modes arrive as a synthesized select config option.
    QCOMPARE(fixture.configOptions.size(), 3);
    QCOMPARE(fixture.configOptions.at(0).configId(), "test.autoApprove");
    QCOMPARE(fixture.configOptions.at(1).configId(), "test.model");
    QCOMPARE(fixture.configOptions.at(2).configId(), "_v1_session_mode");
    QVERIFY(fixture.configOptions.at(2).category().has_value());
    QVERIFY(*fixture.configOptions.at(2).category() == V2::SessionConfigOptionCategory::mode);
    QCOMPARE(fixture.currentModeValue(), "ask");

    // Changing the mode round-trips through the server.
    fixture.controller.setConfigOption("_v1_session_mode", "code");
    QTRY_COMPARE(fixture.currentModeValue(), "code");

    // Changing a config option reports the new state.
    fixture.controller.setConfigOption("test.autoApprove", true);
    QTRY_VERIFY(Utils::anyOf(fixture.updates, [](const V2::SessionUpdate &update) {
        return update.kind() == QLatin1String("config_option_update");
    }));
    QVERIFY(fixture.errors.isEmpty());
}

// sendPrompt() delivers the streamed chunks as sessionUpdate signals followed by
// promptFinished - the sequence AcpChatTab renders.
void AcpClientTest::testControllerPromptStreaming()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture);

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);
    QCOMPARE(fixture.updates.size(), 3);
    for (int i = 0; i < 3; ++i) {
        QCOMPARE(fixture.updates.at(i).kind(), "agent_message_chunk");
        const auto *chunk = fixture.updates.at(i).get<V2::ContentChunk>();
        QVERIFY(chunk);
        QVERIFY(!chunk->messageId().isEmpty()); // synthesized by the v1 adapter
        const auto *text = std::get_if<V2::TextContent>(&chunk->content());
        QVERIFY(text);
        QCOMPARE(text->text(), QString("chunk-%1:hello").arg(i + 1));
    }
    QVERIFY(fixture.errors.isEmpty());
}

// Creating a session against an auth-requiring agent emits
// authenticationRequired; a failing authenticate reports authenticationFailed;
// a successful one creates the session.
void AcpClientTest::testControllerAuthentication()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--require-auth"});

    // Creating a session triggers the authentication workflow.
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const FilePath workingDirectory = FilePath::fromUserInput(tempDir.path());
    fixture.controller.createNewSession(workingDirectory);
    QTRY_COMPARE(fixture.authMethods.size(), 1);
    const auto *agentMethod = std::get_if<V2::AuthMethodAgent>(&fixture.authMethods.first());
    QVERIFY(agentMethod);
    QCOMPARE(agentMethod->name(), "Test Login");
    QCOMPARE(agentMethod->methodId(), "test-login");
    QVERIFY(fixture.createdSessions.isEmpty());

    // A failing authentication is reported.
    fixture.controller.authenticate("bogus");
    QTRY_COMPARE(fixture.authErrors.size(), 1);

    // A successful authentication creates the session in the same directory.
    fixture.controller.authenticate("test-login");
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    QCOMPARE(fixture.controller.workingDirectory(), workingDirectory);
}

// supportsSessionList/Delete/Close reflect the capabilities advertised by the
// agent in the initialize response.
void AcpClientTest::testControllerCapabilityGating()
{
    {
        ControllerFixture fixture;
        CONNECT_CONTROLLER(fixture);
        QVERIFY(!fixture.controller.supportsSessionList());
        QVERIFY(!fixture.controller.supportsSessionDelete());
        QVERIFY(!fixture.controller.supportsSessionClose());
    }
    {
        ControllerFixture fixture;
        CONNECT_CONTROLLER(fixture, {"--sessions", "3"});
        QVERIFY(fixture.controller.supportsSessionList());
        QVERIFY(fixture.controller.supportsSessionDelete());
        QVERIFY(fixture.controller.supportsSessionClose());
    }
}

// The session picker workflows: paginated listSessions, loadSession with history
// replay, deleteSession, and closeSession which asks for a new session
// selection.
void AcpClientTest::testControllerSessionManagement()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--sessions", "5"});

    // Paginated listing, the way the session picker drives it.
    fixture.controller.listSessions();
    QTRY_COMPARE(fixture.listCount, 1);
    QCOMPARE(fixture.listedSessions.size(), 2);
    QVERIFY(fixture.lastCursor);

    fixture.controller.listSessions(fixture.lastCursor);
    QTRY_COMPARE(fixture.listCount, 2);
    QCOMPARE(fixture.listedSessions.size(), 4);

    // Loading a session replays its history.
    fixture.controller.loadSession("session-1",
                                   Utils::FilePath::fromUserInput(QDir::currentPath()));
    QTRY_COMPARE(fixture.loadedSessions.size(), 1);
    QCOMPARE(fixture.controller.sessionId(), "session-1");
    QTRY_VERIFY(!fixture.updates.isEmpty());
    QCOMPARE(fixture.updates.first().kind(), "agent_message_chunk");

    // The replayed user messages are told apart although v1 has no ids.
    QStringList userMessageIds;
    for (const V2::SessionUpdate &update : std::as_const(fixture.updates)) {
        if (update.kind() == QLatin1String("user_message_chunk"))
            userMessageIds.append(update.get<V2::ContentChunk>()->messageId());
    }
    QCOMPARE(userMessageIds.size(), 3);
    QCOMPARE(QStringList(userMessageIds).removeDuplicates(), 0);

    // Deleting.
    fixture.controller.deleteSession("session-2");
    QTRY_COMPARE(fixture.deletedSessions, QStringList("session-2"));

    // Closing ends the session and asks for a new selection.
    const int selectionsBefore = fixture.sessionSelectionRequiredCount;
    fixture.controller.closeSession();
    QTRY_COMPARE(fixture.closedSessions, QStringList("session-1"));
    QVERIFY(fixture.controller.sessionId().isEmpty());
    QCOMPARE(fixture.sessionSelectionRequiredCount, selectionsBefore + 1);
    QVERIFY(fixture.errors.isEmpty());
}

// cancelPrompt() during a streaming prompt leads to promptFinished without
// errors.
void AcpClientTest::testControllerCancelPrompt()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--cancel"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("work", {}, false);
    QTRY_COMPARE(fixture.updates.size(), 1);
    QCOMPARE(fixture.promptFinishedCount, 0);

    fixture.controller.cancelPrompt();
    QTRY_COMPARE(fixture.promptFinishedCount, 1);
    QVERIFY(fixture.errors.isEmpty());
}

// A server crash mid-prompt is reported through errorOccurred and results in a
// disconnected state.
void AcpClientTest::testControllerServerCrash()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--crash-on-prompt"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("boom", {}, false);
    QTRY_VERIFY(!fixture.errors.isEmpty());
    QTRY_VERIFY(fixture.states.contains(AcpClientObject::State::Disconnected));
}

// disconnectFromServer() emits the disconnected state and fully resets the
// controller.
void AcpClientTest::testControllerDisconnect()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture);

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.disconnectFromServer();
    QVERIFY(fixture.states.contains(AcpClientObject::State::Disconnected));
    QVERIFY(!fixture.controller.isInitialized());
    QVERIFY(fixture.controller.sessionId().isEmpty());
}

static bool hasChunkText(const ControllerFixture &fixture, const QString &text)
{
    return Utils::anyOf(fixture.updates, [&text](const V2::SessionUpdate &update) {
        if (update.kind() != QLatin1String("agent_message_chunk"))
            return false;
        const auto *chunk = update.get<V2::ContentChunk>();
        if (!chunk)
            return false;
        const auto *content = std::get_if<V2::TextContent>(&chunk->content());
        return content && content->text() == text;
    });
}

// Sends a prompt and waits for the mid-turn elicitation request the
// --elicitation scenario raises for it.
static void promptUntilElicitation(ControllerFixture &fixture)
{
    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.elicitationRequests.size(), 1);
    QCOMPARE(fixture.promptFinishedCount, 0); // the turn is blocked on the elicitation
}

// The elicitation flow is identical for both protocol versions: the turn is
// blocked on the form request, the accepted content reaches the agent, and
// the agent's follow-up chunk echoes it.
static void runElicitationRound(ControllerFixture &fixture)
{
    promptUntilElicitation(fixture);
    if (QTest::currentTestFailed())
        return;

    const ElicitationRequest &request = fixture.elicitationRequests.first();
    QCOMPARE(request.message, "Please enter your name");
    QVERIFY(request.mode == ElicitationRequest::Mode::Form);
    const auto &properties = request.requestedSchema.properties();
    QVERIFY(properties.contains("name"));
    const V2::ElicitationPropertySchema nameProperty = properties.value("name");
    const auto *nameSchema = std::get_if<V2::StringPropertySchema>(&nameProperty);
    QVERIFY(nameSchema);
    QCOMPARE(nameSchema->title().asOptional().value_or(QString()), "Your name");

    fixture.controller.sendElicitationAccepted(fixture.elicitationIds.first(),
                                               QJsonObject{{"name", "Alice"}});
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    QVERIFY(hasChunkText(fixture, "elicited:Alice"));
    QVERIFY(fixture.errors.isEmpty());
}

void AcpClientTest::testControllerElicitation()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--elicitation", "form"});
    runElicitationRound(fixture);
}

// A declined elicitation still finishes the turn; the agent sees the decline
// action.
void AcpClientTest::testControllerElicitationDecline()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--elicitation", "form"});
    promptUntilElicitation(fixture);

    fixture.controller.sendElicitationDeclined(fixture.elicitationIds.first());
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    QVERIFY(hasChunkText(fixture, "elicited:decline"));
    QVERIFY(fixture.errors.isEmpty());
}

// Cancelling the prompt makes the agent withdraw the pending elicitation via
// $/cancel_request, which surfaces as an agent-side cancellation.
void AcpClientTest::testControllerElicitationPromptCancel()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--elicitation", "form"});
    promptUntilElicitation(fixture);

    fixture.controller.cancelPrompt();
    QTRY_COMPARE(fixture.promptFinishedCount, 1);
    QTRY_COMPARE(fixture.cancelledElicitationIds.size(), 1);
    QCOMPARE(fixture.cancelledElicitationIds.first(), fixture.elicitationIds.first());
    QVERIFY(fixture.errors.isEmpty());
}

// A URL elicitation is auto-accepted once the agent reports completion via
// elicitation/complete. The completion arrives right after the request, so
// the turn is not observably blocked in between.
void AcpClientTest::testControllerElicitationUrl()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--elicitation", "url"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.elicitationRequests.size(), 1);

    const ElicitationRequest &request = fixture.elicitationRequests.first();
    QVERIFY(request.mode == ElicitationRequest::Mode::Url);
    QCOMPARE(request.url, "https://example.com/login");
    QCOMPARE(request.elicitationId, "elic-1");

    QTRY_COMPARE(fixture.completedElicitationIds.size(), 1);
    QCOMPARE(fixture.completedElicitationIds.first(), fixture.elicitationIds.first());
    QTRY_COMPARE(fixture.promptFinishedCount, 1);
    QVERIFY(hasChunkText(fixture, "elicited:accepted"));
    QVERIFY(fixture.errors.isEmpty());
}

// An unknown elicitation mode is not rendered but answered with an error, so
// the turn continues.
void AcpClientTest::testControllerElicitationUnknownMode()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--elicitation", "unknown"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    // The turn ended, so a rendered request would already have arrived.
    QVERIFY(fixture.elicitationRequests.isEmpty());
    QVERIFY(hasChunkText(fixture, "elicited:error"));
    QVERIFY(fixture.errors.isEmpty());
}

// v1 lets the requested schema leave out its type, which v2 requires.
void AcpClientTest::testControllerElicitationUntypedSchema()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--elicitation", "form-untyped"});
    runElicitationRound(fixture);
}

// v1 plans, commands and command input carry no type, which their v2
// counterparts dispatch on.
void AcpClientTest::testControllerV1PlanAndCommands()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--updates-all"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    const V2::PlanItems *planItems = nullptr;
    const V2::Command *command = nullptr;
    for (const V2::SessionUpdate &update : std::as_const(fixture.updates)) {
        if (const auto *planUpdate = update.get<V2::PlanUpdate>())
            planItems = std::get_if<V2::PlanItems>(&planUpdate->plan());
        if (const auto *commandsUpdate = update.get<V2::AvailableCommandsUpdate>()) {
            QCOMPARE(commandsUpdate->availableCommands().size(), 1);
            command = std::get_if<V2::Command>(&commandsUpdate->availableCommands().first());
        }
    }
    QVERIFY(planItems);
    QCOMPARE(planItems->entries().size(), 1);
    QCOMPARE(planItems->entries().first().content(), "first step");
    QVERIFY(command);
    QCOMPARE(command->name(), "test_command");
    QVERIFY(command->input().has_value());
    const auto *input = std::get_if<V2::TextCommandInput>(&*command->input());
    QVERIFY(input);
    QCOMPARE(input->hint(), "an argument");
}

// --- Tier 3b -----------------------------------------------------------------

static bool isStateUpdate(const V2::SessionUpdate &update, const QString &state)
{
    if (update.kind() != QLatin1String("state_update"))
        return false;
    const auto *stateUpdate = update.get<V2::StateUpdate>();
    return stateUpdate && V2::dispatchValue(*stateUpdate) == state;
}

static int indexOfStateUpdate(const QList<V2::SessionUpdate> &updates, const QString &state)
{
    for (int i = 0; i < updates.size(); ++i) {
        if (isStateUpdate(updates.at(i), state))
            return i;
    }
    return -1;
}

// Negotiating protocol version 2 yields a working surface: agent info from the
// v2 initialize response, capabilities implied by the session capability
// object, and session creation over session/new.
void AcpClientTest::testV2InitializeNegotiation()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2"});

    QCOMPARE(fixture.agentName, "acptestserver");
    QCOMPARE(fixture.agentVersion, "1.0");
    QVERIFY(fixture.controller.isInitialized());

    // capabilities.session commits the agent to list/close; delete stays an
    // explicit presence marker (absent without seeded sessions).
    QVERIFY(fixture.controller.supportsSessionList());
    QVERIFY(fixture.controller.supportsSessionClose());
    QVERIFY(!fixture.controller.supportsSessionDelete());
    QVERIFY(fixture.controller.supportsImagePrompt());

    fixture.controller.createNewSession(Utils::FilePath::fromUserInput(QDir::currentPath()));
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    QCOMPARE(fixture.controller.sessionId(), fixture.createdSessions.first());
    QVERIFY(fixture.errors.isEmpty());
}

// In v2 the session/prompt response only acknowledges acceptance; the turn is
// driven by state updates: running before the streamed output, promptFinished
// exactly once from the idle state update.
void AcpClientTest::testV2PromptLifecycle()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_VERIFY(indexOfStateUpdate(fixture.updates, "idle") >= 0);
    QCOMPARE(fixture.promptFinishedCount, 1);

    QStringList chunkTexts;
    int firstChunkIndex = -1;
    for (int i = 0; i < fixture.updates.size(); ++i) {
        const V2::SessionUpdate &update = fixture.updates.at(i);
        if (update.kind() != QLatin1String("agent_message_chunk"))
            continue;
        if (firstChunkIndex < 0)
            firstChunkIndex = i;
        const auto *chunk = update.get<V2::ContentChunk>();
        QVERIFY(chunk);
        QVERIFY(!chunk->messageId().isEmpty());
        if (const auto *text = std::get_if<V2::TextContent>(&chunk->content()))
            chunkTexts.append(text->text());
    }
    QCOMPARE(chunkTexts,
             QStringList({"chunk-1:hello", "chunk-2:hello", "chunk-3:hello"}));

    const int runningIndex = indexOfStateUpdate(fixture.updates, "running");
    const int idleIndex = indexOfStateUpdate(fixture.updates, "idle");
    QVERIFY(runningIndex >= 0);
    QVERIFY(runningIndex < firstChunkIndex);
    QVERIFY(firstChunkIndex < idleIndex);

    const auto *idleState = fixture.updates.at(idleIndex).get<V2::StateUpdate>();
    QVERIFY(idleState);
    const auto *idle = std::get_if<V2::IdleStateUpdate>(idleState);
    QVERIFY(idle);
    QVERIFY(idle->stopReason().has_value());
    QVERIFY(*idle->stopReason() == QLatin1String("end_turn"));
    QVERIFY(fixture.errors.isEmpty());
}

// session/cancel during a v2 prompt finishes the turn through an idle state
// update carrying stopReason cancelled.
void AcpClientTest::testV2PromptCancel()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--cancel"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("work", {}, false);
    QTRY_VERIFY(Utils::anyOf(fixture.updates, [](const V2::SessionUpdate &update) {
        return update.kind() == QLatin1String("agent_message_chunk");
    }));
    QCOMPARE(fixture.promptFinishedCount, 0);

    fixture.controller.cancelPrompt();
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    const int idleIndex = indexOfStateUpdate(fixture.updates, "idle");
    QVERIFY(idleIndex >= 0);
    const auto *idleState = fixture.updates.at(idleIndex).get<V2::StateUpdate>();
    QVERIFY(idleState);
    const auto *idle = std::get_if<V2::IdleStateUpdate>(idleState);
    QVERIFY(idle);
    QVERIFY(idle->stopReason().has_value());
    QVERIFY(*idle->stopReason() == QLatin1String("cancelled"));
    QVERIFY(fixture.errors.isEmpty());
}

// An idle state update may carry the stop reason "error" next to an error.
// The turn still ends, and the error reaches the chat.
void AcpClientTest::testV2PromptIdleError()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--idle-error"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);
    QCOMPARE(fixture.errors, QStringList("Authentication required"));

    const int idleIndex = indexOfStateUpdate(fixture.updates, "idle");
    QVERIFY(idleIndex >= 0);
    const auto *idleState = fixture.updates.at(idleIndex).get<V2::StateUpdate>();
    QVERIFY(idleState);
    const auto *idle = std::get_if<V2::IdleStateUpdate>(idleState);
    QVERIFY(idle);
    QCOMPARE(idle->stopReason().asOptional().value_or(QString()), QString("error"));
}

// An idle state update that cannot be read at all still ends the turn and
// reports its error, instead of leaving the turn running.
void AcpClientTest::testV2PromptIdleUnparseable()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--idle-unparseable"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);
    QCOMPARE(fixture.errors, QStringList("Turn failed"));
    QCOMPARE(indexOfStateUpdate(fixture.updates, "idle"), -1);
}


// A v2 permission request carries title, subject, and options; answering with
// the allow option completes the tool call and ends the turn.
void AcpClientTest::testV2PermissionRequest()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--permission"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("do it", {}, false);
    QTRY_COMPARE(fixture.permissionIds.size(), 1);

    const V2::RequestPermissionRequest &request = fixture.permissionRequests.first();
    QVERIFY(!request.title().isEmpty());
    QVERIFY(request.subject().has_value());
    const auto *subject = std::get_if<V2::ToolCallPermissionSubject>(&*request.subject());
    QVERIFY(subject);
    QCOMPARE(subject->toolCall().toolCallId(), "tool-perm");
    QCOMPARE(request.options().size(), 2);
    QCOMPARE(request.options().at(0).optionId(), "allow");
    QCOMPARE(fixture.promptFinishedCount, 0); // the turn is blocked on the permission

    fixture.controller.sendPermissionResponse(fixture.permissionIds.first(), "allow");
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    QVERIFY(Utils::anyOf(fixture.updates, [](const V2::SessionUpdate &update) {
        if (update.kind() != QLatin1String("tool_call_update"))
            return false;
        const auto *toolCall = update.get<V2::ToolCallUpdate>();
        return toolCall && toolCall->toolCallId() == QLatin1String("tool-perm")
               && toolCall->status().has_value()
               && *toolCall->status() == V2::ToolCallStatus::completed;
    }));
    QVERIFY(fixture.errors.isEmpty());
}

// session/resume replaces v1 session/load; with a replayFrom cursor the agent
// replays history as ordinary session updates before the response.
void AcpClientTest::testV2SessionResume()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--sessions", "2"});

    QVERIFY(fixture.controller.supportsSessionDelete()); // seeded sessions advertise delete

    fixture.controller.listSessions();
    QTRY_COMPARE(fixture.listCount, 1);
    QCOMPARE(fixture.listedSessions.size(), 2);

    fixture.controller.loadSession("session-1",
                                   Utils::FilePath::fromUserInput(QDir::currentPath()));
    QTRY_COMPARE(fixture.loadedSessions, QStringList("session-1"));
    QCOMPARE(fixture.controller.sessionId(), "session-1");

    // The replayed history arrived before the resume response.
    QVERIFY(Utils::anyOf(fixture.updates, [](const V2::SessionUpdate &update) {
        return update.kind() == QLatin1String("user_message");
    }));
    QVERIFY(Utils::anyOf(fixture.updates, [](const V2::SessionUpdate &update) {
        return update.kind() == QLatin1String("agent_message_chunk");
    }));
    // The agent marked the end of the replay before the response.
    QCOMPARE(fixture.replayedSessions, QStringList("session-1"));
    QVERIFY(fixture.replayFinishedBeforeLoad);
    QVERIFY(fixture.errors.isEmpty());
}

// A resume that fails after part of the history was replayed, without marking
// the end of the replay, reports the history as incomplete.
void AcpClientTest::testV2SessionResumeTruncated()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--sessions", "1",
                                 "--truncated-replay"});

    fixture.controller.loadSession("session-1",
                                   Utils::FilePath::fromUserInput(QDir::currentPath()));
    QTRY_COMPARE(fixture.errors.size(), 2);
    QVERIFY2(fixture.errors.first().contains("Replay interrupted"),
             qPrintable(fixture.errors.first()));
    QCOMPARE(fixture.errors.last(), Tr::tr("The session history could not be fully restored."));
    QVERIFY(fixture.replayedSessions.isEmpty());
    QVERIFY(fixture.loadedSessions.isEmpty());
}

// Resuming a session the agent does not know names the session from the
// error data.
void AcpClientTest::testV2SessionResumeUnknown()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--sessions", "1"});

    fixture.controller.loadSession("no-such-session",
                                   Utils::FilePath::fromUserInput(QDir::currentPath()));
    QTRY_COMPARE(fixture.errors.size(), 1);
    QVERIFY2(fixture.errors.first().contains(
                 "The session \"no-such-session\" does not exist or is not active."),
             qPrintable(fixture.errors.first()));
    QVERIFY(fixture.loadedSessions.isEmpty());
}

// Unknown session update kinds are tolerated: they parse to the raw fallback,
// the UI ignores them, and the turn still completes without errors.
void AcpClientTest::testV2UnknownSessionUpdateIgnored()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--emit-unknown-update"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);

    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    QVERIFY(Utils::anyOf(fixture.updates, [](const V2::SessionUpdate &update) {
        return update.kind() == QLatin1String("_test_future_kind");
    }));
    QVERIFY(fixture.errors.isEmpty());
}

void AcpClientTest::testV2Elicitation()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--elicitation", "form"});
    runElicitationRound(fixture);
}

// Collects the texts of the stats lines the message view appended for finished
// turns.
static QStringList turnStatsTexts(const ChatPanel &panel)
{
    QStringList result;
    const QList<QLabel *> labels
        = panel.messageView()->findChildren<QLabel *>(QLatin1String("turnStats"));
    for (const QLabel *label : labels)
        result.append(label->text());
    return result;
}

static QStringList userMessageTexts(const ChatPanel &panel)
{
    return Utils::transform(panel.findChildren<QLabel *>("userMessageText"), &QLabel::text);
}

// The agent's copy of a sent prompt is not shown again, and the message shown
// on sending keeps the typed text although the copy holds the context added
// to the prompt. User messages that arrive outside a turn, as in replayed
// history, are messages of their own.
void AcpClientTest::testChatPanelPromptEcho()
{
    ChatPanel panel;

    panel.addUserMessage("hello");
    panel.setPrompting(true);
    panel.appendUserMessageText("user-1", "hello");
    panel.appendUserMessageText("user-1", "The current editor is temporary.");
    QCOMPARE(userMessageTexts(panel), QStringList("hello"));

    panel.setUserMessageText("user-1", std::nullopt);
    panel.setUserMessageText("user-1", "helloThe current editor is temporary.");
    QCOMPARE(userMessageTexts(panel), QStringList("hello"));
    panel.setPrompting(false);

    panel.addUserMessage("unanswered");
    panel.setPrompting(true);
    panel.setPrompting(false);
    panel.setUserMessageText("user-2", "replayed");
    panel.appendUserMessageText("user-2", " again");
    QCOMPARE(userMessageTexts(panel), QStringList({"hello", "unanswered", "replayed again"}));
    panel.setUserMessageText("user-2", "rewritten");
    QCOMPARE(userMessageTexts(panel), QStringList({"hello", "unanswered", "rewritten"}));

    panel.setUserMessageText("user-3", std::nullopt);
    QCOMPARE(userMessageTexts(panel), QStringList({"hello", "unanswered", "rewritten"}));
}

// A retried prompt is the sent prompt again, so the agent's copy of it is not
// shown either.
void AcpClientTest::testChatPanelPromptRetryEcho()
{
    ChatPanel panel;

    panel.addUserMessage("hello");
    panel.setPrompting(true);
    panel.addPromptError("Connection lost", true);
    panel.setPrompting(false);

    const QList<QAbstractButton *> retryButtons
        = Utils::filtered(panel.findChildren<QAbstractButton *>(),
                          [](const QAbstractButton *button) {
                              return button->text() == Tr::tr("Retry");
                          });
    QCOMPARE(retryButtons.size(), 1);
    retryButtons.first()->click();
    panel.setPrompting(true);
    panel.appendUserMessageText("user-1", "hello");
    panel.appendUserMessageText("user-1", "The current editor is temporary.");
    panel.setPrompting(false);
    QCOMPARE(userMessageTexts(panel), QStringList("hello"));
}

// A finished turn is annotated with the context and cost it consumed, which is
// the difference between the usage reported before and after the turn, not the
// cumulative session usage.
void AcpClientTest::testChatPanelTurnStats()
{
    ChatPanel panel;

    panel.setUsage(V2::UsageUpdate().used(100).size(1000).cost(
        V2::Cost().amount(0.5).currency("USD")));
    panel.setPrompting(true);
    QVERIFY(turnStatsTexts(panel).isEmpty());

    panel.setUsage(V2::UsageUpdate().used(350).size(1000).cost(
        V2::Cost().amount(0.75).currency("USD")));
    panel.setPrompting(false);

    const QStringList stats = turnStatsTexts(panel);
    QCOMPARE(stats.size(), 1);
    QVERIFY2(stats.first().startsWith("+250 context"), qPrintable(stats.first()));
    QVERIFY2(stats.first().contains(QLocale::system().toString(0.25, 'f', 4) + " USD"),
             qPrintable(stats.first()));

    // The cumulative figure stays visible next to the input.
    const QList<QLabel *> labels = panel.findChildren<QLabel *>();
    const QString expected =
        QString("%1/%2").arg(formatTokenCount(350), formatTokenCount(1000));
    QVERIFY2(
        Utils::anyOf(labels,
                     [expected](const QLabel *label) { return label->text() == expected; }),
        QString("\"%1\"").arg(Utils::transform(labels, &QLabel::text).join("\",\"")).toUtf8());
}

// The context figure of a turn as it is shown, which carries the locale's own
// sign rather than a literal one.
static QString contextText(int delta)
{
    const QLocale locale = QLocale::system();
    const QString sign = delta < 0 ? locale.negativeSign() : locale.positiveSign();
    return sign + QString::number(qAbs(delta)) + QLatin1String(" context");
}

// While a turn runs, the message view shows what that turn consumed so far
// rather than the cumulative session usage, and nothing before the first
// usage update of the turn or after the turn ended. A turn whose context
// shrank reports what it gave back, both while it runs and once it finished.
void AcpClientTest::testChatPanelLiveUsageDelta()
{
    ChatPanel panel;
    QLabel *liveUsage = panel.messageView()->findChild<QLabel *>("liveUsage");
    QVERIFY(liveUsage);

    panel.setUsage(V2::UsageUpdate().used(100).size(1000));
    panel.setPrompting(true);
    QVERIFY(liveUsage->text().isEmpty());

    // An update that reports the same count is still an update, so the figure
    // appears and stays: it may not blink out whenever the delta is zero.
    panel.setUsage(V2::UsageUpdate().used(100).size(1000));
    QCOMPARE(liveUsage->text(), contextText(0));

    panel.setUsage(V2::UsageUpdate().used(350).size(1000));
    QCOMPARE(liveUsage->text(), contextText(250));

    // A compaction mid-turn gives context back.
    panel.setUsage(V2::UsageUpdate().used(40).size(1000));
    QCOMPARE(liveUsage->text(), contextText(-60));

    panel.setPrompting(false);
    QVERIFY(liveUsage->text().isEmpty());

    // The finished turn states the same figure the live one showed last.
    const QStringList stats = turnStatsTexts(panel);
    QCOMPARE(stats.size(), 1);
    QVERIFY2(stats.first().contains(contextText(-60)), qPrintable(stats.first()));
}

// The chat input's configuration menu toggle hides the usage figures and the
// per-turn stats lines, including the ones of turns that already finished.
void AcpClientTest::testChatPanelTokenUsageToggle()
{
    ChatPanel panel;
    const bool wasVisible = panel.tokenUsageVisible();
    const QScopeGuard restore([&panel, wasVisible] { panel.setTokenUsageVisible(wasVisible); });
    panel.setTokenUsageVisible(false);

    panel.setUsage(V2::UsageUpdate().used(100).size(1000));
    panel.setPrompting(true);
    panel.setUsage(V2::UsageUpdate().used(350).size(1000));
    panel.setPrompting(false);

    const QList<QLabel *> statsLabels
        = panel.messageView()->findChildren<QLabel *>(QLatin1String("turnStats"));
    QCOMPARE(statsLabels.size(), 1);
    QVERIFY(statsLabels.first()->isHidden());

    const QList<QLabel *> labels = panel.findChildren<QLabel *>();
    const bool anyVisibleFigure = Utils::anyOf(labels, [](const QLabel *label) {
        return label->text().contains("1.0k");
    });
    QVERIFY(!anyVisibleFigure);

    panel.setTokenUsageVisible(true);
    QVERIFY(!statsLabels.first()->isHidden());
}

// The first turn has no usage reported before it, so its whole usage is the
// turn's own consumption.
void AcpClientTest::testChatPanelFirstTurnStats()
{
    ChatPanel panel;

    panel.setPrompting(true);
    panel.setUsage(V2::UsageUpdate().used(120).size(1000).cost(
        V2::Cost().amount(0.25).currency("USD")));
    panel.setPrompting(false);

    const QStringList stats = turnStatsTexts(panel);
    QCOMPARE(stats.size(), 1);
    QVERIFY2(stats.first().startsWith("+120 context"), qPrintable(stats.first()));
    QVERIFY2(stats.first().contains(QLocale::system().toString(0.25, 'f', 4) + " USD"),
             qPrintable(stats.first()));
}

// A turn that consumes nothing and reports no cost is still annotated with the
// time it took.
void AcpClientTest::testChatPanelUnchangedUsageElapsedOnly()
{
    ChatPanel panel;

    panel.setUsage(V2::UsageUpdate().used(100).size(1000));
    panel.setPrompting(true);
    panel.setUsage(V2::UsageUpdate().used(100).size(1000));
    panel.setPrompting(false);

    const QStringList stats = turnStatsTexts(panel);
    QCOMPARE(stats.size(), 1);
    QVERIFY2(!stats.first().contains("context"), qPrintable(stats.first()));
    QVERIFY2(!stats.first().contains("USD"), qPrintable(stats.first()));
}

static V2::ElicitationSchema &addQuestion(V2::ElicitationSchema &schema, const QString &id,
                                          const QString &title,
                                          const QList<V2::EnumOption> &options)
{
    schema.addProperty(id, V2::StringPropertySchema().title(title).oneOf(options));
    schema.addProperty(
        id + "_custom",
        V2::StringPropertySchema()
            .title(QStringLiteral("Other"))
            ._meta(QJsonObject{{"_askUserQuestionCustomAnswer",
                                QJsonObject{{"isCustomAnswer", true}, {"questionId", id}}}}));
    return schema;
}

// The question pages of an elicitation, in the order they are asked.
static QList<QWidget *> questionPages(const QWidget *parent)
{
    return parent->findChildren<QWidget *>(QLatin1String("elicitationQuestion"));
}

// The question on screen, which is the only page that is not hidden.
static QWidget *currentQuestionPage(const QWidget *parent)
{
    const QList<QWidget *> pages = questionPages(parent);
    for (QWidget *page : pages) {
        if (!page->isHidden())
            return page;
    }
    return nullptr;
}

// The input of the question titled `title`, which is the last widget of the
// block that title heads, wherever that block sits.
static QWidget *findField(const QWidget *parent, const QString &title)
{
    if (!parent)
        return nullptr;
    const QList<QLabel *> titles
        = parent->findChildren<QLabel *>(QLatin1String("elicitationTitle"));
    for (QLabel *label : titles) {
        if (label->text() != title)
            continue;
        QLayout *block = label->parentWidget()->layout();
        QLayoutItem *input = block ? block->itemAt(block->count() - 1) : nullptr;
        return input ? input->widget() : nullptr;
    }
    return nullptr;
}

// The description shown between a question and its answer.
static QString fieldDescription(const QWidget *parent, const QString &title)
{
    const QList<QLabel *> titles
        = parent->findChildren<QLabel *>(QLatin1String("elicitationTitle"));
    for (QLabel *label : titles) {
        if (label->text() != title)
            continue;
        const auto *description = label->parentWidget()->findChild<QLabel *>(
            QLatin1String("elicitationDescription"));
        return description ? description->text() : QString();
    }
    return {};
}
static Utils::QtcButton *findButton(const QWidget *parent, const QString &text)
{
    const QList<Utils::QtcButton *> buttons = parent->findChildren<Utils::QtcButton *>();
    for (Utils::QtcButton *button : buttons) {
        if (button->text() == text)
            return button;
    }
    return nullptr;
}

// The elicitation form renders the requested schema, refuses to submit while
// a required field is empty, and reports the entered values.
void AcpClientTest::testChatPanelElicitationForm()
{
    ChatPanel panel;

    ElicitationRequest request;
    request.message = "Please enter your name";
    request.mode = ElicitationRequest::Mode::Form;
    request.requestedSchema
        = V2::ElicitationSchema()
              .addProperty("name",
                           V2::StringPropertySchema()
                               .title(QStringLiteral("Your name"))
                               .description(QStringLiteral("The name used in the greeting")))
              .addProperty("verbose", V2::BooleanPropertySchema().default_(true))
              .addProperty("colors",
                           V2::MultiSelectPropertySchema().items(
                               V2::TitledMultiSelectItems().addAnyOf(
                                   V2::EnumOption()
                                       .const_(QStringLiteral("red"))
                                       .title(QStringLiteral("Red"))
                                       .description(QStringLiteral("The warm one")))))
              .required(QJsonArray{"name"});

    QList<QJsonValue> acceptedIds;
    QList<QJsonObject> acceptedContents;
    QObject::connect(&panel, &ChatPanel::elicitationAccepted, &panel,
                     [&](const QJsonValue &id, const QJsonObject &content) {
                         acceptedIds.append(id);
                         acceptedContents.append(content);
                     });

    panel.addElicitationRequest(QJsonValue(7), request);

    auto *edit = panel.messageView()->findChild<QLineEdit *>();
    QVERIFY(edit);

    // The description of a question is read between its title and its answer,
    // and the description of a multi-select item is its tooltip.
    QCOMPARE(fieldDescription(panel.messageView(), "Your name"),
             "The name used in the greeting");
    // Read once, not again inside the input it describes.
    QVERIFY(edit->placeholderText().isEmpty());
    const QList<Utils::QtcCheckBox *> checkBoxes
        = panel.messageView()->findChildren<Utils::QtcCheckBox *>();
    QVERIFY(Utils::anyOf(checkBoxes, [](const Utils::QtcCheckBox *box) {
        return box->text() == QLatin1String("Red")
               && box->toolTip() == QLatin1String("The warm one");
    }));

    Utils::QtcButton *submit = findButton(panel.messageView(), "Submit");
    Utils::QtcButton *next = findButton(panel.messageView(), "Next");
    QVERIFY(submit);
    QVERIFY(next);

    // Three properties are three questions, asked one at a time.
    const QList<QWidget *> pages = questionPages(panel.messageView());
    QCOMPARE(pages.size(), 3);

    // Walk to the question the required field belongs to. Which one that is
    // follows from the order of the properties, which the schema decides.
    for (int step = 0; step < pages.size(); ++step) {
        if (findField(currentQuestionPage(panel.messageView()), "Your name"))
            break;
        next->click();
    }
    QWidget *namePage = currentQuestionPage(panel.messageView());
    QCOMPARE(findField(namePage, "Your name"), edit);

    // Empty and required, so the wizard does not move past it.
    next->click();
    QCOMPARE(currentQuestionPage(panel.messageView()), namePage);
    QVERIFY(acceptedIds.isEmpty());

    edit->setText("Alice");
    for (int step = 0; step < pages.size() && !submit->isEnabled(); ++step)
        next->click();
    QVERIFY(submit->isEnabled());
    submit->click();
    QCOMPARE(acceptedIds.size(), 1);
    QCOMPARE(acceptedIds.first(), QJsonValue(7));
    QCOMPARE(acceptedContents.first().value("name").toString(), "Alice");
    QCOMPARE(acceptedContents.first().value("verbose").toBool(), true);

    // The resolved form no longer accepts input.
    QVERIFY(!submit->isEnabled());
    QVERIFY(!edit->isEnabled());
}

// A single-select enum offers its options as radio buttons: all of them are
// visible, the default one is checked, and picking another one is reported.
void AcpClientTest::testChatPanelElicitationSingleSelect()
{
    // The chat scale multiplies the spacings of the conversation, so the
    // tokens below are only the plain ones at 100 percent.
    const qreal originalScale = ChatFontScale::scale();
    const QScopeGuard restoreScale([originalScale] { ChatFontScale::setScale(originalScale); });
    ChatFontScale::setScale(1.0);

    ChatPanel panel;

    ElicitationRequest request;
    request.mode = ElicitationRequest::Mode::Form;
    const QList<V2::EnumOption> options
        = {V2::EnumOption()
               .const_(QStringLiteral("simple"))
               .title(QStringLiteral("Simple pick"))
               .description(QStringLiteral("One of a few")),
           V2::EnumOption().const_(QStringLiteral("quick")).title(QStringLiteral("Quick pick"))};
    request.requestedSchema = V2::ElicitationSchema().addProperty(
        "mode",
        V2::StringPropertySchema()
            .title(QStringLiteral("Demo type"))
            .description(QStringLiteral("Which demo elicitation to show"))
            .default_(QStringLiteral("quick"))
            .oneOf(options));

    QList<QJsonObject> acceptedContents;
    QObject::connect(&panel, &ChatPanel::elicitationAccepted, &panel,
                     [&](const QJsonValue &, const QJsonObject &content) {
                         acceptedContents.append(content);
                     });

    panel.addElicitationRequest(QJsonValue(9), request);

    // No combo box hides the options.
    QVERIFY(panel.messageView()->findChildren<QComboBox *>().isEmpty());

    // A single question is asked as a plain form, without wizard chrome.
    QVERIFY(questionPages(panel.messageView()).isEmpty());
    QVERIFY(!findButton(panel.messageView(), "Next"));
    QVERIFY(!findButton(panel.messageView(), "Back"));

    // A question reads title, description, answer, in that order, with the
    // title standing out. The three are spaced by a token of their own rather
    // than by whatever the style would hand out.
    using namespace Utils::StyleHelper::SpacingTokens;
    QWidget *field = findField(panel.messageView(), "Demo type");
    QVERIFY(field);
    QLayout *block = field->parentWidget()->layout();
    QCOMPARE(block->spacing(), GapVXxs);
    QCOMPARE(block->count(), 3);
    auto *title = qobject_cast<QLabel *>(block->itemAt(0)->widget());
    auto *description = qobject_cast<QLabel *>(block->itemAt(1)->widget());
    QVERIFY(title);
    QVERIFY(description);
    QCOMPARE(title->text(), "Demo type");
    QVERIFY(title->font().bold());
    QCOMPARE(description->text(), "Which demo elicitation to show");
    QVERIFY(!description->font().bold());
    QCOMPARE(block->itemAt(2)->widget(), field);

    const QList<Utils::QtcRadioButton *> radios
        = panel.messageView()->findChildren<Utils::QtcRadioButton *>();
    QCOMPARE(radios.size(), 2);
    QCOMPARE(radios.at(0)->text(), "Simple pick");
    QCOMPARE(radios.at(0)->toolTip(), "One of a few");
    QCOMPARE(radios.at(1)->text(), "Quick pick");

    // An option is as tall as its text, not as tall as the padding the design
    // widget would add to it, so the options keep the rhythm of the card.
    for (Utils::QtcRadioButton *radio : radios) {
        QVERIFY(radio->maximumHeight() < radio->sizeHint().height());
        QVERIFY(radio->maximumHeight() >= radio->minimumSizeHint().height());
    }

    // The default of the schema decides which one starts out checked.
    QVERIFY(!radios.at(0)->isChecked());
    QVERIFY(radios.at(1)->isChecked());

    radios.at(0)->click();
    QVERIFY(!radios.at(1)->isChecked());

    Utils::QtcButton *submit = nullptr;
    const QList<Utils::QtcButton *> buttons
        = panel.messageView()->findChildren<Utils::QtcButton *>();
    for (Utils::QtcButton *button : buttons) {
        if (button->text() == QLatin1String("Submit"))
            submit = button;
    }
    QVERIFY(submit);

    // The buttons are set off from the form above them.
    QLayout *buttonLayout = nullptr;
    const QList<QHBoxLayout *> rows = panel.messageView()->findChildren<QHBoxLayout *>();
    for (QHBoxLayout *row : rows) {
        if (row->indexOf(submit) >= 0)
            buttonLayout = row;
    }
    QVERIFY(buttonLayout);
    QCOMPARE(buttonLayout->contentsMargins().top(), GapVM);

    submit->click();

    QCOMPARE(acceptedContents.size(), 1);
}


// Several questions are asked one at a time: Back and Next walk them, the last
// one carries the submit, and a custom answer is asked next to the question it
// belongs to rather than on a page of its own.
void AcpClientTest::testChatPanelElicitationWizard()
{
    ChatPanel panel;

    ElicitationRequest request;
    request.mode = ElicitationRequest::Mode::Form;
    V2::ElicitationSchema schema;
    addQuestion(schema, "question_0", "Demo type",
                {V2::EnumOption().const_("Single choice").title("Single choice"),
                 V2::EnumOption().const_("Multi-select").title("Multi-select")});
    // One option more than the first question, so the two pages differ in
    // height.
    addQuestion(schema, "question_1", "Intensity",
                {V2::EnumOption().const_("full").title("full"),
                 V2::EnumOption().const_("lite").title("lite"),
                 V2::EnumOption().const_("ultra").title("ultra")});
    request.requestedSchema = schema;

    QList<QJsonObject> acceptedContents;
    QObject::connect(&panel, &ChatPanel::elicitationAccepted, &panel,
                     [&](const QJsonValue &, const QJsonObject &content) {
                         acceptedContents.append(content);
                     });

    panel.addElicitationRequest(QJsonValue(11), request);

    const QList<QWidget *> pages = questionPages(panel.messageView());
    QCOMPARE(pages.size(), 2);

    Utils::QtcButton *back = findButton(panel.messageView(), "Back");
    Utils::QtcButton *next = findButton(panel.messageView(), "Next");
    Utils::QtcButton *submit = findButton(panel.messageView(), "Submit");
    QVERIFY(back);
    QVERIFY(next);
    QVERIFY(submit);

    // The first question has nothing before it and something after it, and
    // cannot be submitted past. Only that question is on screen.
    QCOMPARE(currentQuestionPage(panel.messageView()), pages.at(0));
    QVERIFY(pages.at(1)->isHidden());
    QVERIFY(back->isHidden());
    QVERIFY(!next->isHidden());
    QVERIFY(submit->isHidden());
    QVERIFY(!submit->isEnabled());

    // The question and the custom answer that belongs to it share a page, and
    // each question has an "Other" of its own.
    QVERIFY(findField(pages.at(0), "Demo type"));
    QVERIFY(findField(pages.at(0), "Other"));
    QVERIFY(findField(pages.at(1), "Intensity"));
    QVERIFY(findField(pages.at(1), "Other"));
    QVERIFY(!findField(pages.at(0), "Intensity"));

    // An answer of one's own replaces the offered ones, which are out of reach
    // while it holds text.
    auto *custom = qobject_cast<QLineEdit *>(findField(pages.at(0), "Other"));
    QWidget *offered = findField(pages.at(0), "Demo type");
    QVERIFY(custom);
    QVERIFY(offered);
    QVERIFY(offered->isEnabled());
    custom->setText("something of my own");
    QVERIFY(!offered->isEnabled());
    custom->clear();
    QVERIFY(offered->isEnabled());

    // The widget is as tall as the question it shows, so the shorter question
    // does not reserve the room the longer one needs.
    QWidget *card = pages.at(0)->parentWidget();
    QVERIFY(card);
    const int shortQuestionHeight = card->sizeHint().height();

    next->click();

    QVERIFY(card->sizeHint().height() > shortQuestionHeight);
    QCOMPARE(currentQuestionPage(panel.messageView()), pages.at(1));
    QVERIFY(pages.at(0)->isHidden());
    QVERIFY(!back->isHidden());
    QVERIFY(next->isHidden());
    QVERIFY(!submit->isHidden());
    QVERIFY(submit->isEnabled());

    back->click();
    QCOMPARE(currentQuestionPage(panel.messageView()), pages.at(0));

    next->click();
    submit->click();

    // Every question is reported, whichever page it was answered on. The
    // custom answers were left empty, so they are not.
    QCOMPARE(acceptedContents.size(), 1);
    const QJsonObject content = acceptedContents.first();
    QCOMPARE(content.value("question_0").toString(), "Single choice");
    QCOMPARE(content.value("question_1").toString(), "full");
    QVERIFY(!content.contains("question_0_custom"));
    QVERIFY(!content.contains("question_1_custom"));
}

// An answer of one's own is the answer: the offered one it replaces is out of
// The questions are asked in the order the required array names them, which is
// the only order the agent chose that survives being parsed - the property map
// and a QJsonObject both sort their keys.
void AcpClientTest::testChatPanelElicitationWizardQuestionOrder()
{
    ChatPanel panel;

    ElicitationRequest request;
    request.mode = ElicitationRequest::Mode::Form;
    V2::ElicitationSchema schema;
    // Sorted by key the style question comes first, so asking what to build
    // first is something only an order of its own can do.
    addQuestion(schema, "kind", "What to build",
                {V2::EnumOption().const_("app").title("app")});
    addQuestion(schema, "style", "Which style",
                {V2::EnumOption().const_("plain").title("plain")});
    schema.required(QJsonArray{"style", "kind"});
    request.requestedSchema = schema;

    panel.addElicitationRequest(QJsonValue(21), request);

    const QList<QWidget *> pages = questionPages(panel.messageView());
    QCOMPARE(pages.size(), 2);
    QVERIFY(findField(pages.at(0), "Which style"));
    QVERIFY(findField(pages.at(1), "What to build"));
}

// "Question 1 of 2" is inside the conversation, so it follows the chat zoom
// like the questions under it.
void AcpClientTest::testChatPanelElicitationWizardStepLabelScale()
{
    const qreal originalScale = ChatFontScale::scale();
    const QScopeGuard restoreScale([originalScale] { ChatFontScale::setScale(originalScale); });
    ChatFontScale::setScale(1.0);

    ChatPanel panel;

    ElicitationRequest request;
    request.mode = ElicitationRequest::Mode::Form;
    V2::ElicitationSchema schema;
    addQuestion(schema, "question_0", "First",
                {V2::EnumOption().const_("a").title("a")});
    addQuestion(schema, "question_1", "Second",
                {V2::EnumOption().const_("b").title("b")});
    request.requestedSchema = schema;

    panel.addElicitationRequest(QJsonValue(22), request);

    QLabel *step = nullptr;
    const QList<QLabel *> labels = panel.messageView()->findChildren<QLabel *>();
    for (QLabel *label : labels) {
        if (label->text().startsWith("Question 1"))
            step = label;
    }
    QVERIFY(step);
    const int height = step->height();
    const qreal pointSize = step->font().pointSizeF();

    ChatFontScale::setScale(2.0);

    QCOMPARE(step->font().pointSizeF(), pointSize * 2);
    QCOMPARE(step->height(), height * 2);
}

// reach, and is not reported next to it either.
void AcpClientTest::testChatPanelElicitationCustomAnswerAnswersAlone()
{
    ChatPanel panel;

    ElicitationRequest request;
    request.mode = ElicitationRequest::Mode::Form;
    V2::ElicitationSchema schema;
    addQuestion(schema, "question_0", "Demo type",
                {V2::EnumOption().const_("Single choice").title("Single choice"),
                 V2::EnumOption().const_("Multi-select").title("Multi-select")});
    schema.required(QJsonArray{"question_0"});
    request.requestedSchema = schema;

    QList<QJsonObject> acceptedContents;
    QObject::connect(&panel, &ChatPanel::elicitationAccepted, &panel,
                     [&](const QJsonValue &, const QJsonObject &content) {
                         acceptedContents.append(content);
                     });

    panel.addElicitationRequest(QJsonValue(12), request);

    auto *custom = qobject_cast<QLineEdit *>(findField(panel.messageView(), "Other"));
    QVERIFY(custom);
    custom->setText("something of my own");

    Utils::QtcButton *submit = findButton(panel.messageView(), "Submit");
    QVERIFY(submit);
    submit->click();

    QCOMPARE(acceptedContents.size(), 1);
    const QJsonObject content = acceptedContents.first();
    QCOMPARE(content.value("question_0_custom").toString(), "something of my own");
    QVERIFY(!content.contains("question_0"));
}

// A custom answer that comes without the note naming its question is still
// recognized by its name, and asked next to the question it belongs to.
void AcpClientTest::testChatPanelElicitationCustomAnswerWithoutMeta()
{
    ChatPanel panel;

    ElicitationRequest request;
    request.mode = ElicitationRequest::Mode::Form;
    V2::ElicitationSchema schema;
    for (const QString &id : {QString("question_0"), QString("question_1")}) {
        schema.addProperty(id, V2::StringPropertySchema().title(id).oneOf(
                                   {V2::EnumOption().const_("A").title("A"),
                                    V2::EnumOption().const_("B").title("B")}));
        schema.addProperty(id + "_custom", V2::StringPropertySchema().title(id + " other"));
    }
    request.requestedSchema = schema;

    panel.addElicitationRequest(QJsonValue(13), request);

    const QList<QWidget *> pages = questionPages(panel.messageView());
    QCOMPARE(pages.size(), 2);
    for (QWidget *page : pages) {
        const QString id = findField(page, "question_0") ? "question_0" : "question_1";
        QVERIFY(findField(page, id));
        QVERIFY(findField(page, id + " other"));
    }

    // An answer of one's own takes its own question out of reach, not another.
    QWidget *offered0 = findField(panel.messageView(), "question_0");
    QWidget *offered1 = findField(panel.messageView(), "question_1");
    auto *custom0 = qobject_cast<QLineEdit *>(findField(panel.messageView(), "question_0 other"));
    QVERIFY(offered0);
    QVERIFY(offered1);
    QVERIFY(custom0);
    custom0->setText("something of my own");
    QVERIFY(!offered0->isEnabled());
    QVERIFY(offered1->isEnabled());
}

// A property named after a question that offers no choices is not a custom
// answer: both are asked, each on a page of its own.
void AcpClientTest::testChatPanelElicitationCustomNameWithoutChoices()
{
    ChatPanel panel;

    ElicitationRequest request;
    request.mode = ElicitationRequest::Mode::Form;
    V2::ElicitationSchema schema;
    schema.addProperty("name", V2::StringPropertySchema().title(QStringLiteral("Name")));
    schema.addProperty("name_custom",
                       V2::StringPropertySchema().title(QStringLiteral("Custom name")));
    request.requestedSchema = schema;

    panel.addElicitationRequest(QJsonValue(14), request);

    const QList<QWidget *> pages = questionPages(panel.messageView());
    QCOMPARE(pages.size(), 2);
    for (QWidget *page : pages)
        QVERIFY(!findField(page, "Name") != !findField(page, "Custom name"));
}


// Declining an elicitation form reports the request id and locks the form.
void AcpClientTest::testChatPanelElicitationDecline()
{
    ChatPanel panel;

    ElicitationRequest request;
    request.message = "Please enter your name";
    request.mode = ElicitationRequest::Mode::Form;
    request.requestedSchema = V2::ElicitationSchema().addProperty(
        "name", V2::StringPropertySchema());

    QList<QJsonValue> declinedIds;
    QObject::connect(&panel, &ChatPanel::elicitationDeclined, &panel,
                     [&](const QJsonValue &id) { declinedIds.append(id); });

    panel.addElicitationRequest(QJsonValue(8), request);
    Utils::QtcButton *decline = findButton(panel.messageView(), "Decline");
    QVERIFY(decline);
    decline->click();

    QCOMPARE(declinedIds.size(), 1);
    QCOMPARE(declinedIds.first(), QJsonValue(8));
    QVERIFY(!decline->isEnabled());
}

// A required field of an unsupported type can never be filled in, so the form
// only offers to decline.
void AcpClientTest::testChatPanelElicitationUnsupportedRequired()
{
    ChatPanel panel;

    ElicitationRequest request;
    request.message = "Future input";
    request.mode = ElicitationRequest::Mode::Form;
    request.requestedSchema = V2::ElicitationSchema()
                                  .addProperty("blob", QJsonObject{{"type", "_future_type"}})
                                  .required(QJsonArray{"blob"});

    panel.addElicitationRequest(QJsonValue(9), request);

    Utils::QtcButton *submit = findButton(panel.messageView(), "Submit");
    QVERIFY(submit);
    QVERIFY(!submit->isEnabled());
    Utils::QtcButton *decline = findButton(panel.messageView(), "Decline");
    QVERIFY(decline);
    QVERIFY(decline->isEnabled());
}

// A URL longer than the chat is wide is shortened to fit, rather than widening
// the chat beyond its view.
void AcpClientTest::testMessageViewElicitationLongUrl()
{
    AcpMessageView view;
    view.resize(400, 800);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));

    const QString url = "https://example.com/authorize?code_challenge=" + QString(300, 'x');
    ElicitationRequest request;
    request.message = "Authenticate";
    request.mode = ElicitationRequest::Mode::Url;
    request.url = url;
    view.addElicitationRequest(QJsonValue(10), request);

    QLabel *link = nullptr;
    QTRY_VERIFY((link = Utils::findOrDefault(view.findChildren<QLabel *>(), [&](QLabel *l) {
                     return l->text().contains(QString("href=\"%1\"").arg(url))
                            && l->isVisible();
                 })));
    // The card is laid out, and the container resized to it, on posted layout
    // requests.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    const auto rightEdge = [&] {
        return link->mapTo(view.viewport(), QPoint(link->width(), 0)).x();
    };
    QVERIFY2(rightEdge() <= view.viewport()->width(),
             qPrintable(QString("link ends at %1, viewport %2")
                            .arg(rightEdge())
                            .arg(view.viewport()->width())));
    // The full URL is offered as tool tip once it is shown elided.
    QTRY_COMPARE(link->toolTip(), url);
}

// A "number" property is a plain double: the entered and reported value keeps
// the precision the agent asked for instead of the spin box default of two
// decimals.
void AcpClientTest::testChatPanelElicitationNumberPrecision()
{
    ChatPanel panel;

    ElicitationRequest request;
    request.mode = ElicitationRequest::Mode::Form;
    request.requestedSchema
        = V2::ElicitationSchema()
              .addProperty("threshold", V2::NumberPropertySchema().default_(0.001))
              .addProperty("ratio", V2::NumberPropertySchema());

    QList<QJsonObject> acceptedContents;
    QObject::connect(&panel, &ChatPanel::elicitationAccepted, &panel,
                     [&](const QJsonValue &, const QJsonObject &content) {
                         acceptedContents.append(content);
                     });

    panel.addElicitationRequest(QJsonValue(20), request);

    // Two properties are two questions, each with its own row.
    auto *ratio = qobject_cast<QDoubleSpinBox *>(findField(panel.messageView(), "ratio"));
    auto *threshold = qobject_cast<QDoubleSpinBox *>(findField(panel.messageView(), "threshold"));
    QVERIFY(ratio);
    QVERIFY(threshold);
    QCOMPARE(threshold->value(), 0.001);

    ratio->setValue(3.14159);
    QCOMPARE(ratio->value(), 3.14159);

    Utils::QtcButton *next = findButton(panel.messageView(), "Next");
    QVERIFY(next);
    next->click();

    Utils::QtcButton *submit = findButton(panel.messageView(), "Submit");
    QVERIFY(submit);
    submit->click();

    QCOMPARE(acceptedContents.size(), 1);
    QCOMPARE(acceptedContents.first().value("threshold").toDouble(), 0.001);
    QCOMPARE(acceptedContents.first().value("ratio").toDouble(), 3.14159);
}

// Clearing the view - on session switch as well as on disconnect - takes the
// request widgets away, so requests still waiting for an answer are cancelled
// instead of leaving the agent blocked forever.
void AcpClientTest::testChatPanelClearAnswersPendingRequests()
{
    ChatPanel panel;

    QList<QJsonValue> cancelledPermissions;
    QList<QJsonValue> cancelledElicitations;
    QObject::connect(&panel, &ChatPanel::permissionCancelled, &panel,
                     [&](const QJsonValue &id) { cancelledPermissions.append(id); });
    QObject::connect(&panel, &ChatPanel::elicitationCancelled, &panel,
                     [&](const QJsonValue &id) { cancelledElicitations.append(id); });

    panel.addPermissionRequest(
        QJsonValue(21),
        V2::RequestPermissionRequest()
            .sessionId("session-1")
            .title("Test tool")
            .addOption(V2::PermissionOption()
                           .optionId("allow")
                           .name("Allow")
                           .kind(V2::PermissionOptionKind::allow_once)));

    ElicitationRequest elicitation;
    elicitation.mode = ElicitationRequest::Mode::Form;
    elicitation.requestedSchema = V2::ElicitationSchema().addProperty(
        "name", V2::StringPropertySchema());
    panel.addElicitationRequest(QJsonValue(22), elicitation);

    panel.clear();

    QCOMPARE(cancelledPermissions, QList<QJsonValue>{QJsonValue(21)});
    QCOMPARE(cancelledElicitations, QList<QJsonValue>{QJsonValue(22)});

    // An answered request is not answered a second time.
    panel.clear();
    QCOMPARE(cancelledPermissions.size(), 1);
    QCOMPARE(cancelledElicitations.size(), 1);
}

// The chat panel reports every change of what its session is doing: whether a
// prompt runs, and whether a request waits for the user.
void AcpClientTest::testChatPanelActivity()
{
    ChatPanel panel;
    QSignalSpy changed(&panel, &ChatPanel::activityChanged);
    QVERIFY(!panel.isPrompting());
    QVERIFY(!panel.hasPendingRequests());

    panel.setPrompting(true);
    QVERIFY(panel.isPrompting());
    QCOMPARE(changed.size(), 1);
    panel.setPrompting(true);
    QCOMPARE(changed.size(), 1);

    const auto permissionRequest = V2::RequestPermissionRequest()
                                       .sessionId("session-1")
                                       .title("Test tool")
                                       .addOption(V2::PermissionOption()
                                                      .optionId("allow")
                                                      .name("Allow")
                                                      .kind(V2::PermissionOptionKind::allow_once));
    panel.addPermissionRequest(QJsonValue(31), permissionRequest);
    QVERIFY(panel.hasPendingRequests());
    QCOMPARE(changed.size(), 2);
    panel.cancelPermissionRequest(QJsonValue(31));
    QVERIFY(!panel.hasPendingRequests());
    QCOMPARE(changed.size(), 3);

    ElicitationRequest elicitation;
    elicitation.mode = ElicitationRequest::Mode::Form;
    elicitation.requestedSchema = V2::ElicitationSchema().addProperty(
        "name", V2::StringPropertySchema());
    panel.addElicitationRequest(QJsonValue(32), elicitation);
    QVERIFY(panel.hasPendingRequests());
    QCOMPARE(changed.size(), 4);
    panel.completeElicitationRequest(QJsonValue(32));
    QVERIFY(!panel.hasPendingRequests());
    QCOMPARE(changed.size(), 5);

    panel.addAuthenticationRequest(
        {V2::AuthMethod(V2::AuthMethodAgent().methodId("agent").name("Agent"))});
    QVERIFY(panel.hasPendingRequests());
    QCOMPARE(changed.size(), 6);
    panel.resolveAuthentication();
    QVERIFY(!panel.hasPendingRequests());
    QCOMPARE(changed.size(), 7);

    panel.addPermissionRequest(QJsonValue(33), permissionRequest);
    QCOMPARE(changed.size(), 8);
    panel.clear();
    QVERIFY(!panel.hasPendingRequests());
    QCOMPARE(changed.size(), 9);
    panel.clear();
    QCOMPARE(changed.size(), 9);

    panel.setPrompting(false);
    QVERIFY(!panel.isPrompting());
    QCOMPARE(changed.size(), 10);
}

void AcpClientTest::testAgentOverviewEntries()
{
    AgentOverview overview;
    QVERIFY(!overview.emptyLabel()->isHidden());
    QVERIFY(overview.entryButtons().isEmpty());

    overview.setEntries({{"Busy", "/busy", SessionActivity::Running},
                     {"Waiting", "/waiting", SessionActivity::InputRequired},
                     {"Done", "/done", SessionActivity::Idle},
                     {"New Chat", {}, SessionActivity::None}});
    QVERIFY(overview.emptyLabel()->isHidden());
    QList<QAbstractButton *> buttons = overview.entryButtons();
    QCOMPARE(buttons.size(), 4);
    for (QAbstractButton *button : std::as_const(buttons)) {
        QVERIFY(button->isCheckable());
        QVERIFY(!button->isChecked());
        QVERIFY(!button->isHidden());
    }
    QCOMPARE(buttons.at(0)->accessibleName(),
             QString("Busy (%1) - /busy").arg(sessionActivityText(SessionActivity::Running)));
    QCOMPARE(buttons.at(1)->accessibleName(),
             QString("Waiting (%1) - /waiting")
                 .arg(sessionActivityText(SessionActivity::InputRequired)));
    QCOMPARE(buttons.at(2)->accessibleName(),
             QString("Done (%1) - /done").arg(sessionActivityText(SessionActivity::Idle)));
    QCOMPARE(buttons.at(3)->accessibleName(),
             QString("New Chat (%1)").arg(sessionActivityText(SessionActivity::None)));
    QVERIFY(buttons.at(0)->toolTip().contains("/busy"));
    QVERIFY(buttons.at(0)->toolTip().contains(sessionActivityText(SessionActivity::Running)));
    QVERIFY(buttons.at(1)->toolTip().contains(
        sessionActivityText(SessionActivity::InputRequired)));
    QCOMPARE(buttons.at(2)->toolTip(), QString("/done"));
    QCOMPARE(buttons.at(3)->toolTip(), sessionActivityText(SessionActivity::None));

    overview.setCurrentEntry(2);
    QVERIFY(buttons.at(2)->isChecked());

    QSignalSpy activated(&overview, &AgentOverview::entryActivated);
    buttons.at(1)->click();
    QCOMPARE(activated.size(), 1);
    QCOMPARE(activated.first().first().toInt(), 1);
    QVERIFY(buttons.at(1)->isChecked());
    QVERIFY(!buttons.at(2)->isChecked());

    // Return activates an entry as a click does.
    QTest::keyClick(buttons.at(0), Qt::Key_Return);
    QCOMPARE(activated.size(), 2);
    QCOMPARE(activated.last().first().toInt(), 0);

    // Each entry carries a close button at its right end.
    QSignalSpy closeRequested(&overview, &AgentOverview::entryCloseRequested);
    overview.resize(400, 300);
    overview.show();
    QVERIFY(QTest::qWaitForWindowExposed(&overview));
    for (QAbstractButton *button : std::as_const(buttons)) {
        auto *closeButton = button->findChild<QAbstractButton *>("closeChatButton");
        QVERIFY(closeButton);
        QVERIFY(closeButton->geometry().right() < button->width());
        QVERIFY(closeButton->geometry().left() > button->width() / 2);
    }
    buttons.at(2)->findChild<QAbstractButton *>("closeChatButton")->click();
    QCOMPARE(closeRequested.size(), 1);
    QCOMPARE(closeRequested.first().first().toInt(), 2);
    QCOMPARE(activated.size(), 2);

    // Escape asks to dismiss the list.
    QSignalSpy dismissed(&overview, &AgentOverview::dismissRequested);
    QTest::keyClick(buttons.at(0), Qt::Key_Escape);
    QCOMPARE(dismissed.size(), 1);

    // Updating keeps the buttons of the remaining entries.
    overview.setEntries({{"Busy", "/busy", SessionActivity::Idle}});
    QCOMPARE(overview.entryButtons().size(), 1);
    QCOMPARE(overview.entryButtons().first(), buttons.first());
    QCOMPARE(buttons.first()->toolTip(), QString("/busy"));
    QVERIFY(buttons.first()->accessibleName().contains(
        sessionActivityText(SessionActivity::Idle)));

    overview.setEntries({});
    QVERIFY(overview.entryButtons().isEmpty());
    QVERIFY(!overview.emptyLabel()->isHidden());
}

// An idle session, or a chat without one, shows the icon of its server. A
// running session and one that waits for the user show their state instead.
void AcpClientTest::testAgentOverviewServerIcon()
{
    QPixmap serverPixmap(16, 16);
    serverPixmap.fill(Qt::red);
    const QIcon serverIcon(serverPixmap);

    for (SessionActivity activity : {SessionActivity::None, SessionActivity::Idle})
        QCOMPARE(sessionActivityIcon(activity, serverIcon).cacheKey(), serverIcon.cacheKey());
    for (SessionActivity activity : {SessionActivity::Running, SessionActivity::InputRequired}) {
        QVERIFY(sessionActivityIcon(activity, serverIcon).cacheKey() != serverIcon.cacheKey());
        QVERIFY(!sessionActivityIcon(activity, serverIcon).isNull());
    }
    QVERIFY(sessionActivityIcon(SessionActivity::None).isNull());
    QVERIFY(sessionActivityIcon(SessionActivity::Idle).isNull());

    const auto render = [](SessionActivity activity, const QIcon &icon) {
        AgentOverview overview;
        overview.setEntries({{"Chat", "/chat", activity, icon}});
        QAbstractButton *button = overview.entryButtons().first();
        button->resize(300, button->sizeHint().height());
        return button->grab().toImage();
    };
    // The list shows the server icon in every state, next to the state.
    for (SessionActivity activity : {SessionActivity::None, SessionActivity::Idle,
                                     SessionActivity::Running, SessionActivity::InputRequired}) {
        QVERIFY(render(activity, serverIcon) != render(activity, {}));
    }
    // The idle state is not shown.
    QCOMPARE(render(SessionActivity::Idle, serverIcon), render(SessionActivity::None, serverIcon));
}

// A running session shows the running icon it is given, and follows it when
// it changes. The other states do not.
void AcpClientTest::testAgentOverviewRunningIcon()
{
    QPixmap runningPixmap(16, 16);
    runningPixmap.fill(Qt::blue);
    const QIcon runningIcon(runningPixmap);

    QCOMPARE(sessionActivityIcon(SessionActivity::Running, {}, runningIcon).cacheKey(),
             runningIcon.cacheKey());
    for (SessionActivity activity :
         {SessionActivity::None, SessionActivity::Idle, SessionActivity::InputRequired}) {
        QVERIFY(sessionActivityIcon(activity, {}, runningIcon).cacheKey()
                != runningIcon.cacheKey());
    }

    const auto render = [](QAbstractButton *button) { return button->grab().toImage(); };
    const auto showOverview = [](AgentOverview &overview) {
        overview.resize(400, 200);
        overview.show();
        return QTest::qWaitForWindowExposed(&overview);
    };

    AgentOverview overview;
    overview.setEntries({{"Busy", "/busy", SessionActivity::Running},
                     {"Done", "/done", SessionActivity::Idle}});
    QVERIFY(showOverview(overview));
    const QImage busyBefore = render(overview.entryButtons().at(0));
    const QImage doneBefore = render(overview.entryButtons().at(1));

    // A new frame reaches the button without new entries.
    overview.setRunningIcon(runningIcon);
    QVERIFY(render(overview.entryButtons().at(0)) != busyBefore);
    QCOMPARE(render(overview.entryButtons().at(1)), doneBefore);

    // Entries set later pick up the current frame.
    AgentOverview other;
    other.setRunningIcon(runningIcon);
    other.setEntries({{"Busy", "/busy", SessionActivity::Running}});
    QVERIFY(showOverview(other));
    QCOMPARE(render(other.entryButtons().at(0)), render(overview.entryButtons().at(0)));
}

// The path follows the label, in a color of its own.
void AcpClientTest::testAgentOverviewPath()
{
    const auto render = [](const QString &path) {
        AgentOverview overview;
        overview.resize(400, 200);
        overview.setEntries({{"Agent", path, SessionActivity::Idle}});
        overview.show();
        if (!QTest::qWaitForWindowExposed(&overview))
            return QImage();
        return overview.entryButtons().first()->grab().toImage();
    };
    const QImage withoutPath = render({});
    QVERIFY(!withoutPath.isNull());
    const QImage withPath = render("/some/where/project");
    QCOMPARE(withPath.size(), withoutPath.size());
    QVERIFY(withPath != withoutPath);

    // Nothing but the path differs, and it is painted in neither the color of
    // the label nor the background.
    const QColor labelColor = creatorColor(Theme::Token_Text_Default);
    const QColor mutedColor = creatorColor(Theme::Token_Text_Muted);
    QVERIFY(labelColor != mutedColor);
    int closestToMuted = std::numeric_limits<int>::max();
    int closestToLabel = std::numeric_limits<int>::max();
    for (int y = 0; y < withPath.height(); ++y) {
        for (int x = 0; x < withPath.width(); ++x) {
            const QColor c = withPath.pixelColor(x, y);
            if (c == withoutPath.pixelColor(x, y))
                continue;
            const auto distance = [&c](const QColor &other) {
                return qAbs(c.red() - other.red()) + qAbs(c.green() - other.green())
                       + qAbs(c.blue() - other.blue());
            };
            closestToMuted = qMin(closestToMuted, distance(mutedColor));
            closestToLabel = qMin(closestToLabel, distance(labelColor));
        }
    }
    QVERIFY2(closestToMuted < closestToLabel,
             qPrintable(QString("muted %1, label %2").arg(closestToMuted).arg(closestToLabel)));

}

// The order of the headers and rows in the list, with headers as their path and
// rows as their index.
static void appendLayoutOrder(const AgentOverview &overview, QLayout *layout, QStringList &order)
{
    for (int i = 0; i < layout->count(); ++i) {
        QLayoutItem *item = layout->itemAt(i);
        if (QLayout *nested = item->layout()) {
            appendLayoutOrder(overview, nested, order);
            continue;
        }
        QWidget *widget = item->widget();
        if (!widget)
            continue;
        if (widget->objectName() == "chatGroupHeader")
            order << widget->toolTip();
        else
            order << QString::number(overview.entryButtons().indexOf(widget));
    }
}

static QStringList overviewLayoutOrder(const AgentOverview &overview)
{
    auto *scrollArea = overview.findChild<QScrollArea *>();
    if (!scrollArea)
        return {};
    QStringList order;
    appendLayoutOrder(overview, scrollArea->widget()->layout(), order);
    return order;
}

// With chats in at least two working directories, and at least two chats in
// one of them, the chats are grouped below a header per directory, which they
// do not repeat.
void AcpClientTest::testAgentOverviewGroups()
{
    AgentOverview overview;
    const auto entry = [](const QString &name, const QString &path) {
        return SessionEntry{name, path, SessionActivity::Idle};
    };

    // One directory, or one chat per directory: no groups.
    overview.setEntries({entry("A", "/a"), entry("B", "/a")});
    QCOMPARE(overviewLayoutOrder(overview), QStringList({"0", "1"}));
    overview.setEntries({entry("A", "/a"), entry("B", "/b"), entry("C", {})});
    QCOMPARE(overviewLayoutOrder(overview), QStringList({"0", "1", "2"}));

    // Groups in the order in which their directories first appear, the chats
    // without a directory after them.
    overview.setEntries({entry("A", "/a"), entry("B", "/b"), entry("C", "/a"), entry("D", {})});
    QCOMPARE(overviewLayoutOrder(overview), QStringList({"/a", "0", "2", "/b", "1", "3"}));

    // At its smallest, the list shows the first header and the chat below it.
    auto *scrollArea = overview.findChild<QScrollArea *>();
    QVERIFY(scrollArea);
    const QWidget *firstHeader = overview.findChild<QWidget *>("chatGroupHeader");
    QVERIFY(firstHeader);
    QVERIFY(scrollArea->minimumHeight() >= firstHeader->sizeHint().height()
                                               + overview.entryButtons().first()->sizeHint().height());

    // The index of an entry stays that of the list that was set.
    QSignalSpy activated(&overview, &AgentOverview::entryActivated);
    overview.entryButtons().at(2)->click();
    QCOMPARE(activated.size(), 1);
    QCOMPARE(activated.first().first().toInt(), 2);

    // Without a group, the headers go away.
    overview.setEntries({entry("A", "/a"), entry("B", "/b")});
    QCOMPARE(overviewLayoutOrder(overview), QStringList({"0", "1"}));
    QVERIFY(overview.findChildren<QWidget *>("chatGroupHeader").isEmpty());

    // A grouped row does not show its directory: rows that differ only in it
    // look the same.
    const auto renderFirstRow = [&](const QString &path) {
        AgentOverview list;
        list.resize(400, 300);
        list.setEntries({entry("A", path), entry("B", "/b"), entry("C", path)});
        list.show();
        if (!QTest::qWaitForWindowExposed(&list))
            return QImage();
        list.layout()->activate();
        return list.entryButtons().first()->grab().toImage();
    };
    const QImage shortPath = renderFirstRow("/a");
    QVERIFY(!shortPath.isNull());
    QCOMPARE(renderFirstRow("/some/where/else/entirely"), shortPath);

    // Ungrouped, the same rows differ in their directory.
    const auto renderUngroupedRow = [&](const QString &path) {
        AgentOverview list;
        list.resize(400, 300);
        list.setEntries({entry("A", path), entry("B", "/b")});
        list.show();
        if (!QTest::qWaitForWindowExposed(&list))
            return QImage();
        list.layout()->activate();
        return list.entryButtons().first()->grab().toImage();
    };
    QVERIFY(renderUngroupedRow("/a") != renderUngroupedRow("/some/where/else/entirely"));
}

// The entries span the width of the list, also when they changed while it was
// hidden, and the list grows to show all of them.
void AcpClientTest::testAgentOverviewRowWidth()
{
    // Like in the chat widget, the overview gets the height it asks for.
    QWidget host;
    auto *layout = new QVBoxLayout(&host);
    auto *overview = new AgentOverview;
    layout->addWidget(overview);
    layout->addStretch(1);
    host.resize(400, 600);
    overview->setEntries({{"Agent", "/path", SessionActivity::Idle},
                          {"Other", "/other", SessionActivity::Idle}});
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    auto *scrollArea = overview->findChild<QScrollArea *>();
    QVERIFY(scrollArea);
    QWidget *container = scrollArea->widget();
    QTRY_COMPARE(container->width(), scrollArea->viewport()->width());

    // A state change keeps the number of entries, so no relayout of the
    // entries follows that would stretch them again.
    overview->hide();
    overview->setEntries({{"Agent", "/path", SessionActivity::Running},
                          {"Other", "/other", SessionActivity::InputRequired}});
    overview->show();
    // Any relayout asked for is posted; deliver it before checking.
    QCoreApplication::sendPostedEvents();
    QCOMPARE(container->width(), scrollArea->viewport()->width());
    for (QAbstractButton *button : overview->entryButtons())
        QCOMPARE(button->width(), container->width());

    overview->setEntries({{"Agent", "/path", SessionActivity::Idle},
                          {"Other", "/other", SessionActivity::Idle},
                          {"Third", "/third", SessionActivity::Idle}});
    QTRY_COMPARE(container->width(), scrollArea->viewport()->width());
    QTRY_VERIFY(container->height() <= scrollArea->viewport()->height());
}

// The list keeps a padding around and inside its frame, and a separator line
// to the chat below.
void AcpClientTest::testAgentOverviewSeparator()
{
    AgentOverview overview;
    overview.resize(400, 200);
    overview.setEntries({{"Agent", "/path", SessionActivity::Idle}});
    overview.show();
    QVERIFY(QTest::qWaitForWindowExposed(&overview));

    auto *scrollArea = overview.findChild<QScrollArea *>();
    QVERIFY(scrollArea);
    QWidget *frame = scrollArea->parentWidget();
    QVERIFY(frame);
    // The same padding as around and inside the chat input.
    using namespace StyleHelper::SpacingTokens;
    QTRY_COMPARE(frame->x(), PaddingHM);
    QCOMPARE(overview.width() - frame->geometry().right() - 1, PaddingHM);
    QCOMPARE(frame->y(), PaddingVM);
    QVERIFY(overview.height() - frame->geometry().bottom() - 1 > PaddingVM);
    QCOMPARE(scrollArea->pos(), QPoint(PaddingHM, PaddingVM));
    QCOMPARE(frame->width() - scrollArea->geometry().right() - 1, PaddingHM);
    QCOMPARE(frame->height() - scrollArea->geometry().bottom() - 1, PaddingVM);
    // The frame is drawn like the chat input.
    auto *rect = static_cast<QtcRectangleWidget *>(frame);
    QCOMPARE(rect->radius(), RadiusM);
    QCOMPARE(rect->fillBrush().color(), creatorColor(Theme::Token_Background_Muted));
    QCOMPARE(rect->strokePen().color(), creatorColor(Theme::Token_Foreground_Muted));

    const QImage image = overview.grab().toImage();
    const QColor separator = creatorColor(Theme::Token_Stroke_Subtle);
    for (int x : {0, image.width() / 2, image.width() - 1})
        QCOMPARE(image.pixelColor(x, image.height() - 1), separator);
    const int dpr = qRound(image.devicePixelRatio());
    QVERIFY(image.pixelColor(0, image.height() - 1 - dpr) != separator);
}

// Entries have the color of the list, except the current one.
void AcpClientTest::testAgentOverviewRowFill()
{
    AgentOverview overview;
    overview.resize(400, 200);
    overview.setEntries({{"Agent", "/path", SessionActivity::Idle},
                         {"Other", "/other", SessionActivity::Idle}});
    overview.setCurrentEntry(1);
    overview.show();
    QVERIFY(QTest::qWaitForWindowExposed(&overview));

    // Left of the icon, away from the rounded corners.
    const auto fillOf = [](QAbstractButton *button) {
        const QImage image = button->grab().toImage();
        const qreal dpr = image.devicePixelRatio();
        return image.pixelColor(qRound(StyleHelper::SpacingTokens::PaddingHXxs * dpr),
                                image.height() / 2);
    };
    const QList<QAbstractButton *> buttons = overview.entryButtons();
    QCOMPARE(fillOf(buttons.at(0)), creatorColor(Theme::Token_Background_Muted));
    QCOMPARE(fillOf(buttons.at(1)), creatorColor(Theme::Token_Foreground_Default));

    overview.setCurrentEntry(0);
    QCOMPARE(fillOf(buttons.at(0)), creatorColor(Theme::Token_Foreground_Default));
    QCOMPARE(fillOf(buttons.at(1)), creatorColor(Theme::Token_Background_Muted));

    // Between the entries, the frame shows through the scroll area.
    QWidget *frame = overview.findChild<QScrollArea *>()->parentWidget();
    const QPoint gap = buttons.at(1)->mapTo(frame, QPoint(buttons.at(1)->width() / 2, -1));
    QVERIFY(gap.y() > buttons.at(0)->mapTo(frame, QPoint(0, buttons.at(0)->height() - 1)).y());
    const QImage frameImage = frame->grab().toImage();
    const qreal dpr = frameImage.devicePixelRatio();
    QCOMPARE(frameImage.pixelColor(qRound(gap.x() * dpr), qRound(gap.y() * dpr)),
             creatorColor(Theme::Token_Background_Muted));
}

// The close button of an entry shows while the entry is hovered, and keeps its
// room otherwise.
void AcpClientTest::testAgentOverviewCloseOnHover()
{
    AgentOverview overview;
    overview.resize(400, 200);
    overview.setEntries({{"Agent", "/path", SessionActivity::Idle}});
    overview.show();
    QVERIFY(QTest::qWaitForWindowExposed(&overview));
    QAbstractButton *row = overview.entryButtons().first();
    auto *closeButton = row->findChild<QAbstractButton *>("closeChatButton");
    QVERIFY(closeButton);

    // Whether anything but the fill of the row is painted where the button is.
    const auto paintsCloseButton = [&] {
        const QImage image = row->grab().toImage();
        const qreal dpr = image.devicePixelRatio();
        const QRect r = closeButton->geometry();
        const QImage area = image.copy(QRect(QPoint(qRound(r.left() * dpr), qRound(r.top() * dpr)),
                                             r.size() * dpr));
        const QColor fill = area.pixelColor(0, 0);
        for (int y = 0; y < area.height(); ++y) {
            for (int x = 0; x < area.width(); ++x) {
                if (area.pixelColor(x, y) != fill)
                    return true;
            }
        }
        return false;
    };

    QVERIFY(!row->underMouse());
    QVERIFY(!paintsCloseButton());
    QVERIFY(closeButton->geometry().right() < row->width());

    // Hovering the entry, not the button itself.
    row->setAttribute(Qt::WA_UnderMouse);
    QVERIFY(!closeButton->underMouse());
    QVERIFY(paintsCloseButton());

    row->setAttribute(Qt::WA_UnderMouse, false);
    QVERIFY(!paintsCloseButton());
}

void AcpClientTest::testRunningIndicator()
{
    RunningIndicator indicator;
    QVERIFY(!indicator.isActive());
    QVERIFY(indicator.icon().isNull());

    QSignalSpy frames(&indicator, &RunningIndicator::iconChanged);
    indicator.setActive(true);
    QVERIFY(indicator.isActive());
    QCOMPARE(frames.size(), 1);
    QVERIFY(!indicator.icon().isNull());
    const QImage first = indicator.icon().pixmap(16, 16).toImage();

    // The indicator turns.
    QTRY_VERIFY(frames.size() >= 2);
    QVERIFY(indicator.icon().pixmap(16, 16).toImage() != first);

    indicator.setActive(false);
    QVERIFY(!indicator.isActive());
}

// The scale applies to the conversation only. The input area - its editor and
// its controls - stays at the application font.
void AcpClientTest::testChatPanelFontScale()
{
    const qreal originalScale = ChatFontScale::scale();
    const QScopeGuard restoreScale([originalScale] { ChatFontScale::setScale(originalScale); });
    ChatFontScale::setScale(1.0);

    ChatPanel panel;
    panel.appendAgentText("Hello");
    panel.finishAgentMessage();

    auto *browser = panel.messageView()->findChild<Utils::MarkdownBrowser *>();
    QVERIFY(browser);
    const qreal messageSize = browser->font().pointSizeF();
    const qreal messageViewSize = panel.messageView()->font().pointSizeF();
    const qreal inputAreaSize = panel.font().pointSizeF();

    ChatFontScale::setScale(1.5);

    QCOMPARE(browser->font().pointSizeF(), messageSize * 1.5);
    QCOMPARE(panel.messageView()->font().pointSizeF(), messageViewSize * 1.5);
    QCOMPARE(panel.font().pointSizeF(), inputAreaSize);
    QCOMPARE(panel.inputEdit()->textDocument()->fontSettings().fontZoom(), 100);
}

// The stats lines of a finished turn are part of the conversation, so they
// follow the scale - including the line height they are pinned to.
void AcpClientTest::testChatPanelStatsScale()
{
    const qreal originalScale = ChatFontScale::scale();
    const QScopeGuard restoreScale([originalScale] { ChatFontScale::setScale(originalScale); });
    ChatFontScale::setScale(1.0);

    ChatPanel panel;
    panel.setUsage(V2::UsageUpdate().used(100).size(1000));
    panel.setPrompting(true);
    panel.setUsage(V2::UsageUpdate().used(350).size(1000));
    panel.setPrompting(false);

    auto *statsLabel = panel.messageView()->findChild<QLabel *>(QLatin1String("turnStats"));
    QVERIFY(statsLabel);
    const qreal statsSize = statsLabel->font().pointSizeF();
    const int lineHeight = statsLabel->minimumHeight();

    ChatFontScale::setScale(2.0);

    QCOMPARE(statsLabel->font().pointSizeF(), statsSize * 2);
    QCOMPARE(statsLabel->minimumHeight(), lineHeight * 2);
}

// The message widget that was added last, before the trailing stats row and
// the bottom stretch.
static QWidget *lastMessageWidget(const ChatPanel &panel)
{
    QLayout *layout = panel.messageView()->widget()->layout();
    QLayoutItem *item = layout->itemAt(layout->count() - 3);
    return item ? item->widget() : nullptr;
}

// Spacings and margins inside the conversation stay in proportion with the
// text, for the widgets present when the chat is zoomed and for the ones that
// arrive afterwards.
void AcpClientTest::testChatPanelSpacingScale()
{
    const qreal originalScale = ChatFontScale::scale();
    const QScopeGuard restoreScale([originalScale] { ChatFontScale::setScale(originalScale); });
    ChatFontScale::setScale(1.0);

    ElicitationRequest request;
    request.mode = ElicitationRequest::Mode::Form;
    request.requestedSchema = V2::ElicitationSchema().addProperty(
        "name", V2::StringPropertySchema());

    ChatPanel panel;
    QLayout *messageLayout = panel.messageView()->widget()->layout();
    QVERIFY(messageLayout);
    const int spacing = messageLayout->spacing();
    const QMargins margins = messageLayout->contentsMargins();
    QVERIFY(spacing > 0);

    panel.addElicitationRequest(QJsonValue(41), request);
    QWidget *zoomedLater = lastMessageWidget(panel);
    QVERIFY(zoomedLater);

    ChatFontScale::setScale(2.0);

    QCOMPARE(messageLayout->spacing(), spacing * 2);
    QCOMPARE(messageLayout->contentsMargins(), margins * 2);

    // The same request, built while the chat is already zoomed, has to end up
    // with the same spacings as the one that was rescaled.
    panel.addElicitationRequest(QJsonValue(42), request);
    QWidget *builtZoomed = lastMessageWidget(panel);
    QVERIFY(builtZoomed);
    QVERIFY(builtZoomed != zoomedLater);
    QCOMPARE(builtZoomed->layout()->spacing(), zoomedLater->layout()->spacing());
    QCOMPARE(builtZoomed->sizeHint(), zoomedLater->sizeHint());
}

// The height an option is pinned to follows the chat, so zooming after the
// card was built neither cuts the option text off nor leaves the same question
// two different heights.
void AcpClientTest::testChatPanelOptionHeightScale()
{
    const qreal originalScale = ChatFontScale::scale();
    const QScopeGuard restoreScale([originalScale] { ChatFontScale::setScale(originalScale); });
    ChatFontScale::setScale(1.0);

    ElicitationRequest request;
    request.mode = ElicitationRequest::Mode::Form;
    request.requestedSchema = V2::ElicitationSchema().addProperty(
        "choice",
        V2::StringPropertySchema().title("Demo type").oneOf(
            {V2::EnumOption().const_("a").title("a"),
             V2::EnumOption().const_("b").title("b")}));

    ChatPanel panel;
    panel.addElicitationRequest(QJsonValue(51), request);
    QWidget *group = findField(panel.messageView(), "Demo type");
    QVERIFY(group);
    auto *zoomedLater = group->findChild<Utils::QtcRadioButton *>();
    QVERIFY(zoomedLater);

    const int unzoomedHeight = zoomedLater->height();
    const QSize unzoomedHint = zoomedLater->sizeHint();

    ChatFontScale::setScale(2.0);

    // The option widget labels itself from its own font, so the text it paints
    // grows with the chat and its hints grow with the text - a row pinned to
    // the text is padding around larger text, not empty space around the same
    // text at the application size.
    QVERIFY2(zoomedLater->sizeHint().height() > unzoomedHint.height(),
             qPrintable(QString("hint %1, unzoomed %2")
                            .arg(zoomedLater->sizeHint().height())
                            .arg(unzoomedHint.height())));
    QVERIFY2(zoomedLater->sizeHint().width() > unzoomedHint.width(),
             qPrintable(QString("hint %1, unzoomed %2")
                            .arg(zoomedLater->sizeHint().width())
                            .arg(unzoomedHint.width())));
    QVERIFY2(zoomedLater->height() > unzoomedHeight,
             qPrintable(QString("height %1, unzoomed %2")
                            .arg(zoomedLater->height())
                            .arg(unzoomedHeight)));

    // The pinned row is between the hints the widget reports, as it is before
    // the zoom: below what the widget asks for, and not under what it needs.
    QVERIFY2(zoomedLater->maximumHeight() <= zoomedLater->sizeHint().height(),
             qPrintable(QString("row %1, hint %2")
                            .arg(zoomedLater->maximumHeight())
                            .arg(zoomedLater->sizeHint().height())));
    QVERIFY2(zoomedLater->maximumHeight() >= zoomedLater->minimumSizeHint().height(),
             qPrintable(QString("row %1, minimum %2")
                            .arg(zoomedLater->maximumHeight())
                            .arg(zoomedLater->minimumSizeHint().height())));

    // The same question, built while the chat is already zoomed.
    panel.addElicitationRequest(QJsonValue(52), request);
    QWidget *builtZoomed = findField(lastMessageWidget(panel), "Demo type");
    QVERIFY(builtZoomed);
    auto *option = builtZoomed->findChild<Utils::QtcRadioButton *>();
    QVERIFY(option);
    QCOMPARE(zoomedLater->minimumHeight(), option->minimumHeight());
}

// A widget that configures its layout the way QWidget subclasses in and below
// Qt do - QAbstractScrollArea's scroll bar containers among them: attach it
// first, set the spacings afterwards.
class LateSpacingWidget : public QWidget
{
public:
    explicit LateSpacingWidget(QWidget *parent)
        : QWidget(parent)
    {
        auto *layout = new QVBoxLayout;
        setLayout(layout);
        layout->setContentsMargins(4, 4, 4, 4);
        layout->setSpacing(2);
        layout->addWidget(new QLabel("late", this));
    }
};

// The spacings a widget sets in its own constructor are the base of the scale,
// not the style defaults its layout carried while it was still empty.
void AcpClientTest::testChatPanelSpacingBaseAfterAttach()
{
    const qreal originalScale = ChatFontScale::scale();
    const QScopeGuard restoreScale([originalScale] { ChatFontScale::setScale(originalScale); });
    ChatFontScale::setScale(1.0);

    QWidget root;
    auto *rootLayout = new QVBoxLayout(&root);
    setChatSpacing(&root);

    // Parented before its constructor body runs, so the scaler sees the layout
    // being attached.
    auto *late = new LateSpacingWidget(&root);
    rootLayout->addWidget(late);

    QCOMPARE(late->layout()->contentsMargins(), QMargins(4, 4, 4, 4));
    QCOMPARE(late->layout()->spacing(), 2);

    ChatFontScale::setScale(2.0);

    QCOMPARE(late->layout()->contentsMargins(), QMargins(8, 8, 8, 8));
    QCOMPARE(late->layout()->spacing(), 4);

    // A second step scales the same base, and is not the base itself.
    ChatFontScale::setScale(3.0);

    QCOMPARE(late->layout()->contentsMargins(), QMargins(12, 12, 12, 12));
    QCOMPARE(late->layout()->spacing(), 6);
}

// Every step of the zoom scales the base the widget set itself. Stepping the
// way Ctrl+wheel does, or zooming back out, must land on the same spacings as
// reaching that scale in one go.
void AcpClientTest::testChatPanelSpacingStepsDoNotDrift()
{
    const qreal originalScale = ChatFontScale::scale();
    const QScopeGuard restoreScale([originalScale] { ChatFontScale::setScale(originalScale); });
    ChatFontScale::setScale(1.0);

    const int baseSpacing = 3;
    const int baseMargin = 4;

    QWidget root;
    auto *rootLayout = new QVBoxLayout(&root);
    rootLayout->setContentsMargins(baseMargin, baseMargin, baseMargin, baseMargin);
    rootLayout->setSpacing(baseSpacing);
    rootLayout->addWidget(new QLabel("step", &root));
    setChatSpacing(&root);

    const qreal steps[] = {1.1, 1.2, 1.3, 1.4, 1.5, 1.0, 2.0, 3.0, 4.0, 1.0};
    for (const qreal scale : steps) {
        ChatFontScale::setScale(scale);
        const int margin = qRound(baseMargin * scale);
        QCOMPARE(rootLayout->spacing(), qRound(baseSpacing * scale));
        QCOMPARE(rootLayout->contentsMargins(), QMargins(margin, margin, margin, margin));
    }
}

// Number of pixels in the top left corner square that carry the full
// background color, which shrinks as the corner gets rounder.
static int filledCornerPixels(QWidget *widget, const QColor &fill)
{
    const QImage image = widget->grab().toImage();
    const int size = qMin(12, qMin(image.width(), image.height()));
    int count = 0;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            if (image.pixelColor(x, y) == fill)
                ++count;
        }
    }
    return count;
}

// The rounded corners of the message bubbles follow the chat scale.
void AcpClientTest::testChatPanelCornerRadiusScale()
{
    const qreal originalScale = ChatFontScale::scale();
    const QScopeGuard restoreScale([originalScale] { ChatFontScale::setScale(originalScale); });
    ChatFontScale::setScale(1.0);

    ChatPanel panel;
    panel.addUserMessage("Hello");

    QLabel *messageLabel = nullptr;
    const QList<QLabel *> labels = panel.messageView()->findChildren<QLabel *>();
    for (QLabel *label : labels) {
        if (label->text() == "Hello") {
            messageLabel = label;
            break;
        }
    }
    QVERIFY(messageLabel);
    QWidget *bubble = messageLabel->parentWidget();
    QVERIFY(bubble);
    // Only the background of the bubble is of interest here, and the text would
    // move around with the scale.
    messageLabel->hide();
    // A fixed size keeps the scale from changing the geometry as well, so the
    // corner is the only difference between the two renderings.
    bubble->setFixedSize(200, 60);

    const QColor fill = Utils::creatorColor(Utils::Theme::Token_Foreground_Default);
    const int roundedBySmallRadius = filledCornerPixels(bubble, fill);
    QVERIFY(roundedBySmallRadius > 0);

    ChatFontScale::setScale(2.0);

    QVERIFY(filledCornerPixels(bubble, fill) < roundedBySmallRadius);
}

// The chat carries its own context, so Qt Creator's zoom commands - and
// whatever shortcuts are configured for them - operate on the chat scale while
// the chat has the focus.
void AcpClientTest::testChatPanelZoomCommands()
{
    const qreal originalScale = ChatFontScale::scale();
    const QScopeGuard restoreScale([originalScale] { ChatFontScale::setScale(originalScale); });
    ChatFontScale::setScale(1.5);

    ChatPanel panel;
    const QList<Core::IContext *> contexts = Core::ICore::contextObjects(&panel);
    QVERIFY(Utils::anyOf(contexts, [](const Core::IContext *context) {
        return context->context().contains(Constants::C_ACP_CHAT);
    }));

    const auto chatAction = [](Utils::Id commandId) -> QAction * {
        Core::Command *command = Core::ActionManager::command(commandId);
        return command ? command->actionForContext(Constants::C_ACP_CHAT) : nullptr;
    };

    QAction *zoomIn = chatAction(Core::Constants::ZOOM_IN);
    QAction *zoomOut = chatAction(Core::Constants::ZOOM_OUT);
    QAction *resetZoom = chatAction(Core::Constants::ZOOM_RESET);
    QVERIFY(zoomIn);
    QVERIFY(zoomOut);
    QVERIFY(resetZoom);

    zoomIn->trigger();
    QCOMPARE(ChatFontScale::scale(), 1.6);
    zoomOut->trigger();
    QCOMPARE(ChatFontScale::scale(), 1.5);
    resetZoom->trigger();
    QCOMPARE(ChatFontScale::scale(), 1.0);
}

// Ctrl+wheel over the message view zooms the chat in ten percent steps.
void AcpClientTest::testChatPanelWheelZoom()
{
    const qreal originalScale = ChatFontScale::scale();
    const QScopeGuard restoreScale([originalScale] { ChatFontScale::setScale(originalScale); });
    ChatFontScale::setScale(1.0);

    ChatPanel panel;
    QWidget *viewport = panel.messageView()->viewport();

    QWheelEvent zoomIn({}, {}, {}, {0, 120}, Qt::NoButton, Qt::ControlModifier,
                       Qt::NoScrollPhase, false);
    QVERIFY(QCoreApplication::sendEvent(viewport, &zoomIn));
    QCOMPARE(ChatFontScale::scale(), 1.1);

    QWheelEvent zoomOut({}, {}, {}, {0, -120}, Qt::NoButton, Qt::ControlModifier,
                        Qt::NoScrollPhase, false);
    QVERIFY(QCoreApplication::sendEvent(viewport, &zoomOut));
    QCOMPARE(ChatFontScale::scale(), 1.0);
}

// The session mode is picked from the same button and popup as the model, so it
// names the mode in use instead of listing all modes in a combo box.
void AcpClientTest::testChatPanelModeSelector()
{
    ChatPanel panel;

    Utils::QtcButton *button = panel.findChild<Utils::QtcButton *>("modeSelector");
    QVERIFY(button);
    QVERIFY(button->isHidden());

    panel.setConfigOptions(
        {V2::SessionConfigOption()
             .configId("_v1_session_mode")
             .name("Mode")
             .category(V2::SessionConfigOptionCategory::mode)
             .additionalProperties("type", "select")
             .additionalProperties("currentValue", "code")
             .additionalProperties("options",
                                   QJsonArray{QJsonObject{{"value", "ask"}, {"name", "Ask"}},
                                              QJsonObject{{"value", "code"}, {"name", "Code"}}})});

    QVERIFY(!button->isHidden());
    QCOMPARE(button->text(), "Code");
    QVERIFY2(button->toolTip().contains("Code"), qPrintable(button->toolTip()));

    panel.clearConfigOptions();
    QVERIFY(button->isHidden());
}

// A model configuration option is presented next to the chat input, naming the
// model in use, instead of hiding in the configuration menu.
void AcpClientTest::testChatPanelModelSelector()
{
    ChatPanel panel;

    Utils::QtcButton *button = panel.findChild<Utils::QtcButton *>("modelSelector");
    QVERIFY(button);
    QVERIFY(button->isHidden());

    const V2::SessionConfigOption option
        = V2::SessionConfigOption()
              .configId("test.model")
              .name("Model")
              .category(V2::SessionConfigOptionCategory::model)
              .additionalProperties("type", "select")
              .additionalProperties("currentValue", "big")
              .additionalProperties("options",
                                    QJsonArray{QJsonObject{{"value", "small"}, {"name", "Small"}},
                                               QJsonObject{{"value", "big"}, {"name", "Big"}}});
    panel.setConfigOptions({option});

    QVERIFY(!button->isHidden());
    QCOMPARE(button->text(), "Big");
    QVERIFY2(button->toolTip().contains("Big"), qPrintable(button->toolTip()));

    panel.clearConfigOptions();
    QVERIFY(button->isHidden());
}

static QList<ConfigSelectEntry> modelEntries()
{
    return {{"anthropic/claude-sonnet", "Claude Sonnet", "Balanced", "Anthropic"},
            {"anthropic/claude-haiku", "Claude Haiku", "Fast", "Anthropic"},
            {"google/gemini-pro", "Gemini Pro", {}, "Google"},
            {"meta/llama-70b", "Llama 70B", {}, "Meta"}};
}

// The filter narrows the list down to the entries matching what was typed,
// matching the displayed name as well as the value and the description.
void AcpClientTest::testConfigSelectPopupFiltering()
{
    ConfigSelectPopup popup;
    popup.setEntries(modelEntries(), "google/gemini-pro");

    QCOMPARE_EQ(popup.visibleValues(),
             QStringList({"anthropic/claude-sonnet", "anthropic/claude-haiku",
                          "google/gemini-pro", "meta/llama-70b"}));

    popup.setFilter("haiku");
    QCOMPARE_EQ(popup.visibleValues(), QStringList({"anthropic/claude-haiku"}));

    // Matching is case insensitive and also considers the value, which is what
    // distinguishes the models of a router agent.
    popup.setFilter("META");
    QCOMPARE_EQ(popup.visibleValues(), QStringList({"meta/llama-70b"}));

    // The description is searched as well.
    popup.setFilter("Balanced");
    QCOMPARE_EQ(popup.visibleValues(), QStringList({"anthropic/claude-sonnet"}));

    popup.setFilter("notamodel");
    QVERIFY(popup.visibleValues().isEmpty());

    popup.setFilter({});
    QCOMPARE(popup.visibleValues().size(), 4);
}

// Favorites are repeated in a section on top of the full list, and take part in
// filtering like every other entry.
void AcpClientTest::testConfigSelectPopupFavorites()
{
    ConfigSelectPopup popup;
    popup.setEntries(modelEntries(), "google/gemini-pro");
    popup.setFavorites({"meta/llama-70b", "anthropic/claude-haiku"});

    // The favorites come first, in the order they were marked in, and the full
    // list still holds them in its own order.
    QCOMPARE_EQ(popup.visibleValues(),
             QStringList({"meta/llama-70b", "anthropic/claude-haiku",
                          "anthropic/claude-sonnet", "anthropic/claude-haiku",
                          "google/gemini-pro", "meta/llama-70b"}));

    popup.setFilter("gemini");
    QCOMPARE_EQ(popup.visibleValues(), QStringList({"google/gemini-pro"}));

    popup.setFilter("llama");
    QCOMPARE_EQ(popup.visibleValues(), QStringList({"meta/llama-70b", "meta/llama-70b"}));
}

// The list does not take the focus a click gives it, so that typing after a
// click in the list keeps filtering.
void AcpClientTest::testConfigSelectPopupKeepsFilterFocus()
{
    ConfigSelectPopup popup;
    popup.setEntries(modelEntries(), "google/gemini-pro");

    const auto *view = popup.findChild<QAbstractItemView *>();
    QVERIFY(view);
    QCOMPARE(view->focusPolicy(), Qt::NoFocus);
}

// An empty string is a valid value, and is chosen like any other.
void AcpClientTest::testConfigSelectPopupEmptyValue()
{
    ConfigSelectPopup popup;
    popup.setEntries({{{}, "Default", {}, {}}, {"big", "Big", {}, {}}}, {});
    QCOMPARE_EQ(popup.visibleValues(), QStringList({QString(), "big"}));

    QSignalSpy selected(&popup, &ConfigSelectPopup::valueSelected);
    auto *filter = popup.findChild<QLineEdit *>();
    QVERIFY(filter);
    QTest::keyClick(filter, Qt::Key_Return);
    QCOMPARE(selected.size(), 1);
    QCOMPARE(selected.at(0).at(0).toString(), QString());
}

// Escape closes the popup, even though a global shortcut is bound to it.
void AcpClientTest::testConfigSelectPopupOverridesEscapeShortcut()
{
    ConfigSelectPopup popup;
    popup.setEntries(modelEntries(), "google/gemini-pro");

    auto *filter = popup.findChild<QLineEdit *>();
    QVERIFY(filter);
    QKeyEvent override(QEvent::ShortcutOverride, Qt::Key_Escape, Qt::NoModifier);
    override.ignore();
    QCoreApplication::sendEvent(filter, &override);
    QVERIFY(override.isAccepted());
}

// An open picker follows the agent's update of its option, and closes when the
// option goes away, so that it cannot submit a value the agent no longer offers.
void AcpClientTest::testChatPanelSelectPopupFollowsOptions()
{
    const auto modelOption = [](const QStringList &values) {
        QJsonArray entries;
        for (const QString &value : values)
            entries.append(QJsonObject{{"value", value}, {"name", value}});
        return V2::SessionConfigOption()
            .configId("test.model")
            .name("Model")
            .category(V2::SessionConfigOptionCategory::model)
            .additionalProperties("type", "select")
            .additionalProperties("currentValue", values.first())
            .additionalProperties("options", entries);
    };

    ChatPanel panel;
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.setConfigOptions({modelOption({"small", "big"})});

    Utils::QtcButton *button = panel.findChild<Utils::QtcButton *>("modelSelector");
    QVERIFY(button);
    button->click();
    const QPointer<ConfigSelectPopup> popup = panel.findChild<ConfigSelectPopup *>();
    QVERIFY(popup);
    QVERIFY(popup->isVisible());
    QCOMPARE_EQ(popup->visibleValues(), QStringList({"small", "big"}));

    panel.setConfigOptions({modelOption({"small", "huge"})});
    QCOMPARE_EQ(popup->visibleValues(), QStringList({"small", "huge"}));

    panel.clearConfigOptions();
    QVERIFY(!popup || popup->isHidden());
    QTRY_VERIFY(!popup);
}

// A name is elided to the room the input row has left, so that it survives
// whole where the row is wide enough for it whatever the width of the UI font.
void AcpClientTest::testChatPanelSelectButtonElide()
{
    const QString name = "GPT-5 Codex High Reasoning Effort";
    const auto modelOptions = [](const QString &modelName) {
        return QList<V2::SessionConfigOption>{
            V2::SessionConfigOption()
                .configId("test.model")
                .name("Model")
                .category(V2::SessionConfigOptionCategory::model)
                .additionalProperties("type", "select")
                .additionalProperties("currentValue", "gpt-5-codex-high")
                .additionalProperties(
                    "options", QJsonArray{QJsonObject{{"value", "gpt-5-codex-high"},
                                                      {"name", modelName}}})};
    };

    ChatPanel panel;
    panel.resize(1000, 600);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    panel.setConfigOptions(modelOptions(name));

    Utils::QtcButton *button = panel.findChild<Utils::QtcButton *>("modelSelector");
    QVERIFY(button);
    QTRY_COMPARE(button->text(), name);

    panel.resize(240, 600);
    QTRY_VERIFY2(button->text() != name, qPrintable(button->text()));
    QVERIFY2(button->text().contains(QChar(0x2026)), qPrintable(button->text()));
    QVERIFY2(button->toolTip().contains(name), qPrintable(button->toolTip()));

    QHBoxLayout *row = Utils::findOrDefault(panel.findChildren<QHBoxLayout *>(),
                                            [button](QHBoxLayout *layout) {
                                                return layout->indexOf(button) >= 0;
                                            });
    QVERIFY(row);
    const auto preferredRowWidth = [row] {
        int width = 0;
        int items = 0;
        for (int i = 0; i < row->count(); ++i) {
            QLayoutItem *item = row->itemAt(i);
            if (item->isEmpty())
                continue;
            width += item->sizeHint().width();
            ++items;
        }
        return width + (items - 1) * row->spacing();
    };
    const auto rowWidth = [row] { return row->parentWidget()->contentsRect().width(); };

    // Well above the panel's minimum width, so that showing a control in the
    // row does not resize the panel, which would elide the name anew by itself.
    const int panelWidth = 600;
    const QString longName = QStringList(3, name).join(" / ");
    panel.resize(panelWidth, 600);
    panel.setConfigOptions(modelOptions(longName));
    QTRY_VERIFY2(button->toolTip().contains(longName), qPrintable(button->toolTip()));
    QVERIFY2(button->text() != longName, qPrintable(button->text()));
    QVERIFY2(preferredRowWidth() <= rowWidth(),
             qPrintable(QString("%1 > %2").arg(preferredRowWidth()).arg(rowWidth())));
    // Elided to the room the row has, not to less.
    const int slack = 2 * button->fontMetrics().maxWidth();
    QVERIFY2(rowWidth() - preferredRowWidth() < slack,
             qPrintable(QString("%1 - %2 >= %3")
                            .arg(rowWidth())
                            .arg(preferredRowWidth())
                            .arg(slack)));

    // A short mode name leaves the room it does not need to the model name.
    const QString modeName = "Agent";
    QList<V2::SessionConfigOption> options = modelOptions(longName);
    options.prepend(V2::SessionConfigOption()
                        .configId("test.mode")
                        .name("Mode")
                        .category(V2::SessionConfigOptionCategory::mode)
                        .additionalProperties("type", "select")
                        .additionalProperties("currentValue", "agent")
                        .additionalProperties(
                            "options",
                            QJsonArray{QJsonObject{{"value", "agent"}, {"name", modeName}}}));
    panel.setConfigOptions(options);
    Utils::QtcButton *modeButton = panel.findChild<Utils::QtcButton *>("modeSelector");
    QVERIFY(modeButton);
    QTRY_COMPARE(modeButton->text(), modeName);
    QVERIFY2(button->text() != longName, qPrintable(button->text()));
    QVERIFY2(preferredRowWidth() <= rowWidth(),
             qPrintable(QString("%1 > %2").arg(preferredRowWidth()).arg(rowWidth())));
    QVERIFY2(rowWidth() - preferredRowWidth() < slack,
             qPrintable(QString("%1 - %2 >= %3")
                            .arg(rowWidth())
                            .arg(preferredRowWidth())
                            .arg(slack)));

    // The commands button takes its room from the name.
    const QString textBeforeCommands = button->text();
    panel.updateAvailableCommands({V2::Command().name("plan").description("Plan")});
    QCOMPARE(panel.width(), panelWidth);
    QVERIFY2(button->text() != textBeforeCommands, qPrintable(button->text()));
    QVERIFY2(preferredRowWidth() <= rowWidth(),
             qPrintable(QString("%1 > %2").arg(preferredRowWidth()).arg(rowWidth())));
}

// The running tool title in a collapsed tool call group takes at most three
// lines, and all of its lines once the group is expanded.
void AcpClientTest::testMessageViewRunningToolTitleClamp()
{
    AcpMessageView view;
    view.resize(400, 800);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));

    QStringList lines;
    for (int i = 0; i < 12; ++i)
        lines << QString("line %1 of a long running tool command").arg(i);
    const QString title = lines.join('\n');
    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("tool-1")
                            .title(title)
                            .status(V2::ToolCallStatus::in_progress));

    QLabel *label = nullptr;
    QTRY_VERIFY((label = Utils::findOrDefault(view.findChildren<QLabel *>(), [&](QLabel *l) {
                     return l->wordWrap() && l->text() == title && l->isVisible()
                            && !qobject_cast<Utils::ElidingLabel *>(l);
                 })));

    CollapsibleFrame *group = nullptr;
    for (QWidget *w = label->parentWidget(); w && !group; w = w->parentWidget())
        group = qobject_cast<CollapsibleFrame *>(w);
    QVERIFY(group);
    QVERIFY(group->isCollapsed());

    const QMargins margins = label->contentsMargins();
    const int lineHeight = label->fontMetrics().height();
    const int clampedHeight = 3 * lineHeight + margins.top() + margins.bottom();
    QTRY_COMPARE(label->height(), clampedHeight);

    group->setCollapsed(false);
    const int fullHeight = label->QLabel::heightForWidth(label->width());
    QVERIFY2(fullHeight >= 12 * lineHeight, qPrintable(QString::number(fullHeight)));
    QTRY_COMPARE(label->height(), label->QLabel::heightForWidth(label->width()));

    group->setCollapsed(true);
    QTRY_COMPARE(label->height(), clampedHeight);

    // A token wider than the label is not broken, so the collapsed label
    // paints the same lines it measures, like the expanded one.
    const QString longTitle = "Read " + QString(500, 'x');
    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("tool-1")
                            .title(longTitle)
                            .status(V2::ToolCallStatus::in_progress));
    QTRY_COMPARE(label->text(), longTitle);
    QVERIFY(label->fontMetrics().horizontalAdvance(longTitle) > 3 * label->width());
    const int longTitleHeight = label->QLabel::heightForWidth(label->width());
    QVERIFY(longTitleHeight < clampedHeight);
    QTRY_COMPARE(label->height(), longTitleHeight);
    const QSize collapsedSize = label->size();
    const QImage collapsedImage = label->grab().toImage();

    group->setCollapsed(false);
    QTRY_COMPARE(label->size(), collapsedSize);
    QCOMPARE(label->grab().toImage(), collapsedImage);
}

// A terminal is shown inside the tool call that references it, whether its
// state arrives before or after the reference. A terminal no tool call
// references is shown on its own once the turn ends.
void AcpClientTest::testMessageViewTerminalInToolCall()
{
    AcpMessageView view;
    view.setPrompting(true);

    view.updateTerminal(V2::TerminalUpdate().terminalId("term-1").command("ls"));
    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("tool-1")
                            .title("Run ls")
                            .content(QList<V2::ToolCallContent>{
                                V2::Terminal().terminalId("term-1")}));
    view.updateToolCall(V2::ToolCallUpdate().toolCallId("tool-2").title("Run pwd"));
    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("tool-2")
                            .content(QList<V2::ToolCallContent>{
                                V2::Terminal().terminalId("term-2")}));
    view.updateTerminal(V2::TerminalUpdate().terminalId("term-2").command("pwd"));
    view.updateTerminal(V2::TerminalUpdate().terminalId("term-3").command("true"));

    const QList<ToolCallDetailWidget *> details = view.findChildren<ToolCallDetailWidget *>();
    QCOMPARE(details.size(), 2);
    const QList<QWidget *> terminals = view.findChildren<QWidget *>("terminal");
    QCOMPARE(terminals.size(), 3);
    QVERIFY(details.at(0)->isAncestorOf(terminals.at(0)));
    QVERIFY(details.at(1)->isAncestorOf(terminals.at(1)));
    QVERIFY(!terminals.at(2)->isVisibleTo(&view));

    view.setPrompting(false);
    QVERIFY(terminals.at(2)->isVisibleTo(&view));
    QVERIFY(!Utils::anyOf(details, [&](const ToolCallDetailWidget *detail) {
        return detail->isAncestorOf(terminals.at(2));
    }));

    // Outside a turn, as in replayed history or after a turn ended, a
    // terminal no tool call references is shown at the end of the replay or
    // before the next user message.
    view.updateTerminal(V2::TerminalUpdate().terminalId("term-4").command("make"));
    QWidget *replayed = view.findChildren<QWidget *>("terminal").last();
    QVERIFY(!replayed->isVisibleTo(&view));
    view.placeUnreferencedTerminals();
    QVERIFY(replayed->isVisibleTo(&view));

    view.updateTerminal(V2::TerminalUpdate().terminalId("term-5").command("late"));
    QWidget *late = view.findChildren<QWidget *>("terminal").last();
    QVERIFY(!late->isVisibleTo(&view));
    view.addUserMessage("next");
    QVERIFY(late->isVisibleTo(&view));
}

// Kinds are given as one character per segment: 'p' for prose, 'c' for code.
void AcpClientTest::testSplitCodeBlocks_data()
{
    QTest::addColumn<QString>("markdown");
    QTest::addColumn<QStringList>("texts");
    QTest::addColumn<QString>("kinds");

    QTest::newRow("prose only") << "Hello\nworld" << QStringList{"Hello\nworld\n"} << "p";
    QTest::newRow("prose, code, prose")
        << "Text\n```cpp\nint x;\n```\nMore"
        << QStringList{"Text\n", "```cpp\nint x;\n```\n", "More\n"} << "pcp";
    QTest::newRow("longer fence around backtick fence")
        << "````\n# README\n```bash\nmake\n```\n````"
        << QStringList{"````\n# README\n```bash\nmake\n```\n````\n"} << "c";
    QTest::newRow("tilde fence") << "~~~\ncode\n~~~" << QStringList{"~~~\ncode\n~~~\n"} << "c";
    QTest::newRow("backtick fence does not close tilde fence")
        << "~~~\n```\n~~~" << QStringList{"~~~\n```\n~~~\n"} << "c";
    QTest::newRow("indented fence") << "   ```\nx\n   ```" << QStringList{"   ```\nx\n   ```\n"}
                                    << "c";
    QTest::newRow("indented code is no fence") << "    ```\nx\n    ```"
                                               << QStringList{"    ```\nx\n    ```\n"} << "p";
    QTest::newRow("backtick in info string") << "``` `x` ```" << QStringList{"``` `x` ```\n"}
                                             << "p";
    QTest::newRow("unterminated") << "Text\n```\ncode" << QStringList{"Text\n", "```\ncode\n"}
                                  << "pc";
    QTest::newRow("closing fence with trailing text")
        << "```\na\n``` no\nb" << QStringList{"```\na\n``` no\nb\n"} << "c";
    QTest::newRow("whitespace-only segments dropped")
        << "\n```\nx\n```\n\n" << QStringList{"```\nx\n```\n"} << "c";
}

void AcpClientTest::testSplitCodeBlocks()
{
    QFETCH(QString, markdown);
    QFETCH(QStringList, texts);
    QFETCH(QString, kinds);

    const QList<MarkdownSegment> segments = splitCodeBlocks(markdown);
    QStringList actualTexts;
    QString actualKinds;
    for (const MarkdownSegment &segment : segments) {
        actualTexts.append(segment.text);
        actualKinds.append(segment.isCode ? QLatin1Char('c') : QLatin1Char('p'));
    }
    QCOMPARE(actualTexts, texts);
    QCOMPARE(actualKinds, kinds);
    QCOMPARE(isSingleCodeBlock(markdown), kinds == "c");
}

// A streamed agent message is split into prose and code block browsers; only
// the code block scrolls horizontally. Browsers of segments that keep their
// kind are reused when more text arrives.
void AcpClientTest::testMessageViewCodeBlockSegments()
{
    AcpMessageView view;
    view.appendAgentText("Text\n```");
    QTRY_COMPARE(view.findChildren<Utils::MarkdownBrowser *>().size(), 2);
    const QList<Utils::MarkdownBrowser *> streamed = view.findChildren<Utils::MarkdownBrowser *>();
    const QPointer<Utils::MarkdownBrowser> prose = streamed.at(0);
    const QPointer<Utils::MarkdownBrowser> code = streamed.at(1);

    view.appendAgentText("cpp\nint x;\n```\nMore");
    view.finishAgentMessage();

    const QList<Utils::MarkdownBrowser *> browsers = view.findChildren<Utils::MarkdownBrowser *>();
    QCOMPARE(browsers.size(), 3);
    QCOMPARE(browsers.at(0), prose.data());
    QCOMPARE(browsers.at(1), code.data());
    QCOMPARE(browsers.at(0)->lineWrapMode(), QTextEdit::WidgetWidth);
    QCOMPARE(browsers.at(1)->lineWrapMode(), QTextEdit::NoWrap);
    QCOMPARE(browsers.at(2)->lineWrapMode(), QTextEdit::WidgetWidth);
    QVERIFY(browsers.at(1)->toPlainText().contains("int x;"));
}

// --- Tier 5 ------------------------------------------------------------------

static QAbstractButton *buttonWithText(const QWidget *parent, const QString &text)
{
    const QList<QAbstractButton *> buttons = parent->findChildren<QAbstractButton *>();
    return Utils::findOrDefault(buttons, [&text](const QAbstractButton *button) {
        return button->text() == text;
    });
}


static bool licenseCheckerEnabled()
{
    const ExtensionSystem::PluginSpec *spec
        = ExtensionSystem::PluginManager::specById("licensechecker");
    return spec && spec->isEffectivelyEnabled();
}

// The terms show the shipped text, and cannot be accepted before the confirmation is
// checked. Accepting stores the acceptance and reports it.
void AcpClientTest::testTermsWidget()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(false);

    AcpTermsWidget termsWidget;
    termsWidget.resize(600, 800);
    termsWidget.layout()->activate();
    bool accepted = false;
    connect(&termsWidget, &AcpTermsWidget::accepted, this, [&accepted] { accepted = true; });

    auto *terms = termsWidget.findChild<QTextBrowser *>();
    QVERIFY(terms);
    QVERIFY(terms->toPlainText().contains("Appendix for Qt AI Services"));

    QAbstractButton *acceptButton = buttonWithText(&termsWidget, Tr::tr("Accept"));
    QVERIFY(acceptButton);
    QVERIFY(!acceptButton->isEnabled());

    acceptButton->click();
    QVERIFY(!accepted);
    QVERIFY(!acpTermsAccepted());

    auto *confirmation = termsWidget.findChild<QCheckBox *>("acpConfirmTermsCheckBox");
    QVERIFY(confirmation);
    QVERIFY(!confirmation->accessibleName().isEmpty());
    QVERIFY(confirmation->accessibleDescription().contains("I confirm that I have reviewed"));

    // Clicking the confirmation text must toggle the box, not just the box itself.
    auto *confirmationLabel = termsWidget.findChild<QLabel *>("acpConfirmTermsLabel");
    QVERIFY(confirmationLabel);
    QVERIFY(!confirmationLabel->rect().isEmpty());
    const QPointF center = confirmationLabel->rect().center();
    QMouseEvent press(QEvent::MouseButtonPress, center, center,
                      Qt::LeftButton, Qt::LeftButton, {});
    QMouseEvent release(QEvent::MouseButtonRelease, center, center,
                        Qt::LeftButton, Qt::LeftButton, {});
    QVERIFY(QCoreApplication::sendEvent(confirmationLabel, &press));
    QVERIFY(QCoreApplication::sendEvent(confirmationLabel, &release));
    QVERIFY(confirmation->isChecked());
    QVERIFY(acceptButton->isEnabled());

    acceptButton->click();
    QVERIFY(accepted);
    QVERIFY(acpTermsAccepted());
}

// While the terms and conditions are not accepted, the chat widget shows them instead of a
// chat and creates no chat tab. Accepting them swaps in exactly one chat.
void AcpClientTest::testChatWidgetTermsGate()
{
    if (!licenseCheckerEnabled())
        QSKIP("The terms only apply with the licensechecker plugin installed and enabled.");

    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(false);
    QVERIFY(acpTermsPending());

    AcpChatWidget widget;
    QCOMPARE(widget.findChildren<AcpChatTab *>().size(), 0);

    const QList<AcpTermsWidget *> termsWidgets = widget.findChildren<AcpTermsWidget *>();
    QCOMPARE(termsWidgets.size(), 1);
    AcpTermsWidget *termsWidget = termsWidgets.first();
    QVERIFY(termsWidget->isVisibleTo(&widget));

    QAbstractButton *addButton = widget.findChild<QAbstractButton *>("newChatButton");
    QVERIFY(addButton);
    QVERIFY(!addButton->isEnabled());

    auto *confirmation = termsWidget->findChild<QCheckBox *>("acpConfirmTermsCheckBox");
    QVERIFY(confirmation);
    confirmation->setChecked(true);

    QAbstractButton *acceptButton = buttonWithText(termsWidget, Tr::tr("Accept"));
    QVERIFY(acceptButton);
    acceptButton->click();

    QVERIFY(!acpTermsPending());
    QCOMPARE(widget.findChildren<AcpChatTab *>().size(), 1);
    QVERIFY(!termsWidget->isVisibleTo(&widget));
    QVERIFY(addButton->isEnabled());
}

// The switcher in the tool bar shows the state of a session that runs or waits
// for the user, and the icon of the server otherwise. It does not spell out the
// state, but shows the workspace after the name and an arrow after that.
void AcpClientTest::testSessionSwitcherButton()
{
    QPixmap serverPixmap(16, 16);
    serverPixmap.fill(Qt::red);
    const QIcon serverIcon(serverPixmap);
    QPixmap runningPixmap(16, 16);
    runningPixmap.fill(Qt::blue);
    const QIcon runningIcon(runningPixmap);

    SessionSwitcherButton button;
    QVERIFY(button.isCheckable());
    for (SessionActivity activity : {SessionActivity::None, SessionActivity::Idle}) {
        button.setEntry({"Agent", "/path", activity, serverIcon}, runningIcon);
        QCOMPARE(button.icon().cacheKey(), serverIcon.cacheKey());
    }
    button.setEntry({"Agent", "/path", SessionActivity::Running, serverIcon}, runningIcon);
    QCOMPARE(button.icon().cacheKey(), runningIcon.cacheKey());
    button.setEntry({"Agent", "/path", SessionActivity::InputRequired, serverIcon}, runningIcon);
    QVERIFY(!button.icon().isNull());
    QVERIFY(button.icon().cacheKey() != serverIcon.cacheKey());
    QVERIFY(button.accessibleName().contains(
        sessionActivityText(SessionActivity::InputRequired)));
    QVERIFY(button.toolTip().contains("/path"));

    const auto render = [&](const SessionEntry &entry, bool checked = false) {
        button.setEntry(entry, runningIcon);
        button.setChecked(checked);
        button.resize(button.sizeHint());
        return button.grab().toImage();
    };

    // Without the state in text, two states with the same icon look the same.
    QCOMPARE(render({"Agent", "/path", SessionActivity::None, serverIcon}),
             render({"Agent", "/path", SessionActivity::Idle, serverIcon}));

    // The workspace makes the button wider.
    render({"Agent", {}, SessionActivity::Idle, serverIcon});
    const int withoutPath = button.width();
    render({"Agent", "/some/where", SessionActivity::Idle, serverIcon});
    QVERIFY(button.width() > withoutPath);

    // The arrow follows the text: in a wider button, the rest stays empty.
    button.resize(button.sizeHint().width() + 100, button.sizeHint().height());
    const QImage wide = button.grab().toImage();
    const qreal dpr = wide.devicePixelRatio();
    const QImage rest = wide.copy(QRect(QPoint(qRound((button.sizeHint().width() + 10) * dpr), 0),
                                        QPoint(wide.width() - 1, wide.height() - 1)));
    QImage empty(rest.size(), rest.format());
    empty.fill(rest.pixelColor(rest.width() - 1, rest.height() - 1));
    QCOMPARE(rest, empty);

    // A titled session shows its title in place of the agent name, which
    // moves to the tool tip.
    const SessionEntry titled{"Agent", "/path", SessionActivity::Idle, serverIcon, "Fix the bug"};
    QCOMPARE(sessionEntryName(titled), "Fix the bug");
    button.setEntry(titled, runningIcon);
    QVERIFY(button.accessibleName().startsWith("Fix the bug"));
    QVERIFY(button.toolTip().contains("Agent"));
    QVERIFY(button.toolTip().contains("/path"));
    QVERIFY(render(titled) != render({"Agent", "/path", SessionActivity::Idle, serverIcon}));
}

// The button in the tool bar shows the current chat and opens the list of all
// chats below it. The list follows state changes, and picking a chat from it
// switches to that chat and closes the list.
void AcpClientTest::testChatWidgetOverview()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    AcpChatWidget widget;
    auto *overview = widget.findChild<AgentOverview *>();
    QVERIFY(overview);
    auto *switcher = widget.findChild<SessionSwitcherButton *>();
    QVERIFY(switcher);
    QAbstractButton *addButton = widget.findChild<QAbstractButton *>("newChatButton");
    QVERIFY(addButton);
    QVERIFY(!addButton->toolTip().isEmpty());

    addButton->click();
    const QList<AcpChatTab *> tabs = widget.findChildren<AcpChatTab *>();
    QCOMPARE(tabs.size(), 2);
    auto *stack = qobject_cast<QStackedWidget *>(tabs.at(0)->parentWidget());
    QVERIFY(stack);
    QCOMPARE(stack->currentWidget(), tabs.at(1));
    QCOMPARE(switcher->entry().agentName, tabs.at(1)->agentName());
    QCOMPARE(switcher->entry().activity, SessionActivity::None);

    // The list sits above the chat, in the same column.
    QCOMPARE(overview->parentWidget(), stack->parentWidget());

    QVERIFY(overview->isHidden());
    switcher->click();
    QVERIFY(switcher->isChecked());
    QVERIFY(!overview->isHidden());
    QVERIFY(!stack->isHidden());
    QCOMPARE(overview->entryButtons().size(), 2);
    QVERIFY(overview->entryButtons().at(1)->isChecked());
    QVERIFY(overview->entryButtons().at(0)->toolTip().contains(
        sessionActivityText(SessionActivity::None)));

    auto *panel = tabs.at(0)->findChild<ChatPanel *>();
    QVERIFY(panel);
    auto *indicator = widget.findChild<RunningIndicator *>();
    QVERIFY(indicator);
    QVERIFY(!indicator->isActive());
    panel->setPrompting(true);
    QCOMPARE(tabs.at(0)->activity(), SessionActivity::Running);
    QVERIFY(indicator->isActive());
    QVERIFY(overview->entryButtons().at(0)->toolTip().contains(
        sessionActivityText(SessionActivity::Running)));
    // The switcher shows the current chat, which is not the running one.
    QVERIFY(switcher->toolTip().contains(sessionActivityText(SessionActivity::None)));
    QVERIFY(switcher->icon().cacheKey() != indicator->icon().cacheKey());

    panel->addPermissionRequest(
        QJsonValue(41),
        V2::RequestPermissionRequest().sessionId("session-1").title("Test tool").addOption(
            V2::PermissionOption()
                .optionId("allow")
                .name("Allow")
                .kind(V2::PermissionOptionKind::allow_once)));
    QCOMPARE(tabs.at(0)->activity(), SessionActivity::InputRequired);
    QVERIFY(!indicator->isActive());
    QVERIFY(overview->entryButtons().at(0)->toolTip().contains(
        sessionActivityText(SessionActivity::InputRequired)));
    QVERIFY(overview->entryButtons().at(0)->accessibleName().contains(
        sessionActivityText(SessionActivity::InputRequired)));

    // Picking a chat switches to it and keeps the list open.
    overview->entryButtons().at(0)->click();
    QCOMPARE(stack->currentWidget(), tabs.at(0));
    QVERIFY(switcher->toolTip().contains(sessionActivityText(SessionActivity::InputRequired)));
    QCOMPARE(switcher->entry().activity, SessionActivity::InputRequired);
    QVERIFY(switcher->accessibleName().contains(
        sessionActivityText(SessionActivity::InputRequired)));
    QVERIFY(switcher->isChecked());
    QVERIFY(!overview->isHidden());

    // A new chat closes the list.
    addButton->click();
    QVERIFY(overview->isHidden());
    QVERIFY(!switcher->isChecked());
    QCOMPARE(overview->entryButtons().size(), 3);
    QVERIFY(overview->entryButtons().at(2)->isChecked());

    // Closing an entry closes its chat and keeps the list open.
    switcher->click();
    QPointer<AcpChatTab> closedTab = tabs.at(1);
    overview->entryButtons().at(1)->findChild<QAbstractButton *>("closeChatButton")->click();
    QVERIFY(!closedTab);
    QCOMPARE(stack->count(), 2);
    QCOMPARE(overview->entryButtons().size(), 2);
    QCOMPARE(stack->widget(0), tabs.at(0));
    QVERIFY(!overview->isHidden());

    // Escape closes the list.
    QTest::keyClick(overview->entryButtons().at(0), Qt::Key_Escape);
    QVERIFY(overview->isHidden());
    QVERIFY(!switcher->isChecked());

    switcher->click();
    QVERIFY(!overview->isHidden());
    switcher->click();
    QVERIFY(overview->isHidden());
    QVERIFY(!stack->isHidden());
}

// The title an agent reports for its session names the chat in the switcher
// and in the list, until the agent clears it again.
void AcpClientTest::testChatWidgetSessionTitle()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    AcpChatWidget widget;
    const QList<AcpChatTab *> tabs = widget.findChildren<AcpChatTab *>();
    QCOMPARE(tabs.size(), 1);
    AcpChatTab *tab = tabs.first();
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    auto *switcher = widget.findChild<SessionSwitcherButton *>();
    QVERIFY(switcher);
    auto *overview = widget.findChild<AgentOverview *>();
    QVERIFY(overview);
    QVERIFY(switcher->entry().sessionTitle.isEmpty());

    const auto sendTitle = [controller](const QJsonValue &title) {
        const auto update = V2::fromJson<V2::SessionUpdate>(
            QJsonObject{{"sessionUpdate", "session_info_update"}, {"title", title}});
        QVERIFY(update);
        emit controller->sessionUpdate("session", *update);
    };

    sendTitle("Fix the bug");
    QCOMPARE(tab->sessionTitle(), "Fix the bug");
    QCOMPARE(switcher->entry().sessionTitle, "Fix the bug");
    QCOMPARE(sessionEntryName(switcher->entry()), "Fix the bug");
    QCOMPARE(overview->entryButtons().size(), 1);
    QVERIFY(overview->entryButtons().first()->accessibleName().startsWith("Fix the bug"));

    // An update without a title leaves it alone.
    const auto noTitle = V2::fromJson<V2::SessionUpdate>(
        QJsonObject{{"sessionUpdate", "session_info_update"},
                    {"updatedAt", "2026-01-01T00:00:00Z"}});
    QVERIFY(noTitle);
    emit controller->sessionUpdate("session", *noTitle);
    QCOMPARE(switcher->entry().sessionTitle, "Fix the bug");

    // A long title does not widen the chat pane: the switcher can still get
    // as narrow as with the agent name and elides the title.
    sendTitle(QJsonValue::Null);
    const int minimumWidth = switcher->minimumSizeHint().width();
    const int preferredWidth = switcher->sizeHint().width();
    sendTitle(QString(200, 'x'));
    QCOMPARE(switcher->minimumSizeHint().width(), minimumWidth);
    QVERIFY(switcher->sizeHint().width() > preferredWidth);

    // Agents often take the first prompt as title, which may span lines.
    // Only its first line names the chat.
    sendTitle("\n  review abc  \r\nThe current editor in Qt Creator");
    QCOMPARE(sessionEntryName(switcher->entry()), "review abc");
    QVERIFY(overview->entryButtons().first()->accessibleName().startsWith("review abc ("));

    sendTitle(QJsonValue::Null);
    QVERIFY(tab->sessionTitle().isEmpty());
    QCOMPARE(sessionEntryName(switcher->entry()), tab->agentName());
    QVERIFY(overview->entryButtons().first()->accessibleName().startsWith(tab->agentName()));
}

// A chat without a server shows no server icon, neither in the switcher nor
// in the list.
void AcpClientTest::testChatWidgetServerIconClearedOnDisconnect()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    AcpSettings::ServerInfo info = ControllerFixture::serverInfo({});
    if (QTest::currentTestFailed())
        return;
    const Utils::TemporaryDirectory iconDir("acpclient-icon");
    const Utils::FilePath iconFile = iconDir.filePath("icon.svg");
    QVERIFY(iconFile.writeFileContents(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\">"
        "<rect width=\"16\" height=\"16\" fill=\"currentColor\"/></svg>"));
    info.iconUrl = iconFile.toUrl().toString();

    AcpChatWidget widget;
    const QList<AcpChatTab *> tabs = widget.findChildren<AcpChatTab *>();
    QCOMPARE(tabs.size(), 1);
    AcpChatTab *tab = tabs.first();
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    auto *switcher = widget.findChild<SessionSwitcherButton *>();
    QVERIFY(switcher);

    controller->connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(!tab->serverIcon().isNull(), 15000);
    QTRY_VERIFY(!switcher->entry().serverIcon.isNull());

    controller->disconnectFromServer();
    QVERIFY(tab->serverIcon().isNull());
    QVERIFY(switcher->entry().serverIcon.isNull());
    QVERIFY(switcher->icon().isNull());
}

// The commands an agent reports in its session/new response reach the chat
// panel's commands button.
void AcpClientTest::testChatTabResponseCommands()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo(
        {"--protocol-version", "2", "--available-commands"});
    if (QTest::currentTestFailed())
        return;

    AcpChatWidget widget;
    auto *tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    QAbstractButton *commandsButton = Utils::findOrDefault(
        tab->findChildren<QAbstractButton *>(), [](const QAbstractButton *button) {
            return button->toolTip() == Tr::tr("Insert Command");
        });
    QVERIFY(commandsButton);
    QVERIFY(commandsButton->isHidden());

    QSignalSpy created(controller, &AcpChatController::sessionCreated);
    controller->connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(controller->isInitialized(), 15000);
    controller->createNewSession();
    QTRY_COMPARE(created.count(), 1);
    QVERIFY(!commandsButton->isHidden());
}

// A due task is handed out once, however often it came due while waiting,
// and a task that does not repeat is gone once handed out.
void AcpClientTest::testScheduledTaskManager()
{
    using namespace std::chrono_literals;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);
    const QString chatId = "test-chat-manager";
    QVERIFY(!manager->addTask(chatId, {}, "prompt", 1min, true));
    manager->registerChat(chatId);
    const QScopeGuard unregister([manager, chatId] { manager->unregisterChat(chatId); });

    QVERIFY(!manager->addTask(chatId, {}, "  ", 1min, true));
    QVERIFY(!manager->addTask(chatId, {}, "prompt", 0ms, true));

    QSignalSpy due(manager, &ScheduledTaskManager::taskDue);
    const Utils::Result<ScheduledTask> repeating
        = manager->addTask(chatId, {}, "Check the build\nand report", 20ms, true);
    QVERIFY(repeating);
    QCOMPARE(repeating->title, "Check the build");
    QTRY_VERIFY(due.count() >= 2);
    QVERIFY(manager->task(repeating->id)->due);
    const std::optional<ScheduledTask> taken = manager->takeDueTask(chatId);
    QVERIFY(taken);
    QCOMPARE(taken->id, repeating->id);
    QCOMPARE(taken->runCount, 1);
    QVERIFY(!manager->takeDueTask(chatId));
    QVERIFY(manager->cancelTask(repeating->id));
    QVERIFY(!manager->task(repeating->id));

    const Utils::Result<ScheduledTask> once
        = manager->addTask(chatId, "Drink", "Remind the user to drink.", 1h, false);
    QVERIFY(once);
    QVERIFY(manager->runNow(once->id));
    const std::optional<ScheduledTask> onceTaken = manager->takeDueTask(chatId);
    QVERIFY(onceTaken);
    QCOMPARE(ScheduledTaskManager::promptText(*onceTaken),
             QString("Scheduled task \"Drink\" (%1, once):\nRemind the user to drink.")
                 .arg(onceTaken->id));

    // The agent reads the header, in English whatever the user's language.
    ScheduledTask header;
    header.id = "task-7";
    header.title = "Drink";
    header.prompt = "Remind the user.";
    header.repeat = true;
    header.runCount = 3;
    header.interval = 1min;
    QCOMPARE(ScheduledTaskManager::promptText(header),
             "Scheduled task \"Drink\" (task-7, every minute, run 3):\nRemind the user.");
    header.interval = 90min;
    QVERIFY(ScheduledTaskManager::promptText(header).contains("(task-7, every 90 minutes, run 3)"));
    header.interval = 2h;
    QVERIFY(ScheduledTaskManager::promptText(header).contains("(task-7, every 2 hours, run 3)"));
    QVERIFY(!manager->task(once->id));

    for (int i = 0; i < ScheduledTaskManager::MaxTasksPerChat; ++i)
        QVERIFY(manager->addTask(chatId, {}, "prompt", 1h, true));
    QVERIFY(!manager->addTask(chatId, {}, "prompt", 1h, true));
    manager->cancelTasksOf(chatId);
    QVERIFY(manager->tasks(chatId).isEmpty());
}

static Utils::Result<QJsonObject> callScheduledTaskTool(const QString &name,
                                                        const QJsonObject &arguments,
                                                        const QString &chatId)
{
    QMap<QByteArray, QByteArray> headers;
    if (!chatId.isEmpty())
        headers.insert(QByteArray(Constants::CHAT_ID_HEADER).toLower(), chatId.toUtf8());
    std::optional<Utils::Result<Mcp::Schema::CallToolResult>> answer;
    Mcp::ToolRegistry::callToolForTests(
        name,
        Mcp::Schema::CallToolRequestParams().name(name).arguments(arguments),
        [&answer](const Utils::Result<Mcp::Schema::CallToolResult> &result) { answer = result; },
        headers);
    if (!answer)
        return Utils::ResultError(QString("no answer"));
    if (!*answer)
        return Utils::ResultError(answer->error());
    QJsonObject content;
    if (const auto structured = (*answer)->structuredContent()) {
        for (auto it = structured->cbegin(); it != structured->cend(); ++it)
            content.insert(it.key(), it.value());
    }
    return content;
}

// The tools act on the chat that the request header names, and refuse
// clients that are not a chat.
void AcpClientTest::testScheduledTaskTools()
{
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);
    const QString chatId = "test-chat-tools";
    const QString otherChatId = "test-chat-tools-other";
    manager->registerChat(chatId);
    manager->registerChat(otherChatId);
    const QScopeGuard unregister([manager, chatId, otherChatId] {
        manager->unregisterChat(chatId);
        manager->unregisterChat(otherChatId);
    });

    const QJsonObject args{{"prompt", "Remind the user to drink."}, {"interval_minutes", 10}};
    // Agents bring schedulers of their own, which post nothing into the chat.
    // Only the chat's own agent is told to prefer the tools: no other client
    // can use them.
    const auto mentionsTools = [](const QString &paragraph) {
        return paragraph.contains("scheduled_task_create") && paragraph.contains("CronCreate")
               && paragraph.contains("automation");
    };
    const auto chatHeader = [&chatId](const QByteArray &name) {
        return name.compare(Constants::CHAT_ID_HEADER, Qt::CaseInsensitive) == 0
                   ? chatId.toUtf8()
                   : QByteArray();
    };
    QVERIFY(Utils::anyOf(Mcp::ToolRegistry::instructions(chatHeader), mentionsTools));
    QVERIFY(!Utils::anyOf(Mcp::ToolRegistry::instructions([](const QByteArray &) {
        return QByteArray();
    }), mentionsTools));
    // Nor while the user has disabled the tool.
    {
        const QScopeGuard enableAgain(
            [] { Mcp::ToolRegistry::enableTool("scheduled_task_create", true); });
        Mcp::ToolRegistry::enableTool("scheduled_task_create", false);
        QVERIFY(!Utils::anyOf(Mcp::ToolRegistry::instructions(chatHeader), mentionsTools));
    }

    const auto refusal = [&args](const QString &callerChatId) {
        const Utils::Result<QJsonObject> result
            = callScheduledTaskTool("scheduled_task_create", args, callerChatId);
        return result ? QString() : result.error();
    };
    QVERIFY2(refusal({}).contains("This connection does not identify such a chat."),
             qPrintable(refusal({})));
    QVERIFY(refusal("no-such-chat").contains("This connection does not identify such a chat."));
    for (const double minutes : {0.5, 10081.0}) {
        const Utils::Result<QJsonObject> outOfRange = callScheduledTaskTool(
            "scheduled_task_create", {{"prompt", "x"}, {"interval_minutes", minutes}}, chatId);
        QVERIFY(!outOfRange);
        QVERIFY2(outOfRange.error().startsWith("interval_minutes must be between 1 and 10080"),
                 qPrintable(outOfRange.error()));
    }
    const Utils::Result<QJsonObject> blank = callScheduledTaskTool(
        "scheduled_task_create", {{"prompt", "   "}, {"interval_minutes", 10}}, chatId);
    QVERIFY(!blank);
    QCOMPARE(blank.error(), "The task has no prompt.");
    QVERIFY(manager->tasks(chatId).isEmpty());

    const Utils::Result<QJsonObject> created
        = callScheduledTaskTool("scheduled_task_create", args, chatId);
    QVERIFY2(created, qPrintable(created ? QString() : created.error()));
    const QJsonObject task = created->value("task").toObject();
    const QString id = task.value("id").toString();
    QVERIFY(!id.isEmpty());
    QCOMPARE(task.value("interval_minutes").toDouble(), 10.0);
    QCOMPARE(task.value("repeat").toBool(), true);
    QCOMPARE(manager->tasks(chatId).size(), 1);
    QCOMPARE(manager->tasks(chatId).first().interval, std::chrono::minutes(10));

    const Utils::Result<QJsonObject> listed
        = callScheduledTaskTool("scheduled_task_list", {}, chatId);
    QVERIFY(listed);
    QCOMPARE(listed->value("tasks").toArray().size(), 1);
    const Utils::Result<QJsonObject> otherListed
        = callScheduledTaskTool("scheduled_task_list", {}, otherChatId);
    QVERIFY(otherListed);
    QCOMPARE(otherListed->value("tasks").toArray().size(), 0);

    QVERIFY(!callScheduledTaskTool("scheduled_task_cancel", {{"id", id}}, otherChatId));
    QCOMPARE(manager->tasks(chatId).size(), 1);
    QVERIFY(callScheduledTaskTool("scheduled_task_cancel", {{"id", id}}, chatId));
    QVERIFY(manager->tasks(chatId).isEmpty());

    // A title is one short line. Times carry their offset from UTC.
    const QJsonObject titledArgs{{"prompt", "x"},
                                 {"interval_minutes", 10},
                                 {"repeat", false},
                                 {"title", QString("Check\tthe build\nand " + QString(80, 'x'))}};
    const Utils::Result<QJsonObject> titled
        = callScheduledTaskTool("scheduled_task_create", titledArgs, chatId);
    QVERIFY(titled);
    const QJsonObject titledTask = titled->value("task").toObject();
    const QString title = titledTask.value("title").toString();
    QCOMPARE(title.size(), ScheduledTaskManager::MaxTitleLength);
    QVERIFY2(title.startsWith("Check the build and xxx"), qPrintable(title));
    QCOMPARE(titledTask.value("repeat").toBool(), false);
    const QString nextRun = titledTask.value("next_run").toString();
    QVERIFY2(QRegularExpression("(Z|[+-]\\d\\d:\\d\\d)$").match(nextRun).hasMatch(),
             qPrintable(nextRun));
    manager->cancelTasksOf(chatId);
}

// The button's dial follows the task that comes due next, and is full while
// a task waits for the agent.
void AcpClientTest::testScheduledTasksButtonDial()
{
    using namespace std::chrono_literals;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);
    const QString chatId = "test-chat-dial";
    manager->registerChat(chatId);
    const QScopeGuard unregister([manager, chatId] { manager->unregisterChat(chatId); });

    QWidget hiddenParent;
    ScheduledTasksButton button(chatId, &hiddenParent);
    QCOMPARE(button.progress(), 0.0);
    QVERIFY(manager->addTask(chatId, {}, "Far away", 1h, true));
    const Utils::Result<ScheduledTask> soon = manager->addTask(chatId, {}, "Soon", 6s, true);
    QVERIFY(soon);
    QVERIFY(button.progress() < 0.5);
    const qint64 iconAtStart = button.icon().cacheKey();
    // The hour-long task would barely move the dial; the soon one fills it.
    // That holds only while it is not due yet: a due task fills the dial anyway.
    QTRY_VERIFY(button.progress() > 0.5);
    QVERIFY(!manager->nextDueTask(chatId));
    QVERIFY(button.progress() < 1.0);
    QVERIFY(button.icon().cacheKey() != iconAtStart);
    QVERIFY2(button.toolTip().contains("\"Soon\", next run"), qPrintable(button.toolTip()));

    QVERIFY(manager->runNow(soon->id));
    QCOMPARE(button.progress(), 1.0);
}

// Each opening of the menu rebuilds the per-task submenus, and leaves none of
// the earlier ones behind.
void AcpClientTest::testScheduledTasksButtonMenu()
{
    using namespace std::chrono_literals;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);
    const QString chatId = "test-chat-menu";
    manager->registerChat(chatId);
    const QScopeGuard unregister([manager, chatId] { manager->unregisterChat(chatId); });

    QWidget hiddenParent;
    ScheduledTasksButton button(chatId, &hiddenParent);
    QVERIFY(manager->addTask(chatId, "First", "First task.", 1h, true));
    QVERIFY(manager->addTask(chatId, "Second", "Second task.", 2h, true));
    QMenu *menu = button.menu();
    QVERIFY(menu);
    const auto taskMenus = [menu] {
        return menu->findChildren<QMenu *>(Qt::FindDirectChildrenOnly);
    };
    for (int opening = 0; opening < 3; ++opening) {
        emit menu->aboutToShow();
        QCOMPARE(taskMenus().size(), 2);
    }
    QVERIFY(taskMenus().at(0)->title().startsWith("First"));
    QVERIFY(taskMenus().at(1)->title().startsWith("Second"));

    // An agent's '&' is text, not a mnemonic.
    QVERIFY(manager->addTask(chatId, "Build & test", "Run build & tests.\nThen report.", 3h, true));
    emit menu->aboutToShow();
    QCOMPARE(taskMenus().size(), 3);
    QVERIFY2(taskMenus().at(2)->title().startsWith("Build && test - "),
             qPrintable(taskMenus().at(2)->title()));
    const QList<QAction *> actions = taskMenus().at(2)->actions();
    QVERIFY(!actions.isEmpty());
    QCOMPARE(actions.first()->text(), "Run build && tests.");
}

// The tasks the user runs go first, in the order they were run, then those
// that came due by themselves. The tool bar names the one that goes next.
void AcpClientTest::testScheduledTaskRunNowOrder()
{
    using namespace std::chrono_literals;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);
    const QString chatId = "test-chat-order";
    manager->registerChat(chatId);
    const QScopeGuard unregister([manager, chatId] { manager->unregisterChat(chatId); });
    QWidget hiddenParent;
    ScheduledTasksButton button(chatId, &hiddenParent);

    const Utils::Result<ScheduledTask> queued = manager->addTask(chatId, "Queued", "Q", 1s, false);
    QVERIFY(queued);
    QTRY_VERIFY(manager->task(queued->id) && manager->task(queued->id)->due);
    const Utils::Result<ScheduledTask> first = manager->addTask(chatId, "First", "F", 1h, false);
    QVERIFY(first);
    const Utils::Result<ScheduledTask> second = manager->addTask(chatId, "Second", "S", 1h, false);
    QVERIFY(second);
    QVERIFY(button.toolTip().contains("Next: \"Queued\""));

    QVERIFY(manager->runNow(first->id));
    QVERIFY(manager->runNow(second->id));
    const auto idOf = [](const std::optional<ScheduledTask> &task) {
        return task ? task->id : QString();
    };
    QCOMPARE(idOf(manager->nextDueTask(chatId)), first->id);
    QVERIFY2(button.toolTip().contains("Next: \"First\""), qPrintable(button.toolTip()));

    QCOMPARE(idOf(manager->takeDueTask(chatId)), first->id);
    QCOMPARE(idOf(manager->takeDueTask(chatId)), second->id);
    QCOMPARE(idOf(manager->takeDueTask(chatId)), queued->id);
    QVERIFY(!manager->takeDueTask(chatId));
}

// Only Qt Creator's own MCP server learns which chat is calling.
void AcpClientTest::testScheduledTaskHeaderOnlyForBuiltinServer()
{
    const QList<Core::McpManager::ServerInfo> servers{
        {Core::McpManager::BuiltinServerId, "Qt Creator builtin",
         Core::McpManager::Streamable_Http, QUrl("http://127.0.0.1:1"),
         {"Authorization: Bearer secret"}, {}},
        {"other", "Other", Core::McpManager::Streamable_Http, QUrl("http://127.0.0.1:2"), {}, {}},
    };
    const QJsonArray json = AcpChatController::mcpServersJson(servers, "the-chat");
    QCOMPARE(json.size(), 2);
    const auto headerValue = [](const QJsonValue &server, const QString &name) {
        for (const QJsonValue &header : server.toObject().value("headers").toArray()) {
            if (header.toObject().value("name").toString() == name)
                return header.toObject().value("value").toString();
        }
        return QString();
    };
    QCOMPARE(headerValue(json.at(0), Constants::CHAT_ID_HEADER), "the-chat");

    QCOMPARE(headerValue(json.at(0), "Authorization"), "Bearer secret");
    QVERIFY(headerValue(json.at(1), Constants::CHAT_ID_HEADER).isEmpty());

    // A controller outside a chat tab, such as a headless run, cannot receive
    // scheduled tasks, so it does not claim a chat.
    const AcpChatController headless;
    QVERIFY(headless.chatId().isEmpty());
    const QJsonArray headlessJson = AcpChatController::mcpServersJson(servers, headless.chatId());
    QCOMPARE(headlessJson.size(), 2);
    QVERIFY(headerValue(headlessJson.at(0), Constants::CHAT_ID_HEADER).isEmpty());
    QCOMPARE(headerValue(headlessJson.at(0), "Authorization"), "Bearer secret");
}

// A due task's prompt goes to the agent of its chat, and the tool bar shows
// the tasks while there are any. Ending the session ends its tasks.
void AcpClientTest::testChatTabRunsScheduledTask()
{
    using namespace std::chrono_literals;
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo({});
    if (QTest::currentTestFailed())
        return;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);

    AcpChatWidget widget;
    auto *tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    auto *button = tab->toolBarWidget()->findChild<ScheduledTasksButton *>(
        "scheduledTasksButton");
    QVERIFY(button);
    QVERIFY(button->isHidden());
    QVERIFY(manager->isChatRegistered(controller->chatId()));

    QStringList agentTexts;
    connect(controller, &AcpChatController::sessionUpdate, controller,
            [&agentTexts](const QString &, const V2::SessionUpdate &update) {
                if (const auto *chunk = update.get<V2::ContentChunk>()) {
                    if (const auto *text = std::get_if<V2::TextContent>(&chunk->content()))
                        agentTexts.append(text->text());
                }
            });
    QSignalSpy created(controller, &AcpChatController::sessionCreated);
    QSignalSpy finished(controller, &AcpChatController::promptFinished);
    controller->connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(controller->isInitialized(), 15000);
    controller->createNewSession();
    QTRY_COMPARE(created.count(), 1);

    // Due while the chat is idle, so it is sent at once.
    const Utils::Result<ScheduledTask> task = manager->addTask(
        controller->chatId(), "Drink", "Remind the user to drink.", 1h, false);
    QVERIFY(task);
    QVERIFY(!button->isHidden());
    QCOMPARE(button->text(), "1");
    QVERIFY(manager->runNow(task->id));
    QTRY_COMPARE(finished.count(), 1);
    QVERIFY2(Utils::anyOf(agentTexts, [](const QString &text) {
                 return text.contains("Scheduled task \"Drink\"")
                        && text.contains("Remind the user to drink.");
             }),
             qPrintable(agentTexts.join(" | ")));
    QVERIFY(manager->tasks(controller->chatId()).isEmpty());
    QVERIFY(button->isHidden());

    QVERIFY(manager->addTask(controller->chatId(), {}, "Check the build.", 1h, true));
    QVERIFY(!button->isHidden());
    controller->disconnectFromServer();
    QVERIFY(manager->tasks(controller->chatId()).isEmpty());
    QVERIFY(button->isHidden());
}

// A task that becomes due while a turn runs waits for that turn to end. If the
// turn failed, it waits for the user instead, so that it does not take the
// place of the prompt the user can retry. The retry lets it run.
void AcpClientTest::testChatTabHoldsScheduledTaskAfterFailedPrompt()
{
    using namespace std::chrono_literals;
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info
        = ControllerFixture::serverInfo({"--protocol-version", "2", "--fail-prompt-once"});
    if (QTest::currentTestFailed())
        return;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);

    AcpChatWidget widget;
    auto *tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    auto *panel = tab->findChild<ChatPanel *>();
    QVERIFY(panel);
    const auto retryButtons = [panel] {
        return Utils::filtered(panel->findChildren<QAbstractButton *>(),
                               [](const QAbstractButton *button) {
                                   return button->text() == Tr::tr("Retry");
                               });
    };

    QStringList agentTexts;
    connect(controller, &AcpChatController::sessionUpdate, controller,
            [&agentTexts](const QString &, const V2::SessionUpdate &update) {
                if (const auto *chunk = update.get<V2::ContentChunk>()) {
                    if (const auto *text = std::get_if<V2::TextContent>(&chunk->content()))
                        agentTexts.append(text->text());
                }
            });
    QSignalSpy created(controller, &AcpChatController::sessionCreated);
    QSignalSpy failed(controller, &AcpChatController::promptFailed);
    QSignalSpy finished(controller, &AcpChatController::promptFinished);
    controller->connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(!tab->findChildren<SessionPickerWidget *>().isEmpty(), 15000);

    // The prompt typed in the picker is sent as the session is created, and the
    // agent fails it. The task comes due by itself meanwhile: its timer fires on
    // the next pass of the event loop. Run Now would not do, being the user's
    // decision.
    std::optional<ScheduledTask> task;
    connect(controller, &AcpChatController::sessionCreated, controller,
            [&task, manager, panel, controller] {
                QVERIFY(panel->isPrompting());
                const Utils::Result<ScheduledTask> added = manager->addTask(
                    controller->chatId(), "Drink", "Remind the user to drink.", 1ms, false);
                QVERIFY(added);
                task = *added;
            });
    emit panel->sendRequested("hello");
    QTRY_COMPARE(created.count(), 1);
    QVERIFY(task);
    QTRY_VERIFY(!finished.isEmpty());
    QCOMPARE(failed.count(), 1);
    QVERIFY(failed.first().at(1).toBool());

    // The end of the turn queued the check for due tasks. A call queued now
    // runs after it.
    bool checked = false;
    QMetaObject::invokeMethod(tab, [&checked] { checked = true; }, Qt::QueuedConnection);
    QTRY_VERIFY(checked);
    QCOMPARE(retryButtons().size(), 1);
    QTRY_VERIFY(manager->task(task->id) && manager->task(task->id)->due);
    QCOMPARE(retryButtons().size(), 1);
    const std::optional<ScheduledTask> waiting = manager->task(task->id);
    QVERIFY(waiting);
    QVERIFY(waiting->due);
    QVERIFY(!panel->isPrompting());
    QCOMPARE(finished.count(), 1);

    // The retried prompt goes first, then the task.
    retryButtons().first()->click();
    QTRY_COMPARE(finished.count(), 3);
    QVERIFY(retryButtons().isEmpty());
    QCOMPARE(failed.count(), 1);
    const auto indexOf = [&agentTexts](const QString &part) {
        for (int i = 0; i < agentTexts.size(); ++i) {
            if (agentTexts.at(i).contains(part))
                return i;
        }
        return -1;
    };
    const int retried = indexOf("retried with same key");
    const int scheduled = indexOf("Scheduled task \"Drink\"");
    QVERIFY2(retried >= 0 && scheduled > retried, qPrintable(agentTexts.join(" | ")));
    QVERIFY(!manager->task(task->id));
}

// A task that comes due by itself after a failed turn is held. Run Now in the
// tasks menu is the user's decision, so it stays enabled and sends the task.
void AcpClientTest::testChatTabRunsHeldScheduledTaskOnRunNow()
{
    using namespace std::chrono_literals;
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info
        = ControllerFixture::serverInfo({"--protocol-version", "2", "--fail-prompt-once"});
    if (QTest::currentTestFailed())
        return;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);

    AcpChatWidget widget;
    auto *tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    auto *panel = tab->findChild<ChatPanel *>();
    QVERIFY(panel);
    auto *button = tab->toolBarWidget()->findChild<ScheduledTasksButton *>(
        "scheduledTasksButton");
    QVERIFY(button);

    QStringList agentTexts;
    connect(controller, &AcpChatController::sessionUpdate, controller,
            [&agentTexts](const QString &, const V2::SessionUpdate &update) {
                if (const auto *chunk = update.get<V2::ContentChunk>()) {
                    if (const auto *text = std::get_if<V2::TextContent>(&chunk->content()))
                        agentTexts.append(text->text());
                }
            });
    QSignalSpy created(controller, &AcpChatController::sessionCreated);
    QSignalSpy failed(controller, &AcpChatController::promptFailed);
    QSignalSpy finished(controller, &AcpChatController::promptFinished);
    controller->connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(!tab->findChildren<SessionPickerWidget *>().isEmpty(), 15000);
    emit panel->sendRequested("hello");
    QTRY_COMPARE(created.count(), 1);
    QTRY_VERIFY(!finished.isEmpty());
    QCOMPARE(failed.count(), 1);
    QVERIFY(!panel->isPrompting());

    // The chat checks for a due task as the task comes due, so once it is due
    // the chat has held it.
    const Utils::Result<ScheduledTask> task = manager->addTask(
        controller->chatId(), "Drink", "Remind the user to drink.", 1s, false);
    QVERIFY(task);
    QTRY_VERIFY(manager->task(task->id) && manager->task(task->id)->due);
    QVERIFY(!panel->isPrompting());

    QMenu *menu = button->menu();
    QVERIFY(menu);
    emit menu->aboutToShow();
    const QList<QMenu *> taskMenus = menu->findChildren<QMenu *>(Qt::FindDirectChildrenOnly);
    QCOMPARE(taskMenus.size(), 1);
    QAction *runNow = Utils::findOrDefault(taskMenus.first()->actions(), [](QAction *action) {
        return action->text() == Tr::tr("Run Now");
    });
    QVERIFY(runNow);
    QVERIFY(runNow->isEnabled());
    runNow->trigger();
    QTRY_COMPARE(finished.count(), 2);
    QCOMPARE(failed.count(), 1);
    QVERIFY2(Utils::anyOf(agentTexts, [](const QString &text) {
                 return text.contains("Scheduled task \"Drink\"");
             }),
             qPrintable(agentTexts.join(" | ")));
    QVERIFY(!manager->task(task->id));
}

// Run Now sends the task the user picked, ahead of one that was already
// waiting. The waiting one follows once that turn ends.
void AcpClientTest::testChatTabRunNowGoesFirst()
{
    using namespace std::chrono_literals;
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info
        = ControllerFixture::serverInfo({"--protocol-version", "2", "--fail-prompt-once"});
    if (QTest::currentTestFailed())
        return;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);

    AcpChatWidget widget;
    auto *tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    auto *panel = tab->findChild<ChatPanel *>();
    QVERIFY(panel);
    auto *button = tab->toolBarWidget()->findChild<ScheduledTasksButton *>(
        "scheduledTasksButton");
    QVERIFY(button);

    QStringList agentTexts;
    connect(controller, &AcpChatController::sessionUpdate, controller,
            [&agentTexts](const QString &, const V2::SessionUpdate &update) {
                if (const auto *chunk = update.get<V2::ContentChunk>()) {
                    if (const auto *text = std::get_if<V2::TextContent>(&chunk->content()))
                        agentTexts.append(text->text());
                }
            });
    QSignalSpy created(controller, &AcpChatController::sessionCreated);
    QSignalSpy failed(controller, &AcpChatController::promptFailed);
    QSignalSpy finished(controller, &AcpChatController::promptFinished);
    controller->connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(!tab->findChildren<SessionPickerWidget *>().isEmpty(), 15000);
    emit panel->sendRequested("hello");
    QTRY_COMPARE(created.count(), 1);
    QTRY_VERIFY(!finished.isEmpty());
    QCOMPARE(failed.count(), 1);

    const Utils::Result<ScheduledTask> waiting = manager->addTask(
        controller->chatId(), "Waiting", "The task that waited.", 1s, false);
    QVERIFY(waiting);
    QTRY_VERIFY(manager->task(waiting->id) && manager->task(waiting->id)->due);
    const Utils::Result<ScheduledTask> picked = manager->addTask(
        controller->chatId(), "Picked", "The task the user picked.", 1h, false);
    QVERIFY(picked);
    QVERIFY(!panel->isPrompting());

    QMenu *menu = button->menu();
    QVERIFY(menu);
    emit menu->aboutToShow();
    QMenu *pickedMenu = Utils::findOrDefault(
        menu->findChildren<QMenu *>(Qt::FindDirectChildrenOnly),
        [](QMenu *taskMenu) { return taskMenu->title().startsWith("Picked"); });
    QVERIFY(pickedMenu);
    QAction *runNow = Utils::findOrDefault(pickedMenu->actions(), [](QAction *action) {
        return action->text() == Tr::tr("Run Now");
    });
    QVERIFY(runNow);
    runNow->trigger();
    QTRY_COMPARE(finished.count(), 3);
    QCOMPARE(failed.count(), 1);
    const auto indexOf = [&agentTexts](const QString &part) {
        for (int i = 0; i < agentTexts.size(); ++i) {
            if (agentTexts.at(i).contains(part))
                return i;
        }
        return -1;
    };
    const int pickedAt = indexOf("Scheduled task \"Picked\"");
    const int waitingAt = indexOf("Scheduled task \"Waiting\"");
    QVERIFY2(pickedAt >= 0 && waitingAt > pickedAt, qPrintable(agentTexts.join(" | ")));
    QVERIFY(manager->tasks(controller->chatId()).isEmpty());
}

// Run Now while a cancelled turn is still ending is the user's decision after
// the cancel, so the end of the turn does not hold the task.
void AcpClientTest::testChatTabRunNowDuringCancel()
{
    using namespace std::chrono_literals;
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info
        = ControllerFixture::serverInfo({"--protocol-version", "2", "--cancel"});
    if (QTest::currentTestFailed())
        return;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);

    AcpChatWidget widget;
    auto *tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    auto *panel = tab->findChild<ChatPanel *>();
    QVERIFY(panel);

    QStringList agentTexts;
    connect(controller, &AcpChatController::sessionUpdate, controller,
            [&agentTexts](const QString &, const V2::SessionUpdate &update) {
                if (const auto *chunk = update.get<V2::ContentChunk>()) {
                    if (const auto *text = std::get_if<V2::TextContent>(&chunk->content()))
                        agentTexts.append(text->text());
                }
            });
    QSignalSpy created(controller, &AcpChatController::sessionCreated);
    QSignalSpy finished(controller, &AcpChatController::promptFinished);
    controller->connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(!tab->findChildren<SessionPickerWidget *>().isEmpty(), 15000);
    emit panel->sendRequested("hello");
    QTRY_COMPARE(created.count(), 1);
    QTRY_VERIFY(Utils::anyOf(agentTexts, [](const QString &text) {
        return text.contains("chunk-1:hello");
    }));
    QVERIFY(panel->isPrompting());

    const Utils::Result<ScheduledTask> task = manager->addTask(
        controller->chatId(), "Drink", "Remind the user to drink.", 1h, false);
    QVERIFY(task);
    emit panel->cancelRequested();
    // The agent has not answered the cancel yet.
    QVERIFY(panel->isPrompting());
    QVERIFY(manager->runNow(task->id));
    QTRY_COMPARE(finished.count(), 1);
    // This agent waits for a cancel in every prompt, so the task's turn runs on.
    QTRY_VERIFY2(Utils::anyOf(agentTexts, [](const QString &text) {
                     return text.contains("Scheduled task \"Drink\"");
                 }),
                 qPrintable(agentTexts.join(" | ")));
    QVERIFY(panel->isPrompting());
    QVERIFY(!manager->task(task->id));
}

// A turn that ends with an error holds the due tasks like a failed prompt, and
// the tool bar says that the task waits for the user, not for the agent.
void AcpClientTest::testChatTabHoldsScheduledTaskAfterErrorTurn()
{
    using namespace std::chrono_literals;
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info
        = ControllerFixture::serverInfo({"--protocol-version", "2", "--idle-error"});
    if (QTest::currentTestFailed())
        return;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);

    AcpChatWidget widget;
    auto *tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    auto *panel = tab->findChild<ChatPanel *>();
    QVERIFY(panel);
    auto *button = tab->toolBarWidget()->findChild<ScheduledTasksButton *>(
        "scheduledTasksButton");
    QVERIFY(button);

    QSignalSpy created(controller, &AcpChatController::sessionCreated);
    QSignalSpy errors(controller, &AcpChatController::errorOccurred);
    QSignalSpy finished(controller, &AcpChatController::promptFinished);
    controller->connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(!tab->findChildren<SessionPickerWidget *>().isEmpty(), 15000);
    emit panel->sendRequested("hello");
    QTRY_COMPARE(created.count(), 1);
    QTRY_VERIFY(!finished.isEmpty());
    QVERIFY(!errors.isEmpty());
    QVERIFY(manager->isChatHeld(controller->chatId()));

    // The chat checks for a due task as the task comes due, so once it is due
    // the chat has held it.
    const Utils::Result<ScheduledTask> task = manager->addTask(
        controller->chatId(), "Drink", "Remind the user to drink.", 1s, false);
    QVERIFY(task);
    QTRY_VERIFY(manager->task(task->id) && manager->task(task->id)->due);
    QVERIFY(!panel->isPrompting());
    QVERIFY2(button->toolTip().contains("held until you send a prompt"),
             qPrintable(button->toolTip()));
}

// An error that the turn survives, such as a stray line on the agent's
// output, does not hold the due tasks: they run when the turn ends normally.
void AcpClientTest::testChatTabRunsScheduledTaskAfterSurvivedError()
{
    using namespace std::chrono_literals;
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info
        = ControllerFixture::serverInfo({"--invalid-response-on-prompt"});
    if (QTest::currentTestFailed())
        return;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);

    AcpChatWidget widget;
    auto *tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    auto *panel = tab->findChild<ChatPanel *>();
    QVERIFY(panel);

    QSignalSpy created(controller, &AcpChatController::sessionCreated);
    QSignalSpy finished(controller, &AcpChatController::promptFinished);
    QStringList stopReasons;
    connect(controller, &AcpChatController::promptFinished, controller,
            [&stopReasons](const std::optional<QString> &stopReason) {
                stopReasons.append(stopReason.value_or(QString()));
            });
    int errorsDuringTurn = 0;
    connect(controller, &AcpChatController::errorOccurred, controller,
            [&errorsDuringTurn, panel] {
                if (panel->isPrompting())
                    ++errorsDuringTurn;
            });
    controller->connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(!tab->findChildren<SessionPickerWidget *>().isEmpty(), 15000);

    // The task comes due by itself while the first turn runs.
    std::optional<ScheduledTask> task;
    connect(controller, &AcpChatController::sessionCreated, controller,
            [&task, manager, panel, controller] {
                QVERIFY(panel->isPrompting());
                const Utils::Result<ScheduledTask> added = manager->addTask(
                    controller->chatId(), "Drink", "Remind the user to drink.", 1ms, false);
                QVERIFY(added);
                task = *added;
            });
    emit panel->sendRequested("hello");
    QTRY_COMPARE(created.count(), 1);
    QVERIFY(task);
    QTRY_VERIFY(!finished.isEmpty());
    QCOMPARE(stopReasons.first(), QString("end_turn"));
    QVERIFY(errorsDuringTurn > 0);

    // The end of the turn sends the due task, which starts a turn of its own.
    QTRY_COMPARE(finished.count(), 2);
    QVERIFY(!manager->task(task->id));
    QVERIFY(!manager->isChatHeld(controller->chatId()));
}

// A hold that a failed turn leaves behind ends with its session: the next
// session's tasks run when they come due.
void AcpClientTest::testChatTabNewSessionEndsHold()
{
    using namespace std::chrono_literals;
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info
        = ControllerFixture::serverInfo({"--protocol-version", "2", "--fail-prompt-once"});
    if (QTest::currentTestFailed())
        return;
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    QVERIFY(manager);

    AcpChatWidget widget;
    auto *tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    auto *panel = tab->findChild<ChatPanel *>();
    QVERIFY(panel);

    QStringList agentTexts;
    connect(controller, &AcpChatController::sessionUpdate, controller,
            [&agentTexts](const QString &, const V2::SessionUpdate &update) {
                if (const auto *chunk = update.get<V2::ContentChunk>()) {
                    if (const auto *text = std::get_if<V2::TextContent>(&chunk->content()))
                        agentTexts.append(text->text());
                }
            });
    QSignalSpy created(controller, &AcpChatController::sessionCreated);
    QSignalSpy failed(controller, &AcpChatController::promptFailed);
    QSignalSpy finished(controller, &AcpChatController::promptFinished);
    controller->connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(!tab->findChildren<SessionPickerWidget *>().isEmpty(), 15000);
    emit panel->sendRequested("hello");
    QTRY_COMPARE(created.count(), 1);
    QTRY_VERIFY(!finished.isEmpty());
    QCOMPARE(failed.count(), 1);

    controller->createNewSession();
    QTRY_COMPARE(created.count(), 2);
    const Utils::Result<ScheduledTask> task = manager->addTask(
        controller->chatId(), "Drink", "Remind the user to drink.", 1s, false);
    QVERIFY(task);
    QTRY_COMPARE(finished.count(), 2);
    QVERIFY2(Utils::anyOf(agentTexts, [](const QString &text) {
                 return text.contains("Scheduled task \"Drink\"");
             }),
             qPrintable(agentTexts.join(" | ")));
    QVERIFY(!manager->task(task->id));
}

static QList<Core::IDocument *> chatEditorDocuments()
{
    return Utils::filtered(Core::DocumentModel::openedDocuments(), [](Core::IDocument *document) {
        return document->id() == Constants::CHAT_EDITOR_ID;
    });
}

// The current chat moves from the side panel into an editor, keeping its
// session and showing its tool bar in the editor's, and from there back into
// the side panel.
void AcpClientTest::testChatEditorRoundTrip()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);
    QVERIFY(chatEditorDocuments().isEmpty());

    AcpChatWidget widget;
    QAbstractButton *addButton = widget.findChild<QAbstractButton *>("newChatButton");
    QVERIFY(addButton);
    addButton->click();
    QCOMPARE(widget.findChildren<AcpChatTab *>().size(), 2);

    QAbstractButton *toEditorButton = widget.findChild<QAbstractButton *>("moveChatToEditorButton");
    QVERIFY(toEditorButton);
    QVERIFY(toEditorButton->isEnabled());
    QVERIFY(!toEditorButton->toolTip().isEmpty());

    QPointer<AcpChatTab> tab = widget.findChildren<AcpChatTab *>().last();
    QVERIFY(tab);
    QPointer<QWidget> tabToolBar = tab->toolBarWidget();
    toEditorButton->click();

    QVERIFY(tab);
    QCOMPARE(widget.findChildren<AcpChatTab *>().size(), 1);
    QVERIFY(!widget.isAncestorOf(tab));
    const QList<Core::IDocument *> documents = chatEditorDocuments();
    QCOMPARE(documents.size(), 1);
    QCOMPARE(documents.first()->displayName(), tab->title());
    const QList<Core::IEditor *> editors = Core::DocumentModel::editorsForDocument(documents.first());
    QCOMPARE(editors.size(), 1);
    QPointer<Core::IEditor> editor = editors.first();
    QVERIFY(editor->widget()->isAncestorOf(tab));
    // The editor is wider than the side panel: the chat keeps to a column of
    // readable width in its middle.
    QCOMPARE_LT(tab->maximumWidth(), QWIDGETSIZE_MAX);
    editor->widget()->resize(3 * tab->maximumWidth(), editor->widget()->height());
    editor->widget()->layout()->activate();
    QCOMPARE(tab->width(), tab->maximumWidth());
    QVERIFY(qAbs(tab->geometry().center().x() - editor->widget()->rect().center().x()) <= 1);

    // Dragging either side of the column changes its width, keeps it centered,
    // and is remembered. A double-click restores the default width.
    const Utils::Key columnsKey("AcpClient/ChatEditorColumns");
    const QVariant savedColumns = Core::ICore::settings()->value(columnsKey);
    const QScopeGuard restoreColumns([&] {
        if (savedColumns.isValid())
            Core::ICore::settings()->setValue(columnsKey, savedColumns);
        else
            Core::ICore::settings()->remove(columnsKey);
    });
    const auto dragHandle = [&](const char *name, int dx) {
        auto *handle = editor->widget()->findChild<QWidget *>(name);
        QVERIFY(handle);
        QVERIFY(handle->isVisible());
        const QPoint start = handle->rect().center();
        QTest::mousePress(handle, Qt::LeftButton, {}, start);
        const int widthBefore = tab->width();
        QTest::mouseMove(handle, start + QPoint(dx, 0));
        // A long chat is expensive to lay out: while dragging, only a preview
        // moves, and the chat keeps its width.
        editor->widget()->layout()->activate();
        QCOMPARE(tab->width(), widthBefore);
        auto *preview = editor->widget()->findChild<QWidget *>("chatColumnPreview");
        QVERIFY(preview);
        QVERIFY(preview->isVisible());
        QTest::mouseRelease(handle, Qt::LeftButton, {}, start + QPoint(dx, 0));
        QVERIFY(!preview->isVisible());
        editor->widget()->layout()->activate();
    };
    const int startWidth = tab->width();
    dragHandle("chatColumnRightHandle", 20);
    QCOMPARE(tab->width(), startWidth + 40);
    QVERIFY(qAbs(tab->geometry().center().x() - editor->widget()->rect().center().x()) <= 1);
    dragHandle("chatColumnLeftHandle", 30);
    QCOMPARE(tab->width(), startWidth - 20);
    QVERIFY(qAbs(tab->geometry().center().x() - editor->widget()->rect().center().x()) <= 1);
    const double storedColumns = Core::ICore::settings()->value(columnsKey).toDouble();
    QCOMPARE(qRound(storedColumns * tab->fontMetrics().averageCharWidth()), startWidth - 20);

    auto *rightHandle = editor->widget()->findChild<QWidget *>("chatColumnRightHandle");
    QTest::mouseDClick(rightHandle, Qt::LeftButton);
    editor->widget()->layout()->activate();
    QCOMPARE(tab->width(), tab->fontMetrics().averageCharWidth() * 100);

    // In an editor narrower than the column, widening the chat keeps the column.
    const int columnWidth = editor->widget()->width() + 100;
    tab->setMaximumWidth(columnWidth);
    const QVariant columnsBefore = Core::ICore::settings()->value(columnsKey);
    editor->widget()->layout()->activate();
    QCOMPARE_LT(tab->width(), columnWidth);
    dragHandle("chatColumnRightHandle", 20);
    QCOMPARE(tab->maximumWidth(), columnWidth);
    QCOMPARE(Core::ICore::settings()->value(columnsKey), columnsBefore);

    // Activating the editor gives the focus to the chat.
    QWidget *window = editor->widget()->window();
    window->activateWindow();
    if (QTest::qWaitForWindowActive(window)) {
        Core::EditorManager::activateEditor(editor);
        QVERIFY(tab->isAncestorOf(QApplication::focusWidget()));
    } else {
        qWarning("The window does not become active, so the focus is not checked.");
    }

    QVERIFY(tabToolBar);
    QVERIFY(editor->toolBar()->isAncestorOf(tabToolBar));

    auto *toSidePanelButton
        = editor->toolBar()->findChild<QAbstractButton *>("moveChatToSidePanelButton");
    QVERIFY(toSidePanelButton);
    QVERIFY(!toSidePanelButton->toolTip().isEmpty());
    toSidePanelButton->click();

    QTRY_VERIFY(!editor);
    QVERIFY(tab);
    QVERIFY(chatEditorDocuments().isEmpty());
    auto *sidePanelWidget
        = qobject_cast<AcpChatWidget *>(Core::RightPaneWidget::instance()->widget());
    QVERIFY(sidePanelWidget);
    QVERIFY(sidePanelWidget->isAncestorOf(tab));
    QCOMPARE(tab->maximumWidth(), QWIDGETSIZE_MAX);
    QVERIFY(tabToolBar);
    QVERIFY(sidePanelWidget->isAncestorOf(tabToolBar));
    QVERIFY(Core::RightPaneWidget::instance()->isShown());

    // Hand the chat back to an editor and close that, which ends it.
    auto *sidePanelToEditorButton
        = sidePanelWidget->findChild<QAbstractButton *>("moveChatToEditorButton");
    QVERIFY(sidePanelToEditorButton);
    sidePanelToEditorButton->click();
    QVERIFY(tab);
    QVERIFY(!sidePanelWidget->isAncestorOf(tab));
    QCOMPARE(chatEditorDocuments().size(), 1);
    QVERIFY(Core::EditorManager::closeDocuments(chatEditorDocuments(), false));
    QTRY_VERIFY(!tab);
    Core::RightPaneWidget::instance()->setShown(false);
}

// The list of chats in the side panel also lists the chats in editors, after
// its own. Their entries bring up and close the editors.
void AcpClientTest::testChatEditorsInOverview()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);
    QVERIFY(chatEditorDocuments().isEmpty());
    const QScopeGuard closeChatEditors([] {
        Core::EditorManager::closeDocuments(chatEditorDocuments(), false);
    });

    AcpChatWidget widget;
    auto *overview = widget.findChild<AgentOverview *>();
    QVERIFY(overview);
    auto *switcher = widget.findChild<SessionSwitcherButton *>();
    QVERIFY(switcher);
    QAbstractButton *addButton = widget.findChild<QAbstractButton *>("newChatButton");
    QVERIFY(addButton);
    QAbstractButton *toEditorButton = widget.findChild<QAbstractButton *>("moveChatToEditorButton");
    QVERIFY(toEditorButton);

    QPointer<AcpChatTab> sideTab = widget.findChildren<AcpChatTab *>().first();
    addButton->click();
    QPointer<AcpChatTab> editorTab = widget.findChildren<AcpChatTab *>().last();
    QVERIFY(sideTab != editorTab);
    toEditorButton->click();
    QCOMPARE(chatEditorDocuments().size(), 1);
    const QList<Core::IEditor *> editors
        = Core::DocumentModel::editorsForDocument(chatEditorDocuments().first());
    QCOMPARE(editors.size(), 1);
    QPointer<Core::IEditor> editor = editors.first();

    switcher->click();
    QVERIFY(!overview->isHidden());
    QCOMPARE(overview->entryButtons().size(), 2);
    QAbstractButton *sideRow = overview->entryButtons().at(0);
    QAbstractButton *editorRow = overview->entryButtons().at(1);
    // The chat just moved into the editor is the current one.
    QCOMPARE(Core::EditorManager::currentEditor(), editor);
    QVERIFY(editorRow->isChecked());
    QVERIFY(!sideRow->isChecked());
    QVERIFY(!sideRow->toolTip().contains(Tr::tr("Shown in an editor")));
    QVERIFY(editorRow->toolTip().contains(Tr::tr("Shown in an editor")));

    // The entry follows the title of the chat in the editor.
    auto *controller = editorTab->findChild<AcpChatController *>();
    QVERIFY(controller);
    const auto update = V2::fromJson<V2::SessionUpdate>(
        QJsonObject{{"sessionUpdate", "session_info_update"}, {"title", "In the editor"}});
    QVERIFY(update);
    emit controller->sessionUpdate("session", *update);
    QVERIFY(editorRow->accessibleName().startsWith("In the editor"));

    // With another editor current, the chat of the side panel is the current one.
    Core::IEditor *textEditor = Core::EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID);
    QVERIFY(textEditor);
    const QScopeGuard closeTextEditor([textEditor] {
        Core::EditorManager::closeDocuments({textEditor->document()}, false);
    });
    QCOMPARE(Core::EditorManager::currentEditor(), textEditor);
    QVERIFY(sideRow->isChecked());
    QVERIFY(!editorRow->isChecked());

    // Activating the entry brings up the editor and makes its chat the current
    // one. The side panel keeps its chat and the list stays open.
    editorRow->click();
    QVERIFY(!overview->isHidden());
    QVERIFY(switcher->isChecked());
    QCOMPARE(Core::EditorManager::currentEditor(), editor);
    QVERIFY(editorRow->isChecked());
    QVERIFY(!sideRow->isChecked());
    QCOMPARE(switcher->entry().sessionTitle, sideTab->sessionTitle());
    QVERIFY(widget.isAncestorOf(sideTab));

    // Choosing the chat of the side panel makes it the current one, although the
    // chat editor stays the current editor.
    sideRow->click();
    QCOMPARE(Core::EditorManager::currentEditor(), editor);
    QVERIFY(sideRow->isChecked());
    QVERIFY(!editorRow->isChecked());

    // Switching to the chat editor makes its chat the current one again.
    Core::EditorManager::activateEditor(textEditor);
    QVERIFY(sideRow->isChecked());
    Core::EditorManager::activateEditor(editor);
    QVERIFY(editorRow->isChecked());
    QVERIFY(!sideRow->isChecked());
    QVERIFY(!overview->isHidden());

    // Closing another chat of the side panel keeps the chat editor the current one.
    addButton->click();
    QCOMPARE(overview->entryButtons().size(), 3);
    QAbstractButton *addedRow = overview->entryButtons().at(1);
    sideRow->click();
    Core::EditorManager::activateEditor(textEditor);
    Core::EditorManager::activateEditor(editor);
    QVERIFY(overview->entryButtons().at(2)->isChecked());
    auto *addedCloseButton = addedRow->findChild<QAbstractButton *>("closeChatButton");
    QVERIFY(addedCloseButton);
    addedCloseButton->click();
    QCOMPARE(overview->entryButtons().size(), 2);
    QCOMPARE(overview->entryButtons().at(1), editorRow);
    QVERIFY(editorRow->isChecked());
    QVERIFY(!sideRow->isChecked());

    // Closing the entry closes the editor and ends the chat.
    auto *closeButton = editorRow->findChild<QAbstractButton *>("closeChatButton");
    QVERIFY(closeButton);
    closeButton->click();
    QVERIFY(chatEditorDocuments().isEmpty());
    QCOMPARE(overview->entryButtons().size(), 1);
    QTRY_VERIFY(!editorTab);
    QVERIFY(sideTab);
}

// The chat that gets the focus becomes the current one in the list of chats,
// whether it is in the side panel or in an editor.
void AcpClientTest::testChatFocusSelectsCurrentChat()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);
    QVERIFY(chatEditorDocuments().isEmpty());
    const QScopeGuard closeChatEditors([] {
        Core::EditorManager::closeDocuments(chatEditorDocuments(), false);
    });

    AcpChatWidget widget;
    auto *overview = widget.findChild<AgentOverview *>();
    QVERIFY(overview);
    QAbstractButton *addButton = widget.findChild<QAbstractButton *>("newChatButton");
    QVERIFY(addButton);
    QAbstractButton *toEditorButton = widget.findChild<QAbstractButton *>("moveChatToEditorButton");
    QVERIFY(toEditorButton);

    QPointer<AcpChatTab> sideTab = widget.findChildren<AcpChatTab *>().first();
    addButton->click();
    QPointer<AcpChatTab> editorTab = widget.findChildren<AcpChatTab *>().last();
    toEditorButton->click();
    QCOMPARE(chatEditorDocuments().size(), 1);
    QVERIFY(!widget.isAncestorOf(editorTab));

    QCOMPARE(overview->entryButtons().size(), 2);
    QAbstractButton *sideRow = overview->entryButtons().at(0);
    QAbstractButton *editorRow = overview->entryButtons().at(1);
    QVERIFY(editorRow->isChecked());

    const auto activate = [](QWidget *window) {
        window->activateWindow();
        return QTest::qWaitForWindowActive(window);
    };

    widget.show();
    if (!activate(&widget))
        QSKIP("The window does not become active, so focus changes are not reported.");
    sideTab->setFocus();
    QVERIFY(sideTab->isAncestorOf(QApplication::focusWidget()));
    QVERIFY(sideRow->isChecked());
    QVERIFY(!editorRow->isChecked());

    QWidget *mainWindow = editorTab->window();
    QVERIFY(mainWindow != &widget);
    if (!activate(mainWindow))
        QSKIP("The window does not become active, so focus changes are not reported.");
    editorTab->setFocus();
    QVERIFY(editorTab->isAncestorOf(QApplication::focusWidget()));
    QVERIFY(editorRow->isChecked());
    QVERIFY(!sideRow->isChecked());

    // Focus outside of the chats keeps the current one.
    const QList<Core::IEditor *> editors
        = Core::DocumentModel::editorsForDocument(chatEditorDocuments().first());
    QCOMPARE(editors.size(), 1);
    auto *toSidePanelButton
        = editors.first()->toolBar()->findChild<QWidget *>("moveChatToSidePanelButton");
    QVERIFY(toSidePanelButton);
    toSidePanelButton->setFocus();
    QCOMPARE(QApplication::focusWidget(), toSidePanelButton);
    QVERIFY(editorRow->isChecked());

    if (!activate(&widget))
        QSKIP("The window does not become active, so focus changes are not reported.");
    sideTab->setFocus();
    QVERIFY(sideRow->isChecked());
    QVERIFY(!editorRow->isChecked());
}

// The list of chats is as tall as its entries, but never takes more than a
// third of the chat widget. Beyond that, it scrolls.
void AcpClientTest::testChatWidgetOverviewHeight()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    AcpChatWidget widget;
    widget.resize(400, 900);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));
    auto *overview = widget.findChild<AgentOverview *>();
    QVERIFY(overview);
    auto *scrollArea = overview->findChild<QScrollArea *>();
    QVERIFY(scrollArea);
    QWidget *container = scrollArea->widget();
    auto *switcher = widget.findChild<SessionSwitcherButton *>();
    QVERIFY(switcher);
    QAbstractButton *addButton = widget.findChild<QAbstractButton *>("newChatButton");
    QVERIFY(addButton);

    // Exactly as tall as the entries, without room for another one.
    const auto fitsAll = [&] {
        return scrollArea->viewport()->height() == container->sizeHint().height();
    };

    switcher->click();
    QVERIFY(!overview->isHidden());
    QCOMPARE(overview->entryButtons().size(), 1);
    QTRY_VERIFY(fitsAll());

    // It grows with more chats while it is open.
    for (int i = 0; i < 4; ++i) {
        addButton->click();
        switcher->click();
    }
    QCOMPARE(overview->entryButtons().size(), 5);
    QTRY_VERIFY(fitsAll());
    QVERIFY(overview->height() <= widget.height() / 3);

    // Up to a third of the chat widget.
    for (int i = 0; i < 10; ++i)
        addButton->click();
    switcher->click();
    QCOMPARE(overview->entryButtons().size(), 15);
    QTRY_VERIFY(scrollArea->verticalScrollBar()->isVisible());
    QVERIFY(overview->height() <= widget.height() / 3);
    QVERIFY(overview->height() > widget.height() / 3 - overview->entryButtons().first()->height());
}

// The console on the connecting page is part of that page, not something that
// appears only once the server has written to stderr: a server that starts
// silently must still offer somewhere to type.
void AcpClientTest::testConnectingPageShowsServerConsole()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    AcpChatWidget widget;
    const QList<AcpChatTab *> tabs = widget.findChildren<AcpChatTab *>();
    QCOMPARE(tabs.size(), 1);

    auto *console = tabs.first()->findChild<AcpServerConsole *>();
    QVERIFY(console);

    // Walk up to the stacked page holding the console. The page itself is
    // hidden while another one is current, so the check stops below it.
    for (QWidget *w = console; w->parentWidget(); w = w->parentWidget()) {
        if (qobject_cast<QStackedWidget *>(w->parentWidget()))
            break;
        QVERIFY2(!w->isHidden(),
                 qPrintable(QString("hidden above the console: %1")
                                .arg(QLatin1String(w->metaObject()->className()))));
    }
    QVERIFY(!console->isHidden());
}

// What the console has drawn on one of its rows.
static QString consoleRow(const AcpServerConsole &console, int row)
{
    QString text;
    for (int x = 0, columns = console.surface()->liveSize().width(); x < columns; ++x) {
        const char32_t c = console.surface()->fetchCharAt(x, row);
        if (c != 0)
            text += QString::fromUcs4(&c, 1);
    }
    return text.trimmed();
}

// Masked input is not echoed. There is no pty here, so the console is the
// only thing that could put a typed password on the screen and leave it in
// the scrollback.
void AcpClientTest::testConnectingPageErrorEndsWithStartup()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo(
        {"--log-on-initialize", "--crash-on-prompt"});
    if (QTest::currentTestFailed())
        return;

    AcpChatWidget widget;
    const QList<AcpChatTab *> tabs = widget.findChildren<AcpChatTab *>();
    QCOMPARE(tabs.size(), 1);
    auto *controller = tabs.first()->findChild<AcpChatController *>();
    QVERIFY(controller);
    const QList<QStackedWidget *> stacks
        = tabs.first()->findChildren<QStackedWidget *>(QString(), Qt::FindDirectChildrenOnly);
    QCOMPARE(stacks.size(), 1);
    QStackedWidget *stack = stacks.first();
    QCOMPARE(stack->count(), 4);

    // Each error with the page that was up when it arrived.
    QList<std::pair<QString, int>> errors;
    connect(controller, &AcpChatController::errorOccurred, this, [&](const QString &error) {
        errors.append({error, stack->currentIndex()});
    });
    QStringList createdSessions;
    connect(controller, &AcpChatController::sessionCreated, this,
            [&](const QString &sessionId) { createdSessions.append(sessionId); });
    bool disconnected = false;
    connect(controller, &AcpChatController::connectionStateChanged, this,
            [&](AcpClientObject::State state) {
                disconnected = disconnected || state == AcpClientObject::State::Disconnected;
            });

    // What a server button does: the connecting page, then the connection.
    stack->setCurrentIndex(3);
    controller->connectToServer(info);

    // The log line follows a protocol message, so it is a parse error, and it
    // arrives while the connecting page is up. The startup goes on regardless.
    QTRY_COMPARE_WITH_TIMEOUT(stack->currentIndex(), 2, 15000);
    QCOMPARE(errors.size(), 1);
    QVERIFY2(errors.first().first.contains("JSON parse error"), qPrintable(errors.first().first));
    QCOMPARE(errors.first().second, 3);

    controller->createNewSession();
    QTRY_COMPARE(createdSessions.size(), 1);
    QCOMPARE(stack->currentIndex(), 2);

    // The server dies in the middle of the chat, long after the startup, and
    // the tab goes back to its server buttons.
    controller->sendPrompt("boom");
    QTRY_VERIFY(disconnected);
    QCOMPARE(stack->currentIndex(), 0);

    controller->disconnectFromServer();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void AcpClientTest::testServerConsoleMasksInput()
{
    AcpServerConsole console;
    console.resize(600, 400);
    console.setInputEnabled(true);

    QByteArray entered;
    QObject::connect(&console, &AcpServerConsole::inputEntered, &console,
                     [&entered](const QByteArray &data) { entered = data; });

    console.setInputMasked(true);
    QTest::keyClicks(&console, "hunter2");
    QTest::keyClick(&console, Qt::Key_Return);

    // The console echoes while it collects the line, so the line arriving is
    // also the moment after which nothing more can have been drawn.
    QTRY_COMPARE(entered, QByteArray("hunter2\n"));
    QCOMPARE(consoleRow(console, 0), QString());

    // Unmasked the same typing does show, so the check above can fail.
    console.setInputMasked(false);
    QTest::keyClicks(&console, "visible");
    QTest::keyClick(&console, Qt::Key_Return);
    QTRY_COMPARE(entered, QByteArray("visible\n"));
    QCOMPARE(consoleRow(console, 1), QString("visible"));
}

// The keys that type nothing arrive as escape sequences, and none of their
// bytes may end up in the line: with the input masked, a corrupted password
// could not even be seen.
void AcpClientTest::testServerConsoleDropsEscapeSequences()
{
    AcpServerConsole console;
    console.resize(600, 400);
    console.setInputEnabled(true);

    QByteArray entered;
    QObject::connect(&console, &AcpServerConsole::inputEntered, &console,
                     [&entered](const QByteArray &data) { entered = data; });

    QTest::keyClicks(&console, "ab");
    for (const Qt::Key key : {Qt::Key_Left, Qt::Key_Up, Qt::Key_Home, Qt::Key_End, Qt::Key_F5})
        QTest::keyClick(&console, key);
    QTest::keyClicks(&console, "c");
    QTest::keyClick(&console, Qt::Key_Return);

    QTRY_COMPARE(entered, QByteArray("abc\n"));
    QCOMPARE(consoleRow(console, 0), QString("abc"));
}

// Output arriving while a line is being typed goes above that line, and the
// line is put back below it whole, also when it has wrapped.
void AcpClientTest::testServerConsoleKeepsInputBelowOutput()
{
    AcpServerConsole console;
    console.resize(600, 400);
    console.setInputEnabled(true);

    const int columns = console.surface()->liveSize().width();
    QVERIFY(columns > 10);
    const QString typed = QString(columns, 'x') + "tail";

    QTest::keyClicks(&console, typed);
    QTRY_COMPARE(consoleRow(console, 1), QString("tail"));

    console.appendOutput("Password:\n");

    QCOMPARE(consoleRow(console, 0), QString("Password:"));
    QCOMPARE(consoleRow(console, 1), QString(columns, 'x'));
    QCOMPARE(consoleRow(console, 2), QString("tail"));
    QCOMPARE(consoleRow(console, 3), QString());
}

// Without a licensechecker plugin, and with the terms accepted, the chat comes up directly.
void AcpClientTest::testChatWidgetTermsAccepted()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);
    QVERIFY(!acpTermsPending());

    AcpChatWidget widget;
    QCOMPARE(widget.findChildren<AcpChatTab *>().size(), 1);
    QCOMPARE(widget.findChildren<AcpTermsWidget *>().size(), 0);

    QAbstractButton *addButton = widget.findChild<QAbstractButton *>("newChatButton");
    QVERIFY(addButton);
    QVERIFY(addButton->isEnabled());
}

// A chat started for a directory takes the unused chat, creates its session there
// without asking, and sends the prompt.
void AcpClientTest::testChatWidgetStartChat()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo({});
    if (QTest::currentTestFailed())
        return;
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const FilePath workingDirectory = FilePath::fromUserInput(tempDir.path());

    AcpChatWidget widget;
    QCOMPARE(widget.findChildren<AcpChatTab *>().size(), 1);

    AcpChatTab *started = nullptr;
    widget.startChat(info, workingDirectory, "hello", [&started](AcpChatTab *tab) {
        started = tab;
    });
    QVERIFY(started);
    QSignalSpy finished(started, &AcpChatTab::autoStartedTurnFinished);

    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 15000);
    const QList<AcpChatTab *> tabs = widget.findChildren<AcpChatTab *>();
    QCOMPARE(tabs, QList<AcpChatTab *>{started});
    QCOMPARE(tabs.first()->workingDirectory(), workingDirectory);
    QVERIFY(tabs.first()->findChildren<SessionPickerWidget *>().isEmpty());

    // Later turns in the session are reported, too.
    auto *panel = tabs.first()->findChild<ChatPanel *>();
    QVERIFY(panel);
    emit panel->sendRequested("again");
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 15000);
}

// Text typed while the session of a started chat is still being created is sent
// after the prompt of the chat instead of replacing it.
void AcpClientTest::testChatWidgetStartChatKeepsPrompt()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info
        = ControllerFixture::serverInfo({"--protocol-version", "2", "--require-auth"});
    if (QTest::currentTestFailed())
        return;
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const FilePath workingDirectory = FilePath::fromUserInput(tempDir.path());

    AcpChatWidget widget;
    widget.startChat(info, workingDirectory, "generated prompt");
    const QList<AcpChatTab *> tabs = widget.findChildren<AcpChatTab *>();
    QCOMPARE(tabs.size(), 1);
    QSignalSpy finished(tabs.first(), &AcpChatTab::autoStartedTurnFinished);
    auto *controller = tabs.first()->findChild<AcpChatController *>();
    QVERIFY(controller);
    auto *panel = tabs.first()->findChild<ChatPanel *>();
    QVERIFY(panel);
    QSignalSpy authenticationRequired(controller, &AcpChatController::authenticationRequired);
    QString updates;
    connect(controller, &AcpChatController::sessionUpdate, this,
            [&updates](const QString &, const V2::SessionUpdate &update) {
                updates += QString::fromUtf8(QJsonDocument(V2::toJson(update)).toJson());
            });

    QTRY_COMPARE_WITH_TIMEOUT(authenticationRequired.count(), 1, 15000);
    emit panel->sendRequested("typed text");
    controller->authenticate("test-login");

    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 15000);
    QVERIFY2(updates.contains("generated prompt"), qPrintable(updates));
    QVERIFY2(updates.contains("typed text"), qPrintable(updates));
}

// A chat requested before the terms are accepted starts once they are.
void AcpClientTest::testChatWidgetStartChatAfterTerms()
{
    if (!licenseCheckerEnabled())
        QSKIP("The terms only apply with the licensechecker plugin installed and enabled.");

    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(false);

    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo({});
    if (QTest::currentTestFailed())
        return;
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const FilePath workingDirectory = FilePath::fromUserInput(tempDir.path());

    AcpChatWidget widget;
    AcpChatTab *started = nullptr;
    widget.startChat(info, workingDirectory, "hello", [&started](AcpChatTab *tab) {
        started = tab;
    });
    QVERIFY(!started);
    QCOMPARE(widget.findChildren<AcpChatTab *>().size(), 0);

    AcpTermsWidget *termsWidget = widget.findChild<AcpTermsWidget *>();
    QVERIFY(termsWidget);
    auto *confirmation = termsWidget->findChild<QCheckBox *>("acpConfirmTermsCheckBox");
    QVERIFY(confirmation);
    confirmation->setChecked(true);
    QAbstractButton *acceptButton = buttonWithText(termsWidget, Tr::tr("Accept"));
    QVERIFY(acceptButton);
    acceptButton->click();

    QCOMPARE(widget.findChildren<AcpChatTab *>(), QList<AcpChatTab *>{started});
    QSignalSpy finished(started, &AcpChatTab::autoStartedTurnFinished);
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 15000);
    QCOMPARE(started->workingDirectory(), workingDirectory);
}

// A chat requested before the terms are declined does not start when they are
// accepted later.
void AcpClientTest::testChatWidgetStartChatDeclinedTerms()
{
    if (!licenseCheckerEnabled())
        QSKIP("The terms only apply with the licensechecker plugin installed and enabled.");

    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(false);

    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo({});
    if (QTest::currentTestFailed())
        return;
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const FilePath workingDirectory = FilePath::fromUserInput(tempDir.path());

    AcpChatWidget widget;
    bool started = false;
    widget.startChat(info, workingDirectory, "hello", [&started](AcpChatTab *) {
        started = true;
    });

    AcpTermsWidget *termsWidget = widget.findChild<AcpTermsWidget *>();
    QVERIFY(termsWidget);
    QAbstractButton *declineButton = buttonWithText(termsWidget, Tr::tr("Decline"));
    QVERIFY(declineButton);
    declineButton->click();

    auto *confirmation = termsWidget->findChild<QCheckBox *>("acpConfirmTermsCheckBox");
    QVERIFY(confirmation);
    confirmation->setChecked(true);
    QAbstractButton *acceptButton = buttonWithText(termsWidget, Tr::tr("Accept"));
    QVERIFY(acceptButton);
    acceptButton->click();

    QVERIFY(!started);
    for (const AcpChatTab *tab : widget.findChildren<AcpChatTab *>())
        QVERIFY(tab->workingDirectory() != workingDirectory);
}

// The wizard opens the directory for an agent without the MCP server only once
// the agent has written a project file into it.
void AcpClientTest::testAgentProjectToOpen()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const FilePath directory = FilePath::fromUserInput(tempDir.path());
    QCOMPARE(projectToOpen(directory), FilePath());

    QVERIFY(directory.pathAppended("main.cpp").writeFileContents("int main() {}\n"));
    QCOMPARE(projectToOpen(directory), FilePath());

    // A pattern with a wildcard, such as *.pro, gives the file that matches it.
    const QString pattern
        = Utils::findOrDefault(ProjectExplorer::ProjectExplorerPlugin::projectFilePatterns(),
                               [](const QString &pattern) {
                                   return pattern.contains('*') && !pattern.contains('/');
                               });
    if (!pattern.isEmpty()) {
        const FilePath subDirectory = directory.pathAppended("sub");
        QVERIFY(subDirectory.createDir());
        QCOMPARE(projectToOpen(subDirectory), FilePath());
        QString fileName = pattern;
        fileName.replace('*', "calc");
        const FilePath projectFile = subDirectory.pathAppended(fileName);
        QVERIFY(projectFile.writeFileContents({}));
        QCOMPARE(projectToOpen(subDirectory), projectFile);
    }

    const FilePath workspaceConfig = directory.pathAppended(".qtcreator/project.json");
    QVERIFY(workspaceConfig.parentDir().createDir());
    QVERIFY(workspaceConfig.writeFileContents("{}\n"));
    QCOMPARE(projectToOpen(directory), directory);
}

// The editable instructions of the project wizard name the directory and list the
// project formats that open directly, leaving out the folder types that are their
// fallback. The prompt adds the description to them.
void AcpClientTest::testAgentProjectPrompt()
{
    const FilePath directory = FilePath::fromUserInput(QDir::tempPath()).pathAppended("calc");
    const QString instructions = agentProjectInstructions("calc", directory);
    QVERIFY(instructions.contains("\"calc\""));
    QVERIFY(instructions.contains(directory.toUserOutput()));
    QVERIFY(instructions.contains("project_open"));

    // Which project types there are depends on the plugins loaded for the test.
    const QString formats = projectFormatsDescription();
    QVERIFY2(!formats.contains("project.json"), qPrintable(formats));
    for (const QString &name : ProjectExplorer::ProjectExplorerPlugin::projectMimeTypes()) {
        const MimeType mimeType = Utils::mimeTypeForName(name);
        if (name == "text/x-workspace-project" || mimeType.globPatterns().isEmpty())
            continue;
        QVERIFY2(formats.contains(mimeType.comment() + ": " + mimeType.globPatterns().first()),
                 qPrintable(name));
    }
    QVERIFY(instructions.contains(formats));

    const QString prompt = agentProjectPrompt(instructions, "  A calculator.  ");
    QVERIFY(prompt.startsWith(instructions.trimmed()));
    QVERIFY(prompt.endsWith("\nA calculator."));
}

// The wizard is offered in File > New Project, in a category of its own.
void AcpClientTest::testAgentProjectWizardRegistered()
{
    const Core::IWizardFactory *factory = Utils::findOrDefault(
        Core::IWizardFactory::allWizardFactories(),
        Utils::equal(&Core::IWizardFactory::id, Utils::Id("Z.AcpAgentProject")));
    QVERIFY(factory);
    QCOMPARE(factory->kind(), Core::IWizardFactory::ProjectWizard);
    QCOMPARE(factory->category(), QString(Constants::AGENT_PROJECT_WIZARD_CATEGORY));
    QVERIFY(factory->isAvailable({}));
}

// --- Tier 6 ------------------------------------------------------------------

static const char kRegistryAccessKey[] = "AcpClient/AllowRegistryDownload";

static void setRegistryAccess(const QVariant &access)
{
    if (access.isValid())
        Core::ICore::settings()->setValue(kRegistryAccessKey, access);
    else
        Core::ICore::settings()->remove(kRegistryAccessKey);
}

// A loaded registry answers without asking, and with the download always allowed
// the automatic update from startup may still be on its way.
static QString registryInUseReason()
{
    if (AcpSettings::isRegistryAvailable())
        return "The agent registry is loaded already.";
    if (Core::ICore::settings()->value(kRegistryAccessKey).toBool())
        return "The agent registry download is always allowed.";
    return {};
}

static QDialog *registryAccessDialog()
{
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        auto dialog = qobject_cast<QDialog *>(widget);
        if (dialog && dialog->isVisible()
            && dialog->windowTitle() == Tr::tr("Download Agent Registry")) {
            return dialog;
        }
    }
    return nullptr;
}

static QString visibleInfoText(const QWidget *parent)
{
    QStringList texts;
    for (const QLabel *label : parent->findChildren<QLabel *>()) {
        if (label->isVisibleTo(parent))
            texts.append(label->text());
    }
    return texts.join('\n');
}

// The archive URL reaches dlwrapper as it is, with its percent escapes.
void AcpClientTest::testRegistryLaunchEscapedArchive()
{
    using namespace Acp::Registry;
    const binaryTarget target
        = binaryTarget().archive("https://example.com/agent%2B1%3A2.tar.gz").cmd("./agent");
    const ACPAgent agent = ACPAgent().id("agent").version("1.2").distribution(
        ACPAgent::Distribution().binary(binaryDistribution()
                                            .darwinminusaarch64(target)
                                            .darwinminusx86_64(target)
                                            .linuxminusaarch64(target)
                                            .linuxminusx86_64(target)
                                            .windowsminusaarch64(target)
                                            .windowsminusx86_64(target)));
    const QList<Utils::CommandLine> candidates = registryLaunchCandidates(agent);
    QCOMPARE(candidates.size(), 1);
    QVERIFY2(candidates.first().arguments().startsWith(
                 "--download https://example.com/agent%2B1%3A2.tar.gz --version 1.2 "),
             qPrintable(candidates.first().arguments()));
}

// Selecting a template that cannot run here leaves no command of the previous
// template behind. An update that drops the platform from the template a
// server uses keeps what the server runs.
void AcpClientTest::testRegistryTemplateWithoutLaunch()
{
    using namespace Acp::Registry;
    const binaryDistribution elsewhere
        = HostOsInfo::isWindowsHost()
              ? binaryDistribution().linuxminusx86_64(
                    binaryTarget().archive("https://example.com/a.tar.gz").cmd("./a"))
              : binaryDistribution().windowsminusx86_64(
                    binaryTarget().archive("https://example.com/a.zip").cmd("a.exe"));
    const ACPAgent viaNpx = ACPAgent().id("npx-agent").name("Npx").version("1").distribution(
        ACPAgent::Distribution()
            .npx(packageDistribution().package("npx-agent"))
            .uvx(packageDistribution().package("uvx-agent")));
    const ACPAgent binaryOnly
        = ACPAgent().id("binary-agent").name("Binary").version("1").distribution(
            ACPAgent::Distribution().binary(elsewhere));
    const ACPAgent npxDropped
        = ACPAgent().id("npx-agent").name("Npx").version("2").distribution(
            ACPAgent::Distribution().binary(elsewhere));
    const binaryTarget anywhere
        = binaryTarget().archive("https://example.com/r.tar.gz").cmd("./r");
    const ACPAgent runsHere = ACPAgent().id("runs-here").name("Here").version("1").distribution(
        ACPAgent::Distribution().binary(binaryDistribution()
                                            .darwinminusaarch64(anywhere)
                                            .darwinminusx86_64(anywhere)
                                            .linuxminusaarch64(anywhere)
                                            .linuxminusx86_64(anywhere)
                                            .windowsminusaarch64(anywhere)
                                            .windowsminusx86_64(anywhere)));

    const auto cleanup = qScopeGuard([] { setAcpRegistry({}); });
    setAcpRegistry(ACPAgentRegistry().agents({viaNpx, binaryOnly}));

    const AcpSettings::ServerInfo switched = serverAfterTemplateUpdate(
        "npx-agent", ACPAgentRegistry().agents({viaNpx, binaryOnly}), {"binary-agent"});
    QVERIFY(switched.launchCommand.executable().isEmpty());
    QCOMPARE(switched.launchCommand.arguments(), QString());
    QVERIFY(switched.fallbackCommands.isEmpty());

    const auto verifyKeepsNpx = [](const AcpSettings::ServerInfo &server) {
        QCOMPARE(server.name, QString("Npx"));
        QCOMPARE(server.launchCommand.executable(), Utils::FilePath::fromString("npx"));
        QCOMPARE(server.launchCommand.arguments(), QString("npx-agent "));
        QCOMPARE(server.fallbackCommands.size(), 1);
        QCOMPARE(server.fallbackCommands.first().executable(),
                 Utils::FilePath::fromString("uvx"));
    };

    setAcpRegistry(ACPAgentRegistry().agents({viaNpx, binaryOnly}));
    verifyKeepsNpx(serverAfterTemplateUpdate(
        "npx-agent", ACPAgentRegistry().agents({npxDropped}), {"npx-agent"}));
    if (QTest::currentTestFailed())
        return;

    // Going back to the template of the server after selecting another one
    // brings back what the server runs, whether the other template ran here
    // or not.
    setAcpRegistry(ACPAgentRegistry().agents({viaNpx, binaryOnly}));
    verifyKeepsNpx(serverAfterTemplateUpdate("npx-agent",
                                             ACPAgentRegistry().agents({npxDropped, runsHere}),
                                             {"runs-here", "npx-agent"}));
    if (QTest::currentTestFailed())
        return;

    setAcpRegistry(ACPAgentRegistry().agents({viaNpx, binaryOnly}));
    verifyKeepsNpx(serverAfterTemplateUpdate("npx-agent",
                                             ACPAgentRegistry().agents({npxDropped, binaryOnly}),
                                             {"binary-agent", "npx-agent"}));
}

// A remembered denial answers at once, without asking.
void AcpClientTest::testRegistryRememberedDenial()
{
    if (const QString reason = registryInUseReason(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    const QVariant access = Core::ICore::settings()->value(kRegistryAccessKey);
    const QScopeGuard restoreAccess([access] {
        if (QDialog *dialog = registryAccessDialog())
            dialog->reject();
        setRegistryAccess(access);
    });
    setRegistryAccess(false);

    QSignalSpy denied(&AcpSettings::instance(), &AcpSettings::registryDenied);
    QSignalSpy fetched(&AcpSettings::instance(), &AcpSettings::registryFetched);
    AcpSettings::fetchRegistry();

    QCOMPARE(denied.count(), 1);
    QCOMPARE(fetched.count(), 0);
    QVERIFY(!registryAccessDialog());
}

// Without a remembered decision there is no automatic update, and nothing asks.
void AcpClientTest::testRegistryNoAutomaticUpdateUndecided()
{
    if (const QString reason = registryInUseReason(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    const QVariant access = Core::ICore::settings()->value(kRegistryAccessKey);
    const QScopeGuard restoreAccess([access] {
        if (QDialog *dialog = registryAccessDialog())
            dialog->reject();
        setRegistryAccess(access);
    });
    setRegistryAccess({});

    updateAcpRegistryIfAllowed();
    QVERIFY(!registryAccessDialog());

    // A request started above would still be pending and take this one in, so
    // an answer right away shows that none was started.
    setRegistryAccess(false);
    QSignalSpy denied(&AcpSettings::instance(), &AcpSettings::registryDenied);
    AcpSettings::fetchRegistry();
    QCOMPARE(denied.count(), 1);
}

// The registry page tells a blocked download apart from one that failed.
void AcpClientTest::testChatTabRegistryErrors()
{
    if (const QString reason = registryInUseReason(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    const QVariant access = Core::ICore::settings()->value(kRegistryAccessKey);
    const QScopeGuard restoreAccess([access] {
        if (QDialog *dialog = registryAccessDialog())
            dialog->reject();
        setRegistryAccess(access);
    });
    setRegistryAccess(false);
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    AcpChatWidget widget;
    auto tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    QAbstractButton *addAgent = buttonWithText(tab, Tr::tr("Add Agent"));
    QVERIFY(addAgent);

    addAgent->click();
    QVERIFY(visibleInfoText(tab).contains("is blocked"));
    QVERIFY(!visibleInfoText(tab).contains("could not be fetched"));

    emit AcpSettings::instance().registryFetched(false);
    QVERIFY(visibleInfoText(tab).contains("could not be fetched"));
    QVERIFY(!visibleInfoText(tab).contains("is blocked"));
}

static QAbstractButton *checkedButton(const QWidget *parent)
{
    const QList<QAbstractButton *> buttons = parent->findChildren<QAbstractButton *>();
    return Utils::findOrDefault(buttons, &QAbstractButton::isChecked);
}

// A decision taken once replaces a remembered one.
void AcpClientTest::testRegistryDialogBlockOnce()
{
    if (const QString reason = registryInUseReason(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    const QVariant access = Core::ICore::settings()->value(kRegistryAccessKey);
    const QScopeGuard restoreAccess([access] {
        if (QDialog *dialog = registryAccessDialog())
            dialog->reject();
        setRegistryAccess(access);
    });
    setRegistryAccess(false);

    QSignalSpy denied(&AcpSettings::instance(), &AcpSettings::registryDenied);
    QSignalSpy fetched(&AcpSettings::instance(), &AcpSettings::registryFetched);
    updateAcpRegistry();

    QDialog *dialog = registryAccessDialog();
    QVERIFY(dialog);
    QCOMPARE(checkedButton(dialog), buttonWithText(dialog, Tr::tr("Always block")));
    QAbstractButton *blockOnce = buttonWithText(dialog, Tr::tr("Block once"));
    QVERIFY(blockOnce);
    blockOnce->setChecked(true);
    dialog->accept();

    QVERIFY(!Core::ICore::settings()->contains(kRegistryAccessKey));
    QCOMPARE(denied.count(), 1);
    QCOMPARE(fetched.count(), 0);
}

void AcpClientTest::testRegistryDialogAlwaysBlock()
{
    if (const QString reason = registryInUseReason(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    const QVariant access = Core::ICore::settings()->value(kRegistryAccessKey);
    const QScopeGuard restoreAccess([access] {
        if (QDialog *dialog = registryAccessDialog())
            dialog->reject();
        setRegistryAccess(access);
    });
    setRegistryAccess({});

    QSignalSpy denied(&AcpSettings::instance(), &AcpSettings::registryDenied);
    QSignalSpy fetched(&AcpSettings::instance(), &AcpSettings::registryFetched);
    updateAcpRegistry();

    QDialog *dialog = registryAccessDialog();
    QVERIFY(dialog);
    QCOMPARE(checkedButton(dialog), buttonWithText(dialog, Tr::tr("Allow once")));
    QAbstractButton *alwaysBlock = buttonWithText(dialog, Tr::tr("Always block"));
    QVERIFY(alwaysBlock);
    alwaysBlock->setChecked(true);
    dialog->accept();

    const QVariant remembered = Core::ICore::settings()->value(kRegistryAccessKey);
    QVERIFY(remembered.isValid());
    QCOMPARE(remembered.toBool(), false);
    QCOMPARE(denied.count(), 1);
    QCOMPARE(fetched.count(), 0);
}

// Cancel does not download and keeps the remembered decision.
void AcpClientTest::testRegistryDialogCancel()
{
    if (const QString reason = registryInUseReason(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    const QVariant access = Core::ICore::settings()->value(kRegistryAccessKey);
    const QScopeGuard restoreAccess([access] {
        if (QDialog *dialog = registryAccessDialog())
            dialog->reject();
        setRegistryAccess(access);
    });
    setRegistryAccess(false);

    QSignalSpy denied(&AcpSettings::instance(), &AcpSettings::registryDenied);
    QSignalSpy fetched(&AcpSettings::instance(), &AcpSettings::registryFetched);
    updateAcpRegistry();

    QDialog *dialog = registryAccessDialog();
    QVERIFY(dialog);
    QAbstractButton *allowOnce = buttonWithText(dialog, Tr::tr("Allow once"));
    QVERIFY(allowOnce);
    allowOnce->setChecked(true);
    dialog->reject();

    const QVariant remembered = Core::ICore::settings()->value(kRegistryAccessKey);
    QVERIFY(remembered.isValid());
    QCOMPARE(remembered.toBool(), false);
    QCOMPARE(denied.count(), 1);
    QCOMPARE(fetched.count(), 0);
}

// The template selections on the ACP Servers page do not ask again once the
// download was blocked.
void AcpClientTest::testRegistryBrowserAfterBlockOnce()
{
    if (const QString reason = registryInUseReason(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    const QVariant access = Core::ICore::settings()->value(kRegistryAccessKey);
    const QScopeGuard restoreAccess([access] {
        if (QDialog *dialog = registryAccessDialog())
            dialog->reject();
        setRegistryAccess(access);
    });
    setRegistryAccess({});

    QSignalSpy denied(&AcpSettings::instance(), &AcpSettings::registryDenied);
    updateAcpRegistry();
    QDialog *dialog = registryAccessDialog();
    QVERIFY(dialog);
    QAbstractButton *blockOnce = buttonWithText(dialog, Tr::tr("Block once"));
    QVERIFY(blockOnce);
    blockOnce->setChecked(true);
    dialog->accept();
    QCOMPARE(denied.count(), 1);

    const std::unique_ptr<QWidget> first(createRegistryBrowserWidget());
    QVERIFY(first->findChild<QComboBox *>());
    QVERIFY(!registryAccessDialog());
    const std::unique_ptr<QWidget> second(createRegistryBrowserWidget());
    QVERIFY(!registryAccessDialog());
    QCOMPARE(denied.count(), 1);
}

// --- Tier 3c: ACP v2 additions ----------------------------------------------

static const V2::SessionUpdate *findUpdate(const QList<V2::SessionUpdate> &updates,
                                           const std::function<bool(const V2::SessionUpdate &)> &pred)
{
    for (const V2::SessionUpdate &update : updates) {
        if (pred(update))
            return &update;
    }
    return nullptr;
}

static bool isAgentText(const V2::SessionUpdate &update, const QString &text)
{
    if (update.kind() != QLatin1String("agent_message_chunk"))
        return false;
    const auto *chunk = update.get<V2::ContentChunk>();
    const auto *textBlock = chunk ? std::get_if<V2::TextContent>(&chunk->content()) : nullptr;
    return textBlock && textBlock->text() == text;
}

static bool hasToolCallStatus(const QList<V2::SessionUpdate> &updates, const QString &toolCallId,
                              V2::ToolCallStatus status)
{
    return findUpdate(updates, [&](const V2::SessionUpdate &update) {
        const auto *toolCall = update.get<V2::ToolCallUpdate>();
        return toolCall && toolCall->toolCallId() == toolCallId
               && toolCall->status().asOptional() == status;
    });
}

static std::optional<QList<V2::BackgroundWork>> lastBackground(
    const QList<V2::SessionUpdate> &updates)
{
    for (auto it = updates.crbegin(); it != updates.crend(); ++it) {
        const auto *state = it->get<V2::StateUpdate>();
        const auto *idle = state ? std::get_if<V2::IdleStateUpdate>(state) : nullptr;
        if (idle)
            return idle->background().asOptional();
    }
    return std::nullopt;
}

void AcpClientTest::testV2NoticeAndCompaction()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--notice", "--compaction"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    const V2::SessionUpdate *notice = findUpdate(fixture.updates, [](const auto &update) {
        return update.kind() == QLatin1String("notice");
    });
    QVERIFY(notice);
    QVERIFY(notice->get<V2::Notice>());
    QVERIFY(notice->get<V2::Notice>()->severity() == V2::NoticeSeverity::warning);
    QCOMPARE(notice->get<V2::Notice>()->title(), "Rate limited");

    const V2::SessionUpdate *chunk = findUpdate(fixture.updates, [](const auto &update) {
        return update.kind() == QLatin1String("compaction_summary_chunk");
    });
    QVERIFY(chunk);
    QCOMPARE(chunk->get<V2::CompactionSummaryChunk>()->compactionId(), "compaction-1");
    const V2::SessionUpdate *compaction = findUpdate(fixture.updates, [](const auto &update) {
        return update.kind() == QLatin1String("compaction_update");
    });
    QVERIFY(compaction);
    QVERIFY(compaction->get<V2::CompactionUpdate>()->status() == V2::CompactionStatus::completed);
    QVERIFY(fixture.errors.isEmpty());
}

static QStringList planEvents(const QList<V2::SessionUpdate> &updates)
{
    QStringList events;
    for (const V2::SessionUpdate &update : updates) {
        if (const auto *plan = update.get<V2::PlanUpdate>()) {
            QString id;
            if (const auto *items = std::get_if<V2::PlanItems>(&plan->plan()))
                id = items->planId();
            else if (const auto *markdown = std::get_if<V2::PlanMarkdown>(&plan->plan()))
                id = markdown->planId();
            events << V2::dispatchValue(plan->plan()) + ':' + id;
        } else if (const auto *removal = update.get<V2::PlanRemoved>()) {
            events << "removed:" + removal->planId();
        }
    }
    return events;
}

// A v1 prompt has no idempotency key, so a failed one cannot be retried.
void AcpClientTest::testV1PromptErrorNoRetry()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--fail-prompt-once"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    QCOMPARE(fixture.promptFailures.size(), 1);
    QVERIFY2(fixture.promptFailures.first().first.contains("Temporary failure"),
             qPrintable(fixture.promptFailures.first().first));
    QVERIFY(!fixture.promptFailures.first().second);
    QVERIFY(!fixture.controller.canRetryPrompt());
}

// A retry sends the failed prompt again with the same idempotency key. A new
// prompt gets a key of its own.
void AcpClientTest::testV2PromptRetry()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--fail-prompt-once"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    QCOMPARE(fixture.promptFailures.size(), 1);
    QVERIFY2(fixture.promptFailures.first().first.contains("Temporary failure"),
             qPrintable(fixture.promptFailures.first().first));
    QVERIFY(fixture.promptFailures.first().second);
    QVERIFY(fixture.controller.canRetryPrompt());

    fixture.controller.retryPrompt();
    QTRY_COMPARE(fixture.promptFinishedCount, 2);
    QVERIFY(findUpdate(fixture.updates, [](const V2::SessionUpdate &update) {
        return isAgentText(update, "retried with same key");
    }));

    fixture.controller.sendPrompt("again", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 3);
    QVERIFY(findUpdate(fixture.updates, [](const V2::SessionUpdate &update) {
        return isAgentText(update, "different key");
    }));
    QCOMPARE(fixture.promptFailures.size(), 1);
}

static int indexOfAgentText(const QList<V2::SessionUpdate> &updates, const QString &text)
{
    for (int i = 0; i < updates.size(); ++i) {
        if (isAgentText(updates.at(i), text))
            return i;
    }
    return -1;
}

static const V2::SubagentUpdate *lastSubagentUpdate(const QList<V2::SessionUpdate> &updates)
{
    const V2::SubagentUpdate *last = nullptr;
    for (const V2::SessionUpdate &update : updates) {
        if (const auto *subagent = update.get<V2::SubagentUpdate>())
            last = subagent;
    }
    return last;
}

static bool hasSessionReference(const QList<V2::SessionUpdate> &updates, const QString &sessionId)
{
    return findUpdate(updates, [&sessionId](const V2::SessionUpdate &update) {
        const auto *toolCall = update.get<V2::ToolCallUpdate>();
        if (!toolCall || !toolCall->content().has_value())
            return false;
        return Utils::anyOf(*toolCall->content(), [&sessionId](const V2::ToolCallContent &content) {
            const auto *reference = std::get_if<V2::SessionReference>(&content);
            return reference && reference->sessionId() == sessionId;
        });
    }) != nullptr;
}

// The updates of a subagent arrive on its own session. Its idle state does not
// end the turn of the parent session.
void AcpClientTest::testV2Subagent()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--subagents"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    const QString sessionId = fixture.createdSessions.first();
    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    const int childText = indexOfAgentText(fixture.updates, "child at work");
    QVERIFY(childText >= 0);
    QCOMPARE(fixture.updateSessionIds.at(childText), "child-1");
    const int childIdle = Utils::indexOf(fixture.updates, [](const V2::SessionUpdate &update) {
        return isStateUpdate(update, "idle");
    });
    QVERIFY(childIdle >= 0);
    QCOMPARE(fixture.updateSessionIds.at(childIdle), "child-1");

    // The turn ended with the last update, the idle state of the parent.
    QCOMPARE(fixture.updateCountsAtPromptFinished, QList<int>{int(fixture.updates.size())});
    QCOMPARE(fixture.updateSessionIds.last(), sessionId);
    QVERIFY(isStateUpdate(fixture.updates.last(), "idle"));

    const V2::SubagentUpdate *subagent = lastSubagentUpdate(fixture.updates);
    QVERIFY(subagent);
    QCOMPARE(subagent->sessionId(), "child-1");
    QVERIFY(subagent->state().has_value());
    QVERIFY(std::holds_alternative<V2::IdleStateUpdate>(*subagent->state()));
    QVERIFY(findUpdate(fixture.updates, [](const V2::SessionUpdate &update) {
        return update.kind() == QLatin1String("session_message");
    }));
    QVERIFY(hasSessionReference(fixture.updates, "child-1"));
    QVERIFY(fixture.errors.isEmpty());
}

// The v1 agent runs subagents only for a client that advertised them.
void AcpClientTest::testV1Subagent()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--subagents"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    const V2::SubagentUpdate *subagent = lastSubagentUpdate(fixture.updates);
    QVERIFY(subagent);
    QCOMPARE(subagent->sessionId(), "child-1");
    QVERIFY(findUpdate(fixture.updates, [](const V2::SessionUpdate &update) {
        return update.kind() == QLatin1String("session_message_chunk");
    }));
    QVERIFY(hasSessionReference(fixture.updates, "child-1"));

    // The chunks of the parent and of the subagent belong to separate messages.
    const int childText = indexOfAgentText(fixture.updates, "child at work");
    QVERIFY(childText >= 0);
    QCOMPARE(fixture.updateSessionIds.at(childText), "child-1");
    const QString childMessageId
        = fixture.updates.at(childText).get<V2::ContentChunk>()->messageId();
    const int parentText = indexOfAgentText(fixture.updates, "handing over");
    QVERIFY(parentText >= 0);
    const QString parentMessageId
        = fixture.updates.at(parentText).get<V2::ContentChunk>()->messageId();
    QVERIFY(parentMessageId != childMessageId);
    // A chunk of the subagent in between does not start a new parent message.
    const int parentContinued = indexOfAgentText(fixture.updates, " and waiting");
    QVERIFY(parentContinued > childText);
    QCOMPARE(fixture.updates.at(parentContinued).get<V2::ContentChunk>()->messageId(),
             parentMessageId);

    // The task the subagent gets does not start a new plan of the parent.
    QList<V2::SessionUpdate> parentUpdates;
    for (int i = 0; i < fixture.updates.size(); ++i) {
        if (fixture.updateSessionIds.at(i) != "child-1")
            parentUpdates.append(fixture.updates.at(i));
    }
    QCOMPARE(planEvents(parentUpdates), QStringList({"items:v1-1", "items:v1-1"}));
    QVERIFY(fixture.errors.isEmpty());
}

// Cancelling a subagent ends its work, not its session or the parent's turn.
void AcpClientTest::testV2SubagentCancel()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--subagents",
                                 "--subagent-wait-cancel"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_VERIFY(hasSessionReference(fixture.updates, "child-1"));
    QCOMPARE(fixture.promptFinishedCount, 0);

    fixture.controller.cancelSession("child-1");
    QTRY_COMPARE(fixture.promptFinishedCount, 1);
    QCOMPARE(fixture.stopReasons, QList<std::optional<QString>>{QString("end_turn")});
    const V2::SubagentUpdate *subagent = lastSubagentUpdate(fixture.updates);
    QVERIFY(subagent);
    QVERIFY(subagent->state().has_value());
    const auto *idle = std::get_if<V2::IdleStateUpdate>(&*subagent->state());
    QVERIFY(idle);
    QCOMPARE(idle->stopReason().asOptional(), std::optional<QString>("cancelled"));
}

// The v1 agent sends plans by ID only to a client that advertised them.
void AcpClientTest::testV1Plans()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--plans"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    QCOMPARE(planEvents(fixture.updates),
             QStringList({"items:plan-a", "items:plan-a", "markdown:plan-b", "removed:plan-a"}));
    QVERIFY(fixture.errors.isEmpty());
}

// A plan without ID replaces the previous one only within a turn, live or
// replayed, so each turn shows its own plan.
void AcpClientTest::testV1LegacyPlans()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--sessions", "1", "--updates-all"});

    fixture.controller.loadSession("session-1",
                                   Utils::FilePath::fromUserInput(QDir::currentPath()));
    QTRY_COMPARE(fixture.loadedSessions.size(), 1);
    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);
    fixture.controller.sendPrompt("again", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 2);

    QCOMPARE(planEvents(fixture.updates),
             QStringList({"items:v1-1", "items:v1-2", "items:v1-2", "items:v1-3",
                          "items:v1-4"}));
    QVERIFY(fixture.errors.isEmpty());
}

void AcpClientTest::testV2Plans()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--plans"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    QCOMPARE(planEvents(fixture.updates),
             QStringList({"items:plan-1", "items:plan-a", "items:plan-a", "markdown:plan-b",
                          "removed:plan-a"}));
    const V2::SessionUpdate *markdown = findUpdate(fixture.updates, [](const auto &update) {
        const auto *plan = update.template get<V2::PlanUpdate>();
        return plan && std::holds_alternative<V2::PlanMarkdown>(plan->plan());
    });
    QVERIFY(markdown);
    const auto &plan = std::get<V2::PlanMarkdown>(markdown->get<V2::PlanUpdate>()->plan());
    QVERIFY(plan.path().has_value());
    QVERIFY(Utils::FilePath::fromUserInput(*plan.path()).isAbsolutePath());
    QVERIFY(fixture.errors.isEmpty());
}

// The agent waits for tool_call/cancel, so the turn only ends if the request
// was sent and accepted.
void AcpClientTest::testV2CancelToolCall()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--cancellable-tool-call"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_VERIFY(findUpdate(fixture.updates, [](const V2::SessionUpdate &update) {
        const auto *toolCall = update.get<V2::ToolCallUpdate>();
        return toolCall && toolCall->capabilities().has_value()
               && toolCall->capabilities()->cancel().has_value();
    }));

    fixture.controller.cancelToolCall("tool-cancellable");
    QTRY_COMPARE(fixture.promptFinishedCount, 1);
    QVERIFY(hasToolCallStatus(fixture.updates, "tool-cancellable",
                              V2::ToolCallStatus::cancelled));
    QVERIFY2(fixture.errors.isEmpty(), qPrintable(fixture.errors.join("; ")));
}

void AcpClientTest::testV2CancelTerminal()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--cancellable-terminal"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    fixture.controller.sendPrompt("hello", {}, false);
    QTRY_VERIFY(findUpdate(fixture.updates, [](const V2::SessionUpdate &update) {
        const auto *terminal = update.get<V2::TerminalUpdate>();
        return terminal && terminal->capabilities().has_value();
    }));

    fixture.controller.cancelTerminal("term-1");
    QTRY_COMPARE(fixture.promptFinishedCount, 1);
    QVERIFY(findUpdate(fixture.updates, [](const V2::SessionUpdate &update) {
        const auto *terminal = update.get<V2::TerminalUpdate>();
        return terminal && terminal->exitStatus().has_value();
    }));
    QVERIFY2(fixture.errors.isEmpty(), qPrintable(fixture.errors.join("; ")));
}

void AcpClientTest::testV2BackgroundWork()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--background-work"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.createdSessions.size(), 1);
    fixture.controller.sendPrompt("first", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 1);

    const auto background = lastBackground(fixture.updates);
    QVERIFY(background);
    QCOMPARE(background->size(), 1);
    const auto *toolCall = std::get_if<V2::BackgroundToolCall>(&background->first());
    QVERIFY(toolCall);
    QCOMPARE(toolCall->toolCallId(), "tool-background");
    QVERIFY(!hasToolCallStatus(fixture.updates, "tool-background",
                               V2::ToolCallStatus::completed));

    fixture.controller.sendPrompt("second", {}, false);
    QTRY_COMPARE(fixture.promptFinishedCount, 2);
    // Completed, and not started again.
    const qsizetype completed = Utils::indexOf(fixture.updates, [](const V2::SessionUpdate &u) {
        const auto *toolCall = u.get<V2::ToolCallUpdate>();
        return toolCall && toolCall->toolCallId() == QLatin1String("tool-background")
               && toolCall->status().asOptional() == V2::ToolCallStatus::completed;
    });
    QVERIFY(completed >= 0);
    QVERIFY(!hasToolCallStatus(fixture.updates.mid(completed), "tool-background",
                               V2::ToolCallStatus::in_progress));
    const auto backgroundAfter = lastBackground(fixture.updates);
    QVERIFY(backgroundAfter);
    QVERIFY(backgroundAfter->isEmpty());
    QVERIFY(fixture.errors.isEmpty());
}

void AcpClientTest::testV2StopReason()
{
    {
        ControllerFixture fixture;
        CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--stop-reason", "max_tokens"});
        fixture.controller.createNewSession();
        QTRY_COMPARE(fixture.createdSessions.size(), 1);
        fixture.controller.sendPrompt("hello", {}, false);
        QTRY_COMPARE(fixture.stopReasons.size(), 1);
        QCOMPARE(fixture.stopReasons.first().value_or(QString()), "max_tokens");
        QVERIFY(fixture.errors.isEmpty());
    }
    {
        ControllerFixture fixture;
        CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--stop-reason", "error"});
        fixture.controller.createNewSession();
        QTRY_COMPARE(fixture.createdSessions.size(), 1);
        fixture.controller.sendPrompt("hello", {}, false);
        QTRY_COMPARE(fixture.stopReasons.size(), 1);
        QCOMPARE(fixture.stopReasons.first().value_or(QString()), "error");
        QCOMPARE(fixture.errors.size(), 1);
        QVERIFY2(fixture.errors.first().contains("Model overloaded"),
                 qPrintable(fixture.errors.first()));
    }
}

void AcpClientTest::testV2SystemPrompt()
{
    {
        ControllerFixture fixture;
        fixture.systemPrompt = "Be brief.";
        fixture.systemPromptOverride = true;
        CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--system-prompt"});
        fixture.controller.createNewSession();
        QTRY_COMPARE(fixture.createdSessions.size(), 1);
        fixture.controller.sendPrompt("hello", {}, false);
        QTRY_COMPARE(fixture.promptFinishedCount, 1);
        QVERIFY(findUpdate(fixture.updates, [](const V2::SessionUpdate &update) {
            return isAgentText(update, "system-prompt:override:Be brief.");
        }));
    }
    {
        // Without the capability, nothing is sent.
        ControllerFixture fixture;
        fixture.systemPrompt = "Be brief.";
        CONNECT_CONTROLLER(fixture, {"--protocol-version", "2"});
        fixture.controller.createNewSession();
        QTRY_COMPARE(fixture.createdSessions.size(), 1);
        fixture.controller.sendPrompt("hello", {}, false);
        QTRY_COMPARE(fixture.promptFinishedCount, 1);
        QVERIFY(!findUpdate(fixture.updates, [](const V2::SessionUpdate &update) {
            return isAgentText(update, "system-prompt:append:Be brief.")
                   || isAgentText(update, "system-prompt:override:Be brief.");
        }));
    }
}

void AcpClientTest::testV2AvailableCommandsOnNewSession()
{
    ControllerFixture fixture;
    CONNECT_CONTROLLER(fixture, {"--protocol-version", "2", "--available-commands"});

    fixture.controller.createNewSession();
    QTRY_COMPARE(fixture.availableCommands.size(), 1);
    const auto *command = std::get_if<V2::Command>(&fixture.availableCommands.first());
    QVERIFY(command);
    QCOMPARE(command->name(), "review");
}

// --- Tier 4b: presentation of ACP v2 additions --------------------------------

void AcpClientTest::testMessageViewNotice()
{
    AcpMessageView view;
    view.addNotice(V2::Notice()
                       .severity(V2::NoticeSeverity::warning)
                       .title("Rate limited")
                       .description("Retrying <soon>."));
    const QList<QWidget *> notices = view.findChildren<QWidget *>("notice");
    QCOMPARE(notices.size(), 1);
    const auto *label = static_cast<const Utils::InfoLabel *>(
        notices.first()->findChild<QLabel *>());
    QVERIFY(label);
    QCOMPARE(label->type(), Utils::InfoLabelType::Warning);
    QVERIFY(label->text().contains("Rate limited"));
    QVERIFY(label->text().contains("Retrying &lt;soon&gt;."));
}

void AcpClientTest::testMessageViewCompaction()
{
    AcpMessageView view;
    const auto title = [&view] {
        const QWidget *compaction = view.findChild<QWidget *>("compaction");
        return compaction ? compaction->findChild<Utils::ElidingLabel *>()->text() : QString();
    };
    const auto summary = [&view] {
        return view.findChild<QWidget *>("compaction")
            ->findChild<Utils::MarkdownBrowser *>()->toPlainText();
    };

    view.appendCompactionSummary(V2::CompactionSummaryChunk()
                                     .compactionId("c-1")
                                     .content(V2::TextContent().text("Part one. ")));
    view.appendCompactionSummary(V2::CompactionSummaryChunk()
                                     .compactionId("c-1")
                                     .content(V2::TextContent().text("Part two.")));
    QCOMPARE(view.findChildren<QWidget *>("compaction").size(), 1);
    QCOMPARE(title(), "Compacting context...");
    QCOMPARE(summary(), "Part one. Part two.");

    // An omitted summary leaves it alone.
    view.updateCompaction(V2::CompactionUpdate()
                              .compactionId("c-1")
                              .status(V2::CompactionStatus::completed));
    QCOMPARE(title(), "Context compacted");
    QCOMPARE(summary(), "Part one. Part two.");

    view.updateCompaction(V2::CompactionUpdate()
                              .compactionId("c-1")
                              .status(V2::CompactionStatus::failed)
                              .error(QString("No space"))
                              .summary(std::nullopt));
    QCOMPARE(title(), "Context compaction failed: No space");
    QCOMPARE(summary(), QString());
    QCOMPARE(view.findChildren<QWidget *>("compaction").size(), 1);

    // An omitted error leaves it alone.
    view.updateCompaction(V2::CompactionUpdate()
                              .compactionId("c-1")
                              .status(V2::CompactionStatus::failed)
                              .summary({V2::TextContent().text("Late summary.")}));
    QCOMPARE(title(), "Context compaction failed: No space");
    QCOMPARE(summary(), "Late summary.");

    view.updateCompaction(V2::CompactionUpdate()
                              .compactionId("c-1")
                              .status(V2::CompactionStatus::failed)
                              .error(std::nullopt));
    QCOMPARE(title(), "Context compaction failed");

    // An omitted status leaves it alone.
    view.updateCompaction(V2::CompactionUpdate()
                              .compactionId("c-1")
                              .summary({V2::TextContent().text("Final summary.")}));
    QCOMPARE(title(), "Context compaction failed");
    QCOMPARE(summary(), "Final summary.");

    // A null status resets it to in progress.
    view.updateCompaction(V2::CompactionUpdate()
                              .compactionId("c-1")
                              .status(std::nullopt));
    QCOMPARE(title(), "Compacting context...");
}

static QString planText(const QWidget *plan)
{
    QString text;
    for (const QLabel *label : plan->findChildren<QLabel *>())
        text += label->text();
    for (const Utils::MarkdownBrowser *browser : plan->findChildren<Utils::MarkdownBrowser *>())
        text += browser->toPlainText();
    return text;
}

void AcpClientTest::testMessageViewPlans()
{
    AcpMessageView view;
    const auto plans = [&view] { return view.findChildren<QWidget *>("plan"); };
    const auto items = [](const QString &id, const QString &content) {
        return V2::PlanUpdate().plan(V2::PlanItems().planId(id).addEntry(
            V2::PlanEntry().content(content).status(V2::PlanEntryStatus::pending)));
    };

    view.updatePlan(items("a", "first entry"));
    QCOMPARE(plans().size(), 1);
    const QPointer<QWidget> planA = plans().first();
    QVERIFY(planText(planA).contains("first entry"));

    // An update with the same ID replaces the plan in place.
    view.updatePlan(items("a", "second entry"));
    QCOMPARE(plans().size(), 1);
    QCOMPARE(plans().first(), planA.data());
    QVERIFY(planText(planA).contains("second entry"));
    QVERIFY(!planText(planA).contains("first entry"));

    // A plan of a type this client does not know is ignored.
    const auto unknown = [](const QString &id) {
        return V2::PlanUpdate().plan(QJsonObject{{"type", "_vendor"}, {"planId", id}});
    };
    view.updatePlan(unknown("a"));
    view.updatePlan(unknown("c"));
    QCOMPARE(plans(), QList<QWidget *>{planA});
    QVERIFY(planText(planA).contains("second entry"));

    view.updatePlan(V2::PlanUpdate().plan(V2::PlanMarkdown()
                                              .planId("b")
                                              .content("Markdown plan")
                                              .path(QString("/plans/b.md"))));
    QCOMPARE(plans().size(), 2);
    QWidget *planB = plans().last();
    QVERIFY(planText(planB).contains("Markdown plan"));
    QAbstractButton *openB = buttonWithText(planB, Tr::tr("Open"));
    QVERIFY(openB);
    QVERIFY(!openB->isHidden());

    // The type of a plan can change. A plan without a file cannot be opened.
    view.updatePlan(V2::PlanUpdate().plan(V2::PlanMarkdown().planId("a").content("Now text")));
    QCOMPARE(plans().size(), 2);
    QCOMPARE(plans().first(), planA.data());
    QVERIFY(planText(planA).contains("Now text"));
    QVERIFY(!planText(planA).contains("second entry"));
    QVERIFY(buttonWithText(planA, Tr::tr("Open"))->isHidden());

    // Neither can a plan with a relative path.
    view.updatePlan(V2::PlanUpdate().plan(
        V2::PlanMarkdown().planId("a").content("Now text").path(QString("plans/a.md"))));
    QVERIFY(buttonWithText(planA, Tr::tr("Open"))->isHidden());

    view.removePlan(V2::PlanRemoved().planId("a"));
    QVERIFY(!planA);
    QCOMPARE(plans(), QList<QWidget *>{planB});

    // A removal for an unknown ID is ignored.
    view.removePlan(V2::PlanRemoved().planId("unknown"));
    QCOMPARE(plans(), QList<QWidget *>{planB});
}

void AcpClientTest::testMessageViewPromptError()
{
    AcpMessageView view;
    QSignalSpy retrySpy(&view, &AcpMessageView::retryPromptRequested);
    const auto retryButtons = [&view] {
        return Utils::filtered(view.findChildren<QAbstractButton *>(),
                               [](const QAbstractButton *button) {
                                   return button->text() == Tr::tr("Retry");
                               });
    };

    view.addPromptError("Not retryable", false);
    QCOMPARE(view.findChildren<QWidget *>("promptError").size(), 1);
    QVERIFY(retryButtons().isEmpty());

    // Only the latest failure can be retried.
    view.addPromptError("First failure", true);
    view.addPromptError("Second failure", true);
    QCOMPARE(view.findChildren<QWidget *>("promptError").size(), 3);
    QCOMPARE(retryButtons().size(), 1);
    QVERIFY(view.findChildren<QWidget *>("promptError").last()->isAncestorOf(
        retryButtons().first()));

    retryButtons().first()->click();
    QCOMPARE(retrySpy.size(), 1);
    QTRY_VERIFY(retryButtons().isEmpty());

    // A new prompt ends the chance to retry the failed one.
    view.addPromptError("Third failure", true);
    QCOMPARE(retryButtons().size(), 1);
    view.addUserMessage("next prompt");
    QVERIFY(retryButtons().isEmpty());
    QCOMPARE(retrySpy.size(), 1);
}

static QString labelText(const QWidget *parent, const QString &objectName)
{
    const auto *label = parent->findChild<QLabel *>(objectName);
    return label ? label->text() : QString();
}

static V2::SessionUpdate parsedUpdate(const QJsonObject &json)
{
    const auto update = V2::fromJson<V2::SessionUpdate>(QJsonValue(json));
    QTC_ASSERT(update, return {});
    return *update;
}

void AcpClientTest::testMessageViewSubagent()
{
    AcpMessageView view;
    view.setSessionId("parent");
    QSignalSpy cancelSpy(&view, &AcpMessageView::subagentCancelRequested);
    QSignalSpy shownSpy(&view, &AcpMessageView::subagentShown);
    QWidget *list = view.subagentList();
    QWidget *page = view.subagentPage();
    const auto rows = [list] { return list->findChildren<QWidget *>("subagentRow"); };
    QVERIFY(list->isHidden());

    view.updateSubagent(V2::SubagentUpdate()
                            .sessionId("child")
                            .title(QString("Explorer"))
                            .description(QString("Looks around."))
                            .capabilities(V2::SubagentSessionCapabilities().cancel(
                                V2::SessionCancelCapabilities()))
                            .state(V2::StateUpdate(V2::RunningStateUpdate())));

    // One item tells about the subagents, and lists them when expanded.
    QVERIFY(!list->isHidden());
    QCOMPARE(labelText(list, "subagentSummary"), Tr::tr("%n subagent(s) running", nullptr, 1));
    QVERIFY(static_cast<CollapsibleFrame *>(list)->isCollapsed());
    QCOMPARE(rows().size(), 1);
    QWidget *row = rows().first();
    QCOMPARE(labelText(row, "subagentTitle"), "Explorer");
    QCOMPARE(labelText(row, "subagentState"), Tr::tr("Running"));
    QVERIFY(!view.widget()->isAncestorOf(row));

    // Clicking the subagent shows its page.
    QTest::mouseClick(row, Qt::LeftButton);
    QCOMPARE(shownSpy.size(), 1);
    QCOMPARE(shownSpy.last().first().toString(), "child");
    QCOMPARE(view.shownSubagent(), "child");
    QCOMPARE(labelText(page, "subagentPageTitle"), "Explorer");
    QCOMPARE(labelText(page, "subagentPageState"), Tr::tr("Running"));
    QCOMPARE(labelText(page, "subagentPageDescription"), "Looks around.");
    AcpMessageView *childView = view.findSubagentView("child");
    QVERIFY(childView);
    QVERIFY(childView != &view);
    QVERIFY(page->isAncestorOf(childView));
    QCOMPARE(page->findChild<QStackedWidget *>()->currentWidget(), childView);

    QAbstractButton *cancel = buttonWithText(page, Tr::tr("Cancel"));
    QVERIFY(cancel);
    QVERIFY(!cancel->isHidden());
    cancel->click();
    QCOMPARE(cancelSpy.size(), 1);
    QCOMPARE(cancelSpy.first().first().toString(), "child");
    QVERIFY(cancel->isHidden());

    // Omitted fields are kept, null ones are cleared.
    view.updateSubagent(V2::SubagentUpdate().sessionId("child"));
    QCOMPARE(rows().size(), 1);
    QCOMPARE(labelText(row, "subagentTitle"), "Explorer");
    QCOMPARE(labelText(row, "subagentState"), Tr::tr("Running"));
    view.updateSubagent(V2::SubagentUpdate().sessionId("child").title(std::nullopt));
    QCOMPARE(labelText(row, "subagentTitle"), Tr::tr("Subagent"));
    QCOMPARE(labelText(page, "subagentPageTitle"), Tr::tr("Subagent"));

    view.updateSubagent(V2::SubagentUpdate().sessionId("child").state(
        V2::StateUpdate(V2::RequiresActionStateUpdate())));
    QCOMPARE(labelText(row, "subagentState"), Tr::tr("Waiting for your action"));
    QVERIFY(!cancel->isHidden());

    // An unknown state keeps the last confirmed one as last known.
    view.updateSubagent(V2::SubagentUpdate().sessionId("child").state(
        V2::StateUpdate(V2::UnknownStateUpdate())));
    QCOMPARE(labelText(row, "subagentState"), Tr::tr("Activity unknown"));
    QCOMPARE(row->findChild<QLabel *>("subagentState")->toolTip(),
             Tr::tr("Last known: %1").arg(Tr::tr("Waiting for your action")));

    // The subagent reports its own state on its session, too.
    childView->applySessionUpdate(parsedUpdate({{"sessionUpdate", "state_update"},
                                                {"state", "idle"},
                                                {"stopReason", "error"},
                                                {"error", QJsonObject{{"code", -32603},
                                                                      {"message", "Crashed"}}}}));
    QCOMPARE(labelText(row, "subagentState"), Tr::tr("Failed: %1").arg("Crashed"));
    QCOMPARE(labelText(list, "subagentSummary"), Tr::tr("%n subagent(s)", nullptr, 1));
    QVERIFY(cancel->isHidden());

    // Running in the background is listed by the parent.
    view.updateSubagent(V2::SubagentUpdate().sessionId("child").state(
        V2::StateUpdate(V2::RunningStateUpdate())));
    view.setBackgroundWork({V2::BackgroundSubagent().sessionId("child")});
    QCOMPARE(labelText(row, "subagentState"), Tr::tr("Running in the background"));
    view.setBackgroundWork({});
    QCOMPARE(labelText(row, "subagentState"), Tr::tr("Running"));

    // Idle in the foreground, a subagent may still work in the background,
    // whether it lists that work itself or its parent lists it. Idle ends the
    // turn, so a terminal no tool call references is shown.
    childView->updateTerminal(V2::TerminalUpdate().terminalId("child-term").command("ls"));
    QWidget *childTerminal = childView->findChildren<QWidget *>("terminal").last();
    QVERIFY(!childTerminal->isVisibleTo(childView));
    view.updateSubagent(V2::SubagentUpdate().sessionId("child").state(V2::StateUpdate(
        V2::IdleStateUpdate().stopReason(QString("end_turn")).background(
            QList<V2::BackgroundWork>{V2::BackgroundToolCall().toolCallId("sleep")}))));
    QVERIFY(childTerminal->isVisibleTo(childView));
    QCOMPARE(labelText(row, "subagentState"), Tr::tr("Running in the background"));
    QCOMPARE(labelText(list, "subagentSummary"), Tr::tr("%n subagent(s) running", nullptr, 1));
    view.updateSubagent(V2::SubagentUpdate().sessionId("child").state(V2::StateUpdate(
        V2::IdleStateUpdate().stopReason(QString("end_turn")).background(
            QList<V2::BackgroundWork>{}))));
    QCOMPARE(labelText(row, "subagentState"), Tr::tr("Finished"));
    QCOMPARE(labelText(list, "subagentSummary"), Tr::tr("%n subagent(s)", nullptr, 1));
    view.setBackgroundWork({V2::BackgroundSubagent().sessionId("child")});
    QCOMPARE(labelText(row, "subagentState"), Tr::tr("Running in the background"));
    QCOMPARE(labelText(list, "subagentSummary"), Tr::tr("%n subagent(s) running", nullptr, 1));
    view.setBackgroundWork({});
    view.updateSubagent(V2::SubagentUpdate().sessionId("child").state(
        V2::StateUpdate(V2::RunningStateUpdate())));

    // Without a state, the activity is not confirmed. Without capabilities,
    // the subagent cannot be cancelled.
    view.updateSubagent(V2::SubagentUpdate().sessionId("child").state(std::nullopt));
    QCOMPARE(labelText(row, "subagentState"), QString());
    QVERIFY(!cancel->isHidden());
    view.updateSubagent(V2::SubagentUpdate().sessionId("child").capabilities(std::nullopt));
    QVERIFY(cancel->isHidden());

    // The transcript of the subagent is shown on its page.
    childView->applySessionUpdate(parsedUpdate({{"sessionUpdate", "agent_message_chunk"},
                                                {"messageId", "m-1"},
                                                {"content", QJsonObject{{"type", "text"},
                                                                        {"text", "inner"}}}}));
    childView->finishAgentMessage();
    QVERIFY(Utils::anyOf(childView->findChildren<Utils::MarkdownBrowser *>(),
                         [](const Utils::MarkdownBrowser *browser) {
                             return browser->toPlainText().contains("inner");
                         }));
    QVERIFY(!Utils::anyOf(view.widget()->findChildren<Utils::MarkdownBrowser *>(),
                          [](const Utils::MarkdownBrowser *browser) {
                              return browser->toPlainText().contains("inner");
                          }));

    // A subagent asks for permission in the transcript of the main agent, under
    // its own name, even for a tool call whose ID the main agent uses too.
    const auto detailTitled = [&view](const QString &title) {
        return Utils::findOrDefault(
            view.widget()->findChildren<ToolCallDetailWidget *>(),
            [&title](const ToolCallDetailWidget *detail) {
                return Utils::anyOf(detail->findChildren<QLabel *>(),
                                    [&title](const QLabel *label) {
                                        return label->text() == title;
                                    });
            });
    };
    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("call-1")
                            .title("Main tool")
                            .status(V2::ToolCallStatus::in_progress));
    view.openSubagent("child");
    view.addPermissionRequest(
        QJsonValue(41),
        V2::RequestPermissionRequest()
            .sessionId("child")
            .title("Child tool")
            .subject(V2::ToolCallPermissionSubject().toolCall(
                V2::ToolCallUpdate()
                    .toolCallId("call-1")
                    .title("Child tool")
                    .capabilities(V2::ToolCallCapabilities().cancel(
                        V2::ToolCallCancelCapabilities()))))
            .addOption(V2::PermissionOption()
                           .optionId("allow")
                           .name("Allow")
                           .kind(V2::PermissionOptionKind::allow_once)));
    ToolCallDetailWidget *mainDetail = detailTitled("Main tool");
    ToolCallDetailWidget *childDetail = detailTitled(
        Tr::tr("%1: %2").arg(view.sessionDisplayName("child"), "Child tool"));
    QVERIFY(mainDetail);
    QVERIFY(childDetail);
    QVERIFY(mainDetail != childDetail);
    // The request is answered in the main transcript, so that is shown.
    QVERIFY(view.shownSubagent().isEmpty());
    QVERIFY(!buttonWithText(mainDetail, "Allow"));
    QVERIFY(buttonWithText(childDetail, "Allow"));
    // The card cannot cancel the tool call: the main session does not own it.
    const QAbstractButton *childCancel = buttonWithText(childDetail, Tr::tr("Cancel"));
    QVERIFY(!childCancel || childCancel->isHidden());
    // The end of the parent's turn does not end the subagent's tool call.
    view.setPrompting(true);
    view.setPrompting(false);
    QVERIFY(childDetail->status() == V2::ToolCallStatus::pending);
    // The card follows the tool call that the subagent runs once allowed.
    buttonWithText(childDetail, "Allow")->click();
    childView->updateToolCall(
        V2::ToolCallUpdate().toolCallId("call-1").status(V2::ToolCallStatus::completed));
    QVERIFY(childDetail->status() == V2::ToolCallStatus::completed);
    view.setPrompting(true);
    view.setPrompting(false);
    QVERIFY(childDetail->status() == V2::ToolCallStatus::completed);
    QVERIFY(Utils::anyOf(childView->findChildren<QLabel *>(), [](const QLabel *label) {
        return label->text() == "Child tool";
    }));

    // Thoughts follow the setting in the transcripts of subagents, too.
    const bool thoughtsWereVisible = view.thoughtsVisible();
    const QScopeGuard restoreThoughts(
        [&view, thoughtsWereVisible] { view.setThoughtsVisible(thoughtsWereVisible); });
    view.setThoughtsVisible(true);
    childView->appendAgentThought("pondering");
    const QLabel *thought = Utils::findOrDefault(childView->findChildren<QLabel *>(),
                                                 [](const QLabel *label) {
                                                     return label->text() == "pondering";
                                                 });
    QVERIFY(thought);
    QVERIFY(thought->isVisibleTo(childView->widget()));
    view.setThoughtsVisible(false);
    QVERIFY(!childView->thoughtsVisible());
    QVERIFY(!thought->isVisibleTo(childView->widget()));
    view.setThoughtsVisible(true);
    QVERIFY(thought->isVisibleTo(childView->widget()));

    // A subagent may not offer to cancel its tool calls on its own.
    childView->updateToolCall(V2::ToolCallUpdate()
                                  .toolCallId("child-tool")
                                  .title("Child tool")
                                  .status(V2::ToolCallStatus::in_progress)
                                  .capabilities(V2::ToolCallCapabilities().cancel(
                                      V2::ToolCallCancelCapabilities())));
    QVERIFY(Utils::allOf(childView->findChildren<QAbstractButton *>(),
                         [](const QAbstractButton *button) {
                             return button->text() != Tr::tr("Cancel") || button->isHidden();
                         }));

    // Subagents of subagents are listed with all others.
    childView->updateSubagent(V2::SubagentUpdate().sessionId("grandchild").title(QString("Deep")));
    QVERIFY(view.findSubagentView("grandchild"));
    QCOMPARE(childView->findSubagentView("grandchild"), view.findSubagentView("grandchild"));
    QCOMPARE(view.sessionDisplayName("grandchild"), "Deep");
    QCOMPARE(rows().size(), 2);

    // Back returns to the main agent, as does a new prompt.
    page->findChild<QAbstractButton *>("subagentBack")->click();
    QCOMPARE(shownSpy.last().first().toString(), QString());
    QCOMPARE(view.shownSubagent(), QString());
    view.openSubagent("grandchild");
    QCOMPARE(labelText(page, "subagentPageTitle"), "Deep");
    view.addUserMessage("next prompt");
    QCOMPARE(view.shownSubagent(), QString());

    view.openSubagent("child");
    view.clear();
    QVERIFY(rows().isEmpty());
    QVERIFY(list->isHidden());
    QCOMPARE(view.shownSubagent(), QString());
    QVERIFY(!view.findSubagentView("child"));
}

void AcpClientTest::testMessageViewSessionMessage()
{
    AcpMessageView view;
    view.setSessionId("parent");
    view.updateSubagent(V2::SubagentUpdate().sessionId("child").title(QString("Explorer")));
    const auto messages = [&view] {
        return Utils::filtered(view.findChildren<QWidget *>("sessionMessage"),
                               [&view](const QWidget *message) {
                                   return !view.subagentPage()->isAncestorOf(message);
                               });
    };
    const auto text = [](const QWidget *message) {
        return message->findChild<Utils::MarkdownBrowser *>()->toPlainText();
    };

    // A chunk may arrive before the message names its participants.
    view.appendSessionMessage(V2::SessionMessageChunk().messageId("m").content(
        V2::TextContent().text("Find ")));
    QCOMPARE(messages().size(), 1);
    QWidget *message = messages().first();
    QCOMPARE(labelText(message, "sessionMessageHeader"), Tr::tr("Message"));
    auto *open = message->findChild<QAbstractButton *>("sessionMessageOpen");
    QVERIFY(open);
    QVERIFY(open->text().isEmpty());
    QVERIFY(!open->icon().isNull());
    QVERIFY(open->isHidden());
    // The card paints the background of the text.
    QVERIFY(!message->findChild<Utils::MarkdownBrowser *>()->viewport()->autoFillBackground());

    view.updateSessionMessage(V2::SessionMessage()
                                  .messageId("m")
                                  .senderSessionId(QString("parent"))
                                  .recipientSessionId(QString("child")));
    QCOMPARE(labelText(message, "sessionMessageHeader"),
             Tr::tr("Message to %1").arg("Explorer"));
    view.appendSessionMessage(V2::SessionMessageChunk().messageId("m").content(
        V2::TextContent().text("the bug")));
    QCOMPARE(text(message), "Find the bug");
    QCOMPARE(messages().size(), 1);

    // Collapsed, the message is previewed in one line beside its header.
    QVERIFY(static_cast<CollapsibleFrame *>(message)->isCollapsed());
    QCOMPARE(labelText(message, "sessionMessagePreview"), "Find the bug");
    const QString longText
        = QStringList{" You are a timer. Run this PowerShell command once: "
                      "`start=$($s.ToString('HH:mm:ss'))" + QString("x").repeated(200)
                          + "`. Then reply with exactly the timestamp it prints.",
                      "```",
                      "Start-Sleep -Seconds 30; Get-Date -Format o; " + QString("x").repeated(200),
                      "```"}
              .join(QChar::LineFeed);
    view.appendSessionMessage(V2::SessionMessageChunk().messageId("m").content(
        V2::TextContent().text(longText)));
    QVERIFY(!labelText(message, "sessionMessagePreview").contains(QChar::LineFeed));

    // Expanded, the message itself is shown. The button keeps its size, and
    // a word wider than the view does not widen the transcript.
    view.resize(600, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    // Collapsed, the long preview gives way to the header.
    auto *headerLabel = message->findChild<QLabel *>("sessionMessageHeader");
    QCOMPARE(headerLabel->width(), headerLabel->sizeHint().width());
    const int collapsedButtonWidth = open->width();
    static_cast<CollapsibleFrame *>(message)->setCollapsed(false);
    QVERIFY(message->findChild<QLabel *>("sessionMessagePreview")->isHidden());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    QCOMPARE(open->width(), collapsedButtonWidth);
    QCOMPARE(open->width(), open->sizeHint().width());
    QTRY_VERIFY2(view.widget()->width() <= view.viewport()->width(),
                 qPrintable(QString("%1 > %2").arg(view.widget()->width())
                                .arg(view.viewport()->width())));

    // The subagent it was sent to can be opened from the message.
    QVERIFY(!open->isHidden());
    open->click();
    QCOMPARE(view.shownSubagent(), "child");
    view.closeSubagent();

    view.updateSessionMessage(V2::SessionMessage().messageId("m").content(std::nullopt));
    QCOMPARE(text(message), QString());
    QCOMPARE(labelText(message, "sessionMessageHeader"),
             Tr::tr("Message to %1").arg("Explorer"));

    // The subagent sees the message as one from its parent.
    AcpMessageView *childView = view.findSubagentView("child");
    childView->updateSessionMessage(V2::SessionMessage()
                                        .messageId("incoming")
                                        .senderSessionId(QString("parent"))
                                        .recipientSessionId(QString("child"))
                                        .content({V2::TextContent().text("Find the bug")}));
    const QWidget *incoming = childView->findChild<QWidget *>("sessionMessage");
    QVERIFY(incoming);
    QCOMPARE(labelText(incoming, "sessionMessageHeader"),
             Tr::tr("Message from %1").arg(Tr::tr("the parent session")));
    QVERIFY(incoming->findChild<QAbstractButton *>("sessionMessageOpen")->isHidden());
}

void AcpClientTest::testMessageViewSessionReference()
{
    AcpMessageView view;
    view.setSessionId("parent");
    view.updateSubagent(V2::SubagentUpdate().sessionId("child").title(QString("Explorer")));
    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("delegate")
                            .title("Delegate")
                            .status(V2::ToolCallStatus::completed)
                            .content(QList<V2::ToolCallContent>{
                                V2::SessionReference().sessionId("child"),
                                V2::SessionReference().sessionId("unknown")}));
    const QList<QLabel *> references = view.findChildren<QLabel *>("sessionReference");
    QCOMPARE(references.size(), 2);
    QCOMPARE(references.at(0)->text(), Tr::tr("Subagent: %1").arg("Explorer"));
    QCOMPARE(references.at(1)->text(),
             Tr::tr("Subagent: %1").arg(Tr::tr("another session")));
}

// The location of a tool call opens its file at its line.
void AcpClientTest::testMessageViewToolCallLocationOpensFileAtLine()
{
    QTemporaryDir dir;
    const FilePath file = FilePath::fromUserInput(dir.path()) / "main.cpp";
    QVERIFY(file.writeFileContents("one\ntwo\nthree\nfour\n"));
    AcpMessageView view;
    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("read")
                            .title("Read main.cpp")
                            .status(V2::ToolCallStatus::completed)
                            .locations(QList<V2::ToolCallLocation>{
                                V2::ToolCallLocation().path(file.path()).line(3)}));
    const QList<QLabel *> locations
        = Utils::filtered(view.findChildren<QLabel *>(), [](const QLabel *label) {
              return label->text().contains("main.cpp:3");
          });
    QCOMPARE(locations.size(), 1);
    // A file that cannot be opened shows a modal error; close it, so that the test fails
    // instead of waiting.
    QTimer::singleShot(0, [] {
        if (QWidget *dialog = QApplication::activeModalWidget())
            dialog->close();
    });

    emit locations.first()->linkActivated(locations.first()->text());

    Core::IEditor *editor = Core::EditorManager::currentEditor();
    QVERIFY(editor);
    const auto closeEditor = qScopeGuard(
        [editor] { Core::EditorManager::closeDocuments({editor->document()}, false); });
    QCOMPARE(editor->document()->filePath(), file);
    QCOMPARE(editor->currentLine(), 3);
}

static QWidget *startSubagentChat(AcpChatWidget &widget, const QStringList &arguments,
                                  AcpChatTab **startedTab)
{
    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo(arguments);
    if (QTest::currentTestFailed())
        return nullptr;
    static QTemporaryDir tempDir;
    widget.startChat(info, FilePath::fromUserInput(tempDir.path()), "hello",
                     [startedTab](AcpChatTab *tab) { *startedTab = tab; });
    return *startedTab;
}

// The subagents are listed above the input. Opening one shows its transcript
// in place of the chat of the main agent, until going back.
void AcpClientTest::testChatWidgetSubagent()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    AcpChatWidget widget;
    AcpChatTab *tab = nullptr;
    startSubagentChat(widget, {"--protocol-version", "2", "--subagents"}, &tab);
    QVERIFY(tab);
    QSignalSpy finished(tab, &AcpChatTab::autoStartedTurnFinished);
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 15000);

    auto *panel = tab->findChild<ChatPanel *>();
    QVERIFY(panel);
    AcpMessageView *view = panel->messageView();
    auto *list = panel->findChild<CollapsibleFrame *>("subagentList");
    QVERIFY(list);
    QVERIFY(!view->isAncestorOf(list));
    QCOMPARE(labelText(list, "subagentSummary"), Tr::tr("%n subagent(s)", nullptr, 1));
    const QList<QWidget *> rows = list->findChildren<QWidget *>("subagentRow");
    QCOMPARE(rows.size(), 1);
    QCOMPARE(labelText(rows.first(), "subagentTitle"), "Explorer");
    QCOMPARE(labelText(rows.first(), "subagentState"), Tr::tr("Finished"));

    const auto showsText = [](const QWidget *parent, const QString &text) {
        return Utils::anyOf(parent->findChildren<Utils::MarkdownBrowser *>(),
                            [&text](const Utils::MarkdownBrowser *browser) {
                                return browser->toPlainText().contains(text);
                            });
    };
    QVERIFY(showsText(view, "chunk-1:hello"));
    QVERIFY(!showsText(view, "child at work"));

    const QWidget *message = view->findChild<QWidget *>("sessionMessage");
    QVERIFY(message);
    QCOMPARE(labelText(message, "sessionMessageHeader"),
             Tr::tr("Message to %1").arg("Explorer"));
    QCOMPARE(labelText(view, "sessionReference"), Tr::tr("Subagent: %1").arg("Explorer"));

    auto *stack = qobject_cast<QStackedWidget *>(view->parentWidget());
    QVERIFY(stack);
    QCOMPARE(stack->currentWidget(), view);
    QTest::mouseClick(rows.first(), Qt::LeftButton);
    QWidget *page = view->subagentPage();
    QCOMPARE(stack->currentWidget(), page);
    QVERIFY(showsText(page, "child at work"));

    page->findChild<QAbstractButton *>("subagentBack")->click();
    QCOMPARE(stack->currentWidget(), view);
}

// The Cancel button of a subagent cancels its work.
void AcpClientTest::testChatWidgetSubagentCancel()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    AcpChatWidget widget;
    AcpChatTab *tab = nullptr;
    startSubagentChat(widget,
                      {"--protocol-version", "2", "--subagents", "--subagent-wait-cancel"}, &tab);
    QVERIFY(tab);
    QSignalSpy finished(tab, &AcpChatTab::autoStartedTurnFinished);
    auto *panel = tab->findChild<ChatPanel *>();
    QVERIFY(panel);
    AcpMessageView *view = panel->messageView();

    QWidget *row = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((row = panel->findChild<QWidget *>("subagentRow")), 15000);
    QTRY_VERIFY(view->findChild<QLabel *>("sessionReference"));
    QCOMPARE(labelText(panel->findChild<QWidget *>("subagentList"), "subagentSummary"),
             Tr::tr("%n subagent(s) running", nullptr, 1));
    QTest::mouseClick(row, Qt::LeftButton);
    QWidget *page = view->subagentPage();
    QAbstractButton *cancel = buttonWithText(page, Tr::tr("Cancel"));
    QVERIFY(cancel);
    QVERIFY(!cancel->isHidden());
    cancel->click();

    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 15000);
    QCOMPARE(labelText(row, "subagentState"), Tr::tr("Cancelled"));
    QCOMPARE(labelText(page, "subagentPageState"), Tr::tr("Cancelled"));
}

// The end of a turn fails tool calls that are still running, unless the agent
// reports them as running in the background.
void AcpClientTest::testMessageViewBackgroundToolCall()
{
    AcpMessageView view;
    view.setPrompting(true);
    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("foreground")
                            .status(V2::ToolCallStatus::in_progress));
    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("background")
                            .status(V2::ToolCallStatus::in_progress));
    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("paused")
                            .name("wait_for_input")
                            .status(V2::ToolCallStatus::paused));
    // Process-backed work is listed as its terminal, not as the tool call
    // that shows it.
    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("shell")
                            .status(V2::ToolCallStatus::in_progress)
                            .content({V2::Terminal().terminalId("term-bg")}));
    view.setBackgroundWork({V2::BackgroundToolCall().toolCallId("background"),
                            V2::BackgroundTerminal().terminalId("term-bg")});
    view.setPrompting(false);

    const QList<ToolCallDetailWidget *> details = view.findChildren<ToolCallDetailWidget *>();
    QCOMPARE(details.size(), 4);
    QVERIFY(details.at(0)->status() == V2::ToolCallStatus::failed);
    QVERIFY(details.at(1)->status() == V2::ToolCallStatus::in_progress);
    QVERIFY(details.at(2)->status() == V2::ToolCallStatus::paused);
    QVERIFY(details.at(3)->status() == V2::ToolCallStatus::in_progress);
    // A tool call without a title is named after its tool.
    QCOMPARE(details.at(2)->findChild<Utils::ElidingLabel *>()->text(), "wait_for_input");
}

void AcpClientTest::testChatPanelBackgroundWork()
{
    ChatPanel panel;
    auto *label = panel.findChild<QWidget *>("backgroundWork");
    QVERIFY(label);
    QVERIFY(!label->isVisibleTo(&panel));
    panel.setBackgroundWork({V2::BackgroundToolCall().toolCallId("tool-1"),
                             V2::BackgroundTerminal().terminalId("term-1")});
    QVERIFY(label->isVisibleTo(&panel));
    panel.setBackgroundWork({});
    QVERIFY(!label->isVisibleTo(&panel));

    // Subagents are counted with the subagents, not as tasks.
    panel.setBackgroundWork({V2::BackgroundSubagent().sessionId("child")});
    QVERIFY(!label->isVisibleTo(&panel));
    panel.setBackgroundWork({V2::BackgroundSubagent().sessionId("child"),
                             V2::BackgroundToolCall().toolCallId("tool-1")});
    QVERIFY(label->isVisibleTo(&panel));
    QCOMPARE(static_cast<QLabel *>(label)->text(),
             Tr::tr("%n task(s) running in the background.", nullptr, 1));
}

void AcpClientTest::testMessageViewCancelButtons()
{
    AcpMessageView view;
    QSignalSpy toolCallSpy(&view, &AcpMessageView::toolCallCancelRequested);
    QSignalSpy terminalSpy(&view, &AcpMessageView::terminalCancelRequested);

    view.updateToolCall(V2::ToolCallUpdate().toolCallId("plain").title("Plain").name("read_file"));
    view.updateToolCall(
        V2::ToolCallUpdate()
            .toolCallId("cancellable")
            .title("Cancellable")
            .capabilities(V2::ToolCallCapabilities().cancel(V2::ToolCallCancelCapabilities())));
    const QList<ToolCallDetailWidget *> details = view.findChildren<ToolCallDetailWidget *>();
    QCOMPARE(details.size(), 2);
    // The label sets its tool tip when it paints.
    auto *plainTitle = details.at(0)->findChild<Utils::ElidingLabel *>();
    plainTitle->grab();
    QVERIFY2(plainTitle->toolTip().contains("read_file"), qPrintable(plainTitle->toolTip()));
    QVERIFY(!buttonWithText(details.at(0), "Cancel")->isVisibleTo(details.at(0)));
    QAbstractButton *cancel = buttonWithText(details.at(1), "Cancel");
    QVERIFY(cancel->isVisibleTo(details.at(1)));

    cancel->click();
    QCOMPARE(toolCallSpy.size(), 1);
    QCOMPARE(toolCallSpy.first().first().toString(), "cancellable");
    QVERIFY(!cancel->isVisibleTo(details.at(1)));

    view.updateToolCall(V2::ToolCallUpdate()
                            .toolCallId("cancellable")
                            .status(V2::ToolCallStatus::cancelled)
                            .capabilities(std::nullopt));
    QVERIFY(!cancel->isVisibleTo(details.at(1)));

    view.updateTerminal(
        V2::TerminalUpdate()
            .terminalId("term-1")
            .command("sleep")
            .size(V2::TerminalSize().cols(80).rows(24))
            .capabilities(V2::TerminalCapabilities().cancel(V2::TerminalCancelCapabilities())));
    view.placeUnreferencedTerminals();
    QWidget *terminal = view.findChild<QWidget *>("terminal");
    QVERIFY(terminal);
    auto *terminalTitle = terminal->findChild<Utils::ElidingLabel *>();
    terminalTitle->grab();
    QVERIFY2(terminalTitle->toolTip().contains("80 columns, 24 rows"),
             qPrintable(terminalTitle->toolTip()));
    QAbstractButton *terminalCancel = buttonWithText(terminal, "Cancel");
    QVERIFY(terminalCancel->isVisibleTo(terminal));
    terminalCancel->click();
    QCOMPARE(terminalSpy.size(), 1);
    QCOMPARE(terminalSpy.first().first().toString(), "term-1");
    QVERIFY(!terminalCancel->isVisibleTo(terminal));

    view.updateTerminal(V2::TerminalUpdate().terminalId("term-1").exitStatus(
        V2::TerminalExitStatus().exitCode(130)));
    view.updateTerminal(
        V2::TerminalUpdate()
            .terminalId("term-1")
            .capabilities(V2::TerminalCapabilities().cancel(V2::TerminalCancelCapabilities())));
    QVERIFY(!terminalCancel->isVisibleTo(terminal));
}

// QVERIFY2 evaluates its message also when the check passes.
template<typename T>
static QByteArray errorOf(const Utils::Result<T> &result)
{
    return result ? QByteArray() : result.error().toUtf8();
}

// Every session with the test server remembers its options for the AI target.
void AcpClientTest::cleanupTestCase()
{
    const Utils::Key key("AcpClient/AgentConfigOptions");
    QVariantMap remembered = Utils::userSettings().value(key).toMap();
    remembered.remove("acptestserver");
    if (remembered.isEmpty())
        Utils::userSettings().remove(key);
    else
        Utils::userSettings().setValue(key, remembered);
}

// Select options become target parameters, with their category, choices
// (also from groups) and current value; other options are left out, and so
// are further options of a category that is offered already.
void AcpClientTest::testAiTargetParameters()
{
    const QJsonArray json{
        QJsonObject{{"configId", "flag"}, {"name", "Flag"}, {"type", "boolean"},
                    {"currentValue", true}},
        QJsonObject{{"configId", "effort"}, {"name", "Effort"}, {"category", "thought_level"},
                    {"type", "select"}, {"currentValue", "high"},
                    {"options",
                     QJsonArray{QJsonObject{
                         {"groupId", "levels"}, {"name", "Levels"},
                         {"options",
                          QJsonArray{QJsonObject{{"value", "low"}, {"name", "Low"}},
                                     QJsonObject{{"value", "high"}, {"name", "High"},
                                                 {"description", "Think hard"}}}}}}}},
        QJsonObject{{"configId", "model"}, {"name", "Model"}, {"category", "model"},
                    {"type", "select"}, {"currentValue", "big"},
                    {"options", QJsonArray{QJsonObject{{"value", "small"}, {"name", "Small"}},
                                           QJsonObject{{"value", "big"}, {"name", "Big"}}}}},
        QJsonObject{{"configId", "mode"}, {"name", "Mode"}, {"category", "mode"},
                    {"type", "select"}, {"currentValue", "ask"},
                    {"options", QJsonArray{QJsonObject{{"value", "ask"}, {"name", "Ask"}}}}},
        QJsonObject{{"configId", "_v1_session_mode"}, {"name", "Mode"}, {"category", "mode"},
                    {"type", "select"}, {"currentValue", "ask"},
                    {"options", QJsonArray{QJsonObject{{"value", "ask"}, {"name", "Ask"}}}}}};
    QList<V2::SessionConfigOption> options;
    for (const QJsonValue &value : json) {
        const auto option = V2::fromJson<V2::SessionConfigOption>(value);
        QVERIFY2(option, errorOf(option).constData());
        options.append(*option);
    }

    const QList<Utils::AiTargetParameter> parameters = aiTargetParameters(options);
    QCOMPARE(parameters.size(), 3);
    QCOMPARE(parameters.at(0).id, "effort");
    QCOMPARE(parameters.at(0).category, Utils::AiTargetParameter::Effort);
    QCOMPARE(parameters.at(0).defaultValue, "high");
    QCOMPARE(parameters.at(0).choices.size(), 2);
    QCOMPARE(parameters.at(0).choices.at(1).value, "high");
    QCOMPARE(parameters.at(0).choices.at(1).displayName, "High");
    QCOMPARE(parameters.at(0).choices.at(1).description, "Think hard");
    QCOMPARE(parameters.at(1).id, "model");
    QCOMPARE(parameters.at(1).displayName, "Model");
    QCOMPARE(parameters.at(1).category, Utils::AiTargetParameter::Model);
    QCOMPARE(parameters.at(1).defaultValue, "big");
    QCOMPARE(parameters.at(1).choices.size(), 2);
    QCOMPARE(parameters.at(2).id, "mode");
    QCOMPARE(parameters.at(2).category, Utils::AiTargetParameter::Mode);
}

// Files are linked, a range of a file is also quoted, text and images become
// context of their own, and the chosen parameters become config values.
void AcpClientTest::testAiPromptRequest()
{
    const Utils::TemporaryDirectory dir("acpclient-ai");
    const Utils::FilePath whole = dir.filePath("whole.cpp");
    const Utils::FilePath part = dir.filePath("part.cpp");
    QVERIFY(whole.writeFileContents("whole\n"));
    QVERIFY(part.writeFileContents("line 1\nline 2\nline 3\nline 4\n"));
    Utils::Text::Range range;
    range.begin.line = 2;
    range.end.line = 3;

    Utils::AiRequest request;
    request.prompt = "Explain";
    request.workingDirectory = dir.path();
    Utils::Text::Range singleLine;
    singleLine.begin.line = 4;
    singleLine.end.line = 4;
    request.context = {Utils::AiContextItem::fromFile(whole),
                       Utils::AiContextItem::fromFile(part, range),
                       Utils::AiContextItem::fromText("Snippet", "some text"),
                       Utils::AiContextItem::fromImage("Shot", QImage(2, 2, QImage::Format_RGB32)),
                       Utils::AiContextItem::fromFile(part, singleLine)};
    const Utils::AiTargetSelection selection{"Test.Provider", "agent", {{"model", "big"}}};

    const AcpPromptRequest result = acpPromptRequest(request, selection);
    QCOMPARE(result.prompt, "Explain");
    QCOMPARE(result.workingDirectory, dir.path());
    QCOMPARE(result.configValues, selection.parameters);
    QCOMPARE(result.files, QList<Utils::FilePath>({whole, part, part}));
    QCOMPARE(result.textContexts.size(), 3);
    // The excerpts are named by file and lines, as the files go along with their path.
    QCOMPARE(result.textContexts.at(0).name, "part.cpp:2-3");
    QCOMPARE(result.textContexts.at(0).text, "line 2\nline 3");
    QVERIFY(result.textContexts.at(0).scope == TextContextScope::None);
    QCOMPARE(result.textContexts.at(1).name, "Snippet");
    QCOMPARE(result.textContexts.at(1).text, "some text");
    QCOMPARE(result.textContexts.at(2).name, "part.cpp:4");
    QCOMPARE(result.textContexts.at(2).text, "line 4");
    QCOMPARE(result.imageContexts.size(), 1);
    QCOMPARE(result.imageContexts.first().name, "Shot");
}

void AcpClientTest::testAiHeadlessRequest_data()
{
    QTest::addColumn<QStringList>("protocolArguments");
    QTest::newRow("v1") << QStringList();
    QTest::newRow("v2") << QStringList{"--protocol-version", "2"};
}

// A headless request connects, applies the chosen model before it prompts, and
// answers with the streamed agent text.
void AcpClientTest::testAiHeadlessRequest()
{
    QFETCH(QStringList, protocolArguments);
    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo(
        QStringList{"--config-options", "--echo-model"} + protocolArguments);
    if (QTest::currentTestFailed())
        return;

    AcpPromptRequest request;
    request.prompt = "hello";
    request.configValues = {{"test.model", "big"}};
    // Names become part of a resource URI, which agents check for being a URL.
    request.textContexts = {{"Standard output", "some output", TextContextScope::None},
                            {"/path/to/file.cpp:2-3", "line 2", TextContextScope::None}};
    auto response = new Utils::AiResponse;
    QSignalSpy textSpy(response, &Utils::AiResponse::textReceived);
    QSignalSpy finishedSpy(response, &Utils::AiResponse::finished);
    runHeadlessAcpRequest(info, request, nullptr, response);

    QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 15000);
    const auto result = finishedSpy.first().first().value<Utils::Result<QString>>();
    QVERIFY2(result, errorOf(result).constData());
    QString streamed;
    for (const QList<QVariant> &arguments : std::as_const(textSpy))
        streamed += arguments.first().toString();
    QCOMPARE(*result, streamed);
    QVERIFY2(result->contains("chunk-1:big:hello"), qPrintable(*result));
    QVERIFY2(!result->contains("small"), qPrintable(*result));
}

// Nobody can answer a permission request of a headless run, so it is refused.
void AcpClientTest::testAiHeadlessRejectsPermissions()
{
    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo({"--permission"});
    if (QTest::currentTestFailed())
        return;

    AcpPromptRequest request;
    request.prompt = "hello";
    auto response = new Utils::AiResponse;
    QSignalSpy finishedSpy(response, &Utils::AiResponse::finished);
    runHeadlessAcpRequest(info, request, nullptr, response);

    QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 15000);
    const auto result = finishedSpy.first().first().value<Utils::Result<QString>>();
    QVERIFY2(result, errorOf(result).constData());
    QCOMPARE(*result, "chunk-1:hellorejected:hello");
}

void AcpClientTest::testAiHeadlessIgnoresSubagents_data()
{
    QTest::addColumn<QStringList>("protocolArguments");
    QTest::newRow("v1") << QStringList();
    QTest::newRow("v2") << QStringList{"--protocol-version", "2"};
}

// The answer of a headless run is the text of its own session, without the
// text that subagents stream on theirs.
void AcpClientTest::testAiHeadlessIgnoresSubagents()
{
    QFETCH(QStringList, protocolArguments);
    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo(
        QStringList{"--subagents"} + protocolArguments);
    if (QTest::currentTestFailed())
        return;

    AcpPromptRequest request;
    request.prompt = "hello";
    auto response = new Utils::AiResponse;
    QSignalSpy finishedSpy(response, &Utils::AiResponse::finished);
    runHeadlessAcpRequest(info, request, nullptr, response);

    QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 15000);
    const auto result = finishedSpy.first().first().value<Utils::Result<QString>>();
    QVERIFY2(result, errorOf(result).constData());
    QVERIFY2(result->contains("handing over"), qPrintable(*result));
    QVERIFY2(!result->contains("child at work"), qPrintable(*result));
}

// A headless run cannot sign in, so it fails instead of waiting.
void AcpClientTest::testAiHeadlessNeedsAuthentication()
{
    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo({"--require-auth"});
    if (QTest::currentTestFailed())
        return;

    AcpPromptRequest request;
    request.prompt = "hello";
    auto response = new Utils::AiResponse;
    QSignalSpy finishedSpy(response, &Utils::AiResponse::finished);
    runHeadlessAcpRequest(info, request, nullptr, response);

    QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 15000);
    const auto result = finishedSpy.first().first().value<Utils::Result<QString>>();
    QVERIFY(!result);
    QVERIFY2(result.error().contains("authentication"), errorOf(result).constData());
}

// A turn that ends for any other reason than end_turn leaves an incomplete
// answer, which must not be reported as the result.
void AcpClientTest::testAiHeadlessStopsEarly_data()
{
    QTest::addColumn<QStringList>("protocolArguments");
    QTest::addColumn<QString>("stopReason");
    QTest::newRow("v1 max_tokens") << QStringList() << "max_tokens";
    QTest::newRow("v1 refusal") << QStringList() << "refusal";
    QTest::newRow("v2 max_tokens") << QStringList{"--protocol-version", "2"} << "max_tokens";
    QTest::newRow("v2 refusal") << QStringList{"--protocol-version", "2"} << "refusal";
}

void AcpClientTest::testAiHeadlessStopsEarly()
{
    QFETCH(QStringList, protocolArguments);
    QFETCH(QString, stopReason);
    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo(
        QStringList{"--stop-reason", stopReason} + protocolArguments);
    if (QTest::currentTestFailed())
        return;

    AcpPromptRequest request;
    request.prompt = "hello";
    auto response = new Utils::AiResponse;
    QSignalSpy textSpy(response, &Utils::AiResponse::textReceived);
    QSignalSpy finishedSpy(response, &Utils::AiResponse::finished);
    runHeadlessAcpRequest(info, request, nullptr, response);

    QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 15000);
    QVERIFY(!textSpy.isEmpty()); // the partial answer did arrive
    const auto result = finishedSpy.first().first().value<Utils::Result<QString>>();
    QVERIFY2(!result, qPrintable(result.value_or(QString())));
    QVERIFY2(result.error().contains(stopReason), errorOf(result).constData());
}

// An interactive request starts a session in a chat tab on its own, applies
// the chosen model, and shows the prompt there.
void AcpClientTest::testAiInteractiveRequest_data()
{
    QTest::addColumn<QStringList>("protocolArguments");
    QTest::newRow("v1") << QStringList();
    QTest::newRow("v2") << QStringList{"--protocol-version", "2"};
}

void AcpClientTest::testAiInteractiveRequest()
{
    QFETCH(QStringList, protocolArguments);
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo(
        QStringList{"--config-options", "--echo-model", "--sessions", "2"} + protocolArguments);
    if (QTest::currentTestFailed())
        return;

    AcpChatWidget widget;
    auto *tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    QStringList chunks;
    QObject::connect(controller, &AcpChatController::sessionUpdate, controller,
                     [&chunks](const QString &, const V2::SessionUpdate &update) {
        if (update.kind() != QLatin1String("agent_message_chunk"))
            return;
        if (const auto *chunk = update.get<V2::ContentChunk>()) {
            if (const auto *text = std::get_if<V2::TextContent>(&chunk->content()))
                chunks.append(text->text());
        }
    });
    QSignalSpy finished(controller, &AcpChatController::promptFinished);

    std::optional<Utils::Result<>> sent;
    AcpPromptRequest request;
    request.prompt = "hello";
    request.configValues = {{"test.model", "big"}};
    request.textContexts = {{"Standard output", "some output", TextContextScope::None}};
    request.onSent = [&sent](const Utils::Result<> &result) { sent = result; };
    tab->startRequest(info, request);

    QTRY_VERIFY_WITH_TIMEOUT(sent.has_value(), 15000);
    QVERIFY2(*sent, errorOf(*sent).constData());
    QTRY_COMPARE(finished.count(), 1);
    QCOMPARE(controller->serverId(), info.id);
    QVERIFY(!controller->sessionId().isEmpty());
    QVERIFY(!tab->findChild<SessionPickerWidget *>());
    QVERIFY2(chunks.contains("chunk-1:big:hello"), qPrintable(chunks.join(", ")));
    const QStringList shownUserMessages = Utils::transform(
        tab->findChildren<QLabel *>("userMessageText"), &QLabel::text);
    QVERIFY2(shownUserMessages.contains("hello"), qPrintable(shownUserMessages.join(", ")));
    const QList<ContextItem *> chips = tab->findChildren<ContextItem *>("userMessageContextChip");
    QCOMPARE(chips.size(), 1);
    QVERIFY(Utils::transform(chips.first()->findChildren<QLabel *>(), &QLabel::text)
                .contains("Standard output"));
    QCOMPARE(chips.first()->toolTip(), "some output");
}

// A request for a tab that is connected already replaces that connection,
// whose end does not count as the end of the request.
void AcpClientTest::testAiInteractiveRequestInConnectedTab()
{
    const bool wasAccepted = acpTermsAccepted();
    const QScopeGuard restoreAcceptance([wasAccepted] { setAcpTermsAccepted(wasAccepted); });
    setAcpTermsAccepted(true);

    const AcpSettings::ServerInfo info = ControllerFixture::serverInfo({});
    if (QTest::currentTestFailed())
        return;

    AcpChatWidget widget;
    auto *tab = widget.findChild<AcpChatTab *>();
    QVERIFY(tab);
    auto *controller = tab->findChild<AcpChatController *>();
    QVERIFY(controller);
    controller->connectToServer(info);
    QTRY_VERIFY_WITH_TIMEOUT(controller->isInitialized(), 15000);
    QSignalSpy finished(controller, &AcpChatController::promptFinished);

    std::optional<Utils::Result<>> sent;
    AcpPromptRequest request;
    request.prompt = "hello";
    request.onSent = [&sent](const Utils::Result<> &result) { sent = result; };
    tab->startRequest(info, request);

    QTRY_VERIFY_WITH_TIMEOUT(sent.has_value(), 15000);
    QVERIFY2(*sent, errorOf(*sent).constData());
    QTRY_COMPARE(finished.count(), 1);
}

// The context that went with a prompt is shown as chips in its bubble, which
// cannot be removed. A text chip shows its text in a scratch editor.
void AcpClientTest::testUserMessageAttachments()
{
    AcpMessageView view;
    const QString longText = QString("first line\n") + QString(30000, 'x');
    const Utils::FilePath file = Utils::FilePath::fromString("/tmp/a.cpp");
    view.addUserMessage("Look at this",
                        {{UserMessageAttachment::Text, "Output", longText, {}, {}},
                         {UserMessageAttachment::File, "a.cpp", {}, file, {}}});

    const QList<ContextItem *> chips = view.findChildren<ContextItem *>("userMessageContextChip");
    QCOMPARE(chips.size(), 2);
    const auto chipTexts = [](const ContextItem *chip) {
        return Utils::transform(chip->findChildren<QLabel *>(), &QLabel::text);
    };
    QVERIFY(chipTexts(chips.at(0)).contains("Output"));
    QVERIFY(chipTexts(chips.at(1)).contains("a.cpp"));
    QCOMPARE(chips.at(1)->toolTip(), file.toUserOutput());
    QVERIFY(chips.at(0)->toolTip().startsWith("first line\n"));
    QVERIFY(chips.at(0)->toolTip().size() < longText.size());
    for (const ContextItem *chip : chips) {
        auto closeButton = chip->findChild<QAbstractButton *>();
        QVERIFY(closeButton);
        QVERIFY(!closeButton->isVisibleTo(chip));
    }

    const int documentsBefore = Core::DocumentModel::openedDocuments().size();
    emit chips.at(0)->clicked();
    Core::IDocument *scratch = Core::EditorManager::currentDocument();
    QVERIFY(scratch);
    const QScopeGuard closeScratch([scratch] {
        Core::EditorManager::closeDocuments({scratch}, false);
    });
    QCOMPARE(scratch->displayName(), "Output");
    QCOMPARE(scratch->contents(), longText.toUtf8());
    QVERIFY(scratch->filePath().isEmpty());
    QVERIFY(!scratch->isModified());
    // A title without a known extension must not get the binary editor.
    QVERIFY(qobject_cast<TextEditor::BaseTextEditor *>(Core::EditorManager::currentEditor()));
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), documentsBefore + 1);

    // Clicking again shows the same scratch editor.
    emit chips.at(0)->clicked();
    QCOMPARE(Core::EditorManager::currentDocument(), scratch);
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), documentsBefore + 1);

    // Content that tells what it is gets its type, for highlighting.
    const QByteArray snippet = "#include <atomic>\n\nint main() { return 0; }\n";
    AcpMessageView codeView;
    codeView.addUserMessage("And this", {{UserMessageAttachment::Text, "Snippet",
                                          QString::fromUtf8(snippet), {}, {}}});
    emit codeView.findChild<ContextItem *>("userMessageContextChip")->clicked();
    Core::IDocument *code = Core::EditorManager::currentDocument();
    QVERIFY(code && code != scratch);
    const QScopeGuard closeCode([code] { Core::EditorManager::closeDocuments({code}, false); });
    QVERIFY(code->mimeType() != "text/plain");
    QCOMPARE(code->mimeType(), Utils::mimeTypeForData(snippet).name());
    QVERIFY(!code->isModified());
}

// The current editor goes along with a typed prompt, so its bubble names it,
// unless the user removed it from the context.
void AcpClientTest::testUserMessageShowsCurrentEditor()
{
    QString title = "bubble-context.txt";
    Core::IEditor *editor = Core::EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &title, "text");
    QVERIFY(editor);
    const QScopeGuard closeEditor([editor] { Core::EditorManager::closeEditors({editor}, false); });
    QCOMPARE(Core::EditorManager::currentEditor(), editor);

    ChatPanel panel;
    panel.addUserMessage("with editor", {}, true);
    panel.addUserMessage("without editor", {}, false);
    const QList<ContextItem *> chips = panel.findChildren<ContextItem *>("userMessageContextChip");
    QCOMPARE(chips.size(), 1);
    const QStringList chipTexts = Utils::transform(chips.first()->findChildren<QLabel *>(),
                                                   &QLabel::text);
    QVERIFY2(chipTexts.contains("bubble-context.txt"), qPrintable(chipTexts.join(", ")));
}

QObject *createAcpClientTest()
{
    return new AcpClientTest;
}

} // namespace AcpClient::Internal

#include "acpclienttest.moc"
