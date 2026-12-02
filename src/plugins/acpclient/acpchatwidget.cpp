// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "acpchatwidget.h"

#include "acpchateditor.h"
#include "acpchattab.h"
#include "acpclienttr.h"
#include "acpsettings.h"
#include "acptermswidget.h"
#include "agentoverview.h"

#include <coreplugin/coreicons.h>
#include <coreplugin/rightpane.h>
#include <utils/stylehelper.h>
#include <utils/utilsicons.h>
#include <utils/widgets.h>

#include <QApplication>
#include <QHBoxLayout>
#include <QResizeEvent>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

namespace AcpClient::Internal {

class CurrentPageStack final : public QStackedWidget
{
public:
    explicit CurrentPageStack(QWidget *parent)
        : QStackedWidget(parent)
    {
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        connect(this, &QStackedWidget::currentChanged, this, &QWidget::updateGeometry);
    }

    QSize sizeHint() const final
    {
        const QWidget *page = currentWidget();
        return page ? page->sizeHint() : QSize(0, 0);
    }

    QSize minimumSizeHint() const final { return sizeHint(); }
};

AcpChatWidget::AcpChatWidget(QWidget *parent)
    : QWidget(parent)
{
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(0);

    auto toolBar = new Utils::StyledBar(this);
    auto *toolBarLayout = new QHBoxLayout(toolBar);
    toolBarLayout->setContentsMargins(0, 0, 0, 0);
    toolBarLayout->setSpacing(0);
    m_layout->addWidget(toolBar);

    // Shows the current chat and opens the list of all chats below the tool bar.
    m_switcherButton = new SessionSwitcherButton(toolBar);
    connect(m_switcherButton, &QAbstractButton::clicked, this, [this](bool checked) {
        setOverviewShown(checked);
        if (checked)
            m_overview->focusCurrentEntry();
    });
    toolBarLayout->addWidget(m_switcherButton);

    m_addButton = new QToolButton(toolBar);
    m_addButton->setIcon(Utils::Icons::PLUS_TOOLBAR.icon());
    m_addButton->setObjectName("newChatButton");
    m_addButton->setToolTip(Tr::tr("Add Chat"));
    connect(m_addButton, &QToolButton::clicked, this, &AcpChatWidget::addNewTabFromUser);
    toolBarLayout->addWidget(m_addButton);

    m_closeChatButton = new QToolButton(toolBar);
    m_closeChatButton->setIcon(Utils::Icons::CLOSE_TOOLBAR.icon());
    m_closeChatButton->setObjectName("closeChatButton");
    m_closeChatButton->setToolTip(Tr::tr("Close Chat"));
    connect(m_closeChatButton, &QToolButton::clicked, this, [this] {
        closeTab(m_stack->currentIndex());
    });
    toolBarLayout->addWidget(m_closeChatButton);

    m_toolBarWidgetStack = new CurrentPageStack(toolBar);
    toolBarLayout->addWidget(m_toolBarWidgetStack);

    toolBarLayout->addStretch();

    m_moveToEditorButton = new QToolButton(toolBar);
    m_moveToEditorButton->setIcon(Core::Icons::MODE_EDIT_FLAT.icon());
    m_moveToEditorButton->setObjectName("moveChatToEditorButton");
    m_moveToEditorButton->setToolTip(Tr::tr("Move Chat to Editor"));
    connect(m_moveToEditorButton, &QToolButton::clicked,
            this, &AcpChatWidget::moveCurrentTabToEditor);
    toolBarLayout->addWidget(m_moveToEditorButton);

    auto *closeButton = new QToolButton(toolBar);
    closeButton->setIcon(Utils::Icons::CLOSE_SPLIT_RIGHT.icon());
    closeButton->setToolTip(Tr::tr("Close"));
    connect(closeButton, &QToolButton::clicked, this, [] {
        Core::RightPaneWidget::instance()->setShown(false);
    });
    toolBarLayout->addWidget(closeButton);

    m_stack = new QStackedWidget;
    connect(m_stack, &QStackedWidget::currentChanged, this, &AcpChatWidget::setCurrentIndex);

    m_runningIndicator = new RunningIndicator(this);
    connect(m_runningIndicator, &RunningIndicator::iconChanged, this, [this] {
        m_overview->setRunningIcon(m_runningIndicator->icon());
        if (m_switcherButton->entry().activity == SessionActivity::Running)
            m_switcherButton->setIcon(m_runningIndicator->icon());
    });

    m_overview = new AgentOverview;
    m_overview->hide();
    connect(m_overview, &AgentOverview::entryActivated, this, [this](int index) {
        if (AcpChatTab *tab = editorTab(index)) {
            // The side panel keeps its current chat.
            m_currentEditorTab = tab;
            updateOverview();
            ChatEditors::activate(tab);
            return;
        }
        // A chat chosen in the side panel is the current one, even while a chat
        // editor stays the current editor.
        m_currentEditorTab.clear();
        setCurrentIndex(index);
        setFocus();
    });
    connect(m_overview, &AgentOverview::entryCloseRequested, this, [this](int index) {
        if (AcpChatTab *tab = editorTab(index))
            ChatEditors::close(tab);
        else
            closeTab(index);
    });
    connect(ChatEditors::instance(), &ChatEditors::changed,
            this, &AcpChatWidget::updateOverview);
    connect(ChatEditors::instance(), &ChatEditors::currentTabChanged,
            this, [this](AcpChatTab *tab) {
                m_currentEditorTab = tab;
                updateOverview();
            });
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
        updateCurrentChatForFocus(now);
    });
    connect(m_overview, &AgentOverview::dismissRequested, this, [this] {
        setOverviewShown(false);
        m_switcherButton->setFocus();
    });

    m_chatArea = new QWidget;
    auto *chatAreaLayout = new QVBoxLayout(m_chatArea);
    chatAreaLayout->setContentsMargins(0, 0, 0, 0);
    chatAreaLayout->setSpacing(0);
    chatAreaLayout->addWidget(m_overview);
    chatAreaLayout->addWidget(m_stack, 1);
    m_layout->addWidget(m_chatArea);

    updateTermsState();
}

