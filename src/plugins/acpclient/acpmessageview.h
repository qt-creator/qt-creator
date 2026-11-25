// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "acpelicitationhandler.h"

#include <acp/acpv2.h>

#include <utils/filepath.h>
#include <utils/infolabel.h>

#include <QHash>
#include <QImage>
#include <QJsonValue>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QScrollArea>
#include <QSet>

#include <optional>

QT_BEGIN_NAMESPACE
class QElapsedTimer;
class QLabel;
class QTimer;
class QVBoxLayout;
QT_END_NAMESPACE

namespace Utils { class ProgressIndicator; }

namespace AcpClient::Internal {

class AgentMessageWidget;
class AuthenticationWidget;
class CollapsibleFrame;
class CompactionWidget;
class ElicitationWidget;
class SessionMessageWidget;
class SubagentEntry;
class SubagentList;
class SubagentPage;
class PlanWidget;
class SessionPickerWidget;
class TerminalDisplayWidget;
class ThoughtWidget;
class ToolCallDetailWidget;
class ToolCallGroupWidget;
class UserMessageWidget;

// Context that went along with a prompt.
class UserMessageAttachment
{
public:
    enum Kind { Text, File, Image };

    Kind kind = Text;
    QString title;
    QString text;
    Utils::FilePath filePath; // Empty for an editor without a file.
    QImage image;
};

QString formatTokenCount(int tokens);
void applyStatsFormat(QLabel *label);

class AcpMessageView : public QScrollArea
{
    Q_OBJECT

public:
    explicit AcpMessageView(QWidget *parent = nullptr);
    ~AcpMessageView() override;

    void setAgentIconUrl(const QString &iconUrl);
    void setThoughtsVisible(bool visible);
    bool thoughtsVisible() const { return m_thoughtsVisible; }

    void setPrompting(bool prompting);
    // What the running turn consumed so far; std::nullopt hides the figure.
    void setLiveUsage(std::optional<int> contextDelta);
    void setTurnStatsVisible(bool visible);
    void addTurnStats(int contextDelta, const std::optional<double> &costDelta,
                      const QString &currency);

    void clear();
    void addUserMessage(const QString &text,
                        const QList<UserMessageAttachment> &attachments = {});
    void appendUserMessageText(const QString &messageId, const QString &text);
    void setUserMessageText(const QString &messageId, const std::optional<QString> &text);
    void appendAgentText(const QString &text);
    void appendAgentThought(const QString &text);
    void updateToolCall(const Acp::V2::ToolCallUpdate &update);
    void updateTerminal(const Acp::V2::TerminalUpdate &update);
    void placeUnreferencedTerminals();
    void appendTerminalOutput(const Acp::V2::TerminalOutputChunk &chunk);
    void updatePlan(const Acp::V2::PlanUpdate &plan);
    void removePlan(const Acp::V2::PlanRemoved &removal);
    void addStatusMessage(const QString &text);
    void addErrorMessage(const QString &text);
    void addPromptError(const QString &text, bool retryable);
    void addNotice(const Acp::V2::Notice &notice);
    void addStopReason(const QString &stopReason);
    void updateCompaction(const Acp::V2::CompactionUpdate &update);
    void appendCompactionSummary(const Acp::V2::CompactionSummaryChunk &chunk);
    // The complete set of work the agent runs in the background.
    void setBackgroundWork(const QList<Acp::V2::BackgroundWork> &work);
    void finishAgentMessage();

    // Applies an update of the session shown in this view.
    void applySessionUpdate(const Acp::V2::SessionUpdate &update);
    void updateSubagent(const Acp::V2::SubagentUpdate &update);
    void updateSessionMessage(const Acp::V2::SessionMessage &message);
    void appendSessionMessage(const Acp::V2::SessionMessageChunk &chunk);

    void setSessionId(const QString &sessionId);
    QString sessionId() const { return m_sessionId; }
    void setSubagentOf(AcpMessageView *parentView, AcpMessageView *rootView,
                       const QString &sessionId);
    AcpMessageView *findSubagentView(const QString &sessionId) const;
    QString sessionDisplayName(const QString &sessionId) const;
    // The item that lists the subagents, apart from the transcript.
    QWidget *subagentList() const;
    // Takes the place of this view while a subagent is shown.
    QWidget *subagentPage() const;
    void openSubagent(const QString &sessionId);
    void closeSubagent();
    QString shownSubagent() const;

    void addPermissionRequest(const QJsonValue &id,
                              const Acp::V2::RequestPermissionRequest &request);
    void cancelPermissionRequest(const QJsonValue &id);

    void addElicitationRequest(const QJsonValue &id, const ElicitationRequest &request);
    void cancelElicitationRequest(const QJsonValue &id);
    void completeElicitationRequest(const QJsonValue &id);

    void addAuthenticationRequest(const QList<Acp::V2::AuthMethod> &methods);
    void showAuthenticationError(const QString &error);
    void resolveAuthentication();

    // Whether a permission, elicitation or authentication request waits for
    // the user.
    bool hasPendingRequests() const;

