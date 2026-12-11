// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "../coreconstants.h"
#include "../coreplugintr.h"
#include "../find/findplugin.h"
#include "../findplaceholder.h"
#include "../generalsettings.h"
#include "../icontext.h"
#include "../icore.h"
#include "../idocument.h"
#include "../imode.h"
#include "../messagemanager.h"
#include "../minisplitter.h"
#include "../modemanager.h"
#include "../outputpane.h"
#include "../outputpanemanager.h"
#include "documentmodel_p.h"
#include "editormanager_p.h"
#include "ieditorfactory.h"

#include <utils/algorithm.h>
#include <utils/searchresultitem.h>
#include <utils/temporaryfile.h>

#include <QApplication>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QScopeGuard>
#include <QSet>
#include <QSignalSpy>
#include <QTest>
#include <QVBoxLayout>

using namespace Utils;

namespace Core::Internal {

using EMP = EditorManagerPrivate;
using EM = EditorManager;

class TabbedEditorTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void init();
    void cleanup();

    void testCloseLastTabInSplit();
    void testKeepTabForMovedEditors();
    void testKeepTabForSuspendedDocuments();
    void testKeepDocumentWhenClosingTabWithMoreSuspendedTabs();
    void testCurrentEditorIsResetWhenClosingLastTabInView();
    void testCurrentEditorFollowsViewWhenClosingTab();
    void testAlwaysSwitchToTab();
    void testCloseSplit();
    void testPinned();
    void testMoveEditorToNextSplitWithTabs();
};

QObject *createTabbedEditorTest()
{
    return new TabbedEditorTest;
}

class EditorManagerTest : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    void testDisambiguateUnnamedDuplicates();
    void testNavigationHistoryDedup();
    void testMoveEditorToNextSplit();
    void testMoveEditorToNextSplitKeepsPrevious();
    void testMoveEditorToNextSplitWithExistingEditor();
    void testMoveEditorToNextSplitWhenAlreadyVisible();
    void testMoveEditorToNextSplitRestoresSuspendedTab();
    void testDoNotChangeCurrentEditor();
    void testViewIdForEditor();
    void testOtherViewIdWithoutSplit();
    void testOtherViewIdCyclesWithinWindow();
    void testSplitView();
    void testSplitViewLeaveEmpty();
    void testOpenEditorInView();
    void testOpenEditorInClosedView();
    void testClosedViewIsReported();
    void testMultiFileContextMenu();
    void testClosingCurrentViewKeepsCurrentView();
    void testRemovingAllSplitsKeepsCurrentView();
    void testNoStaleEntryAfterResolvedPathChange();
    void testOpenSearchResultBelowGroup();
    void testEditorWithoutFileKeepsItsSplit_data();
    void testEditorWithoutFileKeepsItsSplit();
};

QObject *createEditorManagerTest()
{
    return new EditorManagerTest;
}

// The escape key logic is about what is on screen and where the keyboard focus
// is, so these tests set up two modes to have something to switch between: one
// without any editor area, like Projects mode, and one that owns an area, like
// Profile mode, whose documents are only on screen while the mode is.
// The cases with an editor view in an external window are not covered: whether
// a window comes to the front is up to the window manager.
class EscapeKeyTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void init();
    void cleanup();

    void testHidesFindToolBar();
    void testHidesOutputPane();
    void testMovesFocusToEditorViewInMode();
    void testMovesFocusPastHiddenFocusWidget();
    void testActivatesEditModeFromModeWithoutEditorView();
    void testActivatesModeOfCurrentEditorArea();
    void testLeavesModeWithOwnEditorArea();
    void testStaysInEditMode();

private:
    IMode *m_plainMode = nullptr;
    IMode *m_areaMode = nullptr;
};

QObject *createEscapeKeyTest()
{
    return new EscapeKeyTest;
}

class ModeAreaTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void init();
    void cleanup();

    void testOpenInVisibleSplitIgnoresViewOutOfSight();
    void testOpenInVisibleSplitReusesMainAreaOutOfSight();

private:
    IMode *m_plainMode = nullptr;
    IMode *m_areaMode = nullptr;
};

QObject *createModeAreaTest()
{
    return new ModeAreaTest;
}

// Records the QTC_ASSERT reports that are emitted while it is alive, so that a
// test can assert that a code path stays quiet. QTC_ASSERT reports through
// qDebug(); other messages, such as warnings of the platform plugin, are ignored.
class MessageLog
{
public:
    MessageLog() { s_instance = this; m_previous = qInstallMessageHandler(&handler); }
    ~MessageLog() { qInstallMessageHandler(m_previous); s_instance = nullptr; }

    QStringList messages() const { return m_messages; }

private:
    static void handler(QtMsgType type, const QMessageLogContext &context, const QString &message)
    {
        if (s_instance && message.startsWith("SOFT ASSERT"))
            s_instance->m_messages.append(message);
        if (s_instance && s_instance->m_previous)
            s_instance->m_previous(type, context, message);
    }

    QStringList m_messages;
    QtMessageHandler m_previous = nullptr;
    static MessageLog *s_instance;
};

MessageLog *MessageLog::s_instance = nullptr;

static int fileCount = 0;

class TestFile : public TemporaryFile
{
public:
    TestFile()
        : TemporaryFile(QString("testfile%1").arg(++fileCount))
    {
        QVERIFY(open());
    }

    ~TestFile()
    {
        if (isOpen())
            close();
    }
};

static QList<EditorView *> mainAreaViews()
{
    EditorView *it = EMP::mainEditorArea()->findFirstView();
    QList<EditorView *> views;
    while (it) {
        views += it;
        it = it->findNextView();
    }
    return views;
}

static void closeAll()
{
    const QList<DocumentModel::Entry *> entries = DocumentModel::entries();
    for (DocumentModel::Entry *entry : entries)
        DocumentModelPrivate::setPinned(entry, false);
    EditorManager::closeAllEditors(false);
    EditorArea *mainArea = EMP::mainEditorArea();
    if (mainArea->hasSplits())
        mainArea->unsplit(mainArea->findFirstView());
}

// An area picks up its current view from the application focus, so a test that
// needs a particular one only says something while the application has the
// focus.
static bool activateMainWindow()
{
    ICore::raiseWindow(ICore::mainWindow());
    return QTest::qWaitFor([] { return QApplication::activeWindow() == ICore::mainWindow(); });
}

void TabbedEditorTest::initTestCase()
{
    generalSettings().useTabsInEditorViews.setValue(true);
}

void TabbedEditorTest::cleanupTestCase()
{
    generalSettings().useTabsInEditorViews.setValue(false);
}

void TabbedEditorTest::init()
{
    closeAll();
}

void TabbedEditorTest::cleanup()
{
    closeAll();
}

// Test descriptions:
// A, B, C etc refer to specific files/documents
// ! designates the current document in the view
// (s) designates a tab that is not backed by an editor ("suspended tab")

/*
    When closing the last tab in a view, we want the view to show no editor anymore.
    Without tabs we show another open document there, if available.
*/
void TabbedEditorTest::testCloseLastTabInSplit()
{
    // A! in first view, B! in second view
    // close B
    // A! in first view, none in second view

    // without tabs, A is opened in the second view as well, since we do not want empy views as long
    // as there are documents
    TestFile a;
    TestFile b;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    QCOMPARE(views.at(0)->editors(), QList<IEditor *>{editorA});
    IEditor *editorB = EMP::openEditor(views.at(1), b.filePath());
    QCOMPARE(views.at(1)->editors(), QList<IEditor *>{editorB});

    EMP::closeEditorOrDocument(editorB);

    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorA}));
    QVERIFY(views.at(1)->editors().isEmpty());
    QVERIFY(views.at(1)->tabs().isEmpty());
}

