// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "acpaiprovider.h"
#include "acpsettings.h"
#include "agentoverview.h"

#include <utils/filepath.h>

#include <QWidget>

#include <optional>

class QAbstractButton;
class QComboBox;
class QLabel;
class QScrollArea;
class QStackedWidget;
class QVBoxLayout;

namespace Utils {
class InfoLabel;
class ProgressIndicator;
class QtcButton;
}

namespace AcpClient::Internal {

class AcpChatController;
class AcpInspector;
class AcpServerConsole;
class ChatPanel;
class CollapsibleFrame;
class SessionPickerWidget;

class AcpChatTab : public QWidget
{
    Q_OBJECT

public:
    explicit AcpChatTab(QWidget *parent = nullptr);
    ~AcpChatTab() override;

    void setInspector(AcpInspector *inspector);
    void startRequest(const AcpSettings::ServerInfo &server, const AcpPromptRequest &request);

    void startSession(const AcpSettings::ServerInfo &serverInfo,
                      const Utils::FilePath &workingDirectory, const QString &prompt);

    bool hasFocus() const;
    void setFocus();

    QString title() const;
    QString agentName() const;
    QString sessionTitle() const { return m_sessionTitle; }
    QString toolTip() const;
    Utils::FilePath workingDirectory() const;
    bool isUnused() const;
    QWidget *toolBarWidget() const;
    SessionActivity activity() const { return m_activity; }
    QIcon serverIcon() const { return m_serverIcon; }

signals:
    void titleChanged();
    void activityChanged();
    void serverIconChanged();
    void autoStartedTurnFinished();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum ConfigPage { NoServers, Connect, Registry };
    enum class RegistryFailure { Blocked, DownloadFailed };

    void populateServerButtons();
    void connectToServer(const AcpSettings::ServerInfo &serverInfo);
    void sendPendingPrompt();
    void sendDueTask();
    void setHoldDueTasks(bool hold);
    void sendRequest();
    void finishRequest(const Utils::Result<> &result);
    void abandonStartup();
    void showRegistryPage();
    void clearRegistryButtons();
    void populateRegistryButtons();
    void registryFetchFailed(RegistryFailure failure);
    void showSessionPicker();
    void updateActivity();
    void setSessionTitle(const QString &title);

    // Config page
    QStackedWidget *m_stack;
    QStackedWidget *m_configStack;
    QVBoxLayout *m_serverButtonsLayout = nullptr;
    Utils::InfoLabel *m_noServerLabel;
    Utils::InfoLabel *m_connectionErrorLabel = nullptr;
    QScrollArea *m_registryScrollArea = nullptr;
    QVBoxLayout *m_registryButtonsLayout = nullptr;
    Utils::InfoLabel *m_registryInfoLabel = nullptr;

    // Initializing page
    QLabel *m_initializingLabel = nullptr;
    Utils::ProgressIndicator *m_initSpinner = nullptr;
    Utils::InfoLabel *m_initErrorLabel = nullptr;
    Utils::QtcButton *m_initCancelButton = nullptr;
    CollapsibleFrame *m_serverConsoleFrame = nullptr;
    AcpServerConsole *m_serverConsole = nullptr;

    // Auth page
    QComboBox *m_authMethodCombo = nullptr;
    QLabel *m_authDescriptionLabel = nullptr;
    Utils::InfoLabel *m_authErrorLabel = nullptr;

    // Chat page
    ChatPanel *m_chatPanel;

    AcpChatController *m_controller;
    SessionPickerWidget *m_activePicker = nullptr;
    bool m_sessionPending = false;
    bool m_startupFailed = false;
    QString m_pendingPrompt;
    QString m_sessionTitle;
    // Set by startSession(): where to create the session instead of asking.
    Utils::FilePath m_autoStartDirectory;
    bool m_autoStartedPromptPending = false;
    bool m_autoStartedSession = false;
    std::optional<AcpPromptRequest> m_request;
    bool m_configuringRequest = false;
    // Set when a turn failed or was canceled, so that a due task does not take
    // the place of what the user decides next. The user's next prompt, retry or
    // Run Now clears it.
    bool m_holdDueTasks = false;
    // Run Now came while a turn ran, so the end of that turn does not hold.
    bool m_runNowDuringTurn = false;
    SessionActivity m_activity = SessionActivity::None;
    QIcon m_serverIcon;
};

} // namespace AcpClient::Internal