AcpChatWidget::~AcpChatWidget() = default;

void AcpChatWidget::updateTermsState()
{
    const bool gated = acpTermsPending();
    if (gated && !m_termsWidget)
        createTermsWidget();
    if (m_termsWidget)
        m_termsWidget->setVisible(gated);
    updateContentVisibility();
    m_addButton->setEnabled(!gated);
    m_closeChatButton->setEnabled(!gated);
    m_moveToEditorButton->setEnabled(!gated);
    if (gated)
        return;
    if (m_pendingStart) {
        const StartRequest request = *std::exchange(m_pendingStart, std::nullopt);
        startChat(request.serverInfo, request.workingDirectory, request.prompt,
                  request.onStarted);
    } else if (m_stack->count() == 0) {
        addNewTab();
    }
}

/*!
    Opens a chat with the agent \a serverInfo in a new session in \a workingDirectory
    and sends \a prompt to it. An unused current chat is taken instead of a new one.
    If \a onStarted is set, it is called with the chat.

    While the terms are not accepted, the chat is only started once they are.
*/
void AcpChatWidget::startChat(const AcpSettings::ServerInfo &serverInfo,
                              const Utils::FilePath &workingDirectory, const QString &prompt,
                              const std::function<void(AcpChatTab *)> &onStarted)
{
    if (acpTermsPending()) {
        m_pendingStart = StartRequest{serverInfo, workingDirectory, prompt, onStarted};
        return;
    }
    auto *tab = qobject_cast<AcpChatTab *>(m_stack->currentWidget());
    if (!tab || !tab->isUnused())
        tab = addNewTab();
    setOverviewShown(false);
    tab->startSession(serverInfo, workingDirectory, prompt);
    if (onStarted)
        onStarted(tab);
    tab->setFocus();
}

void AcpChatWidget::createTermsWidget()
{
    m_termsWidget = new AcpTermsWidget(this);
    connect(m_termsWidget, &AcpTermsWidget::accepted, this, &AcpChatWidget::updateTermsState);
    connect(m_termsWidget, &AcpTermsWidget::declined, this, [this] {
        m_pendingStart.reset();
        Core::RightPaneWidget::instance()->setShown(false);
    });
    m_layout->addWidget(m_termsWidget);
}

void AcpChatWidget::addNewTabFromUser()
{
    AcpChatTab *tab = addNewTab();
    setOverviewShown(false);
    tab->setFocus();
}

void AcpChatWidget::setOverviewShown(bool shown)
{
    m_overviewShown = shown;
    updateContentVisibility();
}

void AcpChatWidget::updateContentVisibility()
{
    const bool gated = acpTermsPending();
    m_chatArea->setVisible(!gated);
    m_overview->setVisible(m_overviewShown);
    m_switcherButton->setEnabled(!gated);
    m_switcherButton->setChecked(m_overviewShown);
}

void AcpChatWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    // The list of chats takes at most a third of the room.
    m_overview->setMaximumHeight(event->size().height() / 3);
}

void AcpChatWidget::updateOverview()
{
    QList<AgentOverview::Entry> entries;
    bool anyRunning = false;
    const auto addEntry = [&](const AcpChatTab *tab, bool inEditor) {
        entries.append({tab->agentName(), tab->toolTip(), tab->activity(), tab->serverIcon(),
                        tab->sessionTitle(), inEditor});
        anyRunning |= tab->activity() == SessionActivity::Running;
    };
    for (int i = 0; i < m_stack->count(); ++i) {
        if (auto *tab = qobject_cast<AcpChatTab *>(m_stack->widget(i)))
            addEntry(tab, false);
    }
    // The chats in editors follow those of the side panel.
    m_editorTabs.clear();
    for (AcpChatTab *tab : ChatEditors::tabs()) {
        m_editorTabs.append(tab);
        addEntry(tab, true);
    }
    m_runningIndicator->setActive(anyRunning);
    m_overview->setRunningIcon(m_runningIndicator->icon());
    m_overview->setEntries(entries);
    const int editorIndex = m_currentEditorTab ? m_editorTabs.indexOf(m_currentEditorTab) : -1;
    m_overview->setCurrentEntry(editorIndex >= 0 ? m_stack->count() + editorIndex
                                                 : m_stack->currentIndex());
    updateSwitcherButton();
}

