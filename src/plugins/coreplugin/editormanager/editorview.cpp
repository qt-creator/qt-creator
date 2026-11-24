// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "editorview.h"

#include "../coreplugintr.h"
#include "../editormanager/ieditor.h"
#include "../editortoolbar.h"
#include "../findplaceholder.h"
#include "../generalsettings.h"
#include "../iversioncontrol.h"
#include "../minisplitter.h"
#include "../vcsmanager.h"
#include "documentmodel.h"
#include "documentmodel_p.h"
#include "editormanager.h"
#include "editormanager_p.h"

#include <extensionsystem/pluginmanager.h>

#include <utils/algorithm.h>
#include <utils/dropsupport.h>
#include <utils/environment.h>
#include <utils/infobar.h>
#include <utils/layoutbuilder.h>
#include <utils/link.h>
#include <utils/overlaywidget.h>
#include <utils/qtcassert.h>
#include <utils/stylehelper.h>
#include <utils/theme/theme.h>
#include <utils/utilsicons.h>
#include <utils/widgets.h>

#include <QDrag>
#include <QHBoxLayout>
#include <QLabel>
#include <QLibraryInfo>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QSplitter>
#include <QStackedLayout>
#include <QStackedWidget>
#include <QStylePainter>
#include <QTabBar>
#include <QToolButton>
#include <QVBoxLayout>

using namespace Core;
using namespace Utils;

namespace Core::Internal {

class ViewTabBar : public DocumentTabBar
{
    Q_OBJECT

public:
    explicit ViewTabBar(EditorView *view, QWidget *parent)
        : DocumentTabBar(parent)
        , m_editorView(view)
    {
        setProperty(StyleHelper::C_TABBAR_WHEELSCROLLING, true);
    }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton)
            m_leftClickedIndex = tabAt(event->pos());
        else if (event->button() == Qt::RightButton)
            return; // do not switch tabs when context menu is requested
        DocumentTabBar::mousePressEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        m_leftClickedIndex = -1;
        DocumentTabBar::mouseReleaseEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (event->buttons() == Qt::NoButton) {
            m_leftClickedIndex = -1;
            DocumentTabBar::mouseMoveEvent(event);
            return;
        }
        QWidget *parentView = m_editorView;
        QTC_ASSERT(parentView, return);
        const QPoint posInView = mapTo(parentView, event->pos());
        if (m_leftClickedIndex >= 0
            && (posInView.y() > parentView->height() || posInView.x() > parentView->width()
                || posInView.x() < 0 || posInView.y() < 0)) {
            // Hack to stop the tab dragging.
            // A mouse move event without buttons lets QTabBar::mouseMoveEvent
            // call moveTabFinished.
            auto modEv = std::make_unique<QMouseEvent>(
                event->type(),
                event->position(),
                event->globalPosition().toPoint(),
                Qt::NoButton,
                Qt::NoButton,
                Qt::NoModifier,
                event->pointingDevice());
            DocumentTabBar::mouseMoveEvent(modEv.get());
            // Then do our own drag&drop that can go anywhere.
            // We are outside our rect() vertically, so look which top is above.
            const auto tabPos = QPoint(event->pos().x(), rect().center().y());
            const int tabAtPos = tabAt(tabPos);
            const int tabIndex = tabAtPos >= 0 ? tabAtPos : (posInView.x() < 0 ? 0 : count() - 1);
            // Move it back to original position, otherwise a Drag-Copy operation also results
            // in moved original tab
            if (tabIndex != m_leftClickedIndex)
                moveTab(tabIndex, m_leftClickedIndex);
            emit dragRequested(m_leftClickedIndex);
        } else {
            DocumentTabBar::mouseMoveEvent(event);
        }
    }

    void wheelEvent(QWheelEvent *e) override
    {
        if (QLibraryInfo::version() >= QVersionNumber(6, 10, 3)) {
            // HACK claim that the input device supports PixelScroll to make it scroll
            // the bar instead of switching tab even for mouse wheels.
            // See QTCREATORBUG-34131
            // We only do this for Qt 6.10.3 or later, because the pixel scrolling is pretty broken
            // in earlier versions.
            // See QTBUG-143075
            const QPointingDevice *rd = qobject_cast<const QPointingDevice *>(e->device());
            if (rd && !rd->capabilities().testFlag(QInputDevice::Capability::PixelScroll)) {
                // create a copied device with forced pixel scroll capability
                QPointingDevice pseudoDevice(
                    rd->name(),
                    rd->systemId(),
                    rd->type(),
                    rd->pointerType(),
                    rd->capabilities() | QInputDevice::Capability::PixelScroll,
                    rd->maximumPoints(),
                    rd->buttonCount(),
                    rd->seatName());
                // create event with new device and make sure it is considered horizontal
                // and use angle delta as the pixel data for devices that actually set pixel data to
                // null, to be sure
                const bool isWheelVertical = qAbs(e->angleDelta().y()) > qAbs(e->angleDelta().x());
                const QPoint adaptedAngleDelta = isWheelVertical ? e->angleDelta().transposed()
                                                                 : e->angleDelta();
                const QPoint adaptedPixelDelta = e->pixelDelta().isNull() ? adaptedAngleDelta
                                                 : isWheelVertical ? e->pixelDelta().transposed()
                                                                   : e->pixelDelta();
                QWheelEvent event(
                    e->position(),
                    e->globalPosition(),
                    adaptedPixelDelta,
                    adaptedAngleDelta,
                    e->buttons(),
                    e->modifiers(),
                    e->phase(),
                    e->inverted(),
                    e->source(),
                    &pseudoDevice);
                DocumentTabBar::wheelEvent(&event);
                return;
            }
        }

        // If QTabBar wheel event results in selection of a different tab,
        // its implementation only results in a currentChanged event
        // which makes it impossible to identify it as a "user triggered" change.
        // That makes it ugly for tab bars that are 'manually managed' and want to
        // only react on user changes, like the editor tab bar.
        // Work around the issue by emitting tabBarClicked if the wheel event results in
        // a change.
        const int oldIndex = currentIndex();
        DocumentTabBar::wheelEvent(e);
        if (currentIndex() != oldIndex)
            emit tabBarClicked(currentIndex());
    }
signals:
    void dragRequested(int index);

private:
    EditorView *m_editorView = nullptr;
    int m_leftClickedIndex = -1;
};

class TabBarInfo
{
public:
    TabBarInfo(EditorView *parent)
        : m_parentView(parent)
    {
        m_tabBarContainer = new QWidget(m_parentView);
        m_tabBarContainer->setVisible(false);
        auto layout = new QVBoxLayout(m_tabBarContainer);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);