/*
    When moving editors to a different view because they are not visible in the source view,
    we have to keep the tab.
*/
void TabbedEditorTest::testKeepTabForMovedEditors()
{
    // A and B! in first view
    // open A in second view
    // A(s) und B! in first view, A! in second view
    TestFile a;
    TestFile b;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    IEditor *editorB = EMP::openEditor(views.at(0), b.filePath());
    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorA, editorB}));
    QCOMPARE(views.at(0)->currentEditor(), editorB);

    EMP::openEditor(views.at(1), a.filePath());

    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorB}));
    const QList<EditorView::TabData> view0Tabs = views.at(0)->tabs();
    QCOMPARE(view0Tabs.size(), 2);
    QCOMPARE(view0Tabs.at(0).editor, nullptr);
    QCOMPARE(view0Tabs.at(0).entry->filePath(), a.filePath());
    QCOMPARE(view0Tabs.at(1).editor, editorB);
    QCOMPARE(views.at(0)->currentEditor(), editorB);
    QCOMPARE(views.at(1)->editors(), (QList<IEditor *>{editorA}));
}

/*
    When suspending documents, the tab should stay (as a suspended tab).
    And when closing the only tab for a suspended entry, that should be removed.
*/
void TabbedEditorTest::testKeepTabForSuspendedDocuments()
{
    // A and B! in view
    // explicitly suspend A
    // A(s) and B! in view
    // close tab for A
    // B! in view, entry for A is removed
    TestFile a;
    TestFile b;
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 1);
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    IEditor *editorB = EMP::openEditor(views.at(0), b.filePath());
    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorA, editorB}));
    QCOMPARE(views.at(0)->currentEditor(), editorB);

    EMP::closeEditors({editorA}, EMP::CloseFlag::Suspend);

    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorB}));
    const QList<EditorView::TabData> view0Tabs = views.at(0)->tabs();
    QCOMPARE(view0Tabs.size(), 2);
    QCOMPARE(view0Tabs.at(0).editor, nullptr);
    QCOMPARE(view0Tabs.at(0).entry->filePath(), a.filePath());
    QCOMPARE(view0Tabs.at(1).editor, editorB);
    DocumentModel::Entry *entryA = DocumentModel::entryForFilePath(a.filePath());
    QVERIFY(entryA != nullptr);

    views.at(0)->closeTab(entryA);

    QCOMPARE(views.at(0)->tabs().size(), 1);
    QVERIFY(DocumentModel::entryForFilePath(a.filePath()) == nullptr);
}

/*
    When closing a tab for a document, we may not close the editor if there is
    another tab for it, even if it is suspended.

    But when we close a last remaining suspended tab, the editor/document needs to be closed.
*/
void TabbedEditorTest::testKeepDocumentWhenClosingTabWithMoreSuspendedTabs()
{
    // A(s) and B! in first view, A! in second view
    // close tab for A in second view
    // A(s) and B! in first view, none in second view, editor for A still in document model
    // close tab A(s) in first view
    // B! in first view, none in second view, editor for A is closed
    TestFile a;
    TestFile b;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    IEditor *editorB = EMP::openEditor(views.at(0), b.filePath());
    EMP::openEditor(views.at(1), a.filePath());
    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorB}));
    QCOMPARE(views.at(0)->tabs().size(), 2);
    QCOMPARE(views.at(1)->editors(), (QList<IEditor *>{editorA}));
    // now we have A(s) and B! in first view, A! in second view
    // that is the state tested in testKeepTabForMovedEditors

    EMP::closeEditorOrDocument(editorA);

    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorB}));
    const QList<EditorView::TabData> view0Tabs = views.at(0)->tabs();
    QCOMPARE(view0Tabs.size(), 2);
    QCOMPARE(view0Tabs.at(0).editor, nullptr);
    QCOMPARE(view0Tabs.at(0).entry->filePath(), a.filePath());
    QCOMPARE(view0Tabs.at(1).editor, editorB);
    QVERIFY(views.at(1)->editors().isEmpty());
    QVERIFY(views.at(1)->tabs().isEmpty());
    const QList<IEditor *> editorsForA = DocumentModel::editorsForFilePath(a.filePath());
    QCOMPARE(editorsForA.size(), 1);
    QCOMPARE(editorsForA.at(0), editorA);
    DocumentModel::Entry *entryForA = DocumentModel::entryForFilePath(a.filePath());
    QVERIFY(entryForA != nullptr);

    views.at(0)->closeTab(entryForA);

    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorB}));
    QCOMPARE(views.at(0)->tabs().size(), 1);
    QVERIFY(DocumentModel::editorsForFilePath(a.filePath()).isEmpty());
    QVERIFY(DocumentModel::entryForFilePath(a.filePath()) == nullptr);
}

/*
    When closing the only tab of the current view while another view still has a
    suspended tab for the document, the editor is kept but removed from its view.
    It must not stay the current editor, because closing the current editor again
    expects it to be in a view.
*/
void TabbedEditorTest::testCurrentEditorIsResetWhenClosingLastTabInView()
{
    // A(s) and B! in first view, A! in second view, A is the current editor
    // close A
    // A(s) and B! in first view, none in second view, A is not the current editor
    TestFile a;
    TestFile b;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    EMP::openEditor(views.at(0), a.filePath());
    IEditor *editorB = EMP::openEditor(views.at(0), b.filePath());
    IEditor *editorA = EMP::openEditor(views.at(1), a.filePath());
    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorB}));
    QCOMPARE(views.at(0)->tabs().size(), 2);
    QCOMPARE(views.at(1)->editors(), (QList<IEditor *>{editorA}));
    QCOMPARE(views.at(1)->tabs().size(), 1);
    QCOMPARE(EM::currentEditor(), editorA);

    EMP::closeEditorOrDocument(editorA);

    QVERIFY(views.at(1)->editors().isEmpty());
    QCOMPARE(DocumentModel::editorsForFilePath(a.filePath()), (QList<IEditor *>{editorA}));
    QVERIFY(EM::currentEditor() != editorA);
    if (IEditor *current = EM::currentEditor())
        QVERIFY(EMP::viewForEditor(current) != nullptr);
}

/*
    Like testCurrentEditorIsResetWhenClosingLastTabInView, but the view has another
    editor to show, which then becomes the current editor.
*/
void TabbedEditorTest::testCurrentEditorFollowsViewWhenClosingTab()
{
    // A(s) and B! in first view, C and A! in second view, A is the current editor
    // close A
    // A(s) and B! in first view, C! in second view, C is the current editor
    TestFile a;
    TestFile b;
    TestFile c;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    EMP::openEditor(views.at(0), a.filePath());
    IEditor *editorB = EMP::openEditor(views.at(0), b.filePath());
    IEditor *editorC = EMP::openEditor(views.at(1), c.filePath());
    IEditor *editorA = EMP::openEditor(views.at(1), a.filePath());
    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorB}));
    QCOMPARE(views.at(0)->tabs().size(), 2);
    QCOMPARE(views.at(1)->editors(), (QList<IEditor *>{editorC, editorA}));
    QCOMPARE(EM::currentEditor(), editorA);

    EMP::closeEditorOrDocument(editorA);

    QCOMPARE(views.at(1)->editors(), (QList<IEditor *>{editorC}));
    QCOMPARE(DocumentModel::editorsForFilePath(a.filePath()), (QList<IEditor *>{editorA}));
    QCOMPARE(EM::currentEditor(), editorC);
}