    SessionPickerWidget *addSessionPicker();

signals:
    void pendingRequestsChanged();
    void permissionOptionSelected(const QJsonValue &id, const QString &optionId);
    void permissionCancelled(const QJsonValue &id);
    void elicitationAccepted(const QJsonValue &id, const QJsonObject &content);
    void elicitationDeclined(const QJsonValue &id);
    void elicitationCancelled(const QJsonValue &id);
    void authenticateRequested(const QString &methodId);
    void toolCallCancelRequested(const QString &toolCallId);
    void terminalCancelRequested(const QString &terminalId);
    void retryPromptRequested();
    void subagentCancelRequested(const QString &sessionId);
    // An empty session ID returns to the main agent.
    void subagentShown(const QString &sessionId);
    void stateReported(const Acp::V2::StateUpdate &state);

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    QString elapsedTimeText() const;
    void updateElapsedTimeLabel();
    void scrollToBottom();
    QWidget *wrapWithSpacer(QWidget *widget, Qt::Alignment side);
    ToolCallGroupWidget *ensureToolCallGroup();
    void finishToolCallGroup();
    TerminalDisplayWidget *ensureTerminalWidget(const QString &terminalId);
    ToolCallDetailWidget *createToolCallDetail(const Acp::V2::ToolCallUpdate &toolCall,
                                               ToolCallGroupWidget *group);
    CompactionWidget *ensureCompactionWidget(const QString &compactionId);
    SessionMessageWidget *ensureSessionMessageWidget(const QString &messageId);
    void updateSessionMessageHeader(SessionMessageWidget *widget);
    AcpMessageView *rootView();
    const AcpMessageView *rootView() const;
    void applySubagentUpdate(const Acp::V2::SubagentUpdate &update, AcpMessageView *parentView);
    void setSubagentState(const QString &sessionId,
                          const std::optional<Acp::V2::StateUpdate> &state);
    void refreshSubagent(const QString &sessionId);
    void updateBackgroundSubagents();
    CollapsibleFrame *addInfoMessage(const QString &html, Utils::InfoLabelType type,
                                     const QString &objectName);
    void embedTerminals(ToolCallDetailWidget *detail, const Acp::V2::ToolCallUpdate &update);
    void addWidget(QWidget *widget);
    int contentMaxWidth() const;
    UserMessageWidget *createUserMessage(const QString &text);
    UserMessageWidget *userMessage(const QString &messageId, bool *isNew);
    bool sessionPickerActive() const;

    QWidget *m_container = nullptr;
    QVBoxLayout *m_layout = nullptr;
    QLabel *m_elapsedLabel = nullptr;
    QLabel *m_usageLabel = nullptr;
    Utils::ProgressIndicator *m_progressIndicator = nullptr;
    QElapsedTimer *m_elapsedTimer = nullptr;
    QTimer *m_progressUpdateTimer = nullptr;
    AgentMessageWidget *m_currentAgentWidget = nullptr;
    ThoughtWidget *m_currentThoughtWidget = nullptr;
    QList<ThoughtWidget *> m_thoughtWidgets;
    bool m_thoughtsVisible = true;
    QList<QLabel *> m_turnStatsLabels;
    bool m_turnStatsVisible = true;
    bool m_prompting = false;
    ToolCallGroupWidget *m_currentToolCallGroup = nullptr;
    QHash<QString, ToolCallDetailWidget *> m_toolCallDetailWidgets;
    QList<QPair<QJsonValue, ToolCallDetailWidget *>> m_pendingPermissionRequests;
    QList<QPair<QJsonValue, ElicitationWidget *>> m_pendingElicitationRequests;
    QHash<QString, ToolCallGroupWidget *> m_toolCallGroups; // toolCallId -> owning group
    QHash<QString, TerminalDisplayWidget *> m_terminalWidgets;
    QList<TerminalDisplayWidget *> m_unplacedTerminals;
    QHash<QString, CompactionWidget *> m_compactionWidgets;
    QHash<QString, PlanWidget *> m_planWidgets;
    QHash<QString, SubagentEntry> m_subagents; // Of all subagents, in the main view
    QHash<QString, SessionMessageWidget *> m_sessionMessageWidgets;
    QSet<QString> m_backgroundSubagents;
    QString m_sessionId;
    AcpMessageView *m_parentView = nullptr; // Set for the view of a subagent
    QPointer<AcpMessageView> m_rootView;     // Set for the view of a subagent
    QPointer<SubagentList> m_subagentList;
    QPointer<SubagentPage> m_subagentPage;
    QString m_shownSubagent;
    QSet<QString> m_backgroundToolCalls;
    QSet<QString> m_subagentCards; // Follow the tool calls of subagents, not the turn
    QHash<QString, QString> m_terminalToolCalls; // terminalId -> toolCallId showing it
    QHash<QString, UserMessageWidget *> m_userMessages;
    UserMessageWidget *m_sentUserMessage = nullptr;
    QPointer<UserMessageWidget> m_lastSentUserMessage;
    QSet<QString> m_sentMessageIds;
    AuthenticationWidget *m_currentAuthWidget = nullptr;
    QString m_agentIconUrl;
    bool m_autoScroll = true;
    QPointer<SessionPickerWidget> m_sessionPicker;
    QPointer<QWidget> m_retryButton;
};

} // namespace AcpClient::Internal