        // Watch for items that are removed from the document model, e.g. suspended items
        // when the user closes one in Open Documents view, which we otherwise not get notified for.
        // Uses m_tabBarContainer as context so it fires even when m_tabBar doesn't exist.
        QObject::connect(
            DocumentModel::model(),
            &QAbstractItemModel::rowsAboutToBeRemoved,
            m_tabBarContainer,
            [this](const QModelIndex & /*parent*/, int first, int last) {
                for (int i = first; i <= last; ++i) {
                    DocumentModel::Entry *e = DocumentModel::entryAtRow(i);
                    const int tabIndex = tabForEntry(e);
                    if (tabIndex >= 0) {
                        // for editors we get a call of removeEditor, but not for suspended tabs
                        if (!m_tabData.at(tabIndex).editor) {
                            if (m_tabBar)
                                m_tabBar->removeTab(tabIndex);
                            m_tabData.removeAt(tabIndex);
                        }
                    }
                }
            });
    }

    ~TabBarInfo()
    {
        // The parent of m_tabBarContainer lives longer than `this`,
        // so make sure that connections are removed when TabBarInfo dies
        delete m_tabBarContainer;
    }

    QWidget *tabBar() { return m_tabBarContainer; }

    void setVisible(bool visible)
    {
        if (visible && !m_tabBar)
            createTabBar();
        else if (!visible && m_tabBar)
            destroyTabBar();
        m_tabBarContainer->setVisible(visible);
    }

    void saveTabState(QDataStream *stream) const
    {
        QStringList tabs;
        for (const auto &data : m_tabData) {
            IDocument *document = data.entry->document;
            const FilePath path = document->filePath();
            if (!document->isTemporary() && !path.isEmpty())
                tabs << path.toUrlishString();
        }
        *stream << tabs;
    }

    void restoreTabState(QDataStream *stream)
    {
        if (stream->atEnd())
            return;
        m_tabData.clear();
        QStringList tabs;
        *stream >> tabs;
        QSet<DocumentModel::Entry *> seen;
        for (const QString &tab : std::as_const(tabs)) {
            DocumentModel::Entry *entry = DocumentModel::entryForFilePath(FilePath::fromString(tab));
            if (!entry || !Utils::insert(seen, entry))
                continue;
            // use already added IEditor for auto saved document if possible
            m_tabData.append(
                EditorView::TabData({m_parentView->editorForDocument(entry->document), entry}));
        }
        if (m_tabBar) {
            while (m_tabBar->count() > m_tabData.size())
                m_tabBar->removeTab(0);
            while (m_tabBar->count() < m_tabData.size())
                m_tabBar->addTab("");
            for (int i = 0; i < m_tabData.size(); ++i)
                updateTabUi(i, m_tabData.at(i).entry->document);
        }
    }

    void addTab(IEditor *editor)
    {
        IDocument *document = editor->document();
        int tabIndex = tabForEditor(editor);
        DocumentModel::Entry *entry = DocumentModel::entryForDocument(document);
        QTC_CHECK(entry);
        if (tabIndex < 0) {
            tabIndex = m_tabData.size();
            m_tabData.append(EditorView::TabData({editor, entry}));
            if (m_tabBar)
                m_tabBar->addTab(""); // text set below
        } else {
            m_tabData[tabIndex] = EditorView::TabData({editor, entry});
        }
        if (m_tabBar) {
            updateTabUi(tabIndex, document);
            m_tabBar->setVisible(false); // something is wrong with QTabBar... this is needed
            m_tabBar->setVisible(m_parentView->isShowingTabs());
        }
        ensurePinnedOrder();
    }

    void removeTab(IEditor *editor, EditorView::RemovalOption option)
    {
        const int tabIndex = tabForEditor(editor);
        if (QTC_GUARD(tabIndex >= 0)) {
            if (option == EditorView::RemoveTab) {
                if (m_tabBar)
                    m_tabBar->removeTab(tabIndex);
                m_tabData.removeAt(tabIndex);
            } else {
                DocumentModel::Entry *entry = m_tabData.at(tabIndex).entry;
                m_tabData[tabIndex] = EditorView::TabData({nullptr, entry});
                // use entry->document here, since the editor's document might have been
                // removed from the document model already
                if (m_tabBar)
                    updateTabUi(tabIndex, entry->document);
            }
        }
    }

    int tabForEditor(IEditor *editor) const
    {
        if (!editor)
            return -1;
        return Utils::indexOf(m_tabData, [editor](const EditorView::TabData &data) {
            return data.editor ? data.editor == editor : data.entry->document == editor->document();
        });
    }

    void closeOtherTabs(DocumentModel::Entry *entry)
    {
        // Make sure to close current tab last, if included, to avoid unnecessary current editor changes
        const int indexToKeep = tabForEntry(entry);
        IEditor *current = m_parentView->currentEditor();
        bool closeCurrentEditor = false;
        for (int i = m_tabData.size() - 1; i >= 0; --i) {
            if (i != indexToKeep) {
                if (m_tabData.at(i).editor == current)
                    closeCurrentEditor = true;
                else
                    closeTab(i);
            }
        }
        if (closeCurrentEditor) {
            const int index = tabForEditor(current);
            if (QTC_GUARD(index >= 0 && index < m_tabData.size()))
                closeTab(index);
        }
    }

    void removeUnpinnedSuspendedTabs()
    {
        for (int i = m_tabData.size() - 1; i >= 0; --i) {
            const auto &data = m_tabData.at(i);
            if (!data.editor && !data.entry->pinned) {
                if (m_tabBar)
                    m_tabBar->removeTab(i);
                m_tabData.removeAt(i);
            }
        }
    }

    void tabCloseRequested(int index)
    {
        if (index < 0 || index >= m_tabData.size())
            return;
        const auto data = m_tabData.at(index);
        if (data.entry->pinned) {
            DocumentModelPrivate::setPinned(data.entry, false);
        } else {
            closeTab(index);
        }
    }

    void closeTab(int index)
    {
        if (index < 0 || index >= m_tabData.size())
            return;
        const auto data = m_tabData.at(index);
        if (data.entry->pinned)
            return;
        if (data.editor)
            EditorManagerPrivate::closeEditorOrDocument(data.editor);
        else {
            if (m_tabBar)
                m_tabBar->removeTab(index);
            m_tabData.removeAt(index);
            EditorManagerPrivate::tabClosed(data.entry);
        }
    }

    void closeTab(DocumentModel::Entry *entry) { closeTab(tabForEntry(entry)); }

    void ensurePinnedOrder()
    {
        if (m_ensuringPinnedOrder)
            return;
        // ensure that pinned tabs go first
        // m_ensuringPinnedOrder prevents re-entry via the tabMoved signal emitted by moveTab;
        // m_tabData is still kept in sync by the signal handler during our moveTab calls
        m_ensuringPinnedOrder = true;
        int lastPinnedIndex = -1;
        for (int i = 0; i < m_tabData.size(); ++i) {
            const auto &data = m_tabData.at(i);
            QTC_ASSERT(data.entry, continue);
            if (data.entry->pinned) {
                if (i > lastPinnedIndex + 1) { // there were unpinned in between, move
                    if (m_tabBar)
                        m_tabBar->moveTab(i, lastPinnedIndex + 1);
                    else
                        m_tabData.move(i, lastPinnedIndex + 1);
                }
                ++lastPinnedIndex;
            }
        }
        m_ensuringPinnedOrder = false;
    }

    QList<EditorView::TabData> tabs() const { return m_tabData; }

    int tabForEntry(DocumentModel::Entry *entry) const
    {
        return Utils::indexOf(m_tabData, [entry](const EditorView::TabData &data) {
            return data.entry == entry;
        });
    }

    void activateTab(int index)
    {
        if (index < 0) // this happens when clicking in the bar outside of tabs on macOS...
            return;
        const auto data = m_tabData.at(index);
        if (data.editor)
            EditorManagerPrivate::activateEditor(m_parentView, data.editor);
        else
            EditorManagerPrivate::activateEditorForEntry(m_parentView, data.entry);
    }

    void setCurrentEditor(IEditor *editor)
    {
        if (!m_tabBar)
            return;
        if (!editor) {
            // QTabBar still shows a tab selected in the UI when setting current index to -1
            // but we should only temporarily end up here when tabs are actually shown
            // anyway.
            m_tabBar->setCurrentIndex(-1);
            return;
        }
        const int tabIndex = tabForEditor(editor);
        m_tabBar->setCurrentIndex(tabIndex);
    }

    void gotoNextTab()
    {
        if (!m_tabBar || m_tabBar->count() == 0)
            return;
        activateTab((m_tabBar->currentIndex() + 1) % m_tabBar->count());
    }

    void gotoPreviousTab()
    {
        if (!m_tabBar || m_tabBar->count() == 0)
            return;
        activateTab((m_tabBar->currentIndex() + m_tabBar->count() - 1) % m_tabBar->count());
    }