/*
    When a view has only suspended tabs plus the active one,
    when closing the active tab it should switch to one of the suspended tabs.
    Without tabs it would just choose an existing non-visible editor if available.
*/
void TabbedEditorTest::testAlwaysSwitchToTab()
{
    // A and B! in first view, C(s) and D! in second view
    // close D
    // A and B! in first view, C in second view
    TestFile a;
    TestFile b;
    TestFile c;
    TestFile d;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    IEditor *editorB = EMP::openEditor(views.at(0), b.filePath());
    IEditor *editorC = EMP::openEditor(views.at(1), c.filePath());
    IEditor *editorD = EMP::openEditor(views.at(1), d.filePath());
    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorA, editorB}));
    QCOMPARE(views.at(1)->editors(), (QList<IEditor *>{editorC, editorD}));
    EMP::closeEditors({editorC}, EMP::CloseFlag::Suspend); // editorC is dead now
    QCOMPARE(views.at(1)->editors(), (QList<IEditor *>{editorD}));

    EMP::closeEditorOrDocument(editorD);

    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorA, editorB}));
    QCOMPARE(views.at(1)->editors().size(), 1);
    QCOMPARE(views.at(1)->editors().at(0)->document()->filePath(), c.filePath());
    QCOMPARE(views.at(1)->tabs().size(), 1);
}

/*
    When closing a view, this should close editors if the view had the only tab (suspended or not),
    but not if there are other tabs for them in other views (suspended or not).
*/
void TabbedEditorTest::testCloseSplit()
{
    // A(s), C!, and B in first view, B(s), D(s), E!, A in second view, with editor for D in
    // the document model
    // close second view
    // first view unchanged, A moved to document model, D and E closed
    TestFile a;
    TestFile b;
    TestFile c;
    TestFile d;
    TestFile e;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    IEditor *editorB = EMP::openEditor(views.at(1), b.filePath());
    IEditor *editorC = EMP::openEditor(views.at(0), c.filePath());
    IEditor *editorD = EMP::openEditor(views.at(1), d.filePath());
    IEditor *editorE = EMP::openEditor(views.at(1), e.filePath());
    EMP::openEditor(views.at(0), b.filePath());
    EMP::openEditor(views.at(0), d.filePath());
    EMP::closeEditorOrDocument(editorD);
    views.at(0)->setCurrentEditor(editorC);
    EMP::openEditor(views.at(1), a.filePath());
    views.at(1)->setCurrentEditor(editorE);
    // verify the setup
    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorB, editorC})); // not in tab order
    QCOMPARE(views.at(1)->editors(), (QList<IEditor *>{editorA, editorE})); // not in tab order
    QList<EditorView::TabData> view0Tabs = views.at(0)->tabs();
    QCOMPARE(view0Tabs.size(), 3);
    QCOMPARE(view0Tabs.at(0).entry->filePath(), a.filePath());
    QCOMPARE(view0Tabs.at(0).editor, nullptr);
    QCOMPARE(view0Tabs.at(1).editor, editorC);
    QCOMPARE(view0Tabs.at(2).editor, editorB);
    QList<EditorView::TabData> view1Tabs = views.at(1)->tabs();
    QCOMPARE(view1Tabs.size(), 4);
    QCOMPARE(view1Tabs.at(0).entry->filePath(), b.filePath());
    QCOMPARE(view1Tabs.at(0).editor, nullptr);
    QCOMPARE(view1Tabs.at(1).entry->filePath(), d.filePath());
    QCOMPARE(view1Tabs.at(1).editor, nullptr);
    QCOMPARE(view1Tabs.at(2).editor, editorE);
    QCOMPARE(view1Tabs.at(3).editor, editorA);
    QCOMPARE(DocumentModel::editorsForFilePath(d.filePath()), (QList<IEditor *>{editorD}));

    EMP::closeView(views.at(1));

    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorB, editorC})); // not in tab order
    QCOMPARE(views.at(0)->tabs(), view0Tabs);
    QCOMPARE(DocumentModel::editorsForFilePath(a.filePath()), (QList<IEditor *>{editorA}));
    QCOMPARE(DocumentModel::entryForFilePath(d.filePath()), nullptr);
    QCOMPARE(DocumentModel::entryForFilePath(e.filePath()), nullptr);
}

void TabbedEditorTest::testPinned()
{
    TestFile a;
    TestFile b;
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 1);
    EditorView *view0 = views.at(0);
    IEditor *editorB = EMP::openEditor(view0, b.filePath()); // B first then A, for tab order check
    IEditor *editorA = EMP::openEditor(view0, a.filePath());
    QVERIFY(editorA);
    QVERIFY(editorB);
    QCOMPARE(view0->tabs().size(), 2);
    QCOMPARE(view0->tabs().at(0).editor, editorB);
    QCOMPARE(view0->tabs().at(1).editor, editorA);
    DocumentModel::Entry *entryA = DocumentModel::entryForDocument(editorA->document());
    DocumentModel::Entry *entryB = DocumentModel::entryForDocument(editorB->document());
    QVERIFY(entryA);
    QVERIFY(entryB);
    // check that tab for pinned document is moved to front
    DocumentModelPrivate::setPinned(entryA, true);
    QCOMPARE(entryA->pinned, true);
    QCOMPARE(view0->tabs().at(0).editor, editorA);
    QCOMPARE(view0->tabs().at(1).editor, editorB);
    // check that clicking the close button unpins instead of closes
    emit view0->tabCloseRequested(0);
    QCOMPARE(view0->tabs().size(), 2);
    QCOMPARE(entryA->pinned, false);
    // and that after that the document is closed
    emit view0->tabCloseRequested(0);
    QCOMPARE(view0->tabs().size(), 1);
}

void EditorManagerTest::init()
{
    closeAll();
}

void EditorManagerTest::cleanup()
{
    closeAll();
}

void EditorManagerTest::testDisambiguateUnnamedDuplicates()
{
    // Editors without a file path that share a display name must get stable,
    // distinct names. Re-running disambiguation (here by opening a third one)
    // used to append " (N)" on top of an already-appended suffix, so names grew
    // "View (1) (1) (1)" on each pass. See QTCREATORBUG-33271.
    const Id id = Constants::K_DEFAULT_TEXT_EDITOR_ID;
    const auto open = [id](const char *title) -> IEditor * {
        QString pattern = QLatin1String(title);
        return EM::openEditorWithContents(id, &pattern, "x", QString(),
                                          EditorManager::IgnoreNavigationHistory);
    };

    IEditor *e1 = open("View");
    IEditor *e2 = open("View");
    IEditor *e3 = open("View");
    QVERIFY(e1 && e2 && e3);

    const QStringList names = {e1->document()->displayName(),
                               e2->document()->displayName(),
                               e3->document()->displayName()};
    // No name grew a doubled " (n) (m)" suffix ...
    for (const QString &name : names)
        QVERIFY2(!name.contains(") ("), qPrintable(name));
    // ... and they are all distinct.
    QCOMPARE(QSet<QString>(names.begin(), names.end()).size(), names.size());
}

// Adding the current position again without moving must not create a duplicate
// "Go Back" entry (e.g. Follow Symbol on the symbol's own declaration).
void EditorManagerTest::testNavigationHistoryDedup()
{
    TestFile a;
    TestFile b;
    EditorView *view = mainAreaViews().at(0);
    QVERIFY(EMP::openEditor(view, a.filePath()));

    view->m_navigationHistory.clear();
    view->m_currentNavigationHistoryPosition = 0;

    view->addCurrentPositionToNavigationHistory();
    QCOMPARE(view->m_navigationHistory.size(), 1);
    // Same location again -> deduplicated.
    view->addCurrentPositionToNavigationHistory();
    QCOMPARE(view->m_navigationHistory.size(), 1);

    // A genuinely different location is still recorded.
    QVERIFY(EMP::openEditor(view, b.filePath()));
    view->addCurrentPositionToNavigationHistory();
    QVERIFY(view->m_navigationHistory.size() >= 2);
    QCOMPARE(view->m_navigationHistory.last().filePath, b.filePath());
}

