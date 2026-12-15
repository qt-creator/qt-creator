// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "acpchatcontroller.h"

#include "acpaiprovider.h"
#include "acpclientconstants.h"
#include "acpclientobject.h"
#include "acpclienttr.h"
#include "acpfilesystemhandler.h"
#include "acpinspector.h"
#include "acppermissionhandler.h"
#include "acpprotocolv1adapter.h"
#include "acpprotocolv2adapter.h"
#include "acpsettings.h"
#include "acpstdiotransport.h"
#include "acpterminalhandler.h"

#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/idocument.h>
#include <coreplugin/mcp/mcpmanager.h>

#include <utils/algorithm.h>
#include <utils/filepath.h>
#include <utils/fileutils.h>
#include <utils/qtcassert.h>

#include <texteditor/textdocument.h>
#include <texteditor/texteditor.h>

#include <QBuffer>
#include <QImage>
#include <QJsonArray>
#include <QLoggingCategory>
#include <QPointer>
#include <QUrl>
#include <QUuid>

#include <utility>

static Q_LOGGING_CATEGORY(logController, "qtc.acpclient.controller", QtWarningMsg);

using namespace Acp;
using namespace Utils;

namespace AcpClient::Internal {

static QString initializeErrorMessage(const Error &error)
{
    if (error.code() != V2::ErrorCode::Unsupported_protocol_version)
        return error.message();
    const auto data = V2::fromJson<V2::UnsupportedProtocolVersionErrorData>(
        error.data().value_or(QJsonValue()));
    if (!data)
        return error.message();
    const QStringList supported = Utils::transform(data->supported(), [](int version) {
        return QString::number(version);
    });
    return Tr::tr("The agent does not support ACP protocol version %1. Supported versions: %2.")
        .arg(data->requested())
        .arg(supported.join(", "));
}

AcpChatController::AcpChatController(QObject *parent)
    : QObject(parent)
{
}

AcpChatController::~AcpChatController()
{
    disconnectFromServer();
}

void AcpChatController::setInspector(AcpInspector *inspector)
{
    m_inspector = inspector;
}

void AcpChatController::showInspector()
{
    if (m_inspector)
        m_inspector->show(m_serverName);
}

void AcpChatController::connectToServer(const QString &serverId)
{
    if (serverId.isEmpty()) {
        disconnectFromServer();
        return;
    }

    const QList<AcpSettings::ServerInfo> servers = AcpSettings::servers();
    const auto it = std::find_if(servers.begin(), servers.end(),
                                  [&serverId](const AcpSettings::ServerInfo &s) {
                                      return s.id == serverId;
                                  });
    if (it == servers.end()) {
        disconnectFromServer();
        return;
    }

    connectToServer(*it);
}

void AcpChatController::connectToServer(const AcpSettings::ServerInfo &serverInfo)
{
    disconnectFromServer();

    m_serverInfo = serverInfo;
    m_serverName = serverInfo.name;
    m_serverId = serverInfo.id;
    m_iconUrl = serverInfo.iconUrl;
    m_systemPrompt = serverInfo.systemPrompt;
    m_systemPromptOverride = serverInfo.systemPromptOverride;

    const CommandLine &cmdLine = serverInfo.launchCommand;
    auto *transport = new AcpStdioTransport(this);
    const FilePath command = cmdLine.executable();
    transport->setCommandLine(CommandLine(command, cmdLine.arguments(), CommandLine::Raw));
    if (serverInfo.envChanges.hasItems()) {
        Environment env = command.deviceEnvironment();
        serverInfo.envChanges.modifyEnvironment(env, nullptr);
        transport->setEnvironment(env);
    }
    m_transport = transport;

    connect(m_transport, &AcpTransport::consoleOutput,
            this, &AcpChatController::serverConsoleOutput);
    connect(m_transport, &AcpTransport::acceptsConsoleInputChanged,
            this, &AcpChatController::serverConsoleInputAcceptedChanged);

    m_client = new AcpClientObject(m_transport, this);
    if (m_inspector)
        m_client->setInspector(m_inspector, m_serverName);
    m_permissionHandler = new AcpPermissionHandler(m_client, this);

    connect(m_permissionHandler, &AcpPermissionHandler::permissionCancelledByAgent,
            this, &AcpChatController::permissionCancelledByAgent);

    m_elicitationHandler = new AcpElicitationHandler(m_client, this);
    connect(m_elicitationHandler, &AcpElicitationHandler::elicitationRequested,
            this, &AcpChatController::elicitationRequested);
    connect(m_elicitationHandler, &AcpElicitationHandler::elicitationCancelledByAgent,
            this, &AcpChatController::elicitationCancelledByAgent);
    connect(m_elicitationHandler, &AcpElicitationHandler::elicitationCompletedByAgent,
            this, &AcpChatController::elicitationCompletedByAgent);

    // An agent that ends before it is initialized may still start another way, so
    // until then its errors only go to the console while a fallback is left.
    const auto canFallBack = [this] {
        return !m_initialized && !m_serverInfo.fallbackCommands.isEmpty();
    };
    connect(m_client, &AcpClientObject::stateChanged, this,
            [this, canFallBack](AcpClientObject::State state) {
        if (state == AcpClientObject::State::Disconnected && canFallBack()) {
            m_disconnectHeldBack = true;
            return;
        }
        m_disconnectHeldBack = false;
        emit connectionStateChanged(state);
    });
    connect(m_transport, &AcpTransport::finished, this, [this, canFallBack] {
        if (!canFallBack()) {
            // A fallback that fails before its client changes state does not
            // report the disconnect itself.
            if (std::exchange(m_disconnectHeldBack, false))
                emit connectionStateChanged(AcpClientObject::State::Disconnected);
            return;
        }
        m_fallbackPending = true;
        // The transport is still emitting, so it must not be torn down here.
        QMetaObject::invokeMethod(this, &AcpChatController::startFallback, Qt::QueuedConnection);
        emit serverConsoleOutput(Tr::tr("Trying \"%1\" instead.\n")
                                     .arg(m_serverInfo.fallbackCommands.first().toUserOutput())
                                     .toUtf8());
    });
    connect(m_client, &AcpClientObject::errorOccurred, this,
            [this, canFallBack](const QString &error) {
        if (canFallBack())
            emit serverConsoleOutput((error + '\n').toUtf8());
        else
            emit errorOccurred(error);
    });

    // This goes out before anything can be typed into the server's console,
    // so console input always follows it on stdin.
    connect(m_transport, &AcpTransport::started, this, [this] {
        m_client->initializeRaw(buildInitializeParams(),
                                [this](const QJsonObject &result,
                                       const std::optional<Error> &error) {
            // An agent that answers has started, so a later exit is no failed start.
            m_serverInfo.fallbackCommands.clear();
            if (error) {
                emit errorOccurred(
                    Tr::tr("Initialization failed: %1").arg(initializeErrorMessage(*error)));
                return;
            }
            onInitializeResult(result);
        });
    });

    m_transport->start();
}

void AcpChatController::startFallback()
{
    if (!m_fallbackPending)
        return;
    AcpSettings::ServerInfo serverInfo = m_serverInfo;
    serverInfo.launchCommand = serverInfo.fallbackCommands.takeFirst();
    m_switchingToFallback = true;
    connectToServer(serverInfo);
}

// The initialize request must parse for both v1 and v2 agents: the v2 shape
// (protocolVersion 2, info, capabilities) is merged with the v1 fields
// (clientInfo, clientCapabilities), which v1 requires and v2 ignores.
QJsonObject AcpChatController::buildInitializeParams()
{
    V2::InitializeRequest v2Request;
    v2Request.protocolVersion(2);
    v2Request.info(V2::Implementation()
                       .name(QStringLiteral("QtCreator"))
                       .version(QStringLiteral("1.0")));
    V2::ElicitationCapabilities v2ElicitationCaps;
    v2ElicitationCaps.form(V2::ElicitationFormCapabilities());
    v2ElicitationCaps.url(V2::ElicitationUrlCapabilities());
    v2Request.capabilities(V2::ClientCapabilities().elicitation(v2ElicitationCaps));
    QJsonObject params = V2::toJson(v2Request);

    Implementation clientInfoImpl;
    clientInfoImpl.name(QStringLiteral("QtCreator"));
    clientInfoImpl.version(QStringLiteral("1.0"));
    params.insert(QStringLiteral("clientInfo"), toJson(clientInfoImpl));

    ClientCapabilities caps;
    caps.terminal(true);
    FileSystemCapabilities fsCaps;
    fsCaps.readTextFile(true);
    fsCaps.writeTextFile(true);
    caps.fs(fsCaps);

    SessionConfigOptionsCapabilities configOptionsCaps;
    configOptionsCaps.boolean(BooleanConfigOptionCapabilities());
    ClientSessionCapabilities sessionCaps;
    sessionCaps.configOptions(configOptionsCaps);
    sessionCaps.compaction(CompactionCapabilities());
    sessionCaps.notices(NoticeCapabilities());
    caps.session(sessionCaps);
    caps.plan(PlanCapabilities());
    caps.subagents(SubagentCapabilities());

    ElicitationCapabilities elicitationCaps;
    elicitationCaps.form(ElicitationFormCapabilities());
    elicitationCaps.url(ElicitationUrlCapabilities());
    caps.elicitation(elicitationCaps);
    params.insert(QStringLiteral("clientCapabilities"), toJson(caps));

    return params;
}

void AcpChatController::writeServerConsoleInput(const QByteArray &data)
{
    if (m_transport)
        m_transport->writeConsoleInput(data);
}

void AcpChatController::closeServerConsoleInput()
{
    // Ending the input is the user's call, not a failed start.
    m_serverInfo.fallbackCommands.clear();
    if (m_transport)
        m_transport->closeConsoleInput();
}

void AcpChatController::disconnectFromServer()
{
    const bool switchingToFallback = std::exchange(m_switchingToFallback, false);
    const bool wasConnected
        = (m_client && m_client->state() != AcpClientObject::State::Disconnected)
          || (m_disconnectHeldBack && !switchingToFallback);
    if (!switchingToFallback)
        m_disconnectHeldBack = false;

    m_serverInfo = {};
    if (m_transport)
        m_transport->stop();

    if (m_adapter) {
        m_adapter->deleteLater();
        m_adapter = nullptr;
    }
    if (m_permissionHandler) {
        m_permissionHandler->deleteLater();
        m_permissionHandler = nullptr;
    }
    if (m_elicitationHandler) {
        m_elicitationHandler->deleteLater();
        m_elicitationHandler = nullptr;
    }
    if (m_filesystemHandler) {
        m_filesystemHandler->deleteLater();
        m_filesystemHandler = nullptr;
    }
    if (m_terminalHandler) {
        m_terminalHandler->deleteLater();
        m_terminalHandler = nullptr;
    }
    if (m_client) {
        m_client->deleteLater();
        m_client = nullptr;
    }
    if (m_transport) {
        m_transport->deleteLater();
        m_transport = nullptr;
    }

    m_workingDirectory.clear();
    m_sessionId.clear();
    m_lastPrompt.reset();
    m_agentName.clear();
    m_agentVersion.clear();
    m_serverName.clear();
    m_serverId.clear();
    m_iconUrl.clear();
    m_systemPrompt.clear();
    m_systemPromptOverride = false;
    m_initialized = false;
    m_fallbackPending = false;

    if (wasConnected)
        emit connectionStateChanged(AcpClientObject::State::Disconnected);
}

// Agents only work in an absolute directory, so one is picked when there is none,
// such as without a project.
static FilePath sessionDirectory(const FilePath &workingDirectory)
{
    if (!workingDirectory.isEmpty() && workingDirectory.isAbsolutePath())
        return workingDirectory;
    return FileUtils::homePath();
}

void AcpChatController::createNewSession(const FilePath &workingDirectory)
{
    if (!m_adapter || !m_initialized)
        return;

    m_workingDirectory = sessionDirectory(workingDirectory);

    m_adapter->newSession(m_workingDirectory.toFSPathString(), buildMcpServersJson(),
                          systemPrompt());
}

void AcpChatController::sendPrompt(const QString &text,
                                   const QList<Utils::FilePath> &additionalFiles,
                                   bool includeCurrentEditor,
                                   const QList<TextContext> &textContexts,
                                   const QList<ImageContext> &imageContexts)
{
    using namespace TextEditor;
    if (text.isEmpty() || !m_adapter || m_sessionId.isEmpty())
        return;

    const bool embeddedContext = m_adapter->supportsEmbeddedContext();

    V2::TextContent textContent;
    textContent.text(text);
    QList<V2::ContentBlock> content = {textContent};
    Core::IEditor *currentEditor = Core::EditorManager::currentEditor();
    if (includeCurrentEditor && currentEditor) {
        const Core::IDocument *document = currentEditor->document();
        const QString mimeTypeName = document->mimeType();
        const FilePath filePath = document->filePath();
        QString stateString;
        if (auto *currentTextEditor = qobject_cast<BaseTextEditor *>(currentEditor)) {
            TextEditorWidget *widget = currentTextEditor->editorWidget();
            stateString = "This is the state of the current Text Editor in Qt Creator\n";
            QTextCursor tc = currentTextEditor->textCursor();
            const QString cursorString
                = "Cursor %1: %2, Line(0-based): %3, Column(0-based): %4\n";
            stateString += cursorString.arg("Position")
                               .arg(tc.position())
                               .arg(tc.blockNumber())
                               .arg(tc.positionInBlock());
            tc.setPosition(tc.anchor());
            stateString += cursorString.arg("Anchor")
                               .arg(tc.position())
                               .arg(tc.blockNumber())
                               .arg(tc.positionInBlock());
            stateString += "First Visible Line: "
                           + QString::number(widget->firstVisibleBlockNumber()) + "\n";
            stateString += "Last Visible Line: "
                           + QString::number(widget->lastVisibleBlockNumber()) + "\n";
        }
        if (!filePath.isEmpty()) {
            const QString uri = filePath.toUrl().toString();
            content << V2::ResourceLink()
                           .name(filePath.fileName())
                           .description(QString("Qt Creator's current editor file."))
                           .mimeType(mimeTypeName)
                           .uri(uri);

            if (embeddedContext && !stateString.isEmpty()) {
                content << V2::EmbeddedResource().resource(
                    V2::TextResourceContents().text(stateString).uri(uri));
            }
        } else {
            QString text = QString("The current editor in Qt Creator, \"%1\" (%2), is temporary "
                                   "and has no file path, so its content is not attached. If "
                                   "the Qt Creator MCP server is available, its editor_get_text "
                                   "tool returns the content of the current editor.\n")
                               .arg(document->displayName(), mimeTypeName);
            text += stateString;
            content << V2::TextContent().text(text);
        }
    }

    for (const Utils::FilePath &file : additionalFiles) {
        const QString uri = file.toUrl().toString();
        content << V2::ResourceLink()
                       .name(file.fileName())
                       .description("Manually added context file.")
                       .uri(uri);
    }

    for (const TextContext &ctx : textContexts) {
        // Agents refuse a URI that is not a valid URL, such as one with a space in it.
        const QString uri = "context:///" + QString::fromLatin1(QUrl::toPercentEncoding(ctx.name));
        content << V2::EmbeddedResource().resource(
            V2::TextResourceContents().text(ctx.text).uri(uri));
    }

    // Images are only ever attached when the agent advertises image support
    // (the chat panel blocks pasting otherwise), so send them as image blocks.
    if (m_adapter->supportsImagePrompt()) {
        for (const ImageContext &imageContext : imageContexts) {
            if (imageContext.image.isNull())
                continue;

            QByteArray bytes;
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::WriteOnly);
            imageContext.image.save(&buffer, "PNG");
            content << V2::ImageContent()
                           .data(QString::fromLatin1(bytes.toBase64()))
                           .mimeType(QStringLiteral("image/png"));
        }
    }