private:
    void createTabBar()
    {
        QTC_ASSERT(!m_tabBar, return);
        m_tabBar = new ViewTabBar(m_parentView, m_tabBarContainer);
        qobject_cast<QVBoxLayout *>(m_tabBarContainer->layout())->addWidget(m_tabBar);

        m_tabBar->setUsesScrollButtons(true);
        m_tabBar->setExpanding(false);
        m_tabBar->setMovable(true);
        m_tabBar->setTabsClosable(true);
        m_tabBar->setElideMode(Qt::ElideNone);
        m_tabBar->setContextMenuPolicy(Qt::CustomContextMenu);
        m_tabBar->setShape(QTabBar::RoundedNorth);
        m_tabBar->installEventFilter(m_parentView);

        QObject::connect(m_tabBar, &QTabBar::tabBarClicked, m_parentView, [this](int index) {
            activateTab(index);
        });
        QObject::connect(
            m_tabBar,
            &QTabBar::tabCloseRequested,
            m_parentView,
            [this](int index) { tabCloseRequested(index); },
            Qt::QueuedConnection /* do not modify tab bar in tab bar signal */);
        QObject::connect(
            m_tabBar,
            &QWidget::customContextMenuRequested,
            m_tabBar,
            [this](const QPoint &pos) {
                const int index = m_tabBar->tabAt(pos);
                if (index < 0 || index >= m_tabBar->count())
                    return;
                const auto data = m_tabData.at(index);
                QMenu menu;
                EditorManagerPrivate::addContextMenuActions(
                    &menu, data.entry, data.editor, m_parentView, EditorManager::ShowEditorActions);
                menu.exec(m_tabBar->mapToGlobal(pos));
            },
            Qt::QueuedConnection);
        QObject::connect(m_tabBar, &QTabBar::tabMoved, m_parentView, [this](int from, int to) {
            m_tabData.move(from, to);
            ensurePinnedOrder();
        });
        // We cannot watch for IDocument changes, because the tab might refer
        // to a suspended document. And if a new editor for that is opened in another view,
        // this view will not know about that.
        QObject::connect(
            DocumentModel::model(),
            &QAbstractItemModel::dataChanged,
            m_tabBar,
            [this](const QModelIndex &topLeft, const QModelIndex &bottomRight) {
                bool anyTabUpdated = false;
                for (int i = topLeft.row(); i <= bottomRight.row(); ++i) {
                    DocumentModel::Entry *e = DocumentModel::entryAtRow(i);
                    const int tabIndex = tabForEntry(e);
                    if (tabIndex >= 0) {
                        updateTabUi(tabIndex, e->document);
                        anyTabUpdated = true;
                    }
                }
                if (anyTabUpdated)
                    ensurePinnedOrder();
            });
        // Handle dragging outside the tab bar (e.g. to a different view)
        QObject::connect(m_tabBar, &ViewTabBar::dragRequested, m_parentView, [this](int index) {
            QTC_ASSERT(index >= 0 && index < m_tabBar->count(), return);
            const auto data = m_tabData.at(index);
            DocumentModel::Entry *entry = data.entry;
            QTC_ASSERT(entry, return);
            auto drag = new QDrag(m_parentView);
            auto dropData = new Utils::DropMimeData;
            dropData->addFile(entry->filePath());
            drag->setMimeData(dropData);
            Qt::DropAction action = drag->exec(Qt::MoveAction | Qt::CopyAction, Qt::MoveAction);
            if (action == Qt::MoveAction)
                QMetaObject::invokeMethod(
                    m_parentView, [this, index] { closeTab(index); }, Qt::QueuedConnection);
        });

        // Populate tab bar to reflect current state
        for (int i = 0; i < m_tabData.size(); ++i) {
            m_tabBar->addTab(""); // text set below
            updateTabUi(i, m_tabData.at(i).entry->document);
        }
        ensurePinnedOrder();
        setCurrentEditor(m_parentView->currentEditor());
    }

    void destroyTabBar()
    {
        QTC_ASSERT(m_tabBar, return);
        delete m_tabBar;
        m_tabBar = nullptr;
    }

    void updateTabUi(int index, IDocument *document)
    {
        QTC_ASSERT(m_tabBar, return);
        QTC_ASSERT(index >= 0 && index < m_tabBar->count(), return);
        const auto &data = m_tabData.at(index);
        QString title = document->displayName();
        if (document->isModified())
            title += '*';
        if (qtcEnvironmentVariableIsSet("QTC_DEBUG_DOCUMENTMODEL") && !data.editor)
            title += " (s)";
        m_tabBar->setTabText(index, title);
        const Utils::FilePath fullPath = document->filePath();
        const VcsFileState state = VcsManager::fileState(fullPath);
        const QColor color = VcsManager::fileStateColor(state);
        m_tabBar->setTabTextColor(index, color);
        QString toolTip = document->toolTip();
        if (state != VcsFileState::Unknown)
            toolTip += "<p>" + VcsManager::fileStateDescription(state);
        m_tabBar->setTabToolTip(index, toolTip);

        // HACK:
        // Make close button to unpin button or back again
        // Relies on Qt implementation details
        QWidget *closeButton = [this, index] {
            if (QWidget *button = m_tabBar->tabButton(index, QTabBar::LeftSide))
                return button;
            return m_tabBar->tabButton(index, QTabBar::RightSide);
        }();
        if (QTC_GUARD(data.entry && closeButton)) {
            closeButton->setProperty(StyleHelper::C_TABBAR_PINNED_DOCUMENT, data.entry->pinned);
            closeButton->setToolTip(
                data.entry->pinned ? Tr::tr("Unpin")
                                   : QCoreApplication::translate("CloseButton", "Close Tab"));
            closeButton->resize(closeButton->sizeHint());
            closeButton->update();
        }
    }

    ViewTabBar *m_tabBar = nullptr;
    QWidget *m_tabBarContainer = nullptr;
    EditorView *m_parentView = nullptr;
    QList<EditorView::TabData> m_tabData;
    bool m_ensuringPinnedOrder = false;
};

static int g_lastViewId = 0;

