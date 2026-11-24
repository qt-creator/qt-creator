// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0+ OR GPL-3.0 WITH Qt-GPL-exception-1.0

#include "terminalsessions_test.h"

#include "terminaleditor.h"
#include "terminalpane.h"
#include "terminalsettings.h"
#include "terminalwidget.h"

#include <coreplugin/session.h>

#include <solutions/terminal/terminalsurface.h>

#include <utils/hostosinfo.h>
#include <utils/qtcprocess.h>
#include <utils/temporarydirectory.h>

#include <QPointer>
#include <QTemporaryDir>
#include <QTest>

using namespace Core;

namespace Terminal::Internal {

const char sessionA[] = "TerminalSessionsTestA";
const char sessionB[] = "TerminalSessionsTestB";
const char sessionC[] = "TerminalSessionsTestC";

static Utils::FilePath contentFolder(const QString &session)
{
    return SessionManager::sessionNameToFileName(session).parentDir().pathAppended(
        session + ".terminals");
}

static QByteArray contentOf(TerminalWidget *terminal)
{
    return terminal->surface()->exportContent(1000);
}

class TerminalSessionsTest final : public QObject
{
    Q_OBJECT

public:
    explicit TerminalSessionsTest(TerminalPane *pane)
        : m_pane(pane)
    {}

private slots:
    void init()
    {
        if (!Utils::HostOsInfo::isAnyUnixHost())
            QSKIP("The test runs /bin/cat as the terminals' command.");
        QVERIFY(m_pane);
    }

    void cleanup()
    {
        settings().saveOutputInSessions.setValue(true);
        SessionManager::loadSession("default");
        for (const char *session : {sessionA, sessionB, sessionC})
            SessionManager::deleteSession(QString::fromLatin1(session));
        for (TerminalWidget *terminal : m_pane->terminals())
            delete terminal;
    }

    void testSwitchingSessionsReplacesAndRestoresTerminals()
    {
        QTemporaryDir workingDirectory;
        QVERIFY(workingDirectory.isValid());
        const Utils::FilePath directory = Utils::FilePath::fromString(workingDirectory.path());
        const Utils::CommandLine cat{Utils::FilePath::fromString("/bin/cat")};

        QVERIFY(SessionManager::createSession(sessionA));
        QVERIFY(SessionManager::createSession(sessionB));
        QVERIFY(SessionManager::loadSession(sessionA));

        TerminalWidget *inPane = m_pane->createTerminal({cat, directory, std::nullopt});
        inPane->writeToTerminal("\x1b[31mcontent in the pane\x1b[0m\r\n", true);
        inPane->setZoomLevel(2);
        m_pane->addTerminalInBackground(inPane, "in pane", TerminalPane::TabSelection::MakeCurrent);

        TerminalWidget *inEditor = m_pane->createTerminal({cat});
        inEditor->writeToTerminal("content in the editor\r\n", true);
        m_pane->addTerminalInBackground(inEditor, "in editor", TerminalPane::TabSelection::KeepCurrent);
        QVERIFY(m_pane->moveTerminalToEditor(inEditor));

        Utils::Terminal::OpenTerminalParameters runParameters{cat};
        runParameters.identifier = Utils::Id("TerminalSessionsTest.Run");
        TerminalWidget *run = m_pane->createTerminal(runParameters);
        m_pane->addTerminalInBackground(run, "run", TerminalPane::TabSelection::KeepCurrent);

        const QPointer<TerminalWidget> inPaneGuard(inPane);
        const QPointer<TerminalWidget> inEditorGuard(inEditor);
        const QPointer<TerminalWidget> runGuard(run);

        QVERIFY(SessionManager::loadSession(sessionB));
        QTRY_VERIFY(!inPaneGuard && !inEditorGuard);
        QVERIFY(runGuard);
        QCOMPARE(m_pane->terminals(), {run});
        QVERIFY(terminalsInEditors().isEmpty());
        QVERIFY(contentFolder(sessionA).exists());

        QVERIFY(SessionManager::loadSession(sessionA));
        QVERIFY(runGuard);
        QList<TerminalWidget *> restored = m_pane->terminals();
        restored.removeAll(run);
        QCOMPARE(restored.size(), 1);
        TerminalWidget *restoredInPane = restored.first();
        QVERIFY(contentOf(restoredInPane).contains("\x1b[0;31mcontent in the pane"));
        QCOMPARE(restoredInPane->zoomLevel(), 2);
        QCOMPARE(restoredInPane->openParameters().workingDirectory, directory);
        QCOMPARE(restoredInPane->openParameters().shellCommand, cat);
        QCOMPARE(m_pane->currentTerminal(), restoredInPane);

        const QList<TerminalWidget *> restoredInEditors = terminalsInEditors();
        QCOMPARE(restoredInEditors.size(), 1);
        QVERIFY(contentOf(restoredInEditors.first()).contains("content in the editor"));

        delete run;
    }