    QJsonArray contentArray;
    for (const V2::ContentBlock &block : std::as_const(content))
        contentArray.append(V2::toJsonValue(block));

    m_lastPrompt = SubmittedPrompt{m_sessionId, contentArray,
                                   QUuid::createUuid().toString(QUuid::WithoutBraces)};
    m_adapter->prompt(m_sessionId, contentArray, m_lastPrompt->idempotencyKey);
}

bool AcpChatController::canRetryPrompt() const
{
    return m_adapter && m_adapter->supportsPromptRetry() && m_lastPrompt
           && m_lastPrompt->sessionId == m_sessionId;
}

// Resends the last prompt with its idempotency key, so an agent that already
// received it does not insert it again.
void AcpChatController::retryPrompt()
{
    QTC_ASSERT(canRetryPrompt(), return);
    m_adapter->prompt(m_lastPrompt->sessionId, m_lastPrompt->content,
                      m_lastPrompt->idempotencyKey);
}

// Cancels the work of a subagent session without ending that session.
void AcpChatController::cancelSession(const QString &sessionId)
{
    if (m_adapter)
        m_adapter->cancel(sessionId);
}

void AcpChatController::cancelPrompt()
{
    if (!m_adapter || m_sessionId.isEmpty())
        return;

    m_adapter->cancel(m_sessionId);
}