/*
    Move the current editor to the next split.
    A! in first view, B! in second view, first view current.
    After moving: first view empty, second view has A! (and B), second view current.
*/
void TabbedEditorTest::testMoveEditorToNextSplitWithTabs()
{
    TestFile a;
    TestFile b;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editorB = EMP::openEditor(views.at(1), b.filePath());
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    QCOMPARE(EMP::currentEditorView(), views.at(0));
    QCOMPARE(views.at(0)->currentEditor(), editorA);

    EMP::moveEditorToNextSplit();

    QVERIFY(!views.at(0)->hasEditor(editorA));
    QVERIFY(views.at(0)->editors().isEmpty());
    QVERIFY(views.at(1)->hasEditor(editorA));
    QVERIFY(views.at(1)->hasEditor(editorB));
    QCOMPARE(views.at(1)->currentEditor(), editorA);
    QCOMPARE(EMP::currentEditorView(), views.at(1));
}

/*
    Move the current editor to the next split.
    A! in first view, B! in second view, first view current.
    After moving: first view shows duplicate of B (so the view isn't empty),
                  second view has A! (and B), second view current.
*/
void EditorManagerTest::testMoveEditorToNextSplit()
{
    TestFile a;
    TestFile b;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editorB = EMP::openEditor(views.at(1), b.filePath());
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    QCOMPARE(EMP::currentEditorView(), views.at(0));
    QCOMPARE(views.at(0)->currentEditor(), editorA);

    EMP::moveEditorToNextSplit();

    QVERIFY(!views.at(0)->hasEditor(editorA));
    QCOMPARE(views.at(0)->editorCount(), 1);
    QCOMPARE(views.at(0)->editors().first()->document(), editorB->document());
    QVERIFY(views.at(1)->hasEditor(editorA));
    QVERIFY(views.at(1)->hasEditor(editorB));
    QCOMPARE(views.at(1)->currentEditor(), editorA);
    QCOMPARE(EMP::currentEditorView(), views.at(1));
}

/*
    Moving the current editor out of a split shows the previously current editor there.
    A and C! in first view, B! in second view, first view current.
    After moving C to the next split: A! in first view, C! (and B) in second view.
*/
void EditorManagerTest::testMoveEditorToNextSplitKeepsPrevious()
{
    TestFile a;
    TestFile b;
    TestFile c;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    EMP::openEditor(views.at(1), b.filePath());
    IEditor *editorC = EMP::openEditor(views.at(0), c.filePath());
    QCOMPARE(EMP::currentEditorView(), views.at(0));
    QCOMPARE(views.at(0)->currentEditor(), editorC);

    EMP::moveEditorToNextSplit();

    QVERIFY(!views.at(0)->hasEditor(editorC));
    QCOMPARE(views.at(0)->currentEditor(), editorA);
    QCOMPARE(views.at(1)->currentEditor(), editorC);
    QCOMPARE(EMP::currentEditorView(), views.at(1));
}

/*
    Moving to a split that has an editor for the document raises that one, also when it is not
    the visible one there.
    A! in first view, A and B! in second view, first view current.
    After moving A to the next split: none in first view, A! (and B) in second view.
*/
void EditorManagerTest::testMoveEditorToNextSplitWithExistingEditor()
{
    TestFile a;
    TestFile b;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    IEditor *duplicateA = EMP::openEditor(views.at(1), a.filePath());
    IEditor *editorB = EMP::openEditor(views.at(1), b.filePath());
    EMP::openEditor(views.at(0), a.filePath()); // makes the first view current again
    // verify the setup
    QVERIFY(duplicateA != editorA);
    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorA}));
    QCOMPARE(views.at(1)->editors(), (QList<IEditor *>{duplicateA, editorB}));
    QCOMPARE(views.at(1)->currentEditor(), editorB);
    QCOMPARE(EMP::currentEditorView(), views.at(0));

    EMP::moveEditorToNextSplit(); // editorA is dead now

    QVERIFY(views.at(0)->editors().isEmpty());
    QVERIFY(views.at(0)->tabs().isEmpty());
    QCOMPARE(views.at(1)->editors(), (QList<IEditor *>{editorB, duplicateA}));
    QCOMPARE(views.at(1)->currentEditor(), duplicateA);
    QCOMPARE(EMP::currentEditorView(), views.at(1));
    QCOMPARE(DocumentModel::editorsForFilePath(a.filePath()), (QList<IEditor *>{duplicateA}));
}

/*
    Moving to a split that already shows the document must still empty the source split,
    otherwise the document gets stuck in the source split.
    A! in first view, A! in second view, first view current.
    After moving A to the next split: none in first view, A! in second view.
*/
void EditorManagerTest::testMoveEditorToNextSplitWhenAlreadyVisible()
{
    TestFile a;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    IEditor *duplicateA = EMP::openEditor(views.at(1), a.filePath());
    EMP::openEditor(views.at(0), a.filePath()); // makes the first view current again
    QVERIFY(duplicateA != editorA);
    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorA}));
    QCOMPARE(views.at(1)->editors(), (QList<IEditor *>{duplicateA}));
    QCOMPARE(EMP::currentEditorView(), views.at(0));

    EMP::moveEditorToNextSplit(); // editorA is dead now

    QVERIFY(views.at(0)->editors().isEmpty());
    QCOMPARE(views.at(1)->currentEditor(), duplicateA);
    QCOMPARE(EMP::currentEditorView(), views.at(1));
    QCOMPARE(DocumentModel::editorsForFilePath(a.filePath()), (QList<IEditor *>{duplicateA}));
}

/*
    Moving the current editor out of a split can bring back a suspended tab there.
    A(s) and C! in first view, A! in second view, first view current.
    After moving C to the next split: A! in first view, C! in second view.
*/
void EditorManagerTest::testMoveEditorToNextSplitRestoresSuspendedTab()
{
    TestFile a;
    TestFile c;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    EMP::openEditor(views.at(0), a.filePath());
    IEditor *editorC = EMP::openEditor(views.at(0), c.filePath());
    EMP::openEditor(views.at(1), a.filePath()); // pulls A over, leaving a suspended tab behind
    EMP::openEditor(views.at(0), c.filePath()); // makes the first view current again
    // verify the setup
    QCOMPARE(views.at(0)->editors(), (QList<IEditor *>{editorC}));
    QCOMPARE(views.at(0)->tabs().size(), 2);
    QCOMPARE(views.at(0)->tabs().at(0).editor, nullptr);
    QCOMPARE(views.at(0)->tabs().at(0).entry->filePath(), a.filePath());
    QCOMPARE(EMP::currentEditorView(), views.at(0));

    EMP::moveEditorToNextSplit();

    QVERIFY(views.at(0)->currentEditor());
    QCOMPARE(views.at(0)->currentEditor()->document()->filePath(), a.filePath());
    QCOMPARE(views.at(1)->currentEditor(), editorC);
    QCOMPARE(EMP::currentEditorView(), views.at(1));
}

void EditorManagerTest::testDoNotChangeCurrentEditor()
{
    // open A
    // open B with DoNotChangeCurrentEditor|DoNotMakeVisible
    // open C
    // close C
    // -> A should become current, not B
    TestFile a;
    TestFile b;
    TestFile c;
    EditorView *view = mainAreaViews().at(0);
    IEditor *editorA = EMP::openEditor(view, a.filePath());
    QCOMPARE(view->currentEditor(), editorA);

    IEditor *editorB = EMP::openEditor(
        view,
        b.filePath(),
        {},
        EditorManager::DoNotChangeCurrentEditor | EditorManager::DoNotMakeVisible);
    QVERIFY(editorB);
    QCOMPARE(view->currentEditor(), editorA);

    IEditor *editorC = EMP::openEditor(view, c.filePath());
    QCOMPARE(view->currentEditor(), editorC);

    EMP::closeEditorOrDocument(editorC);

    QCOMPARE(view->currentEditor(), editorA);
}