EditorView::EditorView(SplitterOrView *parentSplitterOrView, QWidget *parent)
    : QWidget(parent)
    , m_parentSplitterOrView(parentSplitterOrView)
    , m_toolBar(new EditorToolBar(this))
    , m_tabInfo(new TabBarInfo(this))
    , m_container(new QStackedWidget(this))
    , m_infoBarDisplay(new InfoBarDisplay(this))
    , m_statusHLine(Layouting::createHr(this))
    , m_statusWidget(new QFrame(this))
    , m_backMenu(new QMenu(this))
    , m_forwardMenu(new QMenu(this))
    , m_viewId(++g_lastViewId)
{
    auto tl = new QVBoxLayout(this);
    tl->setSpacing(0);
    tl->setContentsMargins(0, 0, 0, 0);
    {
        connect(m_toolBar, &EditorToolBar::goBackClicked,
                this, &EditorView::goBackInNavigationHistory);
        connect(m_toolBar, &EditorToolBar::goForwardClicked,
                this, &EditorView::goForwardInNavigationHistory);
        connect(m_toolBar, &EditorToolBar::closeClicked, this, &EditorView::closeCurrentEditor);
        connect(m_toolBar, &EditorToolBar::listSelectionActivated,
                this, &EditorView::listSelectionActivated);
        connect(m_toolBar, &EditorToolBar::currentDocumentMoved,
                this, &EditorView::closeCurrentEditor);
        connect(m_toolBar, &EditorToolBar::horizontalSplitClicked,
                this, &EditorView::splitHorizontally);
        connect(m_toolBar, &EditorToolBar::verticalSplitClicked, this, &EditorView::splitVertically);
        connect(m_toolBar, &EditorToolBar::splitNewWindowClicked, this, &EditorView::splitNewWindow);
        connect(m_toolBar, &EditorToolBar::closeSplitClicked, this, &EditorView::closeSplit);
        m_toolBar->setMenuProvider([this](QMenu *menu) { fillListContextMenu(menu); });
        m_toolBar->setGoBackMenu(m_backMenu);
        m_toolBar->setGoForwardMenu(m_forwardMenu);
        for (const auto &creator : EditorManagerPrivate::extraToolBarWidgetCreators())
            if (QWidget *widget = creator())
                m_toolBar->addExtraWidget(widget);
        tl->addWidget(m_toolBar);
    }

    tl->addWidget(m_tabInfo->tabBar());

    m_infoBarDisplay->setTarget(tl, 2);

    tl->addWidget(m_container);

    tl->addWidget(new FindToolBarPlaceHolder(this));

    {
        m_statusWidget->setFrameStyle(QFrame::NoFrame);
        m_statusWidget->setLineWidth(0);
        m_statusWidget->setAutoFillBackground(true);

        auto hbox = new QHBoxLayout(m_statusWidget);
        hbox->setContentsMargins(1, 0, 1, 1);
        m_statusWidgetLabel = new QLabel;
        m_statusWidgetLabel->setContentsMargins(3, 0, 3, 0);
        hbox->addWidget(m_statusWidgetLabel);
        hbox->addStretch(1);

        m_statusWidgetButton = new QToolButton;
        m_statusWidgetButton->setContentsMargins(0, 0, 0, 0);
        hbox->addWidget(m_statusWidgetButton);

        m_statusHLine->setVisible(false);
        m_statusWidget->setVisible(false);
        tl->addWidget(m_statusHLine);
        tl->addWidget(m_statusWidget);
    }

    // for the case of no document selected
    auto empty = new QWidget;
    empty->hide();
    auto emptyLayout = new QGridLayout(empty);
    empty->setLayout(emptyLayout);
    m_emptyViewLabel = new QLabel;
    connect(EditorManagerPrivate::instance(), &EditorManagerPrivate::placeholderTextChanged,
            m_emptyViewLabel, &QLabel::setText);
    m_emptyViewLabel->setText(EditorManagerPrivate::placeholderText());
    emptyLayout->addWidget(m_emptyViewLabel);
    m_container->addWidget(empty);
    m_widgetEditorMap.insert(empty, nullptr);

    const auto dropSupport = new DropSupport(this, [this](QDropEvent *event, DropSupport *) {
        // do not accept move events except from other editor views (or their tool bars)
        // otherwise e.g. item views that support moving items within themselves would
        // also "move" the item into the editor view, i.e. the item would be removed from the
        // item view
        if (!qobject_cast<EditorToolBar *>(event->source())
            && !qobject_cast<EditorView *>(event->source())) {
            event->setDropAction(Qt::CopyAction);
        }
        if (event->type() == QDropEvent::DragEnter && !DropSupport::isFileDrop(event))
            return false; // do not accept drops without files
        return event->source() != this
               && event->source() != m_toolBar; // do not accept drops on ourselves
    });
    connect(dropSupport, &DropSupport::filesDropped,
            this, &EditorView::openDroppedFiles);

    updateNavigatorActions();

    auto currentViewOverlay = new OverlayWidget;
    currentViewOverlay->attachToWidget(this);
    currentViewOverlay->setAttribute(Qt::WA_OpaquePaintEvent);
    currentViewOverlay->setResizeFunction([this](QWidget *w, const QSize &) {
        const QRect toolbarRect = m_toolBar->geometry();
        w->setGeometry(toolbarRect.x(), toolbarRect.bottom() - 1, toolbarRect.width(),
                       StyleHelper::HighlightThickness);
    });
    currentViewOverlay->setPaintFunction([](QWidget *w, QPainter &p, QPaintEvent *) {
        QColor viewHighlight = w->palette().color(QPalette::Highlight);
        // Themes that use the application accent color on the mode bar do it on the view, too.
        const QColor modeHighlight = creatorColor(Theme::FancyToolButtonHighlightColor);
        const QColor paletteAccent = w->palette().color(QPalette::Accent);
        if (modeHighlight == paletteAccent)
            viewHighlight = paletteAccent;
        p.fillRect(w->rect(), viewHighlight);
    });
    currentViewOverlay->setVisible(false);
    const auto updateCurrentViewOverlay = [this, currentViewOverlay] {
        currentViewOverlay->setVisible(
            EditorManagerPrivate::hasMoreThanOneview()
            && EditorManagerPrivate::currentEditorView() == this);
    };
    connect(
        EditorManagerPrivate::instance(),
        &EditorManagerPrivate::currentViewChanged,
        currentViewOverlay,
        updateCurrentViewOverlay);
    connect(
        EditorManagerPrivate::instance(),
        &EditorManagerPrivate::viewCountChanged,
        currentViewOverlay,
        updateCurrentViewOverlay);

    // Last, so that whoever listens sees a view that is fully built.
    emit EditorManagerPrivate::instance()->editorViewCreated(m_viewId);
}

void EditorView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (EditorManagerPrivate *d = EditorManagerPrivate::instance();
        d && !ExtensionSystem::PluginManager::isShuttingDown()) {
        emit d->editorViewResized(m_viewId);
    }
}

bool EditorView::isInSplit() const
{
    SplitterOrView *viewParent = parentSplitterOrView();
    SplitterOrView *parentSplitter = (viewParent ? viewParent->findParentSplitter() : nullptr);
    return parentSplitter && parentSplitter->isSplitter();
}

EditorView *EditorView::split(Qt::Orientation orientation, bool duplicateCurrentEditor)
{
    return parentSplitterOrView()->split(orientation, duplicateCurrentEditor);
}

EditorArea *EditorView::editorArea() const
{
    QWidget *current = parentSplitterOrView();
    while (current) {
        if (auto area = qobject_cast<EditorArea *>(current))
            return area;
        current = current->parentWidget();
    }
    QTC_CHECK(false);
    return nullptr;
}

EditorView::~EditorView()
{
    if (!ExtensionSystem::PluginManager::isShuttingDown())
        emit EditorManagerPrivate::instance()->editorViewClosed(m_viewId);
}

EditorToolBar *EditorView::toolBar() const
{
    return m_toolBar;
}

SplitterOrView *EditorView::parentSplitterOrView() const
{
    return m_parentSplitterOrView;
}

EditorView *EditorView::findNextView() const
{
    SplitterOrView *current = parentSplitterOrView();
    QTC_ASSERT(current, return nullptr);
    SplitterOrView *parent = current->findParentSplitter();
    while (parent) {
        QSplitter *splitter = parent->splitter();
        QTC_ASSERT(splitter, return nullptr);
        QTC_ASSERT(splitter->count() == 2, return nullptr);
        // is current the first child? then the next view is the first one in current's sibling
        if (splitter->widget(0) == current) {
            auto second = qobject_cast<SplitterOrView *>(splitter->widget(1));
            QTC_ASSERT(second, return nullptr);
            return second->findFirstView();
        }
        // otherwise go up the hierarchy
        current = parent;
        parent = current->findParentSplitter();
    }
    // current has no parent, so we are at the top and there is no "next" view
    return nullptr;
}

EditorView *EditorView::findPreviousView() const
{
    SplitterOrView *current = parentSplitterOrView();
    QTC_ASSERT(current, return nullptr);
    SplitterOrView *parent = current->findParentSplitter();
    while (parent) {
        QSplitter *splitter = parent->splitter();
        QTC_ASSERT(splitter, return nullptr);
        QTC_ASSERT(splitter->count() == 2, return nullptr);
        // is current the last child? then the previous view is the first child in current's sibling
        if (splitter->widget(1) == current) {
            auto first = qobject_cast<SplitterOrView *>(splitter->widget(0));
            QTC_ASSERT(first, return nullptr);
            return first->findFirstView();
        }
        // otherwise go up the hierarchy
        current = parent;
        parent = current->findParentSplitter();
    }
    // current has no parent, so we are at the top and there is no "previous" view
    return nullptr;
}

void EditorView::closeCurrentEditor()
{
    IEditor *editor = currentEditor();
    if (editor)
       EditorManagerPrivate::closeEditorOrDocument(editor);
}

void EditorView::showEditorStatusBar(const QString &id,
                                     const QString &infoText,
                                     const QString &buttonText,
                                     QObject *object, const std::function<void()> &function)
{
    m_statusWidgetId = id;
    m_statusWidgetLabel->setText(infoText);
    m_statusWidgetButton->setText(buttonText);
    m_statusWidgetButton->setToolTip(buttonText);
    m_statusWidgetButton->disconnect();
    if (object && function)
        connect(m_statusWidgetButton, &QToolButton::clicked, object, function);
    m_statusWidget->setVisible(true);
    m_statusHLine->setVisible(true);
    //m_editorForInfoWidget = currentEditor();
}