void AcpChatController::cancelToolCall(const QString &toolCallId)
{
    if (!m_adapter || m_sessionId.isEmpty())
        return;

    m_adapter->cancelToolCall(m_sessionId, toolCallId);
}

void AcpChatController::cancelTerminal(const QString &terminalId)
{
    if (!m_adapter || m_sessionId.isEmpty())
        return;

    m_adapter->cancelTerminal(m_sessionId, terminalId);
}

void AcpChatController::authenticate(const QString &methodId)
{
    if (!m_adapter || !m_initialized)
        return;

    m_adapter->authenticate(methodId);
}

void AcpChatController::setConfigOption(const QString &configId, const QJsonValue &value)
{
    if (m_sessionId.isEmpty() || !m_adapter)
        return;

    m_adapter->setConfigOption(m_sessionId, configId, value);
}

void AcpChatController::setConfigOptions(const QMap<QString, QString> &values,
                                         const std::function<void()> &done)
{
    if (values.isEmpty() || m_sessionId.isEmpty() || !m_adapter) {
        if (done)
            done();
        return;
    }
    const QString configId = values.firstKey();
    const QString value = values.first();
    QMap<QString, QString> rest = values;
    rest.remove(configId);
    QPointer<AcpChatController> guard(this);
    m_adapter->setConfigOption(m_sessionId, configId, value, [guard, rest, done] {
        if (guard)
            guard->setConfigOptions(rest, done);
    });
}

