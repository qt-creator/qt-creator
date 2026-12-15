// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "acpchattab.h"
#include "acpchatcontroller.h"
#include "acpclienttr.h"
#include "acpmessageview.h"
#include "acppermissionhandler.h"
#include "acpserverconsole.h"
#include "acpsettings.h"
#include "chatinputedit.h"
#include "chatpanel.h"
#include "collapsibleframe.h"
#include "scheduledtasks.h"
#include "sessionpickerwidget.h"

#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/icore.h>
#include <coreplugin/idocument.h>

#include <projectexplorer/project.h>
#include <projectexplorer/projectmanager.h>

#include <utils/async.h>
#include <utils/utilsicons.h>
#include <utils/infolabel.h>
#include <utils/progressindicator.h>
#include <utils/qtcassert.h>
#include <utils/qtdesignwidgets.h>

#include <QComboBox>
#include <QEvent>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QUuid>
#include <QVBoxLayout>

using namespace Acp::V2;
using namespace Core;
using namespace Utils;
using namespace ProjectExplorer;

namespace AcpClient::Internal {

// Visible height of the server console, in lines of its own font.
enum { MinimumConsoleLines = 8 };

AcpChatTab::AcpChatTab(QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    auto makeAddAgentButton = [this](QtcButton::Role role) {
        auto *button = new QtcButton(Tr::tr("Add Agent"), role);
        button->setPixmap(Utils::Icons::PLUS.pixmap());
        button->setToolTip(Tr::tr("Add an agent from the ACP registry."));
        connect(button, &QAbstractButton::clicked, this, [this] { showRegistryPage(); });
        return button;
    };

    m_stack = new QStackedWidget;

    // --- Page 0: Configuration (shown when disconnected) ---
    {
        auto *configPage = new QWidget;
        auto *configOuter = new QVBoxLayout(configPage);

        m_configStack = new QStackedWidget;
        m_configStack->setMaximumWidth(480);
        m_configStack->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

        // Config stack page 0: no servers configured
        {
            auto *noServerPage = new QWidget;
            auto *noServerLayout = new QVBoxLayout(noServerPage);
            noServerLayout->setSpacing(12);
            noServerLayout->addStretch();

            m_noServerLabel = new InfoLabel(
                Tr::tr("No agents configured. Add an agent to get started."),
                InfoLabelType::Information);
            m_noServerLabel->setElideMode(Qt::ElideNone);
            m_noServerLabel->setWordWrap(true);
            noServerLayout->addWidget(m_noServerLabel);

            auto *addButton = makeAddAgentButton(QtcButton::MediumSecondary);

            auto *manageButton = new QtcButton(Tr::tr("Manage Agents..."),
                                               QtcButton::MediumSecondary);
            manageButton->setToolTip(Tr::tr("Open ACP server settings."));
            manageButton->setThemedPixmap(Utils::Icons::SETTINGS);
            connect(manageButton, &QAbstractButton::clicked, this, [] {
                Core::ICore::showSettings("AI.ACPSERVERS");
            });
            auto *manageRow = new QHBoxLayout;
            manageRow->addStretch();
            manageRow->addWidget(addButton);
            manageRow->addWidget(manageButton);
            manageRow->addStretch();
            noServerLayout->addLayout(manageRow);
            noServerLayout->addStretch();

            m_configStack->addWidget(noServerPage); // ConfigPage::NoServers
        }

        // Config stack page 1: list of agent buttons
        {
            auto *connectPage = new QWidget;
            auto *connectLayout = new QVBoxLayout(connectPage);
            connectLayout->setSpacing(12);
            connectLayout->addStretch();

            auto *titleLabel = new QLabel(Tr::tr("Choose AI Agent"));
            QFont titleFont = titleLabel->font();
            titleFont.setPointSizeF(titleFont.pointSizeF() * 1.3);
            titleFont.setBold(true);
            titleLabel->setFont(titleFont);
            titleLabel->setAlignment(Qt::AlignHCenter);
            connectLayout->addWidget(titleLabel);
            connectLayout->addWidget(Layouting::createHr());

            m_serverButtonsLayout = new QVBoxLayout;
            m_serverButtonsLayout->setSpacing(6);
            connectLayout->addLayout(m_serverButtonsLayout);

            m_connectionErrorLabel = new InfoLabel({}, InfoLabelType::Error);
            m_connectionErrorLabel->setFilled(true);
            m_connectionErrorLabel->setElideMode(Qt::ElideNone);
            m_connectionErrorLabel->setWordWrap(true);
            m_connectionErrorLabel->setTextFormat(Qt::RichText);
            m_connectionErrorLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
            m_connectionErrorLabel->hide();
            connectLayout->addWidget(m_connectionErrorLabel);

            auto *addButton = makeAddAgentButton(QtcButton::MediumGhost);

            auto *manageButton = new QtcButton(Tr::tr("Manage Agents..."),
                                               QtcButton::MediumGhost);
            manageButton->setToolTip(Tr::tr("Open ACP server settings."));
            manageButton->setThemedPixmap(Utils::Icons::SETTINGS);
            connect(manageButton, &QAbstractButton::clicked, this, [] {
                Core::ICore::showSettings("AI.ACPSERVERS");
            });
            connectLayout->addWidget(Layouting::createHr());
            connectLayout->addWidget(addButton);
            connectLayout->addWidget(manageButton);

            connectLayout->addStretch();

            m_configStack->addWidget(connectPage); // ConfigPage::Connect
        }

        // Config stack page 2: registry agents that are not configured yet
        {
            auto *registryPage = new QWidget;
            auto *registryLayout = new QVBoxLayout(registryPage);
            registryLayout->setSpacing(12);

            auto *titleLabel = new QLabel(Tr::tr("Add AI Agent"));
            QFont titleFont = titleLabel->font();
            titleFont.setPointSizeF(titleFont.pointSizeF() * 1.3);
            titleFont.setBold(true);
            titleLabel->setFont(titleFont);
            titleLabel->setAlignment(Qt::AlignHCenter);
            registryLayout->addWidget(titleLabel);
            registryLayout->addWidget(Layouting::createHr());

            auto *registryButtonsWidget = new QWidget;
            m_registryButtonsLayout = new QVBoxLayout(registryButtonsWidget);
            m_registryButtonsLayout->setContentsMargins(0, 0, 0, 0);
            m_registryButtonsLayout->setSpacing(2);

            m_registryScrollArea = new QScrollArea;
            m_registryScrollArea->setWidget(registryButtonsWidget);
            m_registryScrollArea->setWidgetResizable(true);
            m_registryScrollArea->setFrameShape(QFrame::NoFrame);
            m_registryScrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            m_registryScrollArea->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
            m_registryScrollArea->viewport()->setAutoFillBackground(false);
            registryButtonsWidget->setAutoFillBackground(false);
            registryButtonsWidget->installEventFilter(this);
            registryLayout->addWidget(m_registryScrollArea, 1);

            m_registryInfoLabel = new InfoLabel({}, InfoLabelType::Information);
            m_registryInfoLabel->setElideMode(Qt::ElideNone);
            m_registryInfoLabel->setWordWrap(true);
            m_registryInfoLabel->hide();
            registryLayout->addWidget(m_registryInfoLabel);

            auto *backButton = new QtcButton(Tr::tr("Back"), QtcButton::MediumGhost);
            connect(backButton, &QAbstractButton::clicked, this, [this] {
                m_configStack->setCurrentIndex(
                    AcpSettings::hasServers() ? ConfigPage::Connect : ConfigPage::NoServers);
            });
            registryLayout->addWidget(Layouting::createHr());
            registryLayout->addWidget(backButton);

            registryLayout->addStretch();

            m_configStack->addWidget(registryPage); // ConfigPage::Registry
        }

        auto *configCenter = new QHBoxLayout;
        configCenter->addStretch();
        configCenter->addWidget(m_configStack);
        configCenter->addStretch();
        configOuter->addLayout(configCenter);

        m_stack->addWidget(configPage);  // index 0
    }

    // --- Page 1: Authentication (shown when auth required) ---
    {
        auto *authPage = new QWidget;
        auto *authOuter = new QVBoxLayout(authPage);
        authOuter->addStretch();

        auto *authForm = new QWidget;
        authForm->setMaximumWidth(480);
        authForm->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        auto *authLayout = new QVBoxLayout(authForm);
        authLayout->setSpacing(12);

        auto *authTitle = new QLabel(Tr::tr("Authentication Required"));
        QFont authFont = authTitle->font();
        authFont.setPointSizeF(authFont.pointSizeF() * 1.3);
        authFont.setBold(true);
        authTitle->setFont(authFont);
        authLayout->addWidget(authTitle);

        auto *authFormLayout = new QFormLayout;
        authFormLayout->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
        m_authMethodCombo = new QComboBox;
        m_authMethodCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        authFormLayout->addRow(Tr::tr("Method:"), m_authMethodCombo);
        authLayout->addLayout(authFormLayout);

        m_authDescriptionLabel = new QLabel;
        m_authDescriptionLabel->setWordWrap(true);
        QPalette descPal = m_authDescriptionLabel->palette();
        descPal.setColor(QPalette::WindowText, descPal.color(QPalette::PlaceholderText));
        m_authDescriptionLabel->setPalette(descPal);
        m_authDescriptionLabel->hide();
        authLayout->addWidget(m_authDescriptionLabel);

        m_authErrorLabel = new InfoLabel({}, InfoLabelType::Error);
        m_authErrorLabel->setFilled(true);
        m_authErrorLabel->setElideMode(Qt::ElideNone);
        m_authErrorLabel->setWordWrap(true);
        m_authErrorLabel->hide();
        authLayout->addWidget(m_authErrorLabel);

        auto *authButtonRow = new QHBoxLayout;
        auto *authCancelButton = new QPushButton(Tr::tr("Cancel"));
        auto *authButton = new QPushButton(Tr::tr("Authenticate"));
        authButton->setDefault(true);
        authButtonRow->addWidget(authCancelButton);
        authButtonRow->addStretch();
        authButtonRow->addWidget(authButton);
        authLayout->addLayout(authButtonRow);

        auto *authCenter = new QHBoxLayout;
        authCenter->addStretch();
        authCenter->addWidget(authForm);
        authCenter->addStretch();
        authOuter->addLayout(authCenter);
        authOuter->addStretch();

        connect(authButton, &QPushButton::clicked, this, [this] {
            m_authErrorLabel->hide();
            const QString methodId = m_authMethodCombo->currentData().toString();
            if (!methodId.isEmpty())
                m_controller->authenticate(methodId);
        });
        connect(authCancelButton, &QPushButton::clicked, this, [this] {
            m_controller->disconnectFromServer();
        });

        m_stack->addWidget(authPage);  // index 1
    }

    // --- Page 2: Chat panel (shown when connected) ---
    m_chatPanel = new ChatPanel;
    m_stack->addWidget(m_chatPanel); // index 2

    // --- Page 3: Initializing (shown after agent button click, before session/chat) ---
    {
        auto *initPage = new QWidget;
        auto *initOuter = new QVBoxLayout(initPage);
        initOuter->addStretch();

        auto *initForm = new QWidget;
        initForm->setMaximumWidth(480);
        initForm->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        auto *initLayout = new QVBoxLayout(initForm);
        initLayout->setSpacing(12);

        m_initSpinner = new Utils::ProgressIndicator(Utils::ProgressIndicatorSize::Large);
        auto *spinnerRow = new QHBoxLayout;
        spinnerRow->addStretch();
        spinnerRow->addWidget(m_initSpinner);
        spinnerRow->addStretch();
        initLayout->addLayout(spinnerRow);

        m_initializingLabel = new QLabel;
        m_initializingLabel->setAlignment(Qt::AlignHCenter);
        initLayout->addWidget(m_initializingLabel);

        m_initErrorLabel = new InfoLabel({}, InfoLabelType::Error);
        m_initErrorLabel->setFilled(true);
        m_initErrorLabel->setElideMode(Qt::ElideNone);
        m_initErrorLabel->setWordWrap(true);
        m_initErrorLabel->hide();
        initLayout->addWidget(m_initErrorLabel);

        m_initCancelButton = new QtcButton(Tr::tr("Cancel"), QtcButton::MediumSecondary);
        auto *cancelRow = new QHBoxLayout;
        cancelRow->addStretch();
        cancelRow->addWidget(m_initCancelButton);
        cancelRow->addStretch();
        initLayout->addLayout(cancelRow);
        connect(m_initCancelButton, &QAbstractButton::clicked, this, &AcpChatTab::abandonStartup);

        auto *initCenter = new QHBoxLayout;
        initCenter->addStretch();
        initCenter->addWidget(initForm);
        initCenter->addStretch();
        initOuter->addLayout(initCenter);
        initOuter->addStretch();

        // The server's own output, and a way to answer it while it starts.
        m_serverConsole = new AcpServerConsole;
        m_serverConsole->setMinimumHeight(m_serverConsole->fontMetrics().height()
                                          * MinimumConsoleLines);

        // Nothing here is a pty, so the server cannot ask for its prompt to be
        // unechoed the way it would for a password; the user has to.
        auto *hideInput = new QtcCheckBox(Tr::tr("Hide input"));
        hideInput->setToolTip(Tr::tr("Do not show what is typed, for a password or a token."));
        connect(hideInput, &QAbstractButton::toggled,
                m_serverConsole, &AcpServerConsole::setInputMasked);

        m_serverConsoleFrame = new CollapsibleFrame;
        m_serverConsoleFrame->setFrameShape(QFrame::NoFrame);
        m_serverConsoleFrame->headerLayout()->addWidget(new QLabel(Tr::tr("Server Output")), 1);
        m_serverConsoleFrame->headerLayout()->addWidget(hideInput);
        m_serverConsoleFrame->bodyLayout()->addWidget(m_serverConsole);
        initOuter->addWidget(m_serverConsoleFrame, 4);

        m_stack->addWidget(initPage); // index 3
    }

    layout->addWidget(m_stack);

    // Controller
    m_controller = new AcpChatController(this);

    populateServerButtons();

    // --- Connections: Settings ---
    connect(&AcpSettings::instance(), &AcpSettings::serversChanged, this, [this] {
        populateServerButtons();
        if (m_configStack->currentIndex() == ConfigPage::Registry)
            populateRegistryButtons();
    });
    // A registry fetched on demand leaves the templates alone, so it does not
    // come in as serversChanged() and fills the registry page from here.
    connect(&AcpSettings::instance(), &AcpSettings::registryFetched, this, [this](bool success) {
        if (!success) {
            registryFetchFailed(RegistryFailure::DownloadFailed);
            return;
        }
        if (m_configStack->currentIndex() == ConfigPage::Registry)
            populateRegistryButtons();
    });
    connect(&AcpSettings::instance(), &AcpSettings::registryDenied, this, [this] {
        registryFetchFailed(RegistryFailure::Blocked);
    });

    // --- Connections: ChatPanel -> Controller ---
    connect(m_chatPanel, &ChatPanel::sendRequested, this, [this](const QString &text) {
        setHoldDueTasks(false);
        if (m_sessionPending) {
            // A session is already being created/loaded (e.g. the user picked a
            // session in the picker). Remember the prompt; it is sent once the
            // session is ready. Do not start a second session. A prompt from
            // startSession() is kept and the text is sent after it.
            if (m_autoStartedPromptPending)
                m_pendingPrompt += "\n\n" + text;
            else
                m_pendingPrompt = text;
            return;
        }
        if (m_activePicker) {
            QObject::disconnect(m_controller, &AcpChatController::sessionsListed,
                                m_activePicker, nullptr);
            const FilePath firstSessionTarget = m_activePicker->defaultTarget();
            m_activePicker->hide();
            m_activePicker->deleteLater();
            m_activePicker = nullptr;
            m_sessionPending = true;
            m_pendingPrompt = text;
            const Project *project = ProjectManager::startupProject();
            const FilePath sessionPath = !firstSessionTarget.isEmpty() ? firstSessionTarget
                                         : project                     ? project->projectDirectory()
                                                                       : FilePath();
            m_controller->createNewSession(sessionPath);
            setSessionTitle({});
            emit titleChanged();
            return;
        }
        m_chatPanel->addUserMessage(text, m_chatPanel->manualContextFiles(),
                                    m_chatPanel->includeCurrentEditorContext(),
                                    m_chatPanel->textContexts(), m_chatPanel->imageContexts());
        m_chatPanel->setPrompting(true);
        m_controller->sendPrompt(
            text, m_chatPanel->manualContextFiles(), m_chatPanel->includeCurrentEditorContext(),
            m_chatPanel->textContexts(), m_chatPanel->imageContexts());
        m_chatPanel->clearImageContexts();
    });
    connect(m_chatPanel, &ChatPanel::cancelRequested, this, [this] {
        setHoldDueTasks(true);
        m_controller->cancelPrompt();
    });
    connect(m_chatPanel, &ChatPanel::toolCallCancelRequested,
            m_controller, &AcpChatController::cancelToolCall);
    connect(m_chatPanel, &ChatPanel::terminalCancelRequested,
            m_controller, &AcpChatController::cancelTerminal);
    connect(m_chatPanel, &ChatPanel::subagentCancelRequested,
            m_controller, &AcpChatController::cancelSession);
    connect(m_chatPanel, &ChatPanel::retryPromptRequested, this, [this] {
        if (!m_controller->canRetryPrompt())
            return;
        setHoldDueTasks(false);
        m_chatPanel->setPrompting(true);
        m_controller->retryPrompt();
    });
    connect(m_controller, &AcpChatController::promptFailed,
            this, [this](const QString &error, bool retryable) {
        setHoldDueTasks(true);
        m_chatPanel->addPromptError(error, retryable);
    });
    connect(m_controller, &AcpChatController::promptEndedInError,
            this, [this] { setHoldDueTasks(true); });
    connect(m_chatPanel, &ChatPanel::configOptionChanged,
            m_controller, &AcpChatController::setConfigOption);
    connect(m_chatPanel, &ChatPanel::inspectRequested,
            m_controller, &AcpChatController::showInspector);
    connect(m_chatPanel, &ChatPanel::closeSessionRequested,
            m_controller, &AcpChatController::closeSession);

    // --- Connections: Controller -> UI ---
    connect(m_controller, &AcpChatController::connectionStateChanged, this, [this](AcpClientObject::State state) {
        const bool disconnected = state == AcpClientObject::State::Disconnected;
        if (disconnected) {
            finishRequest(ResultError(Tr::tr("The agent disconnected.")));
            m_serverConsole->setInputEnabled(false);
            m_sessionPending = false;
            m_pendingPrompt.clear();
            m_autoStartDirectory.clear();
            m_autoStartedPromptPending = false;
            m_autoStartedSession = false;
            if (!m_startupFailed)
                m_stack->setCurrentIndex(0);
            m_chatPanel->clear();
            m_chatPanel->setSendEnabled(false);
            m_chatPanel->setPrompting(false);
            m_chatPanel->clearConfigOptions();
            m_chatPanel->setCanCloseSession(false);
            m_chatPanel->setImagePasteSupported(false);
            if (!m_serverIcon.isNull()) {
                m_serverIcon = {};
                emit serverIconChanged();
            }
            setSessionTitle({});
            emit titleChanged();
        }
    });
    connect(m_controller, &AcpChatController::serverConsoleOutput,
            m_serverConsole, &AcpServerConsole::appendOutput);
    // Typing shares stdin with the protocol, so the transport decides how long
    // it is allowed and the console follows it.
    connect(m_controller, &AcpChatController::serverConsoleInputAcceptedChanged,
            m_serverConsole, &AcpServerConsole::setInputEnabled);
    connect(m_serverConsole, &AcpServerConsole::inputEntered,
            m_controller, &AcpChatController::writeServerConsoleInput);
    connect(m_serverConsole, &AcpServerConsole::endOfInputRequested,
            m_controller, &AcpChatController::closeServerConsoleInput);
    connect(m_serverConsole, &AcpServerConsole::interruptRequested,
            this, &AcpChatTab::abandonStartup);
    connect(m_controller, &AcpChatController::agentInfoReceived, this,
            [this](const QString &, const QString &, const QString &iconUrl) {
        m_chatPanel->setAgentIcon(iconUrl);
        m_chatPanel->setImagePasteSupported(m_controller->supportsImagePrompt());
        if (!m_serverIcon.isNull()) {
            m_serverIcon = {};
            emit serverIconChanged();
        }
        Utils::onResultReady(AcpSettings::iconForUrl(iconUrl), this,
                             [this, iconUrl](const QIcon &icon) {
            // A later connection may have asked for another one meanwhile.
            if (m_controller->iconUrl() != iconUrl)
                return;
            m_serverIcon = icon;
            emit serverIconChanged();
        });
        emit titleChanged();
    });
    connect(m_controller, &AcpChatController::authenticationRequired,
            this, [this](const QList<Acp::V2::AuthMethod> &methods) {
        // Show auth inline in chat instead of a separate page
        m_stack->setCurrentIndex(2);
        m_chatPanel->addAuthenticationRequest(methods);
    });
    connect(m_chatPanel, &ChatPanel::authenticateRequested,
            m_controller, &AcpChatController::authenticate);
    connect(m_controller, &AcpChatController::authenticationFailed, this, [this](const QString &error) {
        m_chatPanel->showAuthenticationError(
            Tr::tr("Authentication failed: %1").arg(error));
    });
    connect(m_controller, &AcpChatController::sessionCreated, this, [this](const QString &sessionId) {
        m_sessionPending = false;
        m_chatPanel->setSessionId(sessionId);
        m_chatPanel->resolveAuthentication();
        m_stack->setCurrentIndex(2);
        m_chatPanel->setSendEnabled(true);
        m_chatPanel->setCanCloseSession(m_controller->supportsSessionClose());
        if (m_request) {
            sendRequest();
        } else if (m_pendingPrompt.isEmpty()) {
            m_chatPanel->appendAgentText(
                "Cute Greetings,\n\n your AI Agent is ready and you can start chatting.");
            m_chatPanel->finishAgentMessage();
        } else  {
            sendPendingPrompt();
        }
    });
    connect(m_controller, &AcpChatController::configOptionsReceived,
            m_chatPanel, &ChatPanel::setConfigOptions);
    connect(m_controller, &AcpChatController::availableCommandsReceived,
            m_chatPanel, &ChatPanel::updateAvailableCommands);
    connect(m_controller, &AcpChatController::sessionUpdate,
            this, [this](const QString &sessionId, const SessionUpdate &update) {
        // Subagents report on their own sessions. Any other session is the one
        // of this tab, also while its history is replayed before it is loaded.
        AcpMessageView *view = m_chatPanel->messageView();
        if (AcpMessageView *subagentView = view->findSubagentView(sessionId)) {
            subagentView->applySessionUpdate(update);
            return;
        }
        view->setSessionId(sessionId);

        const QString &kind = update.kind();
        if (kind == QLatin1String("config_option_update")) {
            if (const auto *cu = update.get<ConfigOptionUpdate>())
                m_chatPanel->setConfigOptions(cu->configOptions());
        } else if (kind == QLatin1String("available_commands_update")) {
            if (const auto *acu = update.get<AvailableCommandsUpdate>())
                m_chatPanel->updateAvailableCommands(acu->availableCommands());
        } else if (kind == QLatin1String("usage_update")) {
            if (const auto *uu = update.get<UsageUpdate>())
                m_chatPanel->setUsage(*uu);
        } else if (kind == QLatin1String("session_info_update")) {
            if (const auto *info = update.get<SessionInfoUpdate>()) {
                if (info->title().isNull())
                    setSessionTitle({});
                else if (info->title().has_value())
                    setSessionTitle(*info->title());
            }
        } else if (kind == QLatin1String("state_update")) {
            // An omitted or null list means the agent does not report
            // background work, not that none is running.
            if (const auto *state = update.get<StateUpdate>()) {
                const Patch<QList<BackgroundWork>> background = std::visit(
                    [](const auto &s) -> Patch<QList<BackgroundWork>> {
                        if constexpr (std::is_same_v<std::decay_t<decltype(s)>, QJsonObject>)
                            return {};
                        else
                            return s.background();
                    },
                    *state);
                if (background.has_value())
                    m_chatPanel->setBackgroundWork(*background);
            }
        } else {
            view->applySessionUpdate(update);
        }
    });
    connect(m_controller, &AcpChatController::permissionRequested,
            this, [this](const QJsonValue &id, const Acp::V2::RequestPermissionRequest &request) {
        m_chatPanel->addPermissionRequest(id, request);
    });
    connect(m_chatPanel, &ChatPanel::permissionOptionSelected,
            m_controller, &AcpChatController::sendPermissionResponse);
    connect(m_chatPanel, &ChatPanel::permissionCancelled,
            m_controller, &AcpChatController::sendPermissionCancelled);
    connect(m_controller, &AcpChatController::permissionCancelledByAgent,
            m_chatPanel, &ChatPanel::cancelPermissionRequest);
    connect(m_controller, &AcpChatController::elicitationRequested,
            m_chatPanel, &ChatPanel::addElicitationRequest);
    connect(m_chatPanel, &ChatPanel::elicitationAccepted,
            m_controller, &AcpChatController::sendElicitationAccepted);
    connect(m_chatPanel, &ChatPanel::elicitationDeclined,
            m_controller, &AcpChatController::sendElicitationDeclined);
    connect(m_chatPanel, &ChatPanel::elicitationCancelled,
            m_controller, &AcpChatController::sendElicitationCancelled);
    connect(m_controller, &AcpChatController::elicitationCancelledByAgent,
            m_chatPanel, &ChatPanel::cancelElicitationRequest);
    connect(m_controller, &AcpChatController::elicitationCompletedByAgent,
            m_chatPanel, &ChatPanel::completeElicitationRequest);

    connect(m_controller, &AcpChatController::sessionSelectionRequired, this, [this] {
        m_chatPanel->clear();
        m_chatPanel->clearConfigOptions();
        m_chatPanel->setPrompting(false);
        m_chatPanel->setCanCloseSession(false);
        m_chatPanel->resolveAuthentication();
        m_stack->setCurrentIndex(2);
        m_autoStartedSession = false;
        if (m_request) {
            if (!m_sessionPending) {
                m_sessionPending = true;
                m_controller->createNewSession(m_request->workingDirectory);
            }
        } else if (m_autoStartDirectory.isEmpty()) {
            showSessionPicker();
        } else {
            m_sessionPending = true;
            m_controller->createNewSession(std::exchange(m_autoStartDirectory, {}));
        }
        setSessionTitle({});
        emit titleChanged();
    });
    // Terminals that no replayed tool call showed are placed once the history
    // is complete. A v1 agent, or a v2 agent that does not mark the end of a
    // replay, completes it with the response.
    connect(m_controller, &AcpChatController::replayFinished, this, [this] {
        m_chatPanel->messageView()->placeUnreferencedTerminals();
    });
    connect(m_controller, &AcpChatController::sessionLoaded, this, [this](const QString &sessionId) {
        m_sessionPending = false;
        m_chatPanel->setSessionId(sessionId);
        m_stack->setCurrentIndex(2);
        m_chatPanel->setSendEnabled(true);
        m_chatPanel->setCanCloseSession(m_controller->supportsSessionClose());
        m_chatPanel->messageView()->placeUnreferencedTerminals();
        if (!m_pendingPrompt.isEmpty())
            sendPendingPrompt();
    });

    connect(m_controller, &AcpChatController::promptFinished,
            this, [this](const std::optional<QString> &stopReason) {
        m_chatPanel->setPrompting(false);
        m_chatPanel->finishAgentMessage();
        if (stopReason == QLatin1String("cancelled"))
            setHoldDueTasks(true);
        // Run Now during the turn is the user's decision after whatever ended it.
        if (m_runNowDuringTurn) {
            m_runNowDuringTurn = false;
            setHoldDueTasks(false);
        }
        if (stopReason)
            m_chatPanel->addStopReason(*stopReason);
        if (m_autoStartedSession)
            emit autoStartedTurnFinished();
    });

    connect(m_chatPanel, &ChatPanel::activityChanged, this, &AcpChatTab::updateActivity);
    connect(m_controller, &AcpChatController::connectionStateChanged,
            this, &AcpChatTab::updateActivity);
    connect(m_controller, &AcpChatController::sessionCreated, this, &AcpChatTab::updateActivity);
    connect(m_controller, &AcpChatController::sessionLoaded, this, &AcpChatTab::updateActivity);
    connect(m_controller, &AcpChatController::sessionClosed, this, &AcpChatTab::updateActivity);
    connect(m_controller, &AcpChatController::sessionSelectionRequired,
            this, &AcpChatTab::updateActivity);

    // Tasks belong to the session whose agent scheduled them, and end with it.
    if (ScheduledTaskManager *manager = ScheduledTaskManager::instance()) {
        const QString chatId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_controller->setChatId(chatId);
        manager->registerChat(chatId);
        m_chatPanel->addToolBarWidget(new ScheduledTasksButton(chatId));
        // A hold that the old session's turn left behind ends with it, too.
        const QPointer<ScheduledTaskManager> guardedManager(manager);
        const auto dropTasks = [this, guardedManager, chatId] {
            m_runNowDuringTurn = false;
            setHoldDueTasks(false);
            if (guardedManager)
                guardedManager->cancelTasksOf(chatId);
        };
        connect(m_controller, &AcpChatController::sessionCreated, this, dropTasks);
        connect(m_controller, &AcpChatController::sessionLoaded, this, dropTasks);
        connect(m_controller, &AcpChatController::sessionClosed, this, dropTasks);
        connect(m_controller, &AcpChatController::sessionSelectionRequired, this, dropTasks);
        connect(m_controller, &AcpChatController::connectionStateChanged,
                this, [dropTasks](AcpClientObject::State state) {
                    if (state == AcpClientObject::State::Disconnected)
                        dropTasks();
                });
        connect(manager, &ScheduledTaskManager::runRequested,
                this, [this](const QString &requestingChatId) {
            if (requestingChatId != m_controller->chatId())
                return;
            setHoldDueTasks(false);
            if (m_chatPanel->isPrompting())
                m_runNowDuringTurn = true;
        });
        connect(manager, &ScheduledTaskManager::taskDue, this, [this](const QString &dueChatId) {
            if (dueChatId == m_controller->chatId())
                sendDueTask();
        });
        // Queued, so that the turn that ended is rendered as finished first.
        connect(m_controller, &AcpChatController::promptFinished,
                this, &AcpChatTab::sendDueTask, Qt::QueuedConnection);
    }
    // A failed startup keeps the connecting page up. Some errors do not end
    // the connection, though, and once the tab has left that page the startup
    // is over either way.
    connect(m_stack, &QStackedWidget::currentChanged, this, [this](int index) {
        if (index != 3)
            m_startupFailed = false;
    });
    connect(m_controller, &AcpChatController::errorOccurred, this, [this](const QString &msg) {
        // A rejected option leaves the agent's own choice in place.
        if (!m_configuringRequest)
            finishRequest(ResultError(msg));
        m_sessionPending = false;
        m_pendingPrompt.clear();
        m_autoStartDirectory.clear();
        m_autoStartedPromptPending = false;
        if (m_stack->currentIndex() == 3) {
            // Stay put: the console holds the output that explains the failure.
            m_startupFailed = true;
            m_initSpinner->hide();
            m_initCancelButton->setText(Tr::tr("Back"));
            m_initErrorLabel->setText(msg);
            m_initErrorLabel->show();
        }
        m_chatPanel->addErrorMessage(msg);
        // Also show on the connection page so errors are visible if we switch back
        m_connectionErrorLabel->setText(Tr::tr("Error:") + " " + msg.toHtmlEscaped());
        m_connectionErrorLabel->show();
    });
}

AcpChatTab::~AcpChatTab()
{
    finishRequest(ResultError(Tr::tr("The AI chat was closed.")));
    // Disconnect all signals from the controller before the blocking
    // disconnectFromServer() call. That call pumps the event loop
    // (waitForFinished), which can deliver signals back to this
    // half-destroyed widget and its already-destroyed siblings.
    m_controller->disconnect(this);
    m_chatPanel->disconnect(this);
    if (ScheduledTaskManager *manager = ScheduledTaskManager::instance())
        manager->unregisterChat(m_controller->chatId());
    m_controller->disconnectFromServer();
}

// Sends the prompt of a due scheduled task, unless the agent is busy. Then it
// waits for the turn to end. After a failed or canceled turn it waits for the
// user's next prompt, retry or Run Now instead: a task sent then would end the
// chance to retry the prompt.
void AcpChatTab::sendDueTask()
{
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    if (!manager || m_holdDueTasks || m_sessionPending || m_controller->sessionId().isEmpty()
        || m_chatPanel->isPrompting()) {
        return;
    }
    const std::optional<ScheduledTask> task = manager->takeDueTask(m_controller->chatId());
    if (!task)
        return;
    const QString text = ScheduledTaskManager::promptText(*task);
    m_chatPanel->addUserMessage(text);
    m_chatPanel->setPrompting(true);
    m_controller->sendPrompt(text, {}, false);
}

void AcpChatTab::setHoldDueTasks(bool hold)
{
    m_holdDueTasks = hold;
    if (ScheduledTaskManager *manager = ScheduledTaskManager::instance())
        manager->setChatHeld(m_controller->chatId(), hold);
}

void AcpChatTab::setInspector(AcpInspector *inspector)
{
    m_controller->setInspector(inspector);
}

bool AcpChatTab::hasFocus() const
{
    return m_chatPanel->inputEdit()->hasFocus() || m_serverConsole->hasFocus()
           || m_initCancelButton->hasFocus();
}

void AcpChatTab::setFocus()
{
    if (m_stack->currentIndex() != 3) {
        m_chatPanel->inputEdit()->setFocus();
        return;
    }
    // A collapsed frame hides the console, and a hidden widget takes no focus,
    // which would leave the page with none at all.
    if (m_serverConsoleFrame->isCollapsed())
        m_initCancelButton->setFocus();
    else
        m_serverConsole->setFocus();
}

/*!
    Connects to \a server, starts a new session without asking for one,
    applies the configuration values of \a request and sends its prompt.
*/
void AcpChatTab::startRequest(const AcpSettings::ServerInfo &server,
                              const AcpPromptRequest &request)
{
    finishRequest(ResultError(Tr::tr("A newer request replaced this one.")));
    m_controller->disconnectFromServer();
    m_request = request;
    connectToServer(server);
}

void AcpChatTab::sendRequest()
{
    QTC_ASSERT(m_request, return);
    m_configuringRequest = true;
    m_controller->setConfigOptions(m_request->configValues, [this] {
        m_configuringRequest = false;
        if (!m_request)
            return;
        const AcpPromptRequest request = *m_request;
        m_chatPanel->addUserMessage(request.prompt, request.files, false,
                                    request.textContexts, request.imageContexts);
        m_chatPanel->setPrompting(true);
        m_controller->sendPrompt(request.prompt, request.files, false, request.textContexts,
                                 request.imageContexts);
        finishRequest(ResultOk);
    });
}

void AcpChatTab::finishRequest(const Result<> &result)
{
    if (!m_request)
        return;
    const auto onSent = m_request->onSent;
    m_request.reset();
    if (onSent)
        onSent(result);
}

void AcpChatTab::abandonStartup()
{
    finishRequest(ResultError(Tr::tr("The connection to the agent was canceled.")));
    m_startupFailed = false;
    m_controller->disconnectFromServer();
    m_stack->setCurrentIndex(0);
}

QString AcpChatTab::title() const
{
    return m_controller->displayName();
}

QString AcpChatTab::agentName() const
{
    const QString name = m_controller->serverName();
    return name.isEmpty() ? Tr::tr("New Chat") : name;
}

QString AcpChatTab::toolTip() const
{
    return m_controller->workingDirectory().toUserOutput();
}

FilePath AcpChatTab::workingDirectory() const
{
    return m_controller->workingDirectory();
}

// Still on the page that lists the agents to connect to.
bool AcpChatTab::isUnused() const
{
    return m_stack->currentIndex() == 0;
}

QWidget *AcpChatTab::toolBarWidget() const
{
    return m_chatPanel->toolBarWidget();
}

void AcpChatTab::updateActivity()
{
    SessionActivity activity = SessionActivity::None;
    if (m_chatPanel->hasPendingRequests())
        activity = SessionActivity::InputRequired;
    else if (m_chatPanel->isPrompting())
        activity = SessionActivity::Running;
    else if (!m_controller->sessionId().isEmpty())
        activity = SessionActivity::Idle;
    if (activity == m_activity)
        return;
    m_activity = activity;
    emit activityChanged();
}

void AcpChatTab::setSessionTitle(const QString &title)
{
    if (title == m_sessionTitle)
        return;
    m_sessionTitle = title;
    emit titleChanged();
}

static IDocument *currentNonTemporaryDocument()
{
    IDocument *currentDocument = EditorManager::currentDocument();
    if (currentDocument && (currentDocument->filePath().isEmpty() || currentDocument->isTemporary()))
        return nullptr;
    return currentDocument;
}

void AcpChatTab::showSessionPicker()
{
    auto *picker = m_chatPanel->addSessionPicker();
    m_activePicker = picker;
    m_chatPanel->setSendEnabled(true);
    connect(picker, &QObject::destroyed, this, [this] { m_activePicker = nullptr; });


    FilePaths targets;
    IDocument *currentDocument = currentNonTemporaryDocument();
    Project *projectForCurrentDocument = currentDocument ? ProjectManager::projectForFile(
                                                               currentDocument->filePath())
                                                         : nullptr;
    if (projectForCurrentDocument) {
        const FilePath dir = projectForCurrentDocument->projectDirectory();
        picker->setDefaultTarget(Tr::tr("Current Project (%1)").arg(dir.toUserOutput()), dir);
    } else if (currentDocument) {
        const FilePath dir = currentDocument->filePath().parentDir();
        picker->setDefaultTarget(Tr::tr("Current Document (%1)").arg(dir.toUserOutput()), dir);
    } else if (const Project *startup = ProjectManager::startupProject()) {
        const FilePath dir = startup->projectDirectory();
        picker->setDefaultTarget(Tr::tr("Startup Project (%1)").arg(dir.toUserOutput()), dir);
    } else {
        const FilePath dir = FilePath::currentWorkingPath();
        picker->setDefaultTarget(Tr::tr("Current Working Directory (%1)").arg(dir.toUserOutput()), dir);
    }
    for (const Project *p : ProjectManager::projects())
        targets.append(p->projectDirectory());
    picker->setNewSessionTargets(targets);
    picker->setCanDeleteSessions(m_controller->supportsSessionDelete());

    connect(picker, &SessionPickerWidget::sessionSelected, this,
            [this, picker](const QString &sessionId, const QString &title, const FilePath &cwd) {
        picker->setResolved(sessionId);
        m_activePicker = nullptr;
        m_sessionPending = true;
        m_controller->loadSession(sessionId, cwd);
        setSessionTitle(title);
        emit titleChanged();
    });
    connect(picker, &SessionPickerWidget::newSessionRequested,
            this, [this](const FilePath &cwd) {
        m_activePicker = nullptr;
        m_sessionPending = true;
        m_controller->createNewSession(cwd);
        setSessionTitle({});
        emit titleChanged();
    });
    connect(picker, &SessionPickerWidget::loadMoreRequested,
            m_controller, &AcpChatController::listSessions);
    connect(picker, &SessionPickerWidget::deleteSessionRequested,
            m_controller, &AcpChatController::deleteSession);
    connect(m_controller, &AcpChatController::sessionDeleted,
            picker, &SessionPickerWidget::removeSession);

    if (!m_controller->supportsSessionList())
        return;

    auto isFirstPage = QSharedPointer<bool>::create(true);
    connect(m_controller, &AcpChatController::sessionsListed, picker,
            [picker, isFirstPage](
                const QList<Acp::V2::SessionInfo> &sessions,
                const std::optional<QString> &nextCursor) {
        if (*isFirstPage) {
            *isFirstPage = false;
            picker->setInitialSessions(sessions, nextCursor);
        } else {
            picker->appendSessions(sessions, nextCursor);
        }
    });

    m_controller->listSessions();
}

void AcpChatTab::populateServerButtons()
{
    while (QLayoutItem *item = m_serverButtonsLayout->takeAt(0)) {
        delete item->widget();
        delete item;
    }

    const QList<AcpSettings::ServerInfo> servers = AcpSettings::servers();
    for (const AcpSettings::ServerInfo &info : servers) {
        auto *button = new QtcButton(info.name, QtcButton::MediumTertiary);
        button->setToolTip(info.name);
        connect(button, &QAbstractButton::clicked, this, [this, info] { connectToServer(info); });
        Utils::onResultReady(
            AcpSettings::iconForUrl(info.iconUrl), button, [button](const QIcon &icon) {
                const int size = button->fontMetrics().height();
                button->setPixmap(icon.pixmap(size, size));
            });
        m_serverButtonsLayout->addWidget(button);
    }

    // Leave the registry page alone, it navigates away on its own.
    if (m_configStack->currentIndex() != ConfigPage::Registry) {
        m_configStack->setCurrentIndex(
            servers.isEmpty() ? ConfigPage::NoServers : ConfigPage::Connect);
    }
}

void AcpChatTab::connectToServer(const AcpSettings::ServerInfo &serverInfo)
{
    m_connectionErrorLabel->hide();
    m_startupFailed = false;
    m_initErrorLabel->hide();
    m_initSpinner->show();
    m_initCancelButton->setText(Tr::tr("Cancel"));
    m_serverConsole->reset();
    m_serverConsoleFrame->setCollapsed(false);
    m_initializingLabel->setText(Tr::tr("Connecting to %1").arg(serverInfo.name));
    m_stack->setCurrentIndex(3);
    m_chatPanel->setAgentId(serverInfo.id);
    m_controller->connectToServer(serverInfo);
    emit titleChanged();
}

/*!
    Connects to the agent \a serverInfo, creates a new session in \a workingDirectory
    without asking the user for one, and sends \a prompt to it.

    The prompt does not get the current editor as context, because it usually
    belongs to something else. Emits autoStartedTurnFinished() whenever the agent
    has finished a turn in that session.
*/
void AcpChatTab::startSession(const AcpSettings::ServerInfo &serverInfo,
                              const FilePath &workingDirectory, const QString &prompt)
{
    QTC_ASSERT(!workingDirectory.isEmpty(), return);
    m_autoStartDirectory = workingDirectory;
    m_pendingPrompt = prompt;
    m_autoStartedPromptPending = true;
    connectToServer(serverInfo);
}

void AcpChatTab::sendPendingPrompt()
{
    const QString text = m_pendingPrompt;
    m_pendingPrompt.clear();
    const bool autoStarted = std::exchange(m_autoStartedPromptPending, false);
    if (autoStarted)
        m_autoStartedSession = true;
    const bool includeCurrentEditor = !autoStarted
                                      && m_chatPanel->includeCurrentEditorContext();
    m_chatPanel->addUserMessage(text, m_chatPanel->manualContextFiles(), includeCurrentEditor,
                                m_chatPanel->textContexts(), m_chatPanel->imageContexts());
    m_chatPanel->setPrompting(true);
    m_controller->sendPrompt(
        text, m_chatPanel->manualContextFiles(), includeCurrentEditor,
        m_chatPanel->textContexts(), m_chatPanel->imageContexts());
    m_chatPanel->clearImageContexts();
}

void AcpChatTab::showRegistryPage()
{
    m_configStack->setCurrentIndex(ConfigPage::Registry);
    if (AcpSettings::isRegistryAvailable()) {
        populateRegistryButtons();
        return;
    }

    clearRegistryButtons();
    m_registryInfoLabel->setType(InfoLabelType::Information);
    m_registryInfoLabel->setText(Tr::tr("Fetching the agent registry..."));
    m_registryInfoLabel->show();
    AcpSettings::fetchRegistry();
}

bool AcpChatTab::eventFilter(QObject *watched, QEvent *event)
{
    // Take the space the agent list needs, but no more than that. A button added
    // to the list is only shown by a queued event, and the layout leaves it out
    // of its size hint until then, so the height cannot be taken right away; the
    // font behind the list can change later, too.
    QWidget *buttons = m_registryScrollArea->widget();
    if (watched == buttons && event->type() == QEvent::LayoutRequest)
        m_registryScrollArea->setMaximumHeight(buttons->sizeHint().height());
    return QWidget::eventFilter(watched, event);
}

void AcpChatTab::clearRegistryButtons()
{
    while (QLayoutItem *item = m_registryButtonsLayout->takeAt(0)) {
        if (QWidget *widget = item->widget()) {
            // A button can be cleared from its own clicked() handler.
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
}

void AcpChatTab::populateRegistryButtons()
{
    clearRegistryButtons();

    const QList<AcpSettings::RegistryAgent> agents = AcpSettings::unconfiguredRegistryAgents();
    for (const AcpSettings::RegistryAgent &agent : agents) {
        auto *button = new QtcButton(agent.name, QtcButton::MediumTertiary);
        button->setToolTip(agent.description);
        const QString registryId = agent.id;
        connect(button, &QAbstractButton::clicked, this, [this, registryId] {
            m_configStack->setCurrentIndex(ConfigPage::Connect);
            AcpSettings::addServerFromRegistry(registryId);
        });
        Utils::onResultReady(
            AcpSettings::iconForUrl(agent.iconUrl), button, [button](const QIcon &icon) {
                const int size = button->fontMetrics().height();
                button->setPixmap(icon.pixmap(size, size));
            });
        m_registryButtonsLayout->addWidget(button);
    }

    m_registryInfoLabel->setType(InfoLabelType::Information);
    m_registryInfoLabel->setText(Tr::tr("All agents of the registry are already configured."));
    m_registryInfoLabel->setVisible(agents.isEmpty());
}

void AcpChatTab::registryFetchFailed(RegistryFailure failure)
{
    if (m_configStack->currentIndex() != ConfigPage::Registry)
        return;
    // A manual update that did not go through leaves the loaded registry, and
    // the list built from it, as they were.
    if (AcpSettings::isRegistryAvailable())
        return;

    clearRegistryButtons();
    m_registryInfoLabel->setType(InfoLabelType::Error);
    m_registryInfoLabel->setText(
        failure == RegistryFailure::Blocked
            ? Tr::tr("Downloading the agent registry is blocked. Use \"Update Agent "
                     "Registry\" in the ACP server settings to allow it, or configure an "
                     "agent there.")
            : Tr::tr("The agent registry could not be fetched. Check the network "
                     "connection and try again, or configure an agent in the ACP server "
                     "settings."));
    m_registryInfoLabel->show();
}

} // namespace AcpClient::Internal