void EditorView::hideEditorStatusBar(const QString &id)
{
    if (id == m_statusWidgetId) {
        m_statusWidget->setVisible(false);
        m_statusHLine->setVisible(false);
    }
}

void EditorView::setCloseSplitEnabled(bool enable)
{
    m_toolBar->setCloseSplitEnabled(enable);
}

void EditorView::setCloseSplitIcon(const QIcon &icon)
{
    m_toolBar->setCloseSplitIcon(icon);
}

bool EditorView::isShowingTabs() const
{
    return m_isShowingTabs;
}

void EditorView::setTabsVisible(bool visible)
{
    m_isShowingTabs = visible;
    m_tabInfo->setVisible(m_isShowingTabs);
    m_toolBar->setDocumentDropdownVisible(!visible);
}

bool EditorView::canGoForward() const
{
    return m_currentNavigationHistoryPosition < m_navigationHistory.size() - 1;
}

bool EditorView::canGoBack() const
{
    return m_currentNavigationHistoryPosition > 0;
}

bool EditorView::canReopen() const
{
    return !m_closedEditorHistory.isEmpty();
}

void EditorView::updateEditorHistory(IEditor *editor, QList<EditLocation> &history)
{
    IDocument *document = editor ? editor->document() : nullptr;
    QTC_ASSERT(document, return);

    const auto location = EditLocation::forEditor(editor);

    for (int i = 0; i < history.size(); ++i) {
        const EditLocation &item = history.at(i);
        // remove items that refer to the same document/file,
        // or that are no longer in the "open documents"
        if (item.document == document || (!item.document && item.filePath == document->filePath())
            || (!item.document && !DocumentModel::indexOfFilePath(item.filePath))) {
            history.removeAt(i--);
        }
    }
    history.prepend(location);
}

void EditorView::saveTabState(QDataStream *stream) const
{
    m_tabInfo->saveTabState(stream);
}

void EditorView::restoreTabState(QDataStream *stream)
{
    m_tabInfo->restoreTabState(stream);
}

void EditorView::paintEvent(QPaintEvent *)
{
    EditorView *editorView = EditorManagerPrivate::currentEditorView();
    if (editorView != this)
        return;

    if (m_container->currentIndex() != 0) // so a document is selected
        return;

    // Discreet indication where an editor would be if there is none
    QPainter painter(this);

    QRect rect = m_container->geometry();
    if (creatorTheme()->flag(Theme::FlatToolBars)) {
        painter.fillRect(rect, creatorColor(Theme::EditorPlaceholderColor));
    } else {
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(Qt::NoPen);
        painter.setBrush(creatorColor(Theme::EditorPlaceholderColor));
        const int r = 3;
        painter.drawRoundedRect(rect.adjusted(r , r, -r, -r), r * 2, r * 2);
    }
}

void EditorView::mousePressEvent(QMouseEvent *e)
{
    if (e->button() == Qt::LeftButton)
        setFocus(Qt::MouseFocusReason);
    QWidget::mousePressEvent(e);
}

void EditorView::focusInEvent(QFocusEvent *)
{
    EditorManagerPrivate::setCurrentView(this);
}

bool EditorView::event(QEvent *e)
{
    if (e->type() == QEvent::NativeGesture) {
        auto ev = static_cast<QNativeGestureEvent *>(e);
        if (ev->gestureType() == Qt::SwipeNativeGesture) {
            if (ev->value() > 0 && canGoBack()) { // swipe from right to left == go back
                goBackInNavigationHistory();
                return true;
            } else if (ev->value() <= 0 && canGoForward()) {
                goForwardInNavigationHistory();
                return true;
            }
        }
    }
    return QWidget::event(e);
}

void EditorView::addEditor(IEditor *editor, bool makeMostRecent)
{
    if (m_editors.contains(editor))
        return;
    QTC_ASSERT(
        !Utils::contains(m_editors, Utils::equal(&IEditor::document, editor->document())), return);

    // m_editors is ordered by "recency", and the last editor is the current & visible one for
    // this view
    if (makeMostRecent)
        m_editors.append(editor);
    else
        m_editors.prepend(editor);

    m_container->addWidget(editor->widget());
    m_widgetEditorMap.insert(editor->widget(), editor);
    m_toolBar->addEditor(editor);
    m_tabInfo->addTab(editor);

    if (editor == currentEditor())
        setCurrentEditor(editor);
}

bool EditorView::hasEditor(IEditor *editor) const
{
    return m_editors.contains(editor);
}

void EditorView::removeEditor(IEditor *editor, RemovalOption option)
{
    QTC_ASSERT(editor, return);
    if (!m_editors.contains(editor))
        return;

    const int index = m_container->indexOf(editor->widget());
    QTC_ASSERT((index != -1), return);
    const bool wasCurrent = (index == m_container->currentIndex());
    m_editors.removeAll(editor);

    m_container->removeWidget(editor->widget());
    m_widgetEditorMap.remove(editor->widget());
    editor->widget()->setParent(nullptr);
    m_toolBar->removeToolbarForEditor(editor);

    m_tabInfo->removeTab(editor, option);

    if (wasCurrent)
        setCurrentEditor(nullptr);
}

IEditor *EditorView::currentEditor() const
{
    if (!m_editors.isEmpty())
        return m_widgetEditorMap.value(m_container->currentWidget());
    return nullptr;
}

void EditorView::listSelectionActivated(int index)
{
    EditorManagerPrivate::activateEditorForEntry(this, DocumentModel::entryAtRow(index));
}

void EditorView::fillListContextMenu(QMenu *menu)
{
    IEditor *editor = currentEditor();
    DocumentModel::Entry *entry = editor ? DocumentModel::entryForDocument(editor->document())
                                         : nullptr;
    EditorManagerPrivate::addContextMenuActions(
        menu, entry, editor, this, EditorManager::ShowEditorActions);
}

void EditorView::splitHorizontally()
{
    if (m_parentSplitterOrView)
        EditorManagerPrivate::activateView(m_parentSplitterOrView->split(Qt::Vertical));
    EditorManagerPrivate::updateActions();
}

void EditorView::splitVertically()
{
    if (m_parentSplitterOrView)
        EditorManagerPrivate::activateView(m_parentSplitterOrView->split(Qt::Horizontal));
    EditorManagerPrivate::updateActions();
}

void EditorView::splitNewWindow()
{
    EditorManagerPrivate::splitNewWindow(this);
}

void EditorView::closeSplit()
{
    EditorManagerPrivate::closeView(this);
    EditorManagerPrivate::updateActions();
}

int EditorView::tabForEditor(IEditor *editor) const
{
    return m_tabInfo->tabForEditor(editor);
}

void EditorView::closeTab(DocumentModel::Entry *entry)
{
    m_tabInfo->closeTab(entry);
}

void EditorView::closeAllTabs()
{
    closeOtherTabs(nullptr);
}

void EditorView::closeOtherTabs(DocumentModel::Entry *entry)
{
    m_tabInfo->closeOtherTabs(entry);
}

void EditorView::removeUnpinnedSuspendedTabs()
{
    m_tabInfo->removeUnpinnedSuspendedTabs();
}

void EditorView::tabCloseRequested(int index)
{
    m_tabInfo->tabCloseRequested(index);
}

QList<EditorView::TabData> EditorView::tabs() const
{
    return m_tabInfo->tabs();
}