void AcpChatController::sendPermissionResponse(const QJsonValue &id, const QString &optionId)
{
    if (m_permissionHandler)
        m_permissionHandler->sendPermissionResponse(id, optionId);
}

void AcpChatController::sendPermissionCancelled(const QJsonValue &id)
{
    if (m_permissionHandler)
        m_permissionHandler->sendPermissionCancelled(id);
}

void AcpChatController::sendElicitationAccepted(const QJsonValue &id, const QJsonObject &content)
{
    if (m_elicitationHandler)
        m_elicitationHandler->sendElicitationAccepted(id, content);
}

void AcpChatController::sendElicitationDeclined(const QJsonValue &id)
{
    if (m_elicitationHandler)
        m_elicitationHandler->sendElicitationDeclined(id);
}

void AcpChatController::sendElicitationCancelled(const QJsonValue &id)
{
    if (m_elicitationHandler)
        m_elicitationHandler->sendElicitationCancelled(id);
}

void AcpChatController::onInitializeResult(const QJsonObject &result)
{
    const QJsonValue versionValue = result.value(QStringLiteral("protocolVersion"));
    const int version = versionValue.isDouble() ? versionValue.toInt() : -1;
    if (version == 1) {
        const auto response = fromJson<InitializeResponse>(QJsonValue(result));
        if (!response) {
            emit errorOccurred(Tr::tr("Initialization failed: invalid response."));
            disconnectFromServer();
            return;
        }
        setUpV1Adapter(*response);
    } else if (version == 2) {
        const auto response = V2::fromJson<V2::InitializeResponse>(QJsonValue(result));
        if (!response) {
            emit errorOccurred(Tr::tr("Initialization failed: invalid response."));
            disconnectFromServer();
            return;
        }
        setUpV2Adapter(*response, result.value(QStringLiteral("capabilities")).toObject());
    } else if (!versionValue.isDouble()) {
        emit errorOccurred(Tr::tr("The agent did not report an ACP protocol version."));
        disconnectFromServer();
    } else {
        emit errorOccurred(Tr::tr("Unsupported ACP protocol version: %1").arg(version));
        disconnectFromServer();
    }
}