void EditorManagerTest::testViewIdForEditor()
{
    TestFile a;
    EditorView *view = mainAreaViews().at(0);
    IEditor *editorA = EMP::openEditor(view, a.filePath());
    QVERIFY(editorA);
    QCOMPARE(EM::viewIdForEditor(editorA), view->viewId());
}

void EditorManagerTest::testOtherViewIdWithoutSplit()
{
    const QList<EditorView *> before = mainAreaViews();
    QCOMPARE(before.size(), 1);

    QCOMPARE(EM::otherViewId(before.at(0)->viewId()), 0);

    QCOMPARE(mainAreaViews(), before); // asking creates nothing
}

void EditorManagerTest::testOtherViewIdCyclesWithinWindow()
{
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);

    QCOMPARE(EM::otherViewId(views.at(0)->viewId()), views.at(1)->viewId());
    QCOMPARE(EM::otherViewId(views.at(1)->viewId()), views.at(0)->viewId());
    QCOMPARE(mainAreaViews().size(), 2);
}

void EditorManagerTest::testSplitView()
{
    TestFile a;
    EditorView *view = mainAreaViews().at(0);
    const int viewId = view->viewId();
    IEditor *editorA = EMP::openEditor(view, a.filePath());
    QVERIFY(editorA);

    const int newId = EM::splitView(viewId, Qt::Horizontal);

    const QList<EditorView *> after = mainAreaViews();
    QCOMPARE(after.size(), 2);
    QVERIFY(newId != 0);
    QVERIFY(newId != viewId);
    // the split view keeps its id and its editors
    QCOMPARE(after.at(0)->viewId(), viewId);
    QCOMPARE(after.at(1)->viewId(), newId);
    QCOMPARE(EM::viewIdForEditor(editorA), viewId);
    // and the new one shows a duplicate of its current editor, as any split does
    IEditor *duplicate = after.at(1)->currentEditor();
    QVERIFY(duplicate);
    QVERIFY(duplicate != editorA);
    QCOMPARE(duplicate->document(), editorA->document());
    // and the focus stays where it was
    QCOMPARE(EMP::currentEditorView(), after.at(0));
    QCOMPARE(EM::otherViewId(viewId), newId);

    QCOMPARE(EM::splitView(0, Qt::Horizontal), 0);
    QCOMPARE(mainAreaViews().size(), 2);
}

void EditorManagerTest::testSplitViewLeaveEmpty()
{
    TestFile a;
    EditorView *view = mainAreaViews().at(0);
    const int viewId = view->viewId();
    IEditor *editorA = EMP::openEditor(view, a.filePath());
    QVERIFY(editorA);

    const int newId = EM::splitView(viewId, Qt::Horizontal, EM::LeaveEmpty);

    const QList<EditorView *> after = mainAreaViews();
    QCOMPARE(after.size(), 2);
    QCOMPARE(after.at(1)->viewId(), newId);
    QCOMPARE(after.at(0)->currentEditor(), editorA);
    QVERIFY(!after.at(1)->currentEditor());
    QCOMPARE(DocumentModel::editorsForDocument(editorA->document()).size(), 1);
    QCOMPARE(EMP::currentEditorView(), after.at(0));
}

void EditorManagerTest::testOpenEditorInView()
{
    TestFile a;
    TestFile b;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editorA = EMP::openEditor(views.at(0), a.filePath());
    QVERIFY(editorA);
    QCOMPARE(EMP::currentEditorView(), views.at(0));

    IEditor *editorB = EM::openEditorInViewAt(views.at(1)->viewId(), Link(b.filePath(), 1, 0));

    QVERIFY(editorB);
    QCOMPARE(views.at(1)->currentEditor(), editorB);
    QCOMPARE(views.at(0)->currentEditor(), editorA);
    QCOMPARE(mainAreaViews().size(), 2);
}

void EditorManagerTest::testOpenEditorInClosedView()
{
    TestFile a;
    const int otherId = EM::splitView(mainAreaViews().at(0)->viewId(), Qt::Horizontal);
    QVERIFY(otherId != 0);
    EMP::closeView(mainAreaViews().at(1));
    QCOMPARE(mainAreaViews().size(), 1);

    // a split that has been closed is an expected outcome, not a programming
    // error: no editor, no complaint
    MessageLog log;
    QCOMPARE(EM::openEditorInViewAt(otherId, Link(a.filePath(), 1, 0)), nullptr);
    QVERIFY2(log.messages().isEmpty(), qPrintable(log.messages().join(", ")));
    QVERIFY(DocumentModel::editorsForFilePath(a.filePath()).isEmpty());
}

void EditorManagerTest::testClosedViewIsReported()
{
    const int otherId = EM::splitView(mainAreaViews().at(0)->viewId(), Qt::Horizontal);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    QCOMPARE(views.at(1)->viewId(), otherId);

    QSignalSpy closed(EM::instance(), &EM::editorViewClosed);
    EMP::closeView(views.at(1));

    QCOMPARE(mainAreaViews().size(), 1);
    QCOMPARE(closed.size(), 1);
    QCOMPARE(closed.at(0).at(0).toInt(), otherId);
}

// A selection of several files gets only the actions that can act on all of
// them. Show in Finder, Open Terminal Here, Properties... and Open With would
// each silently pick one arbitrary member of the selection, so they stay out.
void EditorManagerTest::testMultiFileContextMenu()
{
    TestFile a;
    TestFile b;

    const auto entries = [](const QMenu &menu) {
        QStringList result;
        for (const QAction *action : menu.actions()) {
            if (!action->isSeparator())
                result.append(action->text());
        }
        return result;
    };

    QMenu singleMenu;
    EM::addContextMenuActions(&singleMenu, FilePaths{a.filePath()});
    const QStringList single = entries(singleMenu);
    QVERIFY(single.contains(Tr::tr("Open \"%1\"").arg(a.filePath().fileName())));
    QVERIFY(single.contains(Tr::tr("Properties...")));
    QVERIFY(single.contains(Tr::tr("Open With")));

    QMenu multiMenu;
    EM::addContextMenuActions(&multiMenu, FilePaths{a.filePath(), b.filePath()});
    const QStringList multi = entries(multiMenu);
    QVERIFY(multi.contains(Tr::tr("Copy Full Path")));
    QVERIFY(multi.contains(Tr::tr("Copy Relative Path")));
    QVERIFY(multi.contains(Tr::tr("Copy File Name")));
    QVERIFY(!multi.contains(Tr::tr("Properties...")));
    QVERIFY(!multi.contains(Tr::tr("Open With")));

    // The Open entry counts the selection and opens all of it.
    QAction *openAll = nullptr;
    for (QAction *action : multiMenu.actions()) {
        if (action->text() == Tr::tr("Open %n Files", nullptr, 2))
            openAll = action;
    }
    QVERIFY(openAll);
    openAll->trigger();
    QVERIFY(DocumentModel::entryForFilePath(a.filePath()));
    QVERIFY(DocumentModel::entryForFilePath(b.filePath()));
}