// The chat that gets the focus is the current one. Focus outside of chats
// leaves it alone.
void AcpChatWidget::updateCurrentChatForFocus(QWidget *focusWidget)
{
    AcpChatTab *tab = nullptr;
    for (QWidget *widget = focusWidget; widget && !tab; widget = widget->parentWidget())
        tab = qobject_cast<AcpChatTab *>(widget);
    if (!tab)
        return;
    AcpChatTab *currentEditorTab = nullptr;
    if (m_editorTabs.contains(tab))
        currentEditorTab = tab;
    else if (tab != m_stack->currentWidget())
        return;
    if (currentEditorTab == m_currentEditorTab)
        return;
    m_currentEditorTab = currentEditorTab;
    updateOverview();
}

// The chat in an editor that the entry at index in the overview stands for.
AcpChatTab *AcpChatWidget::editorTab(int index) const
{
    const int editorIndex = index - m_stack->count();
    if (editorIndex < 0 || editorIndex >= m_editorTabs.size())
        return nullptr;
    return m_editorTabs.at(editorIndex);
}

void AcpChatWidget::updateSwitcherButton()
{
    auto *tab = qobject_cast<AcpChatTab *>(m_stack->currentWidget());
    if (!tab)
        return;
    m_switcherButton->setEntry({tab->agentName(), tab->toolTip(), tab->activity(),
                                tab->serverIcon(), tab->sessionTitle()},
                               m_runningIndicator->icon());
}

void AcpChatWidget::setCurrentIndex(int index)
{
    if (m_blockIndexChanges || index < 0)
        return;
    if (index != m_stack->currentIndex())
        m_stack->setCurrentIndex(index);
    if (index != m_toolBarWidgetStack->currentIndex())
        m_toolBarWidgetStack->setCurrentIndex(index);
    updateOverview();
}

void AcpChatWidget::setInspector(AcpInspector *inspector)
{
    m_inspector = inspector;
    for (int i = 0; i < m_stack->count(); ++i) {
        if (auto *tab = qobject_cast<AcpChatTab *>(m_stack->widget(i)))
            tab->setInspector(inspector);
    }
}

void AcpChatWidget::closeTab(int index)
{
    if (index < 0)
        return;

    delete takeTab(index);
    handleTabRemoved();
}

AcpChatTab *AcpChatWidget::takeTab(int index)
{
    auto *tab = qobject_cast<AcpChatTab *>(m_stack->widget(index));
    m_blockIndexChanges = true;
    m_stack->removeWidget(m_stack->widget(index));
    // Only detaches it from display; the owning ChatPanel deletes it.
    m_toolBarWidgetStack->removeWidget(m_toolBarWidgetStack->widget(index));
    m_blockIndexChanges = false;
    if (tab)
        disconnect(tab, nullptr, this, nullptr);
    setCurrentIndex(m_stack->currentIndex());
    return tab;
}

void AcpChatWidget::handleTabRemoved()
{
    updateOverview();

    emit navigateStateUpdate();

    if (m_stack->count() == 0) {
        updateTermsState();
        Core::RightPaneWidget::instance()->setShown(false);
    }
}

void AcpChatWidget::moveCurrentTabToEditor()
{
    const int index = m_stack->currentIndex();
    if (index < 0)
        return;
    AcpChatTab *tab = takeTab(index);
    if (!tab)
        return;
    if (!openChatInEditor(tab)) {
        addTab(tab);
        return;
    }
    setOverviewShown(false);
    handleTabRemoved();
}

void AcpChatWidget::setFocus()
{
    if (auto *tab = qobject_cast<AcpChatTab *>(m_stack->currentWidget()))
        tab->setFocus();
}

AcpChatTab *AcpChatWidget::addNewTab()
{
    auto *tab = new AcpChatTab;
    if (m_inspector)
        tab->setInspector(m_inspector);
    addTab(tab);
    return tab;
}

void AcpChatWidget::addTab(AcpChatTab *tab)
{
    m_blockIndexChanges = true;
    const int index = m_stack->addWidget(tab);
    m_toolBarWidgetStack->insertWidget(index, tab->toolBarWidget());
    m_blockIndexChanges = false;
    m_currentEditorTab.clear();
    setCurrentIndex(index);

    connect(tab, &AcpChatTab::titleChanged, this, &AcpChatWidget::updateOverview);
    connect(tab, &AcpChatTab::activityChanged, this, &AcpChatWidget::updateOverview);
    connect(tab, &AcpChatTab::serverIconChanged, this, &AcpChatWidget::updateOverview);
    updateOverview();

    emit navigateStateUpdate();
}

} // namespace AcpClient::Internal