void AcpChatController::setUpV1Adapter(const InitializeResponse &response)
{
    if (const auto info = response.agentInfo()) {
        m_agentName = info->title().value_or(info->name());
        m_agentVersion = info->version();
    }

    m_initialized = true;

    if (m_inspector) {
        const auto &capabilities = response.agentCapabilities();
        m_inspector->setCapabilities(
            m_serverName,
            {{QStringLiteral("protocolVersion"), 1},
             {QStringLiteral("capabilities"),
              capabilities ? toJson(*capabilities) : QJsonObject()}});
    }

    // The client-side fs/* and terminal/* method surface only exists in v1.
    m_terminalHandler = new AcpTerminalHandler(m_client, this);
    m_filesystemHandler = new AcpFilesystemHandler(m_client, this);

    m_adapter = new AcpProtocolV1Adapter(m_client, response, this);
    connectAdapter();

    emit agentInfoReceived(m_agentName, m_agentVersion, m_iconUrl);

    emit sessionSelectionRequired();
}

void AcpChatController::setUpV2Adapter(const V2::InitializeResponse &response,
                                       const QJsonObject &rawCapabilities)
{
    const V2::Implementation &info = response.info();
    m_agentName = info.title().asOptional().value_or(info.name());
    m_agentVersion = info.version();

    m_initialized = true;

    if (m_inspector) {
        m_inspector->setCapabilities(m_serverName,
                                     {{QStringLiteral("protocolVersion"), 2},
                                      {QStringLiteral("capabilities"), rawCapabilities}});
    }

    m_adapter = new AcpProtocolV2Adapter(m_client, response, this);
    connectAdapter();

    emit agentInfoReceived(m_agentName, m_agentVersion, m_iconUrl);

    emit sessionSelectionRequired();
}

