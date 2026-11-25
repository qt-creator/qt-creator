// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "acpprotocoladapter.h"

#include <QHash>

namespace AcpClient::Internal {

// Speaks the ACP v2 wire protocol. Mostly a thin passthrough; the turn is
// finished by an idle state_update, not by the session/prompt response.
class AcpProtocolV2Adapter : public AcpProtocolAdapter
{
    Q_OBJECT

public:
    AcpProtocolV2Adapter(AcpClientObject *client, const Acp::V2::InitializeResponse &response,
                         QObject *parent = nullptr);

    int protocolVersion() const override { return 2; }

    void newSession(const QString &cwd, const QJsonArray &mcpServers,
                    const std::optional<Acp::V2::SystemPrompt> &systemPrompt) override;
    void resumeSession(const QString &sessionId, const QString &cwd,
                       const QJsonArray &mcpServers,
                       const std::optional<Acp::V2::SystemPrompt> &systemPrompt) override;
    void listSessions(const std::optional<QString> &cursor) override;
    void deleteSession(const QString &sessionId) override;
    void closeSession(const QString &sessionId) override;
    void prompt(const QString &sessionId, const QJsonArray &content,
                const QString &idempotencyKey) override;
    void cancel(const QString &sessionId) override;
    void cancelToolCall(const QString &sessionId, const QString &toolCallId) override;
    void cancelTerminal(const QString &sessionId, const QString &terminalId) override;
    void authenticate(const QString &methodId) override;
    void setConfigOption(const QString &sessionId, const QString &configId,
                         const QJsonValue &value, const std::function<void()> &done) override;

    bool supportsSessionList() const override;
    bool supportsSessionDelete() const override;
    bool supportsSessionClose() const override;
    bool supportsImagePrompt() const override;
    bool supportsEmbeddedContext() const override;
    bool supportsSystemPrompt() const override;
    bool supportsSystemPromptOverride() const override;
    bool supportsPromptRetry() const override;
    QList<Acp::V2::AuthMethod> authMethods() const override;

private:
    void finishTurn(const std::optional<QString> &stopReason);
    void reportIdleError(const QJsonObject &update);
    void handleNotification(const QString &method, const QJsonObject &params);
    void handleRequest(const QJsonValue &id, const QString &method, const QJsonObject &params);
    void emitConfigOptions(const QJsonArray &options);
    void emitAvailableCommands(const QJsonObject &result);

    Acp::V2::InitializeResponse m_initializeResponse;
    bool m_turnActive = false;
    QString m_turnSessionId; // Subagent sessions report their own state
    QHash<QString, int> m_replayedUpdates; // Sessions being resumed with a replay
};

} // namespace AcpClient::Internal