void EditorView::openDroppedFiles(const QList<DropSupport::FileSpec> &files)
{
    bool first = true;
    auto specToLink = [](const DropSupport::FileSpec &spec) {
        return Utils::Link(spec.filePath, spec.line, spec.column);
    };
    auto openEntry = [&](const DropSupport::FileSpec &spec) {
        if (first) {
            first = !EditorManagerPrivate::openEditorAt(this, specToLink(spec)) || m_isShowingTabs;
        } else if (spec.column != -1 || spec.line != -1) {
            EditorManagerPrivate::openEditorAt(this,
                                               specToLink(spec),
                                               Id(),
                                               EditorManager::DoNotChangeCurrentEditor
                                                   | EditorManager::DoNotMakeVisible);
        } else {
            auto factory = IEditorFactory::preferredEditorFactories(spec.filePath).value(0);
            DocumentModelPrivate::addSuspendedDocument(spec.filePath, {},
                                                       factory ? factory->id() : Id());
        }
    };
    Utils::reverseForeach(files, openEntry);
}

void EditorView::setParentSplitterOrView(SplitterOrView *splitterOrView)
{
    m_parentSplitterOrView = splitterOrView;
}

void EditorView::setCurrentEditor(IEditor *editor)
{
    if (!editor || m_container->indexOf(editor->widget()) == -1) {
        QTC_CHECK(!editor);
        m_toolBar->setCurrentEditor(nullptr);
        m_infoBarDisplay->setInfoBar(nullptr);
        m_container->setCurrentIndex(0);
        m_tabInfo->setCurrentEditor(nullptr);
        emit currentEditorChanged(nullptr);
        return;
    }

    m_editors.removeAll(editor);
    m_editors.append(editor);

    const int idx = m_container->indexOf(editor->widget());
    QTC_ASSERT(idx >= 0, return);
    m_container->setCurrentIndex(idx);
    m_toolBar->setCurrentEditor(editor);
    m_tabInfo->setCurrentEditor(editor);

    updateEditorHistory(editor);

    m_infoBarDisplay->setInfoBar(editor->document()->infoBar());
    emit currentEditorChanged(editor);
}

int EditorView::editorCount() const
{
    return m_editors.size();
}

QList<IEditor *> EditorView::editors() const
{
    return m_editors;
}

IEditor *EditorView::editorForDocument(const IDocument *document) const
{
    return Utils::findOrDefault(m_editors, Utils::equal(&IEditor::document, document));
}

QList<EditorView::TabData> EditorView::visibleTabs() const
{
    if (isShowingTabs()) {
        return tabs();
    }
    if (IEditor *current = currentEditor())
        return {TabData({current, DocumentModel::entryForDocument(current->document())})};
    return {};
}

void EditorView::updateEditorHistory(IEditor *editor)
{
    updateEditorHistory(editor, m_editorHistory);
}

constexpr int navigationHistorySize = 100;

void EditorView::addCurrentPositionToNavigationHistory(const QByteArray &saveState)
{
    IEditor *editor = currentEditor();

    if (!editor || !editor->document())
        return;

    const auto location = EditLocation::forEditor(editor, saveState);
    m_currentNavigationHistoryPosition = qMin(m_currentNavigationHistoryPosition, m_navigationHistory.size()); // paranoia
    // Skip a duplicate of the immediately preceding entry, so navigating to the
    // location we are already at (e.g. Follow Symbol on the symbol's own
    // declaration) does not pile up spurious "Go Back" entries.
    const int previousIndex = m_currentNavigationHistoryPosition - 1;
    if (previousIndex >= 0 && previousIndex < m_navigationHistory.size()) {
        const EditLocation &previous = m_navigationHistory.at(previousIndex);
        if (previous.filePath == location.filePath && previous.state == location.state)
            return;
    }
    m_navigationHistory.insert(m_currentNavigationHistoryPosition, location);
    ++m_currentNavigationHistoryPosition;

    while (m_navigationHistory.size() >= navigationHistorySize) {
        if (m_currentNavigationHistoryPosition > navigationHistorySize / 2) {
            m_navigationHistory.removeFirst();
            --m_currentNavigationHistoryPosition;
        } else {
            m_navigationHistory.removeLast();
        }
    }
    updateNavigatorActions();
}

void EditorView::addClosedEditorToCloseHistory(IEditor *editor)
{
    static const int MAX_ITEMS = 20;

    if (!editor || !editor->document())
        return;

    EditLocation location = EditLocation::forEditor(editor);

    m_closedEditorHistory.push_back(location);

    if (m_closedEditorHistory.size() > MAX_ITEMS)
        m_closedEditorHistory.removeFirst();
}

void EditorView::cutForwardNavigationHistory()
{
    while (m_currentNavigationHistoryPosition < m_navigationHistory.size() - 1)
        m_navigationHistory.removeLast();
}

void EditorView::updateNavigatorActions()
{
    static const int MAX_ITEMS = 20;
    QString lastDisplay;
    m_backMenu->clear();
    int count = 0;
    for (int i = m_currentNavigationHistoryPosition - 1; i >= 0; i--) {
        const EditLocation &loc = m_navigationHistory.at(i);
        if (!loc.displayName().isEmpty() && loc.displayName() != lastDisplay) {
            lastDisplay = loc.displayName();
            m_backMenu->addAction(lastDisplay, this, [this, i] { goToNavigationHistory(i); });
            ++count;
            if (count >= MAX_ITEMS)
                break;
        }
    }
    lastDisplay.clear();
    m_forwardMenu->clear();
    count = 0;
    for (int i = m_currentNavigationHistoryPosition + 1; i < m_navigationHistory.size(); i++) {
        const EditLocation &loc = m_navigationHistory.at(i);
        if (!loc.displayName().isEmpty() && loc.displayName() != lastDisplay) {
            lastDisplay = loc.displayName();
            m_forwardMenu->addAction(lastDisplay, this, [this, i] { goToNavigationHistory(i); });
            ++count;
            if (count >= MAX_ITEMS)
                break;
        }
    }
    m_toolBar->setCanGoBack(canGoBack());
    m_toolBar->setCanGoForward(canGoForward());
}

void EditorView::copyNavigationHistoryFrom(EditorView* other)
{
    if (!other)
        return;
    m_currentNavigationHistoryPosition = other->m_currentNavigationHistoryPosition;
    m_navigationHistory = other->m_navigationHistory;
    m_editorHistory = other->m_editorHistory;
    updateNavigatorActions();
}

void EditorView::updateCurrentPositionInNavigationHistory()
{
    IEditor *editor = currentEditor();
    if (!editor || !editor->document())
        return;

    EditLocation *location;
    if (m_currentNavigationHistoryPosition < m_navigationHistory.size()) {
        location = &m_navigationHistory[m_currentNavigationHistoryPosition];
    } else {
        m_navigationHistory.append(EditLocation());
        location = &m_navigationHistory[m_navigationHistory.size()-1];
    }
    *location = EditLocation::forEditor(editor);
}

static bool fileNameWasRemoved(const FilePath &filePath)
{
    return !filePath.isEmpty() && !filePath.exists();
}

bool EditorView::openEditorFromNavigationHistory(int index)
{
    EditLocation location = m_navigationHistory.at(index);
    IEditor *editor = nullptr;
    if (location.document) {
        editor = EditorManagerPrivate::activateEditorForDocument(
            this, location.document, EditorManager::IgnoreNavigationHistory);
    }
    if (!editor) {
        if (fileNameWasRemoved(location.filePath))
            return false;
        editor = EditorManagerPrivate::openEditor(
            this, location.filePath, location.id, EditorManager::IgnoreNavigationHistory);
        if (!editor)
            return false;
    }
    editor->restoreState(location.state);
    return true;
}

void EditorView::goToNavigationHistory(int index)
{
    if (index >= m_navigationHistory.size())
        return;
    updateCurrentPositionInNavigationHistory();
    if (!openEditorFromNavigationHistory(index))
        m_navigationHistory.removeAt(index);
    m_currentNavigationHistoryPosition = index;
    updateNavigatorActions();
}

void EditorView::goBackInNavigationHistory()
{
    updateCurrentPositionInNavigationHistory();
    while (m_currentNavigationHistoryPosition > 0) {
        --m_currentNavigationHistoryPosition;
        if (openEditorFromNavigationHistory(m_currentNavigationHistoryPosition))
            break;
        m_navigationHistory.removeAt(m_currentNavigationHistoryPosition);
    }
    updateNavigatorActions();
}