void AcpChatController::connectAdapter()
{
    connect(m_adapter, &AcpProtocolAdapter::sessionCreated, this, [this](const QString &sessionId) {
        m_sessionId = sessionId;
        emit sessionCreated(sessionId);
    });
    connect(m_adapter, &AcpProtocolAdapter::sessionResumed, this, [this](const QString &sessionId) {
        m_sessionId = sessionId;
        emit sessionLoaded(sessionId);
    });
    connect(m_adapter, &AcpProtocolAdapter::replayFinished,
            this, &AcpChatController::replayFinished);
    connect(m_adapter, &AcpProtocolAdapter::sessionsListed,
            this, &AcpChatController::sessionsListed);
    connect(m_adapter, &AcpProtocolAdapter::sessionDeleted,
            this, &AcpChatController::sessionDeleted);
    connect(m_adapter, &AcpProtocolAdapter::sessionClosed, this, [this](const QString &sessionId) {
        m_sessionId.clear();
        m_workingDirectory.clear();
        emit sessionClosed(sessionId);
        emit sessionSelectionRequired();
    });
    connect(m_adapter, &AcpProtocolAdapter::configOptionsReceived,
            this, [this](const QList<V2::SessionConfigOption> &configOptions) {
        rememberAgentConfigOptions(m_serverId, configOptions);
        emit configOptionsReceived(configOptions);
    });
    connect(m_adapter, &AcpProtocolAdapter::availableCommandsReceived,
            this, &AcpChatController::availableCommandsReceived);
    connect(m_adapter, &AcpProtocolAdapter::sessionUpdate,
            this, &AcpChatController::sessionUpdate);
    connect(m_adapter, &AcpProtocolAdapter::permissionRequested,
            this, &AcpChatController::permissionRequested);
    connect(m_adapter, &AcpProtocolAdapter::authenticationRequired,
            this, &AcpChatController::authenticationRequired);
    connect(m_adapter, &AcpProtocolAdapter::authenticationFailed,
            this, &AcpChatController::authenticationFailed);
    connect(m_adapter, &AcpProtocolAdapter::authenticated,
            this, [this] { createNewSession(m_workingDirectory); });
    connect(m_adapter, &AcpProtocolAdapter::promptFinished,
            this, &AcpChatController::promptFinished);
    connect(m_adapter, &AcpProtocolAdapter::promptFailed, this, [this](const QString &error) {
        emit promptFailed(error, canRetryPrompt());
    });
    connect(m_adapter, &AcpProtocolAdapter::promptEndedInError,
            this, &AcpChatController::promptEndedInError);
    connect(m_adapter, &AcpProtocolAdapter::errorOccurred,
            this, &AcpChatController::errorOccurred);
}