    void testRenamingTheOpenSessionKeepsItsTerminals()
    {
        const Utils::CommandLine cat{Utils::FilePath::fromString("/bin/cat")};
        QVERIFY(SessionManager::createSession(sessionA));
        QVERIFY(SessionManager::loadSession(sessionA));

        TerminalWidget *terminal = m_pane->createTerminal({cat});
        terminal->writeToTerminal("content before the rename\r\n", true);
        m_pane->addTerminalInBackground(terminal, {}, TerminalPane::TabSelection::MakeCurrent);

        // As the session manager does before it offers to rename a session.
        QVERIFY(SessionManager::saveSession());
        QVERIFY(SessionManager::renameSession(sessionA, sessionC));
        QCOMPARE(SessionManager::activeSession(), QString(sessionC));
        QCOMPARE(m_pane->terminals().size(), 1);
        QVERIFY(contentOf(m_pane->terminals().first()).contains("content before the rename"));
        QVERIFY(!contentFolder(sessionA).exists());

        QVERIFY(SessionManager::loadSession("default"));
        QVERIFY(contentFolder(sessionC).exists());
        QVERIFY(SessionManager::deleteSession(sessionC));
        QVERIFY(!contentFolder(sessionC).exists());
    }

    void testCopiedSessionKeepsItsOwnContent()
    {
        const Utils::CommandLine cat{Utils::FilePath::fromString("/bin/cat")};
        QVERIFY(SessionManager::createSession(sessionA));
        QVERIFY(SessionManager::loadSession(sessionA));

        TerminalWidget *terminal = m_pane->createTerminal({cat});
        terminal->writeToTerminal("content when copied\r\n", true);
        m_pane->addTerminalInBackground(terminal, {}, TerminalPane::TabSelection::MakeCurrent);
        QVERIFY(SessionManager::saveSession());
        QVERIFY(SessionManager::cloneSession(sessionA, sessionC));

        // The session that was copied goes on, and is saved again.
        delete terminal;
        TerminalWidget *other = m_pane->createTerminal({cat});
        other->writeToTerminal("content after copying\r\n", true);
        m_pane->addTerminalInBackground(other, {}, TerminalPane::TabSelection::MakeCurrent);
        QVERIFY(SessionManager::saveSession());

        QVERIFY(SessionManager::loadSession(sessionC));
        QCOMPARE(m_pane->terminals().size(), 1);
        const QByteArray content = contentOf(m_pane->terminals().first());
        QVERIFY(content.contains("content when copied"));
        QVERIFY(!content.contains("content after copying"));
    }

    void testSavedOutputCanBeTurnedOff()
    {
        const Utils::CommandLine cat{Utils::FilePath::fromString("/bin/cat")};
        QVERIFY(SessionManager::createSession(sessionA));
        QVERIFY(SessionManager::createSession(sessionB));
        QVERIFY(SessionManager::loadSession(sessionA));

        TerminalWidget *terminal = m_pane->createTerminal({cat});
        terminal->writeToTerminal("secret output\r\n", true);
        m_pane->addTerminalInBackground(terminal, {}, TerminalPane::TabSelection::MakeCurrent);
        QVERIFY(SessionManager::saveSession());
        QVERIFY(contentFolder(sessionA).exists());

        settings().saveOutputInSessions.setValue(false);
        QVERIFY(!contentFolder(sessionA).exists());

        QVERIFY(SessionManager::loadSession(sessionB));
        QVERIFY(!contentFolder(sessionA).exists());
        QVERIFY(SessionManager::loadSession(sessionA));
        // The terminal is restored, but not its output.
        QCOMPARE(m_pane->terminals().size(), 1);
        QVERIFY(!contentOf(m_pane->terminals().first()).contains("secret output"));
    }

    void testClosingATerminalRemovesItsSavedOutput()
    {
        const Utils::CommandLine cat{Utils::FilePath::fromString("/bin/cat")};
        QVERIFY(SessionManager::createSession(sessionA));
        QVERIFY(SessionManager::loadSession(sessionA));

        TerminalWidget *closed = m_pane->createTerminal({cat});
        closed->writeToTerminal("output of the closed terminal\r\n", true);
        m_pane->addTerminalInBackground(closed, {}, TerminalPane::TabSelection::MakeCurrent);
        TerminalWidget *kept = m_pane->createTerminal({cat});
        kept->writeToTerminal("output of the kept terminal\r\n", true);
        m_pane->addTerminalInBackground(kept, {}, TerminalPane::TabSelection::KeepCurrent);
        QVERIFY(SessionManager::saveSession());

        const Utils::FilePath closedFile = contentFolder(sessionA).pathAppended(
            closed->sessionKey() + ".txt");
        const Utils::FilePath keptFile = contentFolder(sessionA).pathAppended(
            kept->sessionKey() + ".txt");
        QVERIFY(closedFile.exists());
        QVERIFY(keptFile.exists());

        const QPointer<TerminalWidget> closedGuard(closed);
        closed->closeTerminal();
        QTRY_VERIFY(!closedGuard);
        QVERIFY(!closedFile.exists());
        QVERIFY(keptFile.exists());
    }

private:
    QPointer<TerminalPane> m_pane;
};

QObject *createTerminalSessionsTest(TerminalPane *pane)
{
    return new TerminalSessionsTest(pane);
}

} // namespace Terminal::Internal

#include "terminalsessions_test.moc"
