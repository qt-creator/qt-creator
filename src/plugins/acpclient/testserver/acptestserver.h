// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>

#include <functional>
#include <optional>

namespace AcpTestServer {

// Behavior switches, selected via command line arguments. See main.cpp.
class ServerScenario
{
public:
    bool requireAuth = false;      // --require-auth
    bool emitUnknownUpdate = false; // --emit-unknown-update
    int seededSessions = 0;        // --sessions <N>
    bool permission = false;       // --permission
    QString elicitation;           // --elicitation <form|url|unknown>
    bool waitForCancel = false;    // --cancel
    bool crashOnPrompt = false;    // --crash-on-prompt
    bool configOptions = false;    // --config-options
    bool echoModel = false;        // --echo-model
    bool modes = false;            // --modes
    bool allUpdateKinds = false;   // --updates-all
    bool stderrNoise = false;      // --stderr-noise
    bool invalidResponse = false;  // --invalid-response-on-prompt
    bool stdoutBanner = false;     // --stdout-banner
    bool promptOnInitialize = false; // --prompt-on-initialize
    bool logOnInitialize = false;  // --log-on-initialize
    int chunks = 3;                // --chunks <N>
    int protocolVersion = -1;      // --protocol-version <N>, -1 negotiates
    bool omitProtocolVersion = false; // --omit-protocol-version
    bool rejectProtocolVersion = false; // --reject-protocol-version
    bool quitAfterInitialize = false; // --quit-after-initialize
    bool idleError = false;        // --idle-error
    bool idleUnparseable = false;  // --idle-unparseable
    bool emitNotice = false;       // --notice
    bool emitCompaction = false;   // --compaction
    bool cancellableToolCall = false; // --cancellable-tool-call
    bool cancellableTerminal = false; // --cancellable-terminal
    bool backgroundWork = false;   // --background-work
    bool pausedToolCall = false;   // --paused-tool-call
    QString stopReason = "end_turn"; // --stop-reason <reason>
    bool systemPrompt = false;     // --system-prompt
    bool availableCommands = false; // --available-commands
    bool plans = false;            // --plans
    bool truncatedReplay = false;  // --truncated-replay
    bool failPromptOnce = false;   // --fail-prompt-once
    bool subagents = false;        // --subagents
    bool subagentWaitCancel = false; // --subagent-wait-cancel

};

// A minimal, deterministic ACP agent speaking newline-delimited JSON-RPC 2.0
// on stdio. All reads are blocking; everything the server owes is written and
// flushed before it blocks on the next read.
class Server
{
public:
    explicit Server(const ServerScenario &scenario);

    int run();

private:
    void dispatch(const QJsonObject &message);
    void handleRequest(const QJsonValue &id, const QString &method, const QJsonObject &params);
    void handleNotification(const QString &method, const QJsonObject &params);
    void beforeInitialize();

    void handleInitialize(const QJsonValue &id, const QJsonObject &params);
    void handleAuthenticate(const QJsonValue &id, const QJsonObject &params);
    void handleNewSession(const QJsonValue &id, const QJsonObject &params);
    void handleListSessions(const QJsonValue &id, const QJsonObject &params);
    void handleLoadSession(const QJsonValue &id, const QJsonObject &params);
    void handleDeleteSession(const QJsonValue &id, const QJsonObject &params);
    void handleCloseSession(const QJsonValue &id, const QJsonObject &params);
    void handlePrompt(const QJsonValue &id, const QJsonObject &params);
    void handleSetMode(const QJsonValue &id, const QJsonObject &params);
    void handleSetConfigOption(const QJsonValue &id, const QJsonObject &params);

    void handleInitializeV2(const QJsonValue &id, const QJsonObject &params);
    void handleLogin(const QJsonValue &id, const QJsonObject &params);
    void handleNewSessionV2(const QJsonValue &id, const QJsonObject &params);
    void handleResumeSession(const QJsonValue &id, const QJsonObject &params);
    void handlePromptV2(const QJsonValue &id, const QJsonObject &params);

    void sendResult(const QJsonValue &id, const QJsonObject &result);
    void sendError(const QJsonValue &id, int code, const QString &message,
                   const QJsonValue &data = QJsonValue::Undefined);
    void sendNotification(const QString &method, const QJsonObject &params);
    void sendAgentMessageChunk(const QString &sessionId, const QString &text);
    void sendUserMessageChunk(const QString &sessionId, const QString &text);
    void sendSessionUpdateV2(const QString &sessionId, const QJsonObject &update);
    void sendAgentMessageChunkV2(const QString &sessionId, const QString &messageId,
                                 const QString &text);
    void sendStateUpdate(const QString &sessionId, const QString &state,
                         const QString &stopReason = {},
                         const std::optional<QJsonArray> &background = {});
    void sendFinalStateUpdate(const QString &sessionId);
    void sendPlans(const QString &sessionId);
    void runSubagent(const QString &sessionId, bool v2);
    bool runCancellableToolCall(const QString &sessionId);
    bool runCancellableTerminal(const QString &sessionId);
    void writeLine(const QJsonObject &message);
    void writeRawLine(const QByteArray &line);
    void noise(const char *context);

    QJsonArray configOptionsJson() const;
    QJsonArray configOptionsJsonV2() const;

    // Blocks reading stdin, dispatching messages that do not match the
    // predicate, until a matching message arrives or stdin is closed.
    std::optional<QJsonObject> readUntil(const std::function<bool(const QJsonObject &)> &pred);

    ServerScenario m_scenario;
    bool m_authenticated = false;
    bool m_quitRequested = false;
    bool m_autoApprove = false;
    QString m_model = "small";
    QString m_currentModeId = "ask";
    QJsonObject m_systemPrompt;
    QJsonObject m_clientCapabilities;
    std::optional<QString> m_failedPromptKey;
    bool m_backgroundStarted = false;
    bool m_backgroundRunning = false;
    QStringList m_sessions;
    int m_nextSessionNumber = 1;
    int m_messageCounter = 0;
    // Ids for server -> client requests. Distinct range from typical client
    // ids to keep protocol logs unambiguous.
    qint64 m_nextOutgoingId = 1000;
};

} // namespace AcpTestServer
