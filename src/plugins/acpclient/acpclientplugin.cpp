// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "acpaiprovider.h"
#include "acpchateditor.h"
#include "acpchattab.h"
#include "acpchatwidget.h"
#include "acpclientconstants.h"
#include "acpclienttr.h"
#include "acpinspector.h"
#include "acpsettings.h"
#include "agentprojectwizard.h"
#include "chatfontscale.h"
#include "scheduledtasks.h"

#ifdef WITH_TESTS
#include "acpclienttest.h"
#endif

#include <coreplugin/actionmanager/actioncontainer.h>
#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/modemanager.h>
#include <coreplugin/progressmanager/taskprogress.h>
#include <coreplugin/rightpane.h>
#include <extensionsystem/iplugin.h>
#include <texteditor/texteditor.h>
#include <utils/icon.h>
#include <utils/utilsicons.h>

#ifdef WITH_VOICE_INPUT
#include <voiceinput/transcriber.h>
#endif

#include <QAction>
#include <QLoggingCategory>
#include <QMenu>
#include <QToolButton>

static Q_LOGGING_CATEGORY(logPlugin, "qtc.acpclient.plugin", QtWarningMsg);

using namespace Core;

namespace AcpClient::Internal {

class AcpClientPlugin final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QtCreatorPlugin" FILE "AcpClient.json")

public:
    AcpClientPlugin() = default;

    ~AcpClientPlugin() final
    {
        delete m_aiProvider;
        delete m_rightPaneChatWidget;
        delete m_inspector;
        delete m_scheduledTasks;
    }

    void initialize() final
    {
        qCDebug(logPlugin) << "ACP Client plugin initializing...";

#ifdef WITH_TESTS
        addTestCreator(createAcpClientTest);
#endif

        setupAcpSettings();
        m_scheduledTasks = new ScheduledTaskManager;
        registerScheduledTaskTools();
        setupChatZoomActions(this);

#ifdef WITH_VOICE_INPUT
        VoiceInput::Transcriber::setDownloadProgressHandler(
            [](QtTaskTree::QTaskTree *taskTree, const QString &title) {
                auto progress = new TaskProgress(taskTree);
                progress->setDisplayName(title);
            });
#endif

        m_inspector = new AcpInspector;

        const auto showChat = [this] {
            createRightPaneChatWidget();
            RightPaneWidget::instance()->setWidget(m_rightPaneChatWidget);
            RightPaneWidget::instance()->setShown(true);
        };
        const auto showTab = [this, showChat](AcpChatTab *tab) {
            createRightPaneChatWidget();
            m_rightPaneChatWidget->addTab(tab);
            showChat();
            tab->setFocus();
        };
        setupAcpChatEditor(m_inspector, showTab);
        m_aiProvider = createAcpAiProvider(m_inspector, showTab, showChat);

        // Create the ACP Client menu under Tools
        ActionContainer *menu = ActionManager::createMenu(Constants::MENU_ID);
        menu->menu()->setTitle(Tr::tr("ACP Client"));
        ActionManager::actionContainer(Core::Constants::M_TOOLS)->addMenu(menu);

        // Show Chat in right side panel action
        auto showSidePanelAction = new QAction(sidePanelIcon(),
            Tr::tr("Show Agentic AI Chat in Side Panel"), this);
        Command *sidePanelCmd = ActionManager::registerAction(
            showSidePanelAction, Constants::SHOW_CHAT_SIDEPANEL_ACTION_ID);
        menu->addAction(sidePanelCmd);

        // Add a tool button to each editor toolbar
        EditorManager::addExtraToolBarWidgetCreator([](){
            auto button = new QToolButton;
            button->setIcon(sidePanelIcon());
            button->setToolTip(Tr::tr("Show Agentic AI Chat in Side Panel"));
            QObject::connect(
                button,
                &QToolButton::clicked,
                ActionManager::command(Constants::SHOW_CHAT_SIDEPANEL_ACTION_ID)->action(),
                &QAction::trigger);
            return button;
        });

        connect(showSidePanelAction, &QAction::triggered, this, [this] {
            createRightPaneChatWidget();
            ModeManager::activateMode(Core::Constants::MODE_EDIT);
            if (RightPaneWidget::instance()->widget() == m_rightPaneChatWidget
                && RightPaneWidget::instance()->isShown()) {
                RightPaneWidget::instance()->setShown(false);
                return;
            }
            showRightPaneChatWidget()->setFocus();
        });

        setupAgentProjectWizard([this] { return showRightPaneChatWidget(); });

        // Inspect action, placed under Tools > Debug Qt Creator
        auto inspectAction = new QAction(Tr::tr("Inspect ACP Client..."), this);
        Command *inspectCmd = ActionManager::registerAction(inspectAction, Constants::INSPECT_ACTION_ID);
        ActionManager::actionContainer(Core::Constants::M_TOOLS_DEBUG)->addAction(inspectCmd);

        connect(inspectAction, &QAction::triggered, this, [this] {
            m_inspector->show();
        });
    }

    void extensionsInitialized() final {}

    bool delayedInitialize() final
    {
        updateAcpRegistryIfAllowed();
        return true;
    }

    ShutdownFlag aboutToShutdown() final
    {
        // Closing the chats below runs the event loop, where a task could
        // still come due and send its prompt.
        if (m_scheduledTasks)
            m_scheduledTasks->cancelAllTasks();
        closeAllChatEditors();
        return SynchronousShutdown;
    }

private:
    void createRightPaneChatWidget()
    {
        if (m_rightPaneChatWidget)
            return;
        m_rightPaneChatWidget = new AcpChatWidget;
        m_rightPaneChatWidget->setInspector(m_inspector);
    }

    AcpChatWidget *showRightPaneChatWidget()
    {
        createRightPaneChatWidget();
        ModeManager::activateMode(Core::Constants::MODE_EDIT);
        RightPaneWidget::instance()->setWidget(m_rightPaneChatWidget);
        RightPaneWidget::instance()->setShown(true);
        return m_rightPaneChatWidget;
    }

    static QIcon sidePanelIcon()
    {
        return Utils::Icons::AI_ASSISTANT.icon();
    }

    AcpInspector *m_inspector = nullptr;
    ScheduledTaskManager *m_scheduledTasks = nullptr;
    AcpChatWidget *m_rightPaneChatWidget = nullptr;
    Utils::AiProvider *m_aiProvider = nullptr;
};

} // namespace AcpClient::Internal

#include "acpclientplugin.moc"
