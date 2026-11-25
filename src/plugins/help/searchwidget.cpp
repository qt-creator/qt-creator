// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "searchwidget.h"

#include "helpconstants.h"
#include "helpmanager.h"
#include "helptr.h"
#include "localhelpmanager.h"

#include <coreplugin/helpmanager.h>
#include <coreplugin/icore.h>

#include <utils/progressindicator.h>
#include <utils/stringutils.h>
#include <utils/utilsicons.h>
#include <utils/widgets.h>

#include <QApplication>
#include <QHelpEngineCore>
#include <QHelpFilterEngine>
#include <QHelpSearchEngine>
#include <QHelpSearchQueryWidget>
#include <QHelpSearchResultWidget>
#include <QKeyEvent>
#include <QLayout>
#include <QLabel>
#include <QMap>
#include <QMenu>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTextBrowser>
#include <QToolButton>

using namespace Core;
using namespace Utils;

namespace Help::Internal {

SearchWidget::SearchWidget() = default;

SearchWidget::~SearchWidget() = default;

void SearchWidget::reindexDocumentation()
{
    HelpManager::reindexDocumentation();
}

void SearchWidget::showEvent(QShowEvent *event)
{
    if (!event->spontaneous() && !searchEngine) {
        auto vLayout = new QVBoxLayout(this);
        vLayout->setContentsMargins(0, 0, 0, 0);
        vLayout->setSpacing(0);

        // The HelpManager already indexes, so the private engine must not start an indexer of
        // its own when its setup finishes.
        auto searchHelpEngine = new QHelpEngineCore(HelpManager::collectionFilePath(), this);
        searchHelpEngine->setUsesFilterEngine(true);
        searchEngine = new QHelpSearchEngine(searchHelpEngine, this);
        QObject::disconnect(searchHelpEngine, &QHelpEngineCore::setupFinished, nullptr, nullptr);
        connect(Core::HelpManager::Signals::instance(), &Core::HelpManager::Signals::setupFinished,
                searchHelpEngine, &QHelpEngineCore::setupData);
        connect(Core::HelpManager::Signals::instance(),
                &Core::HelpManager::Signals::documentationChanged,
                searchHelpEngine, &QHelpEngineCore::setupData);

        QHelpFilterEngine *searchFilterEngine = searchHelpEngine->filterEngine();
        searchFilterEngine->setActiveFilter(LocalHelpManager::filterEngine()->activeFilter());
        connect(LocalHelpManager::filterEngine(), &QHelpFilterEngine::filterActivated,
                searchFilterEngine, &QHelpFilterEngine::setActiveFilter);

        auto toolbar = new Utils::StyledBar(this);
        toolbar->setSingleRow(false);
        m_queryWidget = searchEngine->queryWidget();
        QLayout *tbLayout = new QVBoxLayout();
        tbLayout->setSpacing(6);
        tbLayout->setContentsMargins(4, 4, 4, 4);
        tbLayout->addWidget(m_queryWidget);
        m_indexingDocumentationLabel = new QLabel(Tr::tr("Indexing Documentation"), toolbar);
        m_indexingDocumentationLabel->hide();
        tbLayout->addWidget(m_indexingDocumentationLabel);
        toolbar->setLayout(tbLayout);

        auto toolbar2 = new Utils::StyledBar(this);
        toolbar2->setSingleRow(false);
        tbLayout = new QVBoxLayout();
        tbLayout->setSpacing(0);
        tbLayout->setContentsMargins(0, 0, 0, 0);
        tbLayout->addWidget(resultWidget = searchEngine->resultWidget());
        toolbar2->setLayout(tbLayout);

        // There are tool buttons with icons in the result widget
        // fix them for Qt Creator's theme
        const QList<Icon> icons{
            Icon({{":/utils/images/first-hor.png", Theme::IconsBaseColor}}),
            Icon({{":/utils/images/prev.png", Theme::IconsBaseColor}}),
            Icon({{":/utils/images/next.png", Theme::IconsBaseColor}}),
            Icon({{":/utils/images/last-hor.png", Theme::IconsBaseColor}}),
        };
        const QList<QObject *> children = resultWidget->children();
        auto iconIt = icons.constBegin();
        for (auto childIt = children.constBegin();
             childIt != children.constEnd() && iconIt != icons.constEnd();
             ++childIt) {
            if (auto button = qobject_cast<QToolButton *>(*childIt)) {
                button->setIcon(iconIt->icon());
                button->setIconSize({}); // QtHelp sets a 12x12 icon size
                ++iconIt;
            }
        }

        m_indexingIndicator = new Utils::ProgressIndicator(Utils::ProgressIndicatorSize::Medium,
                                                           resultWidget);
        m_indexingIndicator->attachToWidget(resultWidget);
        m_indexingIndicator->hide();

        vLayout->addWidget(toolbar);
        vLayout->addWidget(toolbar2);

        setFocusProxy(m_queryWidget);

        connect(m_queryWidget, &QHelpSearchQueryWidget::search, this, &SearchWidget::search);
        connect(resultWidget, &QHelpSearchResultWidget::requestShowLink, this,
                [this](const QUrl &url) {
                    emit linkActivated(url, currentSearchTerms(), false/*newPage*/);
                });

        connect(searchEngine, &QHelpSearchEngine::searchingStarted, this,
            &SearchWidget::searchingStarted);
        connect(searchEngine, &QHelpSearchEngine::searchingFinished, this,
            &SearchWidget::searchingFinished);

        auto browser = resultWidget->findChild<const QTextBrowser*>();
        browser->viewport()->installEventFilter(this);

        connect(HelpManager::instance(), &HelpManager::indexingStarted,
                this, &SearchWidget::indexingStarted);
        connect(HelpManager::instance(), &HelpManager::indexingFinished,
                this, &SearchWidget::indexingFinished);

        if (!HelpManager::isSearchIndexReady())
            indexingStarted();
    }
}

void SearchWidget::search() const
{
    searchEngine->search(searchEngine->queryWidget()->searchInput());
}

void SearchWidget::searchingStarted()
{
    QGuiApplication::setOverrideCursor(QCursor(Qt::WaitCursor));
}

void SearchWidget::searchingFinished(int hits)
{
    Q_UNUSED(hits)
    QGuiApplication::restoreOverrideCursor();
}

void SearchWidget::indexingStarted()
{
    m_queryWidget->hide();
    m_indexingDocumentationLabel->show();
    m_indexingIndicator->show();
}

void SearchWidget::indexingFinished()
{
    m_queryWidget->show();
    m_indexingDocumentationLabel->hide();
    m_indexingIndicator->hide();
}

bool SearchWidget::eventFilter(QObject *o, QEvent *e)
{
    auto browser = resultWidget->findChild<const QTextBrowser *>();
    if (browser && o == browser->viewport()
        && e->type() == QEvent::MouseButtonRelease){
        auto me = static_cast<const QMouseEvent *>(e);
        QUrl link = resultWidget->linkAt(me->pos());
        if (!link.isEmpty() || link.isValid()) {
            bool controlPressed = me->modifiers() & Qt::ControlModifier;
            if ((me->button() == Qt::LeftButton && controlPressed)
                || (me->button() == Qt::MiddleButton)) {
                    emit linkActivated(link, currentSearchTerms(), true/*newPage*/);
            }
        }
    }
    return QWidget::eventFilter(o,e);
}

void SearchWidget::contextMenuEvent(QContextMenuEvent *contextMenuEvent)
{
    auto browser = resultWidget->findChild<QTextBrowser *>();
    if (!browser)
        return;

    QPoint point = browser->mapFromGlobal(contextMenuEvent->globalPos());
    if (!browser->rect().contains(point, true))
        return;

    QAction *openLink = nullptr;
    QAction *openLinkInNewTab = nullptr;
    QAction *copyAnchorAction = nullptr;

    QMenu menu;
    QUrl link = browser->anchorAt(point);
    if (!link.isEmpty() && link.isValid()) {
        if (link.isRelative())
            link = browser->source().resolved(link);
        openLink = menu.addAction(Tr::tr("Open Link"));
        openLinkInNewTab = menu.addAction(Tr::tr("Open Link as New Page"));
        copyAnchorAction = menu.addAction(Tr::tr("Copy Link"));
    } else if (browser->textCursor().hasSelection()) {
        connect(menu.addAction(Tr::tr("Copy")), &QAction::triggered, browser, &QTextEdit::copy);
    } else {
        connect(menu.addAction(Tr::tr("Reload")),
                &QAction::triggered,
                browser,
                &QTextBrowser::reload);
    }

    QAction *usedAction = menu.exec(mapToGlobal(contextMenuEvent->pos()));
    if (usedAction == openLink)
        emit linkActivated(link, currentSearchTerms(), false/*newPage*/);
    else if (usedAction == openLinkInNewTab)
        emit linkActivated(link, currentSearchTerms(), true/*newPage*/);
    else if (usedAction == copyAnchorAction)
        Utils::setClipboardAndSelection(link.toString());
}

QStringList SearchWidget::currentSearchTerms() const
{
    static const QRegularExpression regexp("\\W+");
    return searchEngine->searchInput().split(regexp, Qt::SkipEmptyParts);
}

// #pragma mark -- SearchSideBarItem

SearchSideBarItem::SearchSideBarItem()
    : SideBarItem(new SearchWidget, Constants::HELP_SEARCH)
{
    widget()->setWindowTitle(Tr::tr(Constants::SB_SEARCH));
    connect(static_cast<SearchWidget *>(widget()), &SearchWidget::linkActivated,
            this, &SearchSideBarItem::linkActivated);
}

QList<QToolButton *> SearchSideBarItem::createToolBarWidgets()
{
    auto reindexButton = new QToolButton;
    reindexButton->setIcon(Utils::Icons::RELOAD_TOOLBAR.icon());
    reindexButton->setToolTip(Tr::tr("Regenerate Index"));
    connect(reindexButton, &QAbstractButton::clicked,
            static_cast<SearchWidget *>(widget()), &SearchWidget::reindexDocumentation);
    return {reindexButton};
}

} // Help::Internal