// Agents may insist on the MCP server name charset, so map anything else to '_'.
static QString mcpServerName(const QString &name)
{
    QString result = name;
    for (QChar &c : result) {
        const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                             || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!allowed)
            c = '_';
    }
    return result;
}

static QList<McpServer> buildMcpServers(const QList<Core::McpManager::ServerInfo> &servers,
                                        const QString &chatId)
{
    auto generateHeaders = [&chatId](const Core::McpManager::ServerInfo &info) {
        QList<HttpHeader> headers
            = Utils::transform(info.httpHeaders, [](const QString &h) -> HttpHeader {
                  HttpHeader header;
                  int split = h.indexOf(':');
                  header.name(h.left(split).trimmed());
                  header.value(h.mid(split + 1).trimmed());
                  return header;
              });
        // Only Qt Creator's own server is told which chat is calling.
        if (info.id == QLatin1String(Core::McpManager::BuiltinServerId) && !chatId.isEmpty())
            headers.append(HttpHeader().name(Constants::CHAT_ID_HEADER).value(chatId));
        return headers;
    };

    QList<McpServer> mcpServers;
    for (const Core::McpManager::ServerInfo &info : servers) {
        switch (info.connectionType) {
        case Core::McpManager::Stdio: {
            QTC_ASSERT(std::holds_alternative<CommandLine>(info.launchInfo), continue);
            const CommandLine commandLine = std::get<CommandLine>(info.launchInfo);
            const QString command = commandLine.executable().toUserOutput();
            const QStringList args = ProcessArgs::splitArgs(
                commandLine.arguments(), HostOsInfo::hostOs());
            auto stdioServer
                = McpServerStdio().name(mcpServerName(info.name)).command(command).args(args);
            if (info.envChanges.hasItems()) {
                QList<EnvVariable> envVars;
                for (const EnvironmentItem &item : info.envChanges.itemsFromUser()) {
                    if (item.operation == EnvironmentItem::SetEnabled)
                        envVars.append(EnvVariable().name(item.name).value(item.value));
                }
                stdioServer.env(envVars);
            }
            mcpServers.append(stdioServer);
            break;
        }
        case Core::McpManager::Sse: {
            QTC_ASSERT(std::holds_alternative<QUrl>(info.launchInfo), continue);
            const QString url = std::get<QUrl>(info.launchInfo).toString();
            const QList<HttpHeader> headers = generateHeaders(info);
            mcpServers.append(
                McpServerSse().name(mcpServerName(info.name)).url(url).headers(headers));
            break;
        }
        case Core::McpManager::Streamable_Http: {
            QTC_ASSERT(std::holds_alternative<QUrl>(info.launchInfo), continue);
            const QString url = std::get<QUrl>(info.launchInfo).toString();
            const QList<HttpHeader> headers = generateHeaders(info);
            mcpServers.append(
                McpServerHttp().name(mcpServerName(info.name)).url(url).headers(headers));
            break;
        }
        }
    }
    return mcpServers;
}

