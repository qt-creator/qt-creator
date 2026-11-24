// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0+ OR GPL-3.0 WITH Qt-GPL-exception-1.0

#include "terminalsessions.h"

#include "terminaleditor.h"
#include "terminalpane.h"
#include "terminalsettings.h"
#include "terminalwidget.h"

#include <coreplugin/session.h>

#include <extensionsystem/pluginmanager.h>

#include <solutions/terminal/terminalsurface.h>

#include <utils/persistentsettings.h>
#include <utils/qtcassert.h>

#include <QPointer>
#include <QSet>

#include <utility>

using namespace Core;
using namespace ExtensionSystem;
using namespace Utils;

namespace Terminal::Internal {

const char terminalsKey[] = "Terminal.Terminals";
const char contentFolderKey[] = "ContentFolder";
const char terminalListKey[] = "Terminals";
const char shellKey[] = "Shell";
const char shellArgumentsKey[] = "ShellArguments";
const char workingDirectoryKey[] = "WorkingDirectory";
const char titleKey[] = "Title";
const char zoomLevelKey[] = "ZoomLevel";
const char inEditorKey[] = "InEditor";
const char currentKey[] = "Current";
const char contentKey[] = "Content";
const char keyKey[] = "Key";

// About 10000 lines of 100 columns each, which keeps a saved terminal at a
// size that is written quickly with every session save.
const int maxContentRows = 10000;

static QPointer<TerminalPane> s_pane;
// The terminals the editors of a session took while it was being loaded.
static QSet<QString> s_takenKeys;

static FilePath sessionsDirectory(const QString &session)
{
    return SessionManager::sessionNameToFileName(session).parentDir();
}

static QString contentFolderName(const QString &session)
{
    return session + ".terminals";
}

static QString contentFileName(const QString &key)
{
    return key + ".txt";
}

// Terminals that run an application for "Run in Terminal" belong to that run.
static bool belongsToSession(const TerminalWidget *terminal)
{
    return !terminal->identifier();
}

static void saveTerminals()
{
    QTC_ASSERT(s_pane, return);
    const QString session = SessionManager::activeSession();
    const QString folderName = contentFolderName(session);
    const FilePath folder = sessionsDirectory(session).pathAppended(folderName);
    if (folder.exists())
        folder.removeRecursively();

    const TerminalWidget *current = s_pane->currentTerminal();
    QVariantList terminals;
    const auto save = [&](TerminalWidget *terminal, bool inEditor) {
        if (!belongsToSession(terminal))
            return;
        const Utils::Terminal::OpenTerminalParameters &parameters = terminal->openParameters();
        QVariantMap state;
        if (parameters.shellCommand) {
            state.insert(shellKey, parameters.shellCommand->executable().toSettings());
            state.insert(shellArgumentsKey, parameters.shellCommand->arguments());
        }
        const FilePath directory = terminal->cwd().isEmpty()
                                       ? parameters.workingDirectory.value_or(FilePath())
                                       : terminal->cwd();
        state.insert(workingDirectoryKey, directory.toSettings());
        state.insert(titleKey, terminal->title());
        state.insert(zoomLevelKey, terminal->zoomLevel());
        state.insert(inEditorKey, inEditor);
        state.insert(currentKey, terminal == current);
        state.insert(keyKey, terminal->sessionKey());

        const QByteArray content = settings().saveOutputInSessions()
                                       ? terminal->surface()->exportContent(maxContentRows)
                                       : QByteArray();
        if (!content.isEmpty()) {
            const QString fileName = contentFileName(terminal->sessionKey());
            if (folder.ensureWritableDir()
                && folder.pathAppended(fileName).writeFileContents(content)) {
                state.insert(contentKey, fileName);
            }
        }
        terminals << state;
    };
    for (TerminalWidget *terminal : s_pane->terminals())
        save(terminal, false);
    for (TerminalWidget *terminal : terminalsInEditors())
        save(terminal, true);

    if (terminals.isEmpty()) {
        SessionManager::setValue(terminalsKey, {});
        return;
    }
    SessionManager::setValue(terminalsKey,
                             QVariantMap{{contentFolderKey, folderName},
                                         {terminalListKey, terminals}});
}

static QByteArray readContent(const QString &fileName, const FilePaths &folders)
{
    if (fileName.isEmpty() || !settings().saveOutputInSessions())
        return {};
    for (const FilePath &folder : folders) {
        if (const Result<QByteArray> content = folder.pathAppended(fileName).fileContents())
            return *content;
    }
    return {};
}

// A session that was copied before its folder could be, still names the
// folder it was saved with.
static FilePaths contentFolders(const QVariantMap &saved, const QString &session)
{
    const FilePath directory = sessionsDirectory(session);
    return {directory.pathAppended(contentFolderName(session)),
            directory.pathAppended(saved.value(contentFolderKey).toString())};
}

static void removeAllSavedOutput()
{
    for (const QString &session : SessionManager::sessions()) {
        const FilePath folder = sessionsDirectory(session).pathAppended(
            contentFolderName(session));
        if (folder.exists())
            folder.removeRecursively();
    }
}

/*!
    \internal

    Removes the saved output of the terminal with \a key from the folder of
    the current session, when the terminal is closed. Terminals that are
    closed because a session is unloaded or \QC shuts down keep their output.
*/
void removeSavedOutput(const QString &key)
{
    if (key.isEmpty() || PluginManager::isShuttingDown() || SessionManager::isLoadingSession())
        return;
    const QString session = SessionManager::activeSession();
    const FilePath file = sessionsDirectory(session)
                              .pathAppended(contentFolderName(session))
                              .pathAppended(contentFileName(key));
    if (file.exists())
        file.removeFile();
}

static TerminalWidget *createSavedTerminal(const QVariantMap &state, const FilePaths &folders)
{
    Utils::Terminal::OpenTerminalParameters parameters;
    const FilePath shell = FilePath::fromSettings(state.value(shellKey));
    if (!shell.isEmpty()) {
        parameters.shellCommand = CommandLine{shell,
                                              state.value(shellArgumentsKey).toString(),
                                              CommandLine::Raw};
    }
    const FilePath workingDirectory = FilePath::fromSettings(
        state.value(workingDirectoryKey));
    // Checking a directory on a device can take long, and a device shell
    // that cannot change into it still starts.
    if (!workingDirectory.isEmpty()
        && (!workingDirectory.isLocal() || workingDirectory.isDir())) {
        parameters.workingDirectory = workingDirectory;
    }

    TerminalWidget *terminal = s_pane->createTerminal(parameters);
    const QByteArray content = readContent(state.value(contentKey).toString(), folders);
    if (!content.isEmpty())
        terminal->writeToTerminal(content, true);
    terminal->setZoomLevel(state.value(zoomLevelKey).toInt());
    terminal->setSessionKey(state.value(keyKey).toString());
    return terminal;
}

/*!
    \internal

    Returns the terminal with \a key that was in an editor of the session that
    is being loaded, so that the editor that Core restores in its split shows
    it. Returns \c nullptr when no session is being loaded or there is no such
    terminal.
*/
TerminalWidget *takeSavedEditorTerminal(const QString &key)
{
    QTC_ASSERT(s_pane, return nullptr);
    if (key.isEmpty() || !SessionManager::isLoadingSession() || s_takenKeys.contains(key))
        return nullptr;
    const QVariantMap saved = SessionManager::value(terminalsKey).toMap();
    for (const QVariant &entry : saved.value(terminalListKey).toList()) {
        const QVariantMap state = entry.toMap();
        if (!state.value(inEditorKey).toBool() || state.value(keyKey).toString() != key)
            continue;
        s_takenKeys.insert(key);
        return createSavedTerminal(state,
                                   contentFolders(saved, SessionManager::activeSession()));
    }
    return nullptr;
}

static void restoreTerminals(const QString &session)
{
    QTC_ASSERT(s_pane, return);
    const QSet<QString> takenKeys = std::exchange(s_takenKeys, {});
    for (TerminalWidget *terminal : s_pane->terminals()) {
        if (belongsToSession(terminal))
            delete terminal;
    }

    const QVariantMap saved = SessionManager::value(terminalsKey).toMap();
    const FilePaths folders = contentFolders(saved, session);
    for (const QVariant &entry : saved.value(terminalListKey).toList()) {
        const QVariantMap state = entry.toMap();
        const bool inEditor = state.value(inEditorKey).toBool();
        // Core has already put it into the split it was in.
        if (inEditor && takenKeys.contains(state.value(keyKey).toString()))
            continue;
        TerminalWidget *terminal = createSavedTerminal(state, folders);
        if (inEditor && openTerminalInEditor(terminal, EditorActivation::OpenInBackground))
            continue;
        s_pane->addTerminalInBackground(terminal,
                                        state.value(titleKey).toString(),
                                        state.value(currentKey).toBool()
                                            ? TerminalPane::TabSelection::MakeCurrent
                                            : TerminalPane::TabSelection::KeepCurrent);
    }
}

/*!
    \internal

    Saves the terminals of \a pane and of the editors with a session, and
    replaces them with those of a session that is loaded.
*/
void setupTerminalSessions(TerminalPane *pane)
{
    s_pane = pane;
    SessionManager *sessionManager = SessionManager::instance();
    QObject::connect(sessionManager, &SessionManager::aboutToSaveSession, pane, &saveTerminals);
    QObject::connect(sessionManager, &SessionManager::sessionLoaded, pane, &restoreTerminals);
    // A copied session, which is also how one is renamed, gets a copy of the
    // folder, because the session it was copied from rewrites its own whenever
    // it is saved.
    QObject::connect(sessionManager, &SessionManager::sessionCreated, pane, [](const QString &name) {
        const FilePath file = SessionManager::sessionNameToFileName(name);
        PersistentSettingsReader reader;
        if (!file.exists() || !reader.load(file))
            return;
        const QString folderName = reader.restoreValue(Key("value-") + Key(terminalsKey))
                                       .toMap()
                                       .value(contentFolderKey)
                                       .toString();
        const FilePath directory = sessionsDirectory(name);
        const FilePath from = directory.pathAppended(folderName);
        const FilePath to = directory.pathAppended(contentFolderName(name));
        if (folderName.isEmpty() || from == to || !from.exists() || to.exists())
            return;
        from.copyRecursively(to);
    });
    QObject::connect(&settings().saveOutputInSessions, &BaseAspect::changed, pane, [] {
        if (!settings().saveOutputInSessions())
            removeAllSavedOutput();
    });
    QObject::connect(sessionManager, &SessionManager::sessionRemoved, pane, [](const QString &name) {
        const FilePath folder = sessionsDirectory(name).pathAppended(contentFolderName(name));
        if (folder.exists())
            folder.removeRecursively();
    });
}

} // namespace Terminal::Internal