void EditorView::goForwardInNavigationHistory()
{
    updateCurrentPositionInNavigationHistory();
    if (m_currentNavigationHistoryPosition >= m_navigationHistory.size()-1)
        return;
    ++m_currentNavigationHistoryPosition;
    while (m_currentNavigationHistoryPosition < m_navigationHistory.size()) {
        if (openEditorFromNavigationHistory(m_currentNavigationHistoryPosition))
            break;
        m_navigationHistory.removeAt(m_currentNavigationHistoryPosition);
    }
    if (m_currentNavigationHistoryPosition >= m_navigationHistory.size())
        m_currentNavigationHistoryPosition = qMax<int>(m_navigationHistory.size() - 1, 0);
    updateNavigatorActions();
}

void EditorView::reopenLastClosedDocument()
{
    if (m_closedEditorHistory.isEmpty())
        return;
    goToEditLocation(m_closedEditorHistory.takeLast());
}

void EditorView::goToEditLocation(const EditLocation &location)
{
    IEditor *editor = nullptr;

    if (location.document) {
        editor = EditorManagerPrivate::activateEditorForDocument(this, location.document,
                                                                 EditorManager::IgnoreNavigationHistory);
    }

    if (!editor) {
        if (fileNameWasRemoved(location.filePath))
            return;

        editor = EditorManagerPrivate::openEditor(this, location.filePath, location.id,
                                                  EditorManager::IgnoreNavigationHistory);
    }

    if (editor) {
        editor->restoreState(location.state);
    }
}

void EditorView::gotoNextTab()
{
    m_tabInfo->gotoNextTab();
}

void EditorView::gotoPreviousTab()
{
    m_tabInfo->gotoPreviousTab();
}

SplitterOrView::SplitterOrView(IEditor *editor)
{
    m_layout = new QStackedLayout(this);
    m_layout->setSizeConstraint(QLayout::SetNoConstraint);
    m_view = new EditorView(this);
    m_view->setTabsVisible(generalSettings().useTabsInEditorViews.value());
    if (editor)
        m_view->addEditor(editor);
    m_splitter = nullptr;
    m_layout->addWidget(m_view);
}

SplitterOrView::SplitterOrView(EditorView *view)
{
    Q_ASSERT(view);
    m_layout = new QStackedLayout(this);
    m_layout->setSizeConstraint(QLayout::SetNoConstraint);
    m_view = view;
    m_view->setParentSplitterOrView(this);
    m_splitter = nullptr;
    m_layout->addWidget(m_view);
}

SplitterOrView::~SplitterOrView()
{
    delete m_layout;
    m_layout = nullptr;
    if (m_view)
        EditorManagerPrivate::deleteEditors(EditorManagerPrivate::emptyView(m_view));
    delete m_view;
    m_view = nullptr;
    delete m_splitter;
    m_splitter = nullptr;
}

EditorView *SplitterOrView::findFirstView() const
{
    if (m_splitter) {
        for (int i = 0; i < m_splitter->count(); ++i) {
            if (auto splitterOrView = qobject_cast<SplitterOrView*>(m_splitter->widget(i)))
                if (EditorView *result = splitterOrView->findFirstView())
                    return result;
        }
        return nullptr;
    }
    return m_view;
}

EditorView *SplitterOrView::findLastView() const
{
    if (m_splitter) {
        for (int i = m_splitter->count() - 1; 0 < i; --i) {
            if (auto splitterOrView = qobject_cast<SplitterOrView*>(m_splitter->widget(i)))
                if (EditorView *result = splitterOrView->findLastView())
                    return result;
        }
        return nullptr;
    }
    return m_view;
}

SplitterOrView *SplitterOrView::findParentSplitter() const
{
    QWidget *w = parentWidget();
    while (w) {
        if (auto splitter = qobject_cast<SplitterOrView *>(w)) {
            QTC_CHECK(splitter->splitter());
            return splitter;
        }
        w = w->parentWidget();
    }
    return nullptr;
}

QSize SplitterOrView::minimumSizeHint() const
{
    if (m_splitter)
        return m_splitter->minimumSizeHint();
    return QSize(64, 64);
}

QSplitter *SplitterOrView::takeSplitter()
{
    QSplitter *oldSplitter = m_splitter;
    if (m_splitter)
        m_layout->removeWidget(m_splitter);
    m_splitter = nullptr;
    return oldSplitter;
}

EditorView *SplitterOrView::takeView()
{
    EditorView *oldView = m_view;
    if (m_view) {
        // the focus update that is triggered by removing should already have 0 parent
        // so we do that first
        m_view->setParentSplitterOrView(nullptr);
        m_layout->removeWidget(m_view);
    }
    m_view = nullptr;
    return oldView;
}

EditorView *SplitterOrView::split(Qt::Orientation orientation, bool duplicateCurrentEditor)
{
    QTC_ASSERT(m_view && m_splitter == nullptr, return nullptr);
    m_splitter = new MiniSplitter(this);
    m_splitter->setOrientation(orientation);
    m_layout->addWidget(m_splitter);
    m_layout->removeWidget(m_view);
    EditorView *editorView = m_view;
    editorView->setCloseSplitEnabled(true); // might have been disabled for root view
    m_view = nullptr;
    IEditor *e = editorView->currentEditor();
    const QByteArray state = e ? e->saveState() : QByteArray();

    SplitterOrView *view = nullptr;
    SplitterOrView *otherView = nullptr;
    IEditor *duplicate = duplicateCurrentEditor && e && e->duplicateSupported()
                             ? EditorManagerPrivate::duplicateEditor(e)
                             : nullptr;
    m_splitter->addWidget((view = new SplitterOrView(editorView)));
    m_splitter->addWidget((otherView = new SplitterOrView(duplicate)));

    m_layout->setCurrentWidget(m_splitter);

    otherView->view()->copyNavigationHistoryFrom(editorView);
    otherView->view()->setCurrentEditor(duplicate);

    if (orientation == Qt::Horizontal) {
        view->view()->setCloseSplitIcon(Utils::Icons::CLOSE_SPLIT_LEFT.icon());
        otherView->view()->setCloseSplitIcon(Utils::Icons::CLOSE_SPLIT_RIGHT.icon());
    } else {
        view->view()->setCloseSplitIcon(Utils::Icons::CLOSE_SPLIT_TOP.icon());
        otherView->view()->setCloseSplitIcon(Utils::Icons::CLOSE_SPLIT_BOTTOM.icon());
    }

    // restore old state, possibly adapted to the new layout (the editors can e.g. make sure that
    // a previously visible text cursor stays visible)
    if (duplicate)
        duplicate->restoreState(state);
    if (e)
        e->restoreState(state);

    emit splitStateChanged();
    return otherView->view();
}

void SplitterOrView::unsplitAll(EditorView *currentView)
{
    QTC_ASSERT(m_splitter, return);
    // avoid focus changes while unsplitting is in progress
    bool hadFocus = false;
    if (QWidget *w = focusWidget()) {
        if (w->hasFocus()) {
            w->clearFocus();
            hadFocus = true;
        }
    }

    if (currentView) {
        currentView->parentSplitterOrView()->takeView();
        currentView->setParentSplitterOrView(this);
    } else {
        currentView = new EditorView(this);
        currentView->setTabsVisible(generalSettings().useTabsInEditorViews.value());
    }
    m_splitter->hide();
    m_layout->removeWidget(m_splitter); // workaround Qt bug
    const QList<IEditor *> editorsToDelete = unsplitAll_helper();
    m_view = currentView;
    m_layout->addWidget(m_view);
    delete m_splitter;
    m_splitter = nullptr;

    // restore some focus
    if (hadFocus) {
        if (IEditor *editor = m_view->currentEditor())
            editor->widget()->setFocus();
        else
            m_view->setFocus();
    }
    EditorManagerPrivate::deleteEditors(editorsToDelete);
    emit splitStateChanged();
}