// Closing the view that the area tracks leaves the area with the view that
// took its place, so that whoever asks next has something to work with.
void EditorManagerTest::testClosingCurrentViewKeepsCurrentView()
{
    if (!activateMainWindow())
        QSKIP("the main window is not activated in this environment");
    TestFile a;
    EditorArea *area = EMP::mainEditorArea();
    EditorView *first = area->findFirstView();
    QVERIFY(EMP::openEditor(first, a.filePath()));
    QTRY_COMPARE(area->currentView(), first);
    QVERIFY(first->split(Qt::Vertical));
    QCOMPARE(area->currentView(), first);

    EMP::closeView(first);

    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 1);
    QCOMPARE(area->currentView(), views.at(0));
}

// Removing all splits keeps the view that the editor manager considers
// current, which is not necessarily the one the area tracks.
void EditorManagerTest::testRemovingAllSplitsKeepsCurrentView()
{
    if (!activateMainWindow())
        QSKIP("the main window is not activated in this environment");
    TestFile a;
    EditorArea *area = EMP::mainEditorArea();
    EditorView *first = area->findFirstView();
    QVERIFY(EMP::openEditor(first, a.filePath()));
    QTRY_COMPARE(area->currentView(), first);
    EditorView *second = first->split(Qt::Vertical);
    QVERIFY(second);
    EMP::setCurrentView(second); // does not touch the focus, so the area keeps the first view
    QCOMPARE(area->currentView(), first);
    QCOMPARE(EMP::currentEditorView(), second);

    EMP::removeAllSplits();

    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 1);
    QCOMPARE(views.at(0), second);
    QCOMPARE(area->currentView(), second);
}


const char MODE_PLAIN[] = "Core.Test.ModeWithoutEditorArea";
const char MODE_WITH_AREA[] = "Core.Test.ModeWithEditorArea";

// A mode without an editor area, like Projects mode, with something to focus.
class PlainModeWidget final : public MiniSplitter
{
public:
    PlainModeWidget()
    {
        setOrientation(Qt::Vertical);
        addWidget(m_focusable);
        addWidget(new OutputPanePlaceHolder(MODE_PLAIN, this));
    }

    QLineEdit *m_focusable = new QLineEdit;
};

// A mode that owns an editor area, like Profile mode, with something next to
// the editors to focus.
class AreaModeWidget final : public MiniSplitter
{
public:
    AreaModeWidget()
    {
        auto editorAndFocusable = new QWidget;
        auto layout = new QVBoxLayout(editorAndFocusable);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(m_focusable);
        layout->addWidget(m_area);

        setOrientation(Qt::Vertical);
        addWidget(editorAndFocusable);
        addWidget(new OutputPanePlaceHolder(MODE_WITH_AREA, this));
        IContext::attach(this, Context(Constants::C_EDITORMANAGER));
    }

    EditorView *view() const
    {
        EditorArea *area = qobject_cast<EditorArea *>(m_area);
        return area ? area->findFirstView() : nullptr;
    }

    QLineEdit *m_focusable = new QLineEdit;
    QWidget *m_area = EditorManager::createEditorArea(MODE_WITH_AREA);
};

class TestMode final : public IMode
{
public:
    TestMode(Id id, const Context &context, const std::function<QWidget *()> &widgetCreator)
    {
        setId(id);
        setDisplayName(id.toString());
        setContext(context);
        setWidgetCreator(widgetCreator);
    }
};

static bool viewHasFocus(EditorView *view)
{
    QWidget *focus = QApplication::focusWidget();
    return view && focus && focus == view->focusWidget();
}

static PlainModeWidget *plainModeWidget(IMode *mode)
{
    return static_cast<PlainModeWidget *>(mode->widget());
}

static AreaModeWidget *areaModeWidget(IMode *mode)
{
    return static_cast<AreaModeWidget *>(mode->widget());
}

void EscapeKeyTest::initTestCase()
{
    m_plainMode = new TestMode(MODE_PLAIN, Context(), [] { return new PlainModeWidget; });
    m_areaMode = new TestMode(MODE_WITH_AREA,
                              Context(Constants::C_EDITORMANAGER),
                              [] { return new AreaModeWidget; });
    // QTRY_VERIFY because a mode added at run time gets its tab in the next event loop turn, and
    // only then is its widget in the mode stack.
    QTRY_VERIFY(m_plainMode->widget()->parentWidget());
    QTRY_VERIFY(m_areaMode->widget()->parentWidget());
}

void EscapeKeyTest::cleanupTestCase()
{
    ModeManager::activateMode(Id(Constants::MODE_EDIT));
    // in reverse order of registration, so that the mode indexes stay valid
    ModeManager::removeMode(m_areaMode);
    ModeManager::removeMode(m_plainMode);
    delete m_areaMode;
    delete m_plainMode;
}

void EscapeKeyTest::init()
{
    closeAll();
    ModeManager::activateMode(Id(Constants::MODE_EDIT));
    // The escape key logic asks for the active window and the focus widget, so
    // these tests only say anything while the application has the focus.
    ICore::raiseWindow(ICore::mainWindow());
    if (!QTest::qWaitFor([] { return QApplication::activeWindow() == ICore::mainWindow(); }))
        QSKIP("the main window is not activated in this environment");
}

void EscapeKeyTest::cleanup()
{
    Find::hideFindToolBar();
    hideOutputPaneManager();
    ModeManager::activateMode(Id(Constants::MODE_EDIT));
    closeAll();
}

/*
    The focus is in the find tool bar: escape closes it and nothing else.
*/
void EscapeKeyTest::testHidesFindToolBar()
{
    TestFile a;
    EditorView *view = mainAreaViews().at(0);
    QVERIFY(EMP::openEditor(view, a.filePath()));
    Find::openFindToolBar(Find::FindForwardDirection);
    FindToolBarPlaceHolder *findPane = FindToolBarPlaceHolder::getCurrent();
    QVERIFY(findPane);
    QTRY_VERIFY(findPane->isVisible());
    QTRY_VERIFY(findPane->isUsedByWidget(QApplication::focusWidget()));

    EMP::doEscapeKeyFocusMoveMagic();

    QVERIFY(!findPane->isVisible());
    QCOMPARE(ModeManager::currentModeId(), Id(Constants::MODE_EDIT));
}

/*
    The focus is in an editor view in Edit mode and the output pane is up:
    escape hides the output pane and leaves the focus where it is.
*/
void EscapeKeyTest::testHidesOutputPane()
{
    TestFile a;
    EditorView *view = mainAreaViews().at(0);
    QVERIFY(EMP::openEditor(view, a.filePath()));
    QTRY_VERIFY(viewHasFocus(view));
    MessageManager::popup();
    OutputPanePlaceHolder *outputPane = OutputPanePlaceHolder::getCurrent();
    QVERIFY(outputPane);
    QTRY_VERIFY(outputPane->isVisible());

    EMP::doEscapeKeyFocusMoveMagic();

    QVERIFY(!outputPane->isVisible());
    QVERIFY(viewHasFocus(view));
    QCOMPARE(ModeManager::currentModeId(), Id(Constants::MODE_EDIT));
}

/*
    The focus is in a mode that shows an editor view, but not in that view:
    escape moves the focus there and hides nothing, so that the way back to the
    editor does not cost the panes.
*/
void EscapeKeyTest::testMovesFocusToEditorViewInMode()
{
    TestFile a;
    ModeManager::activateMode(MODE_WITH_AREA);
    EditorView *view = areaModeWidget(m_areaMode)->view();
    QVERIFY(view);
    QVERIFY(EMP::openEditor(view, a.filePath()));
    MessageManager::popup();
    OutputPanePlaceHolder *outputPane = OutputPanePlaceHolder::getCurrent();
    QVERIFY(outputPane);
    QTRY_VERIFY(outputPane->isVisible());
    QLineEdit *focusable = areaModeWidget(m_areaMode)->m_focusable;
    focusable->setFocus();
    QTRY_COMPARE(QApplication::focusWidget(), focusable);

    EMP::doEscapeKeyFocusMoveMagic();

    QVERIFY(viewHasFocus(view));
    QVERIFY(outputPane->isVisible());
    QCOMPARE(ModeManager::currentModeId(), Id(MODE_WITH_AREA));
}