// The MCP server list is built with the v1 vocabulary (the SSE variant only
// exists there) and passed to the adapter as an opaque JSON array.
QJsonArray AcpChatController::buildMcpServersJson() const
{
    return mcpServersJson(Core::McpManager::mcpServers(), m_chatId);
}

QJsonArray AcpChatController::mcpServersJson(const QList<Core::McpManager::ServerInfo> &servers,
                                             const QString &chatId)
{
    QJsonArray result;
    const QList<McpServer> mcpServers = buildMcpServers(servers, chatId);
    for (const McpServer &server : mcpServers)
        result.append(Acp::toJsonValue(server));
    return result;
}

QString AcpChatController::displayName() const
{
    if (m_serverName.isEmpty())
        return Tr::tr("New Chat");
    if (m_workingDirectory.isEmpty())
        return m_serverName;
    return QString("%1 - %2").arg(m_serverName, m_workingDirectory.fileName());
}

bool AcpChatController::supportsSessionList() const
{
    return m_adapter && m_adapter->supportsSessionList();
}

bool AcpChatController::supportsSessionDelete() const
{
    return m_adapter && m_adapter->supportsSessionDelete();
}

bool AcpChatController::supportsSessionClose() const
{
    return m_adapter && m_adapter->supportsSessionClose();
}

bool AcpChatController::supportsImagePrompt() const
{
    return m_adapter && m_adapter->supportsImagePrompt();
}

void AcpChatController::closeSession()
{
    if (m_sessionId.isEmpty() || !m_adapter)
        return;

    m_adapter->closeSession(m_sessionId);
}

void AcpChatController::listSessions(const std::optional<QString> &cursor)
{
    if (!m_adapter || !m_initialized)
        return;

    m_adapter->listSessions(cursor);
}

void AcpChatController::deleteSession(const QString &sessionId)
{
    if (!m_adapter || !m_initialized)
        return;

    m_adapter->deleteSession(sessionId);
}

void AcpChatController::loadSession(const QString &sessionId, const FilePath &workingDirectory)
{
    if (!m_adapter || !m_initialized)
        return;

    m_workingDirectory = sessionDirectory(workingDirectory);

    m_adapter->resumeSession(sessionId, m_workingDirectory.toFSPathString(),
                             buildMcpServersJson(), systemPrompt());
}

// An override the agent cannot apply is not downgraded to an append: the
// user asked for the agent's own instructions to be replaced.
std::optional<V2::SystemPrompt> AcpChatController::systemPrompt() const
{
    if (m_systemPrompt.trimmed().isEmpty() || !m_adapter || !m_adapter->supportsSystemPrompt())
        return {};
    if (m_systemPromptOverride && !m_adapter->supportsSystemPromptOverride()) {
        qCWarning(logController) << "The agent cannot override its system prompt, "
                                    "not sending one.";
        return {};
    }
    return V2::SystemPrompt()
        .mode(m_systemPromptOverride ? V2::SystemPromptMode::override_
                                     : V2::SystemPromptMode::append)
        .content({V2::TextContent().text(m_systemPrompt)});
}

} // namespace AcpClient::Internal