/*!
    Recursively empties all views.
    Returns the editors to delete with EditorManagerPrivate::deleteEditors.
    \internal
*/
const QList<IEditor *> SplitterOrView::unsplitAll_helper()
{
    if (m_view)
        return EditorManagerPrivate::emptyView(m_view);
    QList<IEditor *> editorsToDelete;
    if (m_splitter) {
        for (int i = 0; i < m_splitter->count(); ++i) {
            if (auto splitterOrView = qobject_cast<SplitterOrView*>(m_splitter->widget(i)))
                editorsToDelete.append(splitterOrView->unsplitAll_helper());
        }
    }
    return editorsToDelete;
}

void SplitterOrView::unsplit()
{
    if (!m_splitter)
        return;

    Q_ASSERT(m_splitter->count() == 1);
    auto childSplitterOrView = qobject_cast<SplitterOrView*>(m_splitter->widget(0));
    QSplitter *oldSplitter = m_splitter;
    m_splitter = nullptr;
    QList<IEditor *> editorsToDelete;
    if (childSplitterOrView->isSplitter()) {
        Q_ASSERT(childSplitterOrView->view() == nullptr);
        m_splitter = childSplitterOrView->takeSplitter();
        m_layout->addWidget(m_splitter);
        m_layout->setCurrentWidget(m_splitter);
    } else {
        EditorView *childView = childSplitterOrView->view();
        Q_ASSERT(childView);
        if (m_view) {
            m_view->copyNavigationHistoryFrom(childView);
            if (IEditor *e = childView->currentEditor()) {
                childView->removeEditor(e, EditorView::RemoveTab);
                m_view->addEditor(e);
                m_view->setCurrentEditor(e);
            }
            editorsToDelete = EditorManagerPrivate::emptyView(childView);
        } else {
            m_view = childSplitterOrView->takeView();
            m_view->setParentSplitterOrView(this);
            m_layout->addWidget(m_view);
            auto parentSplitter = qobject_cast<QSplitter *>(parentWidget());
            if (parentSplitter) { // not the toplevel splitterOrView
                if (parentSplitter->orientation() == Qt::Horizontal)
                    m_view->setCloseSplitIcon(parentSplitter->widget(0) == this ?
                                                  Utils::Icons::CLOSE_SPLIT_LEFT.icon()
                                                : Utils::Icons::CLOSE_SPLIT_RIGHT.icon());
                else
                    m_view->setCloseSplitIcon(parentSplitter->widget(0) == this ?
                                                  Utils::Icons::CLOSE_SPLIT_TOP.icon()
                                                : Utils::Icons::CLOSE_SPLIT_BOTTOM.icon());
            }
        }
        m_layout->setCurrentWidget(m_view);
    }
    delete oldSplitter;
    if (EditorView *newCurrent = findFirstView())
        EditorManagerPrivate::activateView(newCurrent);
    else
        EditorManagerPrivate::setCurrentView(nullptr);
    EditorManagerPrivate::deleteEditors(editorsToDelete);
    emit splitStateChanged();
}

static QByteArrayList saveHistory(const QList<EditLocation> &history)
{
    const QList<EditLocation> nonTempHistory = Utils::filtered(history, [](const EditLocation &loc) {
        const bool isTemp = loc.filePath.isEmpty() || (loc.document && loc.document->isTemporary());
        return !isTemp;
    });
    return Utils::transform(nonTempHistory, [](const EditLocation &loc) { return loc.save(); });
}

static QList<EditLocation> loadHistory(const QByteArrayList &data)
{
    return Utils::transform(data,
                            [](const QByteArray &locData) { return EditLocation::load(locData); });
}

QByteArray SplitterOrView::saveState() const
{
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);

    if (m_splitter) {
        stream << QByteArray("splitter")
                << (qint32)m_splitter->orientation()
                << m_splitter->saveState()
                << static_cast<SplitterOrView*>(m_splitter->widget(0))->saveState()
                << static_cast<SplitterOrView*>(m_splitter->widget(1))->saveState();
    } else {
        IEditor* e = editor();

        // Save the state of editors that show a file, or that their factory can create
        // again from saveState(), but not of other temporary or ad-hoc editors.
        const auto isRestorable = [](IEditor *candidate) {
            return candidate->isRestorableFromState()
                   || (!candidate->document()->isTemporary()
                       && !candidate->document()->filePath().isEmpty());
        };
        if (e && !isRestorable(e)) {
            // look for another editor that is more suited
            e = Utils::findOrDefault(editors(), isRestorable);
        }

        if (!e) {
            stream << QByteArray("empty");
        } else {
            // An editor without a file is created again from its state, and gets an empty
            // file name.
            const bool fromState = e->document()->filePath().isEmpty();
            QByteArray mode = fromState ? QByteArray("stateeditor") : QByteArray("editor");
            if (e == EditorManager::currentEditor())
                mode.prepend("current");
            stream << mode << e->document()->filePath().toUrlishString()
                   << e->document()->id().toString() << e->saveState();

            // save edit history
            stream << saveHistory(view()->editorHistory());
            view()->saveTabState(&stream);
        }
    }
    return bytes;
}

void SplitterOrView::restoreState(const QByteArray &state)
{
    QDataStream stream(state);
    QByteArray mode;
    stream >> mode;
    if (mode == "splitter") {
        qint32 orientation;
        QByteArray splitter, first, second;
        stream >> orientation >> splitter >> first >> second;
        split((Qt::Orientation) orientation);
        m_splitter->restoreState(splitter);
        static_cast<SplitterOrView*>(m_splitter->widget(0))->restoreState(first);
        static_cast<SplitterOrView*>(m_splitter->widget(1))->restoreState(second);
    } else if (mode == "editor" || mode == "currenteditor" || mode == "stateeditor"
               || mode == "currentstateeditor") {
        QString fileName;
        QString id;
        QByteArray editorState;
        QByteArrayList historyData;
        stream >> fileName >> id >> editorState;
        if (!stream.atEnd())
            stream >> historyData;
        view()->restoreTabState(&stream);
        view()->m_editorHistory = loadHistory(historyData);

        const EditorManager::OpenEditorFlags flags = EditorManager::IgnoreNavigationHistory
                                                     | EditorManager::DoNotChangeCurrentEditor;
        IEditor *e = nullptr;
        if (mode.endsWith("stateeditor")) {
            e = EditorManagerPrivate::openEditorFromState(view(),
                                                          Id::fromString(id),
                                                          editorState,
                                                          flags);
        } else {
            const FilePath filePath = FilePath::fromString(fileName);
            if (!filePath.exists())
                return;
            e = EditorManagerPrivate::openEditor(view(), filePath, Id::fromString(id), flags);

            if (!e) {
                DocumentModel::Entry *entry = DocumentModelPrivate::firstSuspendedEntry();
                if (entry)
                    EditorManagerPrivate::activateEditorForEntry(view(), entry, flags);
            }

            if (e)
                e->restoreState(editorState);
        }

        if (e && mode.startsWith("current"))
            EditorManagerPrivate::setCurrentEditor(e);
    }
}

QByteArray EditLocation::save() const
{
    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream << filePath.toFSPathString() << id << state;
    return data;
}

EditLocation EditLocation::load(const QByteArray &data)
{
    EditLocation loc;
    QDataStream stream(data);
    QString fp;
    stream >> fp;
    loc.filePath = FilePath::fromString(fp);
    stream >> loc.id;
    stream >> loc.state;
    return loc;
}

EditLocation EditLocation::forEditor(const IEditor *editor, const QByteArray &saveState)
{
    QTC_ASSERT(editor, return EditLocation());

    IDocument *document = editor->document();
    QTC_ASSERT(document, return EditLocation());

    const QByteArray &state = saveState.isEmpty() ? editor->saveState() : saveState;

    EditLocation location;
    location.document = document;
    location.filePath = document->filePath();
    location.id = document->id();
    location.state = state;

    return location;
}

QString EditLocation::displayName() const
{
    if (document)
        return document->displayName();
    return filePath.fileName();
}

} // Core::Internal

#include "editorview.moc"