/*
    The focus is in a mode that shows an editor view, but not in that view, and
    the widget in the editor that had the focus last is hidden since: escape
    moves the focus to the editor instead of losing it to the hidden widget.
*/
void EscapeKeyTest::testMovesFocusPastHiddenFocusWidget()
{
    TestFile a;
    ModeManager::activateMode(MODE_WITH_AREA);
    EditorView *view = areaModeWidget(m_areaMode)->view();
    QVERIFY(view);
    IEditor *editor = EMP::openEditor(view, a.filePath());
    QVERIFY(editor);
    auto editorChild = new QLineEdit(editor->widget());
    editorChild->show();
    editorChild->setFocus();
    QTRY_COMPARE(QApplication::focusWidget(), editorChild);
    QLineEdit *focusable = areaModeWidget(m_areaMode)->m_focusable;
    focusable->setFocus();
    QTRY_COMPARE(QApplication::focusWidget(), focusable);
    editorChild->hide();
    QCOMPARE(editor->widget()->focusWidget(), editorChild);

    EMP::doEscapeKeyFocusMoveMagic();

    QVERIFY(viewHasFocus(view));
    QVERIFY(editor->widget()->isAncestorOf(QApplication::focusWidget()));
    QVERIFY(QApplication::focusWidget()->isVisible());
    QCOMPARE(ModeManager::currentModeId(), Id(MODE_WITH_AREA));
}

/*
    The focus is in a mode without an editor view and nothing is there to hide:
    escape goes to the mode that shows the current editor view, Edit mode for
    the area that the modes share. (Edit mode case)
*/
void EscapeKeyTest::testActivatesEditModeFromModeWithoutEditorView()
{
    TestFile a;
    EditorView *view = mainAreaViews().at(0);
    QVERIFY(EMP::openEditor(view, a.filePath()));
    ModeManager::activateMode(MODE_PLAIN);
    QLineEdit *focusable = plainModeWidget(m_plainMode)->m_focusable;
    focusable->setFocus();
    QTRY_COMPARE(QApplication::focusWidget(), focusable);
    QCOMPARE(EMP::currentEditorView(), view);
    QVERIFY(!view->isVisible());

    EMP::doEscapeKeyFocusMoveMagic();

    QCOMPARE(ModeManager::currentModeId(), Id(Constants::MODE_EDIT));
    QVERIFY(viewHasFocus(view));
}

/*
    The focus is in a mode without an editor view and nothing is there to hide:
    escape goes to the mode that shows the current editor view, Edit mode for
    the area that the modes share. (non-Edit mode case)
*/
void EscapeKeyTest::testActivatesModeOfCurrentEditorArea()
{
    TestFile a;
    ModeManager::activateMode(MODE_WITH_AREA);
    EditorView *view = areaModeWidget(m_areaMode)->view();
    QVERIFY(view);
    QVERIFY(EMP::openEditor(view, a.filePath()));
    ModeManager::activateMode(MODE_PLAIN);
    QLineEdit *focusable = plainModeWidget(m_plainMode)->m_focusable;
    focusable->setFocus();
    QTRY_COMPARE(QApplication::focusWidget(), focusable);
    QCOMPARE(EMP::currentEditorView(), view);
    QVERIFY(!view->isVisible());

    MessageLog log;
    EMP::doEscapeKeyFocusMoveMagic();

    QCOMPARE(ModeManager::currentModeId(), Id(MODE_WITH_AREA));
    QVERIFY(viewHasFocus(view));
    QVERIFY2(log.messages().isEmpty(), qPrintable(log.messages().join(", ")));
}

/*
    The focus is in the editor view of a mode that owns its area and nothing is
    there to hide: escape goes to Edit mode, and the focus lands in the view
    that Edit mode shows, not in the one that went off screen with the mode.
*/
void EscapeKeyTest::testLeavesModeWithOwnEditorArea()
{
    TestFile a;
    TestFile b;
    EditorView *mainView = mainAreaViews().at(0);
    QVERIFY(EMP::openEditor(mainView, a.filePath()));
    ModeManager::activateMode(MODE_WITH_AREA);
    EditorView *view = areaModeWidget(m_areaMode)->view();
    QVERIFY(view);
    QVERIFY(EMP::openEditor(view, b.filePath()));
    QTRY_VERIFY(viewHasFocus(view));

    MessageLog log;
    EMP::doEscapeKeyFocusMoveMagic();

    QCOMPARE(ModeManager::currentModeId(), Id(Constants::MODE_EDIT));
    QVERIFY(viewHasFocus(mainView));
    QVERIFY2(log.messages().isEmpty(), qPrintable(log.messages().join(", ")));
}

/*
    The focus is in an editor view in Edit mode and nothing is there to hide:
    escape leaves everything as it is.
*/
void EscapeKeyTest::testStaysInEditMode()
{
    TestFile a;
    EditorView *view = mainAreaViews().at(0);
    QVERIFY(EMP::openEditor(view, a.filePath()));
    QTRY_VERIFY(viewHasFocus(view));

    MessageLog log;
    EMP::doEscapeKeyFocusMoveMagic();

    QCOMPARE(ModeManager::currentModeId(), Id(Constants::MODE_EDIT));
    QVERIFY(viewHasFocus(view));
    QVERIFY2(log.messages().isEmpty(), qPrintable(log.messages().join(", ")));
}

void ModeAreaTest::initTestCase()
{
    m_plainMode = new TestMode(MODE_PLAIN, Context(), [] { return new PlainModeWidget; });
    m_areaMode = new TestMode(MODE_WITH_AREA,
                              Context(Constants::C_EDITORMANAGER),
                              [] { return new AreaModeWidget; });
    QTRY_VERIFY(m_plainMode->widget()->parentWidget());
    QTRY_VERIFY(m_areaMode->widget()->parentWidget());
}

void ModeAreaTest::cleanupTestCase()
{
    ModeManager::activateMode(Id(Constants::MODE_EDIT));
    // in reverse order of registration, so that the mode indexes stay valid
    ModeManager::removeMode(m_areaMode);
    ModeManager::removeMode(m_plainMode);
    delete m_areaMode;
    delete m_plainMode;
}

void ModeAreaTest::init()
{
    closeAll();
    ModeManager::activateMode(Id(Constants::MODE_EDIT));
}

void ModeAreaTest::cleanup()
{
    ModeManager::activateMode(Id(Constants::MODE_EDIT));
    closeAll();
}

/*
    A document that is the current editor in the view of a mode that is not on
    screen is not already visible there: opening it, as the debugger does for
    the location it stops at, must not raise that mode.
*/
void ModeAreaTest::testOpenInVisibleSplitIgnoresViewOutOfSight()
{
    TestFile a;
    ModeManager::activateMode(MODE_WITH_AREA);
    EditorView *areaView = areaModeWidget(m_areaMode)->view();
    QVERIFY(areaView);
    QVERIFY(EMP::openEditor(areaView, a.filePath()));
    ModeManager::activateMode(Id(Constants::MODE_EDIT));
    // The area that comes on screen claims the current view
    EditorView *mainView = mainAreaViews().at(0);
    EMP::setCurrentView(mainView);
    QVERIFY(!areaView->isVisible());

    IEditor *editor = EditorManager::openEditor(a.filePath(),
                                                Id(),
                                                EditorManager::IgnoreNavigationHistory
                                                    | EditorManager::DoNotSwitchToDesignMode
                                                    | EditorManager::SwitchSplitIfAlreadyVisible);

    QVERIFY(editor);
    QCOMPARE(ModeManager::currentModeId(), Id(Constants::MODE_EDIT));
    QVERIFY(mainView->hasEditor(editor));
}

/*
    The main area is not on screen while a mode without an editor area is current,
    but the split of it that shows the document is still the one to switch to.
*/
void ModeAreaTest::testOpenInVisibleSplitReusesMainAreaOutOfSight()
{
    TestFile a;
    EMP::mainEditorArea()->findFirstView()->split(Qt::Vertical);
    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    IEditor *editor = EMP::openEditor(views.at(1), a.filePath());
    QVERIFY(editor);
    EMP::setCurrentView(views.at(0));
    ModeManager::activateMode(MODE_PLAIN);
    QCOMPARE(EMP::currentEditorView(), views.at(0));
    QVERIFY(!views.at(1)->isVisible());

    IEditor *opened = EditorManager::openEditor(a.filePath(),
                                                Id(),
                                                EditorManager::IgnoreNavigationHistory
                                                    | EditorManager::DoNotSwitchToDesignMode
                                                    | EditorManager::SwitchSplitIfAlreadyVisible);

    QCOMPARE(opened, editor);
    QCOMPARE(views.at(1)->currentEditor(), editor);
    QVERIFY(views.at(0)->editors().isEmpty());
}

/*
    Check that removing an Entry actually removes it from the internal m_entryByFixedPath hash
    even if the resolved path for the document changed in the meantime.
*/
void EditorManagerTest::testNoStaleEntryAfterResolvedPathChange()
{
    if (Utils::HostOsInfo::isWindowsHost())
        QSKIP("Creating symbolic links requires elevated privileges on Windows");

    TestFile target;
    const FilePath targetPath = target.filePath();
    const FilePath linkPath = targetPath.stringAppended("_link");
    if (const Result<> createdLink = targetPath.createSymLink(linkPath); !createdLink)
        QFAIL(qPrintable(createdLink.error()));
    const QScopeGuard removeLink([&linkPath] {
        if (linkPath.exists())
            (void) linkPath.removeFile();
    });

    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 1);

    // The entry is registered with the resolved path as key, but the document's file path
    // is the link path.
    IEditor *editor = EMP::openEditor(views.at(0), linkPath);
    QVERIFY(editor);
    QCOMPARE(editor->document()->filePath(), linkPath);
    DocumentModel::Entry *entry = DocumentModel::entryForFilePath(linkPath);
    QVERIFY(entry);
    QCOMPARE(DocumentModel::entryForFilePath(targetPath), entry);

    // After this the link path does not resolve to the target path anymore.
    if (const Result<> removedLink = linkPath.removeFile(); !removedLink)
        QFAIL(qPrintable(removedLink.error()));

    EMP::closeEditorOrDocument(editor);

    const QList<DocumentModel::Entry *> entries = DocumentModel::entries();
    QVERIFY(entries.isEmpty());
    const auto model = static_cast<DocumentModelPrivate *>(DocumentModel::model());
    // Only compare the pointers, they might be dangling.
    for (DocumentModel::Entry *cachedEntry : std::as_const(model->m_entryByFixedPath))
        QVERIFY(entries.contains(cachedEntry));
    QCOMPARE(DocumentModel::entryForFilePath(targetPath), nullptr);

    // Opening the target must create a new entry instead of finding the removed one.
    QVERIFY(EMP::openEditor(views.at(0), targetPath));
    QCOMPARE(DocumentModel::entries().size(), 1);
}

void EditorManagerTest::testOpenSearchResultBelowGroup()
{
    TestFile withFilePath;
    SearchResultItem item;
    item.setFilePath(withFilePath.filePath());
    item.setPath({"Group", "label"});
    item.setMainRange(1, 0, 0);
    EM::openEditorAtSearchResult(item);
    QVERIFY(EM::currentDocument());
    QCOMPARE(EM::currentDocument()->filePath(), withFilePath.filePath());

    TestFile withoutFilePath;
    SearchResultItem fallback;
    fallback.setPath({"Group", withoutFilePath.filePath().toUserOutput()});
    fallback.setMainRange(1, 0, 0);
    EM::openEditorAtSearchResult(fallback);
    QVERIFY(EM::currentDocument());
    QCOMPARE(EM::currentDocument()->filePath(), withoutFilePath.filePath());
}

const char stateEditorId[] = "EditorManagerTest.StateEditor";

class StateDocument final : public IDocument
{
public:
    StateDocument()
    {
        setId(stateEditorId);
        setTemporary(true);
    }
};

class StateEditor final : public IEditor
{
public:
    explicit StateEditor(bool restorable)
        : m_widget(new QWidget)
    {
        setWidget(m_widget);
        setRestorableFromState(restorable);
    }
    ~StateEditor() final { delete m_widget; }

    IDocument *document() const final { return const_cast<StateDocument *>(&m_document); }
    QWidget *toolBar() final { return nullptr; }

    QByteArray saveState() const final { return m_state; }
    void restoreState(const QByteArray &state) final
    {
        m_state = state;
        m_placedWhenRestored << (m_widget->parentWidget() != nullptr);
    }

    QByteArray m_state;
    QList<bool> m_placedWhenRestored;

private:
    StateDocument m_document;
    QWidget *m_widget;
};

class StateEditorFactory final : public IEditorFactory
{
public:
    explicit StateEditorFactory(bool restorable)
    {
        setId(stateEditorId);
        setDisplayName("State Editor");
        setEditorCreator([restorable] { return new StateEditor(restorable); });
    }
};

void EditorManagerTest::testEditorWithoutFileKeepsItsSplit_data()
{
    QTest::addColumn<bool>("restorable");
    QTest::newRow("restorable") << true;
    QTest::newRow("not restorable") << false;
}

void EditorManagerTest::testEditorWithoutFileKeepsItsSplit()
{
    QFETCH(bool, restorable);
    const StateEditorFactory factory(restorable);
    const auto closeEditors = qScopeGuard([] { closeAll(); });

    TestFile file;
    EditorView *first = mainAreaViews().at(0);
    QVERIFY(EMP::openEditor(first, file.filePath()));
    first->split(Qt::Vertical);
    EditorView *second = mainAreaViews().at(1);
    IEditor *created = EMP::openEditorFromState(second,
                                                stateEditorId,
                                                "saved state",
                                                EditorManager::IgnoreNavigationHistory);
    QVERIFY(created);
    QCOMPARE(second->currentEditor(), created);

    const QByteArray state = EM::saveState();
    closeAll();
    QVERIFY(DocumentModel::editorsForOpenedDocuments().isEmpty());
    EM::restoreState(state);

    const QList<EditorView *> views = mainAreaViews();
    QCOMPARE(views.size(), 2);
    QVERIFY(views.at(0)->currentEditor());
    QCOMPARE(views.at(0)->currentEditor()->document()->filePath(), file.filePath());
    if (!restorable) {
        const QList<IEditor *> editors = DocumentModel::editorsForOpenedDocuments();
        QVERIFY(!Utils::anyOf(editors, [](IEditor *editor) {
            return editor->document()->id() == Id(stateEditorId);
        }));
        return;
    }
    QVERIFY(views.at(1)->currentEditor());
    QCOMPARE(views.at(1)->currentEditor()->document()->id(), Id(stateEditorId));
    auto restored = static_cast<StateEditor *>(views.at(1)->currentEditor());
    QCOMPARE(restored->m_state, QByteArray("saved state"));
    // The editor has what it shows before it is shown. Placing it gives it its
    // own state again.
    QVERIFY(!restored->m_placedWhenRestored.isEmpty());
    QVERIFY(!restored->m_placedWhenRestored.first());
}

} // namespace Core::Internal

#include "editormanager_test.moc"
