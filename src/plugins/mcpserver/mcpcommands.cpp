// Copyright (C) 2025 David M. Cotter
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "mcpcommands.h"
#include "mcpservertr.h"

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/dialogs/ioptionspage.h>
#include <coreplugin/documentmanager.h>
#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/icore.h>
#include <coreplugin/idocument.h>
#include <coreplugin/ioutputpane.h>
#include <coreplugin/modemanager.h>
#include <coreplugin/outputwindow.h>
#include <coreplugin/patchtool.h>
#include <coreplugin/session.h>

#include <mcp/server/toolregistry.h>

#include <extensionsystem/pluginmanager.h>
#include <extensionsystem/pluginspec.h>

#include <projectexplorer/project.h>
#include <projectexplorer/projectmanager.h>
#include <projectexplorer/runconfiguration.h>
#include <projectexplorer/target.h>

#include <texteditor/refactoringchanges.h>
#include <texteditor/textdocument.h>
#include <texteditor/textdocumentlayout.h>
#include <texteditor/texteditor.h>
#include <texteditor/codeassist/assistenums.h>
#include <texteditor/codeassist/assistinterface.h>
#include <texteditor/codeassist/assistproposaliteminterface.h>
#include <texteditor/codeassist/completionassistprovider.h>
#include <texteditor/codeassist/genericproposalmodel.h>
#include <texteditor/codeassist/iassistprocessor.h>
#include <texteditor/codeassist/iassistproposal.h>

#include <utils/algorithm.h>
#include <utils/aspects.h>
#include <utils/async.h>
#include <utils/filepath.h>
#include <utils/filepathinfo.h>
#include <utils/filesearch.h>
#include <utils/id.h>
#include <utils/mimeutils.h>
#include <utils/plaintextedit/plaintextedit.h>
#include <utils/stylehelper.h>
#include <utils/theme/theme.h>
#include <utils/qtcprocess.h>
#include <utils/shutdownguard.h>
#include <utils/storekey.h>
#include <utils/textutils.h>

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QCheckBox>
#include <QApplication>
#include <QCursor>
#include <QHeaderView>
#include <QStyle>
#include <QStyleOptionViewItem>

#include <algorithm>
#include <cmath>
#include <utility>
#include <QBuffer>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QMenu>
#include <QMenuBar>
#include <QTreeView>
#include <QFile>
#include <QGroupBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QRadioButton>
#include <QStyleHints>
#include <QStyleOptionButton>
#include <QCursor>

#include <cmath>
#include <QEventLoop>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTabBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextEdit>
#include <QAction>
#include <QDateTime>
#include <QDockWidget>
#include <QLayout>
#include <QLoggingCategory>
#include <QMessageBox>
#include <QMetaEnum>
#include <QPointer>
#include <QScopeGuard>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPixmap>
#include <QProcess>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QUrl>

using namespace Utils;

// QEvent::setSpontaneous() is reachable only for QSpontaneKeyEvent, the friend
// Qt declares so that synthesized input can look like the window system's own.
// QtWebEngine impersonates it for that reason, and the alternative here is a
// QtTest dependency for a single inline call.
QT_BEGIN_NAMESPACE
class QSpontaneKeyEvent
{
public:
    static void setSpontaneous(QEvent *event) { event->setSpontaneous(); }
};
QT_END_NAMESPACE

static Q_LOGGING_CATEGORY(mcpCommands, "qtc.mcpserver.commands", QtWarningMsg)

namespace Mcp::Internal {

// Turns a urlish tool argument into a FilePath. A "file://" URL denotes a local
// file; routed through fromUrl() it becomes a scheme-less local path. Remote paths
// such as "ssh://user@host/path" or "docker://id/path" keep their scheme via
// fromUserInput(), which is how Qt Creator parses such device paths.
static FilePath urlishToFilePath(const QString &path)
{
    if (path.startsWith("file:"))
        return FilePath::fromUrl(QUrl(path));
    return FilePath::fromUserInput(path);
}

// Runs a blocking function on a worker thread and delivers its result to the callback
// on the main thread, so remote file access does not block the GUI thread. The shutdown
// guard owns the watcher, so a pending callback is cancelled at controlled plugin
// shutdown rather than firing into a torn-down state.
static void runFileOpOffThread(
    const std::function<QJsonObject()> &work, const std::function<void(const QJsonObject &)> &callback)
{
    QFuture<QJsonObject> future = Utils::asyncRun(work);
    Utils::onResultReady(future, Utils::shutdownGuard(), [callback](const QJsonObject &result) {
        callback(result);
    });
}

McpCommands::McpCommands(QObject *parent)
    : QObject(parent)
{}

Mcp::Schema::Tool::OutputSchema McpCommands::searchResultsSchema()
{
    static Mcp::Schema::Tool::OutputSchema cachedSchema = [] {
        QFile schemaFile(":/mcpserver/schemas/search-results-schema.json");
        if (!schemaFile.open(QIODevice::ReadOnly)) {
            qCWarning(mcpCommands)
                << "Failed to open schemas/search-results-schema.json from resources:"
                << schemaFile.errorString();
            return Mcp::Schema::Tool::OutputSchema{};
        }

        QJsonParseError parseError;
        QJsonDocument doc = QJsonDocument::fromJson(schemaFile.readAll(), &parseError);
        if (parseError.error != QJsonParseError::NoError) {
            qCWarning(mcpCommands)
                << "Failed to parse search-results-schema.json:" << parseError.errorString();
            return Mcp::Schema::Tool::OutputSchema{};
        }

        QJsonObject obj = doc.object();
        Mcp::Schema::Tool::OutputSchema schema;
        //if (obj.contains("properties"))
        //    schema._properties = obj["properties"].toObject();
        if (obj.contains("required") && obj["required"].isArray()) {
            QStringList req;
            for (const QJsonValue &v : obj["required"].toArray())
                req.append(v.toString());
            schema._required = req;
        }
        return schema;
    }();

    return cachedSchema;
}

QString McpCommands::getVersion()
{
    return QCoreApplication::applicationVersion();
}

bool McpCommands::openFile(const QString &path, int line, int column)
{
    if (path.isEmpty()) {
        qCDebug(mcpCommands) << "Empty file path provided";
        return false;
    }

    FilePath filePath = FilePath::fromUserInput(path);

    if (!filePath.exists()) {
        qCDebug(mcpCommands) << "File does not exist:" << path;
        return false;
    }

    qCDebug(mcpCommands) << "Opening file:" << path;

    if (line > 0)
        Core::EditorManager::openEditorAt({filePath, line, column > 0 ? column - 1 : 0});
    else
        Core::EditorManager::openEditor(filePath);

    return true;
}

static QString sliceLines(const QString &text, int startLine, int endLine)
{
    if (startLine <= 0 && endLine <= 0)
        return text;
    const QStringList lines = text.split('\n');
    const int first = startLine > 0 ? startLine - 1 : 0;
    const int last = endLine > 0 ? qMin(endLine, lines.size()) : lines.size();
    if (first >= lines.size())
        return QString();
    return QStringList(lines.mid(first, last - first)).join('\n');
}

QString McpCommands::getFilePlainText(const QString &path, int startLine, int endLine)
{
    if (path.isEmpty()) {
        qCDebug(mcpCommands) << "Empty file path provided";
        return QString();
    }

    FilePath filePath = FilePath::fromUserInput(path);

    if (!filePath.exists()) {
        qCDebug(mcpCommands) << "File does not exist:" << path;
        return QString();
    }

    QString text;
    if (auto doc = TextEditor::TextDocument::textDocumentForFilePath(filePath))
        text = doc->plainText();
    else {
        MimeType mime = mimeTypeForFile(filePath);
        if (!mime.inherits("text/plain")) {
            qCDebug(mcpCommands) << "File is not a plain text document:" << path
                                 << "MIME type:" << mime.name();
            return QString();
        }

        Result<QByteArray> contents = filePath.fileContents();
        if (!contents.has_value()) {
            qCDebug(mcpCommands) << "Failed to read file contents:" << path
                                 << "Error:" << contents.error();
            return QString();
        }
        text = Core::EditorManager::defaultTextEncoding().decode(*contents);
    }

    return sliceLines(text, startLine, endLine);
}

QJsonObject McpCommands::setFilePlainText(const QString &path, const QString &contents)
{
    // Structured-result helper. AI consumers branch on `reason` to decide
    // what to do next (e.g. on "file_open_with_unsaved_changes", ask the
    // user to save and retry; on "not_text_file", give up). Including a
    // human-readable `message` keeps the failure self-describing without
    // forcing every caller to maintain a reason -> message map.
    auto result = [](bool success, const QString &reason, const QString &message) {
        return QJsonObject{{"success", success}, {"reason", reason}, {"message", message}};
    };

    if (path.isEmpty())
        return result(false, "empty_path", "File path is empty.");

    FilePath filePath = FilePath::fromUserInput(path);

    if (!filePath.exists())
        return result(false, "file_not_found",
                      QStringLiteral("File does not exist: %1").arg(path));

    // If the file is open in an editor, route through the editor's
    // document so the user's view updates in-place. CRITICAL: refuse if
    // the buffer is dirty - overwriting unsaved edits is silent data loss.
    if (auto *doc = Core::DocumentModel::documentForFilePath(filePath)) {
        if (auto *textDoc = qobject_cast<TextEditor::TextDocument *>(doc)) {
            if (textDoc->isModified()) {
                return result(
                    false, "file_open_with_unsaved_changes",
                    QStringLiteral(
                        "The file is currently open in a Qt Creator editor with "
                        "unsaved changes. Refusing to overwrite to avoid losing "
                        "the user's edits. Ask the user to save the file (or "
                        "call editor_save) and retry."));
            }
            if (const auto r = textDoc->setPlainText(contents); !r) {
                return result(false, "write_failed",
                              QStringLiteral("Content too large for editor: %1").arg(r.error()));
            }
            textDoc->document()->setModified(true);
            return result(true, "ok_buffer_updated",
                          QStringLiteral(
                              "Updated the editor buffer in-place. The change "
                              "is visible to the user but not yet on disk - "
                              "call editor_save to persist."));
        }
    }

    // Otherwise write to disk directly. Guard against non-text files to
    // avoid corrupting binary content.
    MimeType mime = mimeTypeForFile(filePath);
    if (!mime.inherits("text/plain")) {
        qCDebug(mcpCommands) << "File is not a plain text document:" << path
                             << "MIME type:" << mime.name();
        return result(false, "not_text_file",
                      QStringLiteral("File is not plain text (MIME: %1). Refusing to "
                                     "overwrite binary content.").arg(mime.name()));
    }

    qCDebug(mcpCommands) << "Setting plain text for file:" << path;

    Result<qint64> writeResult = filePath.writeFileContents(
        Core::EditorManager::defaultTextEncoding().encode(contents));

    if (!writeResult) {
        qCDebug(mcpCommands) << "Failed to write file contents:" << path
                             << "Error:" << writeResult.error();
        return result(false, "write_failed",
                      QStringLiteral("Failed to write to disk: %1").arg(writeResult.error()));
    }
    return result(true, "ok_disk_write",
                  QStringLiteral("File written to disk successfully."));
}

QJsonObject McpCommands::writeFileContentsBase64(const QString &path, const QString &base64)
{
    // Binary write path: decode the base64 payload and write the raw bytes to
    // disk. Unlike setFilePlainText() this does not route through the editor or
    // guard against non-text MIME types, since the caller explicitly asked for a
    // byte-exact write (e.g. of a binary artifact).
    auto result = [](bool success, const QString &reason, const QString &message) {
        return QJsonObject{{"success", success}, {"reason", reason}, {"message", message}};
    };

    if (path.isEmpty())
        return result(false, "empty_path", "File path is empty.");

    const QByteArray data = QByteArray::fromBase64(base64.toLatin1());
    const Result<qint64> writeResult = urlishToFilePath(path).writeFileContents(data);
    if (!writeResult) {
        return result(false, "write_failed",
                      QStringLiteral("Failed to write to disk: %1").arg(writeResult.error()));
    }
    return result(true, "ok_disk_write", QStringLiteral("File written to disk successfully."));
}

bool McpCommands::saveFile(const QString &path)
{
    if (path.isEmpty()) {
        qCDebug(mcpCommands) << "Empty file path provided";
        return false;
    }

    FilePath filePath = FilePath::fromUserInput(path);

    auto doc = Core::DocumentModel::documentForFilePath(filePath);

    if (!doc) {
        qCDebug(mcpCommands) << "No document found for file:" << path;
        return false;
    }

    if (!doc->isModified()) {
        qCDebug(mcpCommands) << "Document is not modified, no need to save:" << path;
        return true;
    }

    qCDebug(mcpCommands) << "Saving file:" << path;

    Result<> res = doc->save();
    if (!res)
        qCDebug(mcpCommands) << "Failed to save document:" << path << "Error:" << res.error();

    return res.has_value();
}

bool McpCommands::closeFile(const QString &path)
{
    if (path.isEmpty()) {
        qCDebug(mcpCommands) << "Empty file path provided";
        return false;
    }

    FilePath filePath = FilePath::fromUserInput(path);

    auto doc = Core::DocumentModel::documentForFilePath(filePath);

    if (!doc) {
        qCDebug(mcpCommands) << "No document found for file:" << path;
        return false;
    }

    // Refuse to silently discard unsaved edits. The Core::EditorManager
    // variant we call below has askAboutModifiedEditors=false, so there
    // is no user prompt - and an MCP caller can't respond to one anyway.
    // Caller must editor_save (or revert) before closing.
    if (doc->isModified()) {
        qCWarning(mcpCommands) << "Refusing to close modified document without save:" << path
                               << "- call editor_save first";
        return false;
    }

    qCDebug(mcpCommands) << "Closing file:" << path;

    bool closed = Core::EditorManager::closeDocuments({doc}, false);
    if (!closed)
        qCDebug(mcpCommands) << "Failed to close document:" << path;

    return closed;
}

static FindFlags findFlags(bool regex, bool caseSensitive)
{
    FindFlags flags;
    if (regex)
        flags |= FindRegularExpression;
    if (caseSensitive)
        flags |= FindCaseSensitively;
    return flags;
}

static void findInFiles(
    const FileContainer &fileContainer,
    bool regex,
    bool caseSensitive,
    const QString &pattern,
    QObject *guard,
    const McpCommands::ResponseCallback &callback)
{
    const QFuture<SearchResultItems> future = Utils::findInFiles(
        pattern,
        fileContainer,
        findFlags(regex, caseSensitive),
        TextEditor::TextDocument::openedTextDocumentContents());
    Utils::onFinished(future, guard, [callback](const QFuture<SearchResultItems> &future) {
        QJsonArray resultsArray;
        for (const Utils::SearchResultItems &results : future.results()) {
            for (const SearchResultItem &item : results) {
                QJsonObject resultObj;
                const Text::Range range = item.mainRange();
                const QString lineText = item.lineText();
                const int startCol = range.begin.column;
                const int endCol = range.end.column;
                const QString matchedText = lineText.mid(startCol, endCol - startCol);

                resultObj["file"] = item.path().value(0, QString());
                resultObj["line"] = range.begin.line;
                resultObj["column"] = startCol + 1; // Convert 0-based to 1-based
                resultObj["text"] = matchedText;
                resultsArray.append(resultObj);
            }
        }

        QJsonObject response;
        response["results"] = resultsArray;
        callback(response);
    });
}

void McpCommands::searchInFile(
    const QString &path,
    const QString &pattern,
    bool regex,
    bool caseSensitive,
    const ResponseCallback &callback)
{
    const FilePath filePath = FilePath::fromUserInput(path);
    if (!filePath.exists()) {
        callback({});
        qCDebug(mcpCommands) << "File does not exist:" << path;
        return;
    }

    TextEncoding encoding;
    if (auto doc = TextEditor::TextDocument::textDocumentForFilePath(filePath))
        encoding = doc->encoding();

    if (!encoding.isValid())
        encoding = Core::EditorManager::defaultTextEncoding();

    const FileListContainer fileContainer({filePath}, {encoding});

    findInFiles(fileContainer, regex, caseSensitive, pattern, this, callback);
}

void McpCommands::searchInDirectory(
    const QString &directory,
    const QString &pattern,
    bool regex,
    bool caseSensitive,
    const ResponseCallback &callback)
{
    const FilePath dirPath = FilePath::fromUserInput(directory);
    if (!dirPath.exists() || !dirPath.isDir()) {
        callback({});
        qCDebug(mcpCommands) << "Directory does not exist or is not a directory:" << directory;
        return;
    }

    const SubDirFileContainer fileContainer({dirPath}, {}, {}, {});

    findInFiles(fileContainer, regex, caseSensitive, pattern, this, callback);
}

static void replace(
    const FileContainer &fileContainer,
    bool regex,
    bool caseSensitive,
    const QString &pattern,
    const QString &replacement,
    QObject *guard,
    const McpCommands::ResponseCallback &callback)
{
    const QFuture<SearchResultItems> future = Utils::findInFiles(
        pattern,
        fileContainer,
        findFlags(regex, caseSensitive),
        TextEditor::TextDocument::openedTextDocumentContents());
    Utils::onFinished(future, guard, [callback, replacement](const QFuture<SearchResultItems> &future) {
        QJsonObject response;
        bool success = true;

        TextEditor::PlainRefactoringFileFactory changes;

        QHash<Utils::FilePath, TextEditor::RefactoringFilePtr> refactoringFiles;
        for (const SearchResultItems &results : future.results()) {
            for (const SearchResultItem &item : results) {
                Text::Range range = item.mainRange();
                if (range.begin >= range.end)
                    continue;
                const FilePath filePath = FilePath::fromUserInput(item.path().value(0));
                if (filePath.isEmpty())
                    continue;
                TextEditor::RefactoringFilePtr refactoringFile = refactoringFiles.value(filePath);
                if (!refactoringFile)
                    refactoringFile
                        = refactoringFiles.insert(filePath, changes.file(filePath)).value();
                const int start = refactoringFile->position(range.begin);
                const int end = refactoringFile->position(range.end);
                ChangeSet changeSet = refactoringFile->changeSet();
                changeSet.replace(ChangeSet::Range(start, end), replacement);
                refactoringFile->setChangeSet(changeSet);
            }
        }

        for (auto refactoringFile : refactoringFiles) {
            if (!refactoringFile->apply()) {
                qCDebug(mcpCommands) << "Failed to apply changes for file:"
                                     << refactoringFile->filePath().toUserOutput();
                success = false;
            }
        }

        response["ok"] = success;
        callback(response);
    });
}

void McpCommands::replaceInFile(
    const QString &path,
    const QString &pattern,
    const QString &replacement,
    bool regex,
    bool caseSensitive,
    const ResponseCallback &callback)
{
    const FilePath filePath = FilePath::fromUserInput(path);
    if (!filePath.exists()) {
        callback({});
        qCDebug(mcpCommands) << "File does not exist:" << path;
        return;
    }

    TextEncoding encoding;
    if (auto doc = TextEditor::TextDocument::textDocumentForFilePath(filePath))
        encoding = doc->encoding();

    if (!encoding.isValid())
        encoding = Core::EditorManager::defaultTextEncoding();

    const FileListContainer fileContainer({filePath}, {encoding});

    replace(fileContainer, regex, caseSensitive, pattern, replacement, this, callback);
}

void McpCommands::replaceInDirectory(
    const QString &directory,
    const QString &pattern,
    const QString &replacement,
    bool regex,
    bool caseSensitive,
    const ResponseCallback &callback)
{
    const FilePath dirPath = FilePath::fromUserInput(directory);
    if (!dirPath.exists() || !dirPath.isDir()) {
        callback({});
        qCDebug(mcpCommands) << "Directory does not exist or is not a directory:" << directory;
        return;
    }

    const SubDirFileContainer fileContainer({dirPath}, {}, {}, {});

    replace(fileContainer, regex, caseSensitive, pattern, replacement, this, callback);
}

bool McpCommands::quit()
{
    Core::ICore::exit();
    return true;
}

void McpCommands::executeCommand(
    const QString &command,
    const QString &arguments,
    const QString &workingDirectory,
    const ResponseCallback &callback)
{
    CommandLine cmd(FilePath::fromUserInput(command), arguments, CommandLine::Raw);
    auto process = new Process(this);
    connect(process, &Process::done, this, [process, callback]() {
        QJsonObject response;
        response["exit_code"] = process->exitCode();
        response["exit_message"] = process->verboseExitMessage();
        response["stdout"] = process->readAllStandardOutput();
        response["stderr"] = process->readAllStandardError();
        callback(response);
        process->deleteLater();
    });
    process->setCommand(cmd);
    if (!workingDirectory.isEmpty())
        process->setWorkingDirectory(FilePath::fromUserInput(workingDirectory));
    process->start();
}

QStringList McpCommands::listOpenFiles()
{
    QStringList files;

    const QList<Core::IDocument *> documents = Core::DocumentModel::openedDocuments();
    for (Core::IDocument *doc : documents) {
        files.append(doc->filePath().toUserOutput());
    }

    qCDebug(mcpCommands) << "Open files:" << files;

    return files;
}

QStringList McpCommands::listVisibleFiles()
{
    QStringList files;

    const QList<Core::IEditor *> editors = Core::EditorManager::visibleEditors();
    for (Core::IEditor *editor : editors) {
        if (auto doc = editor->document()) {
            if (editor == Core::EditorManager::currentEditor())
                files.prepend(doc->filePath().toUserOutput());
            else
                files.append(doc->filePath().toUserOutput());
        }
    }

    qCDebug(mcpCommands) << "Visible files:" << files;

    return files;
}

QStringList McpCommands::listSessions()
{
    QStringList sessions = Core::SessionManager::sessions();
    qCDebug(mcpCommands) << "Available sessions:" << sessions;
    return sessions;
}

QString McpCommands::getCurrentSession()
{
    QString session = Core::SessionManager::activeSession();
    qCDebug(mcpCommands) << "Current session:" << session;
    return session;
}

bool McpCommands::loadSession(const QString &sessionName)
{
    return Core::SessionManager::loadSession(sessionName);
}

bool McpCommands::saveSession()
{
    qCDebug(mcpCommands) << "Saving current session";

    bool successB = Core::SessionManager::saveSession();
    if (successB) {
        qCDebug(mcpCommands) << "Successfully saved session";
    } else {
        qCDebug(mcpCommands) << "Failed to save session";
    }

    return successB;
}

bool McpCommands::createNewFile(const QString &path, const QString &text)
{
    if (path.isEmpty()) {
        qCDebug(mcpCommands) << "Empty file path provided";
        return false;
    }

    FilePath filePath = FilePath::fromUserInput(path);

    if (filePath.exists()) {
        qCDebug(mcpCommands) << "File already exists:" << path;
        return false;
    }

    // Create parent directories if needed
    const FilePath parentDir = filePath.parentDir();
    if (!parentDir.exists()) {
        if (!parentDir.createDir()) {
            qCDebug(mcpCommands) << "Failed to create parent directories:"
                                 << parentDir.toUserOutput();
            return false;
        }
    }

    Result<qint64> result = filePath.writeFileContents(
        Core::EditorManager::defaultTextEncoding().encode(text));
    if (!result) {
        qCDebug(mcpCommands) << "Failed to create file:" << path << "Error:" << result.error();
        return false;
    }
    return true;
}

QJsonObject McpCommands::applyPatch(
    const QString &patch, const QString &workingDirectory, int strip, bool revert)
{
    if (patch.isEmpty())
        return QJsonObject{{"applied", false}, {"output", "Empty patch."}};

    FilePath workDir = FilePath::fromUserInput(workingDirectory);
    if (workingDirectory.isEmpty()) {
        if (ProjectExplorer::Project *pr = ProjectExplorer::ProjectManager::startupProject())
            workDir = pr->projectDirectory();
    }
    if (workDir.isEmpty()) {
        return QJsonObject{
            {"applied", false},
            {"output", "No working_directory given and no startup project to derive one from."}};
    }

    QStringList log;
    const bool applied = Core::PatchTool::runPatch(
        patch.toUtf8(), workDir, strip,
        revert ? Core::PatchAction::Revert : Core::PatchAction::Apply,
        [&log](const QString &message) { log.append(message); });

    // Report the files the patch targets, taken from its "+++" headers with the
    // -p<strip> leading path components removed, matching what patch edited.
    QJsonArray files;
    const QStringList lines = patch.split('\n');
    for (const QString &line : lines) {
        if (!line.startsWith("+++ "))
            continue;
        QString path = line.mid(4).section('\t', 0, 0).trimmed();
        if (path == "/dev/null")
            continue;
        for (int i = 0; i < strip && path.contains('/'); ++i)
            path = path.section('/', 1);
        if (!path.isEmpty())
            files.append(path);
    }

    return QJsonObject{
        {"applied", applied},
        {"working_directory", workDir.toUserOutput()},
        {"files", files},
        {"output", log.join('\n')}};
}

void McpCommands::reformatFile(const QString &path, const ResponseCallback &callback)
{
    const auto result = [](bool success, const QString &reason, const QString &message,
                           bool changed = false) {
        return QJsonObject{{"success", success},
                           {"reason", reason},
                           {"message", message},
                           {"changed", changed}};
    };

    if (path.isEmpty()) {
        callback(result(false, "empty_path", "File path is empty."));
        return;
    }

    const FilePath filePath = urlishToFilePath(path);
    // A suspended entry in Open Documents holds a placeholder without the text.
    const Core::DocumentModel::Entry *entry = Core::DocumentModel::entryForFilePath(filePath);
    Core::IDocument *document = entry && !entry->isSuspended ? entry->document : nullptr;
    if (document && document->isModified()) {
        callback(result(false, "modified",
                        "The file has unsaved changes in Qt Creator. Save or revert them first."));
        return;
    }
    if (!document && !filePath.isFile()) {
        callback(result(false, "not_found", "The file does not exist."));
        return;
    }
    if (filePath.exists() && !filePath.isWritableFile()) {
        callback(result(false, "read_only", "The file is not writable."));
        return;
    }

    // Only the editor opened here is closed again, and only while nobody uses
    // it: opening the file while a language server formats it shows this very
    // editor. A file listed in Open Documents stays listed, and loaded.
    QPointer<Core::IEditor> openedEditor;
    if (!document) {
        Core::IEditor *editor = Core::EditorManager::openEditor(
            filePath, {},
            Core::EditorManager::DoNotChangeCurrentEditor
                | Core::EditorManager::DoNotMakeVisible);
        if (!editor) {
            callback(result(false, "open_failed", "Qt Creator could not open the file."));
            return;
        }
        if (!entry)
            openedEditor = editor;
        document = editor->document();
    }

    const QPointer<Core::IDocument> guardedDocument(document);
    const QByteArray before = document->contents();
    document->reformat([=](const Result<> &formatted) {
        const auto finish = [&](const QJsonObject &response) {
            if (openedEditor && !openedEditor->document()->isModified()
                && !Core::EditorManager::visibleEditors().contains(openedEditor.data())) {
                Core::EditorManager::closeEditors({openedEditor.data()}, false);
            }
            callback(response);
        };
        if (!formatted) {
            finish(result(false, "format_failed", formatted.error()));
            return;
        }
        if (!guardedDocument) {
            finish(result(false, "format_failed", "The file was closed while it was formatted."));
            return;
        }
        if (guardedDocument->contents() == before) {
            finish(result(true, "unchanged", "The file is formatted already."));
            return;
        }
        if (!Core::DocumentManager::saveDocument(guardedDocument)) {
            // The file on disk still has the text from before formatting.
            guardedDocument->reload(Core::IDocument::FlagReload, Core::IDocument::TypeContents);
            finish(result(false, "save_failed", "Saving the formatted file failed."));
            return;
        }
        finish(result(true, "ok", "The file was formatted and saved.", true));
    });
}

static QString pluginStateName(ExtensionSystem::PluginSpec::State state)
{
    switch (state) {
    case ExtensionSystem::PluginSpec::Invalid: return "invalid";
    case ExtensionSystem::PluginSpec::Read: return "read";
    case ExtensionSystem::PluginSpec::Resolved: return "resolved";
    case ExtensionSystem::PluginSpec::Loaded: return "loaded";
    case ExtensionSystem::PluginSpec::Initialized: return "initialized";
    case ExtensionSystem::PluginSpec::Running: return "running";
    case ExtensionSystem::PluginSpec::Stopped: return "stopped";
    case ExtensionSystem::PluginSpec::Deleted: return "deleted";
    }
    return "unknown";
}

// ---- Widget resolution ------------------------------------------------
//
// A semantic addressing layer over the running UI: scenarios say "the OK
// button in the Execute Extension Command dialog", not screen coordinates.
// A query is a conjunction of the fields below; resolveWidgets() walks every
// live widget and returns the matches. The action tools treat more than one
// match as an error - an ambiguous query is a bug in the scenario, not a
// coin toss.

struct WidgetQuery
{
    QString objectName;
    QString text;
    QString className;
    QString windowTitle;
    bool includeInvisible = false;
    int index = -1;
};

static WidgetQuery widgetQueryFromJson(const QJsonObject &p)
{
    WidgetQuery q;
    q.objectName = p.value("object_name").toString();
    q.text = p.value("text").toString();
    q.className = p.value("class_name").toString();
    q.windowTitle = p.value("window_title").toString();
    q.includeInvisible = p.value("include_invisible").toBool(false);
    q.index = p.contains("index") ? p.value("index").toInt(-1) : -1;
    return q;
}

static bool widgetQueryIsEmpty(const WidgetQuery &q)
{
    return q.objectName.isEmpty() && q.text.isEmpty() && q.className.isEmpty()
           && q.windowTitle.isEmpty();
}

// A widget's text is reported as an excerpt: for a text edit it is the whole
// document, and ui_find_widgets answers with one per match.
static constexpr int maxReportedTextLength = 400;

// The visible, human-readable text of a widget, used both to match a query
// and to describe a resolved widget in the generated tutorial. Accelerator
// markers ('&') are stripped from the widgets that carry a caption, so a query
// text of "OK" matches a "&OK" button. What an input or a document holds is
// content rather than a caption, and is reported as it stands.
static QString widgetVisibleText(const QWidget *w)
{
    if (auto b = qobject_cast<const QAbstractButton *>(w))
        return QString(b->text()).remove('&');
    if (auto l = qobject_cast<const QLabel *>(w))
        return QString(l->text()).remove('&');
    if (auto g = qobject_cast<const QGroupBox *>(w))
        return QString(g->title()).remove('&');
    if (auto c = qobject_cast<const QComboBox *>(w))
        return c->currentText();
    if (auto le = qobject_cast<const QLineEdit *>(w))
        return le->text();
    return w->property("plainText").toString();
}

// The text of the QLabel this widget is a buddy of (via setBuddy or an
// Alt-mnemonic), i.e. the caption next to an input such as a QLineEdit. Lets a
// query address "the field labelled X" when the input has no text of its own.
// Empty if no label points at the widget.
static QString buddyText(const QWidget *w)
{
    const QWidget *win = w->window();
    if (!win)
        return {};
    for (QLabel *label : win->findChildren<QLabel *>()) {
        if (label->buddy() == w)
            return QString(label->text()).remove('&');
    }
    return {};
}

static bool widgetMatches(const QWidget *w, const WidgetQuery &q)
{
    if (!q.includeInvisible && !w->isVisible())
        return false;
    if (!q.objectName.isEmpty() && w->objectName() != q.objectName)
        return false;
    if (!q.className.isEmpty()
        && QString::fromLatin1(w->metaObject()->className()) != q.className
        && !w->inherits(q.className.toLatin1().constData())) {
        return false;
    }
    if (!q.text.isEmpty()) {
        const QString want = q.text.trimmed();
        // Match the widget's own text, or - for a labelled input - its buddy
        // label's text. A label that captions another widget (has a buddy) is
        // NOT matched by its own text: that text identifies the buddy field,
        // so "the field labelled X" resolves to the field, not its caption.
        const auto label = qobject_cast<const QLabel *>(w);
        const bool ownTextMatches = !(label && label->buddy())
                                    && widgetVisibleText(w).trimmed() == want;
        if (!ownTextMatches && buddyText(w).trimmed() != want)
            return false;
    }
    if (!q.windowTitle.isEmpty()) {
        const QWidget *win = w->window();
        if (!win || !win->windowTitle().contains(q.windowTitle, Qt::CaseInsensitive))
            return false;
    }
    return true;
}

// A widget's position in its parent's children(), walked up to its window: a
// creation-order key that tells apart identical widgets overlapping on screen.
static QList<int> siblingIndexPath(QWidget *w)
{
    QList<int> path;
    while (QWidget *parent = w->parentWidget()) {
        path.prepend(parent->children().indexOf(w));
        w = parent;
    }
    return path;
}

static QList<QWidget *> resolveWidgets(const WidgetQuery &q)
{
    QList<QWidget *> result;
    for (QWidget *w : QApplication::allWidgets()) {
        if (widgetMatches(w, q))
            result.append(w);
    }
    // allWidgets() has no defined order, so order the matches as they appear on
    // screen to make an index into them reproducible. Identical widgets that
    // overlap exactly (e.g. hidden stacked pages) fall back to their position
    // in the widget tree, which is equally stable across runs.
    Utils::sort(result, [](QWidget *l, QWidget *r) {
        const QPoint lp = l->mapToGlobal(QPoint(0, 0));
        const QPoint rp = r->mapToGlobal(QPoint(0, 0));
        if (lp.y() != rp.y())
            return lp.y() < rp.y();
        if (lp.x() != rp.x())
            return lp.x() < rp.x();
        if (l->objectName() != r->objectName())
            return l->objectName() < r->objectName();
        if (const int c = qstrcmp(l->metaObject()->className(), r->metaObject()->className()))
            return c < 0;
        return siblingIndexPath(l) < siblingIndexPath(r);
    });
    return result;
}

// Applies the query's index to the sorted matches: no index leaves them
// untouched, a valid index picks that single match, anything else is an error.
// An empty input stays empty so "no match" reporting stays with the caller.
static Result<QList<QWidget *>> applyQueryIndex(const QList<QWidget *> &matches,
                                                const WidgetQuery &q)
{
    if (q.index < 0 || matches.isEmpty())
        return matches;
    if (q.index >= matches.size()) {
        return ResultError(QString("Index %1 is out of range; the query matches %2 widgets.")
                               .arg(q.index)
                               .arg(matches.size()));
    }
    return QList<QWidget *>{matches.at(q.index)};
}

static QString checkStateName(Qt::CheckState state)
{
    switch (state) {
    case Qt::Unchecked: return "unchecked";
    case Qt::PartiallyChecked: return "partially_checked";
    case Qt::Checked: return "checked";
    }
    return {};
}

static QJsonObject describeWidget(QWidget *w)
{
    QWidget *win = w->window();
    const QPoint topLeft = w->mapToGlobal(QPoint(0, 0));
    const QString text = widgetVisibleText(w);
    QJsonObject result{
        {"class", QString::fromLatin1(w->metaObject()->className())},
        {"object_name", w->objectName()},
        {"text", text.left(maxReportedTextLength)},
        {"visible", w->isVisible()},
        {"enabled", w->isEnabled()},
        {"x", topLeft.x()},
        {"y", topLeft.y()},
        {"width", w->width()},
        {"height", w->height()},
        {"window_title", win ? win->windowTitle() : QString()},
        // winId() would force-create a native handle on an unmapped window,
        // so only report it for a window that is actually on screen.
        {"window_id", (win && win->isVisible()) ? double(win->winId()) : 0}};
    if (text.size() > maxReportedTextLength)
        result.insert("text_truncated", true);
    if (const QString buddy = buddyText(w); !buddy.isEmpty())
        result.insert("buddy_text", buddy);
    if (auto button = qobject_cast<QAbstractButton *>(w); button && button->isCheckable()) {
        result.insert("checked", button->isChecked());
        // A tristate box answers isChecked() with true for PartiallyChecked as
        // well, so the flag alone cannot tell the middle of the cycle from its
        // end, and a caller cannot see that its click did anything.
        if (auto box = qobject_cast<QCheckBox *>(w); box && box->isTristate())
            result.insert("check_state", checkStateName(box->checkState()));
    }
    return result;
}

static QString describeWidgetShort(QWidget *w)
{
    return QString("%1(object_name=\"%2\", text=\"%3\")")
        .arg(QString::fromLatin1(w->metaObject()->className()), w->objectName(),
             widgetVisibleText(w).left(maxReportedTextLength));
}

// Resolves a query to exactly one widget or explains why it could not: empty
// query, no match, or - the case that keeps tests honest - more than one
// match.
static Result<QWidget *> resolveSingleWidget(const WidgetQuery &q)
{
    if (widgetQueryIsEmpty(q)) {
        return ResultError(QString("Empty widget query; specify at least one of "
                                   "object_name, text, class_name, window_title."));
    }
    const QList<QWidget *> all = resolveWidgets(q);
    if (all.isEmpty())
        return ResultError(QString("No widget matched the query."));
    const Result<QList<QWidget *>> matches = applyQueryIndex(all, q);
    if (!matches)
        return ResultError(matches.error());
    if (matches->size() > 1) {
        QStringList desc;
        for (QWidget *w : *matches)
            desc << describeWidgetShort(w);
        return ResultError(
            QString("Ambiguous widget query: %1 matches [%2]. Narrow it with "
                    "object_name, class_name or window_title, or pick one with index.")
                .arg(matches->size())
                .arg(desc.join(", ")));
    }
    return matches->first();
}

// Resolves a query to the widget that should receive a key event. Unlike
// resolveSingleWidget this accepts a window-level query (e.g. window_title
// alone, which matches every widget in that window): the keys then go to that
// window's focused widget - "press Enter in the About dialog" - rather than
// failing as ambiguous. Still an error if the matches span several windows.
// Keys have to reach whatever actually edits text: a composite like a path chooser
// hands that to a child, which the query resolves to only by accident.
static QWidget *keyEntryWidget(QWidget *widget)
{
    if (QWidget *proxy = widget->focusProxy())
        return keyEntryWidget(proxy);
    if (qobject_cast<QLineEdit *>(widget) || qobject_cast<QAbstractSpinBox *>(widget))
        return widget;
    const QList<QLineEdit *> edits = widget->findChildren<QLineEdit *>();
    return edits.size() == 1 ? edits.first() : widget;
}

static Result<QWidget *> resolveKeyTarget(const WidgetQuery &q)
{
    if (widgetQueryIsEmpty(q)) {
        if (QWidget *focus = QApplication::focusWidget())
            return focus;
        return ResultError(QString("No target widget: give a query or focus one."));
    }
    const QList<QWidget *> all = resolveWidgets(q);
    if (all.isEmpty())
        return ResultError(QString("No widget matched the query."));
    const Result<QList<QWidget *>> matches = applyQueryIndex(all, q);
    if (!matches)
        return ResultError(matches.error());
    if (matches->size() == 1)
        return keyEntryWidget(matches->first());
    QWidgetList windows;
    for (QWidget *w : *matches) {
        if (QWidget *win = w->window(); win && !windows.contains(win))
            windows.append(win);
    }
    if (windows.size() != 1) {
        return ResultError(QString("Query matches %1 widgets across %2 windows; narrow it.")
                               .arg(matches->size())
                               .arg(windows.size()));
    }
    QWidget *window = windows.first();
    return window->focusWidget() ? window->focusWidget() : window;
}

// Items live in a view's model, not in the widget tree, so they need their own
// addressing: the labels leading to a row, joined by " / ". A query names the
// view (the widget query above) and then the item within it.

static QString itemPath(const QModelIndex &index)
{
    QStringList labels;
    for (QModelIndex i = index; i.isValid(); i = i.parent())
        labels.prepend(i.data(Qt::DisplayRole).toString());
    return labels.join(" / ");
}

// Everything currently in the model below parent. Children of a collapsed row
// are included when they exist, but a lazily filled view only creates them on
// expansion - hence ui_set_item_expanded.
static void collectItems(const QAbstractItemModel *model, const QModelIndex &parent,
                         QList<QModelIndex> *out)
{
    if (!model)
        return;
    const int rows = model->rowCount(parent);
    for (int row = 0; row < rows; ++row) {
        const QModelIndex index = model->index(row, 0, parent);
        if (!index.isValid())
            continue;
        out->append(index);
        if (model->hasChildren(index))
            collectItems(model, index, out);
    }
}

// The index of the row's check box. Views often keep it in a column of its own - the
// plugin list has "Name" and a separate "Load" - so the row's own index is only the
// first place to look.
static QModelIndex checkableIndex(const QModelIndex &index)
{
    if (index.flags().testFlag(Qt::ItemIsUserCheckable))
        return index;
    const QAbstractItemModel *model = index.model();
    const QModelIndex parent = index.parent();
    for (int column = 0; column < model->columnCount(parent); ++column) {
        const QModelIndex sibling = model->index(index.row(), column, parent);
        if (sibling.flags().testFlag(Qt::ItemIsUserCheckable))
            return sibling;
    }
    return {};
}

static QJsonObject describeItem(QAbstractItemView *view, const QModelIndex &index)
{
    const auto tree = qobject_cast<QTreeView *>(view);
    const QRect rect = view->visualRect(index);
    const QPoint topLeft = view->viewport()->mapToGlobal(rect.topLeft());
    QJsonObject item{
        {"path", itemPath(index)},
        {"text", index.data(Qt::DisplayRole).toString()},
        {"row", index.row()},
        {"has_children", index.model()->hasChildren(index)},
        {"expanded", tree ? tree->isExpanded(index) : false},
        {"selected", view->selectionModel() && view->selectionModel()->isSelected(index)},
        {"enabled", index.flags().testFlag(Qt::ItemIsEnabled)},
        {"x", topLeft.x()},
        {"y", topLeft.y()},
        {"width", rect.width()},
        {"height", rect.height()}};
    // Only a checkable row reports a state, so its absence says "not checkable"
    // rather than "unchecked".
    if (const QModelIndex checkable = checkableIndex(index); checkable.isValid()) {
        const auto state = checkable.data(Qt::CheckStateRole).value<Qt::CheckState>();
        item.insert("checked", state == Qt::Checked);
        if (state == Qt::PartiallyChecked)
            item.insert("check_state", checkStateName(state));
    }
    return item;
}

static Utils::Result<QAbstractItemView *> resolveSingleView(const WidgetQuery &q)
{
    const Utils::Result<QWidget *> w = resolveSingleWidget(q);
    if (!w)
        return ResultError(w.error());
    if (auto view = qobject_cast<QAbstractItemView *>(*w))
        return view;
    // The view a caller means is often wrapped in a container that carries the
    // stable object name - a dock widget, a search-enabled wrapper. Accept the
    // container as long as it holds exactly one view. A header is part of its
    // view, not a candidate, and hidden ones do not count: a search box brings
    // its completer popup, itself a view, along.
    QList<QAbstractItemView *> inner = (*w)->findChildren<QAbstractItemView *>();
    Utils::erase(inner, [](QAbstractItemView *view) {
        return qobject_cast<QHeaderView *>(view);
    });
    if (!q.includeInvisible)
        Utils::erase(inner, [](QAbstractItemView *view) { return !view->isVisible(); });
    if (inner.size() == 1)
        return inner.first();
    if (inner.size() > 1) {
        return ResultError(QString("%1 holds %2 item views; name one of them.")
                               .arg(describeWidgetShort(*w)).arg(inner.size()));
    }
    return ResultError(
        QString("Widget is not an item view: %1.").arg(describeWidgetShort(*w)));
}

static Utils::Result<Qt::KeyboardModifiers> modifiersFromString(const QString &spec)
{
    static const QMap<QString, Qt::KeyboardModifier> known = {
        {"ctrl", Qt::ControlModifier},
        {"shift", Qt::ShiftModifier},
        {"alt", Qt::AltModifier},
        {"meta", Qt::MetaModifier},
    };
    Qt::KeyboardModifiers result = Qt::NoModifier;
    for (const QString &part : spec.split('+', Qt::SkipEmptyParts)) {
        const auto it = known.constFind(part.trimmed().toLower());
        if (it == known.constEnd()) {
            return ResultError(QString("Unknown modifier \"%1\". Known: [%2].")
                                   .arg(part, QStringList(known.keys()).join(", ")));
        }
        result |= *it;
    }
    return result;
}

struct ModifierKey
{
    Qt::Key key;
    Qt::KeyboardModifier modifier;
};

// The keys a modifier set stands for, in the order a user presses them.
static QList<ModifierKey> modifierKeys(Qt::KeyboardModifiers modifiers)
{
    static const ModifierKey all[] = {
        {Qt::Key_Control, Qt::ControlModifier},
        {Qt::Key_Shift, Qt::ShiftModifier},
        {Qt::Key_Alt, Qt::AltModifier},
        {Qt::Key_Meta, Qt::MetaModifier},
    };
    QList<ModifierKey> keys;
    for (const ModifierKey &candidate : all) {
        if (modifiers & candidate.modifier)
            keys.append(candidate);
    }
    return keys;
}

// Holds the modifier keys down for as long as it lives. Setting them on the
// mouse event alone is not enough: an item view asks QGuiApplication for the
// modifier state when currentChanged() decides whether to keep the selection
// anchor, so without this a shift-click moves the anchor to the clicked row
// and selects only that row. QGuiApplication picks that state up from events
// the window system sent, hence notify() on a spontaneous event rather than
// sendEvent(), which clears the flag.
class HeldModifiers
{
public:
    HeldModifiers(QWidget *target, Qt::KeyboardModifiers modifiers)
        : m_target(target)
        , m_modifiers(modifiers)
    {
        Qt::KeyboardModifiers held = Qt::NoModifier;
        for (const ModifierKey &modifierKey : modifierKeys(m_modifiers)) {
            held |= modifierKey.modifier;
            send(QEvent::KeyPress, modifierKey.key, held);
        }
    }

    ~HeldModifiers()
    {
        const QList<ModifierKey> keys = modifierKeys(m_modifiers);
        Qt::KeyboardModifiers held = m_modifiers;
        for (auto it = keys.crbegin(); it != keys.crend(); ++it) {
            held &= ~it->modifier;
            send(QEvent::KeyRelease, it->key, held);
        }
    }

    HeldModifiers(const HeldModifiers &) = delete;
    HeldModifiers &operator=(const HeldModifiers &) = delete;

private:
    void send(QEvent::Type type, Qt::Key key, Qt::KeyboardModifiers modifiers)
    {
        QKeyEvent event(type, key, modifiers);
        QSpontaneKeyEvent::setSpontaneous(&event);
        QApplication::instance()->notify(m_target, &event);
    }

    QWidget *m_target;
    const Qt::KeyboardModifiers m_modifiers;
};

// An item is named by its full path ("Outgoing / Fix the thing") or, when that
// is unambiguous, by its label alone. More than one match is an error, for the
// same reason an ambiguous widget query is.
static Utils::Result<QModelIndex> resolveSingleItem(QAbstractItemView *view, const QString &item)
{
    QList<QModelIndex> all;
    collectItems(view->model(), view->rootIndex(), &all);
    QList<QModelIndex> matches;
    for (const QModelIndex &index : std::as_const(all)) {
        if (itemPath(index) == item || index.data(Qt::DisplayRole).toString() == item)
            matches.append(index);
    }
    if (matches.isEmpty()) {
        QStringList paths;
        for (const QModelIndex &index : std::as_const(all))
            paths << QString("\"%1\"").arg(itemPath(index));
        if (paths.size() > 20)
            paths = paths.mid(0, 20) << QString("... (%1 in total)").arg(all.size());
        return ResultError(QString("No item \"%1\" in the view. Items: [%2].")
                               .arg(item, paths.join(", ")));
    }
    if (matches.size() > 1) {
        QStringList paths;
        for (const QModelIndex &index : matches)
            paths << QString("\"%1\"").arg(itemPath(index));
        return ResultError(QString("Ambiguous item \"%1\": %2 matches [%3]. Name the full path.")
                               .arg(item)
                               .arg(matches.size())
                               .arg(paths.join(", ")));
    }
    return matches.first();
}

// Prefer the widget's own behaviour over synthesising input: a button's
// click() runs its logic directly, avoiding the popup/dropdown pitfalls of
// posting raw mouse events. Other widgets do get a synthetic left click at
// their centre, delivered in-process so no XTEST or X server round trip is
// needed.
// Pacing for a screen recording.
//
// The tools deliver synthetic events, which is what makes them reliable, but it also
// means nothing moves: text appears at once and no pointer ever travels to what is
// clicked. With a pace set, the pointer glides to its target and text arrives character
// by character, and the wait in between lets the interface repaint, so a capture of a
// driven session looks like someone using it. Off by default.
class DemoPace
{
public:
    int keyDelayMs = 0;
    int pointerPixelsPerSecond = 0;
    int clickHoldMs = 0;

    bool isSet() const
    {
        return keyDelayMs > 0 || pointerPixelsPerSecond > 0 || clickHoldMs > 0;
    }
};

static DemoPace &demoPace()
{
    static DemoPace thePace;
    return thePace;
}

// Waits without freezing what is being recorded.
static void waitPainting(int ms)
{
    if (ms <= 0)
        return;
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
}

static void glidePointerToGlobal(const QPoint &target);

// Where a click reaches the widget. Its centre, except for a check box or radio button
// with no text of its own: laid out in a form it is as wide as the field column, while
// only the indicator reacts, and the centre then lands on nothing.
static QPoint clickPoint(QWidget *w)
{
    QStyle::SubElement indicator = QStyle::SE_CheckBoxIndicator;
    if (qobject_cast<QRadioButton *>(w))
        indicator = QStyle::SE_RadioButtonIndicator;
    else if (!qobject_cast<QCheckBox *>(w))
        return w->rect().center();

    QStyleOptionButton option;
    option.initFrom(w);
    const QRect rect = w->style()->subElementRect(indicator, &option, w);
    return rect.isValid() ? rect.center() : w->rect().center();
}

// Moves the actual pointer, so the recording shows it arrive. It travels at a set
// speed, so that how long it takes follows how far it has to go.
static void glidePointerTo(QWidget *w)
{
    const DemoPace &pace = demoPace();
    if (pace.pointerPixelsPerSecond <= 0)
        return;
    // The same point the click will land on, so the pointer is not seen
    // stopping somewhere the widget does not react.
    glidePointerToGlobal(w->mapToGlobal(clickPoint(w)));
}

static void glidePointerToGlobal(const QPoint &target)
{
    const DemoPace &pace = demoPace();
    if (pace.pointerPixelsPerSecond <= 0)
        return;
    const QPoint start = QCursor::pos();
    const qreal distance = std::hypot(target.x() - start.x(), target.y() - start.y());
    if (distance < 1)
        return;

    const int frameMs = 16; // One step per frame at 60Hz, which any capture can follow.
    const int steps = qMax(1, qRound(distance / pace.pointerPixelsPerSecond * 1000 / frameMs));
    for (int step = 1; step <= steps; ++step) {
        const qreal t = qreal(step) / steps;
        QCursor::setPos(start + (target - start) * t);
        waitPainting(frameMs);
    }
}

// A scroll area never sees a mouse event sent to itself: QAbstractScrollArea handles
// the ones its viewport receives, which is where real input arrives.
static QWidget *mouseTarget(QWidget *w)
{
    if (auto scrollArea = qobject_cast<QAbstractScrollArea *>(w))
        return scrollArea->viewport();
    return w;
}

// Focus on click is QApplication's doing, not the widget's, so a synthetic press
// would leave a line edit unfocused and the next keystroke elsewhere.
static void applyClickFocus(QWidget *w)
{
    for (; w; w = w->parentWidget()) {
        if (w->isEnabled() && (w->focusPolicy() & Qt::ClickFocus)) {
            w->setFocus(Qt::MouseFocusReason);
            return;
        }
        if (w->isWindow())
            return;
    }
}

// Runs the action, and calls onBlocked if it opens a popup or a modal widget and runs
// its event loop, as QMenu::exec() and QDialog::exec() do. The call comes from inside
// that loop, so it is the only chance to act before the loop ends. A handler that
// merely processes events for a while does not count, and neither does a popup or modal
// widget that was already open, or one shown without a loop. ownLoops is the number of
// event loops the action runs itself.
static void runNoticingBlock(
    const std::function<void()> &action,
    const std::function<void()> &onBlocked,
    int ownLoops = 0)
{
    QSet<QWidget *> visibleBefore;
    for (QWidget *window : QApplication::topLevelWidgets()) {
        if (window->isVisible())
            visibleBefore.insert(window);
    }
    const int levelBefore = QThread::currentThread()->loopLevel();
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, [&] {
        const auto isNew = [&visibleBefore](QWidget *window) {
            return window && !visibleBefore.contains(window);
        };
        const bool inItsLoop = QThread::currentThread()->loopLevel() > levelBefore + ownLoops;
        if (inItsLoop
            && (isNew(QApplication::activePopupWidget())
                || isNew(QApplication::activeModalWidget()))) {
            onBlocked();
        } else {
            timer.start(50); // Not 0, which would spin a loop waiting for a process.
        }
    });
    timer.start(0);
    action();
}

// Returns false if the widget went away before the press, so nothing was clicked.
static bool clickWidget(QWidget *w, const std::function<void()> &onBlocked)
{
    const QPointer<QWidget> guard(w);
    glidePointerTo(w);
    if (!guard)
        return false;
    // Deliver the events a real click produces rather than calling click() on a
    // button: a widget is free to act on the mouse itself, and some do - Qt Creator's
    // own buttons emit a separate signal from their mouse handler, so click() leaves
    // them looking pressed while nothing happens.
    applyClickFocus(w);
    QWidget *target = mouseTarget(w);
    const QPoint center = target->mapFrom(w, clickPoint(w));
    const QPointF global = target->mapToGlobal(center);
    QMouseEvent press(
        QEvent::MouseButtonPress, center, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(
        QEvent::MouseButtonRelease, center, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    const QPointer<QWidget> targetGuard(target);
    runNoticingBlock([&] { QApplication::sendEvent(target, &press); }, onBlocked);
    // A press may start a timer that runs a menu, as a QToolButton's delayed popup does.
    const int holdMs = demoPace().clickHoldMs;
    runNoticingBlock([holdMs] { waitPainting(holdMs); }, onBlocked, holdMs > 0 ? 1 : 0);
    if (targetGuard)
        runNoticingBlock([&] { QApplication::sendEvent(target, &release); }, onBlocked);
    return true;
}

// Sends a single mouse press/move/release to a widget at widget-local (x, y).
// Unlike clickWidget these are separate tool calls, so a caller can hold a
// press, do something else (e.g. start a debug session), then move/release -
// which is how a dock-separator drag racing a relayout is reproduced.
static Utils::Result<> sendMouseEventTo(
    QWidget *w,
    const QString &action,
    int x,
    int y,
    Qt::MouseButton held,
    const std::function<void()> &onBlocked)
{
    QWidget *const clicked = w;
    // A scroll area's own children (viewport, header, scroll bars) get the events
    // at their place, which the scroll area itself never sees.
    if (qobject_cast<QAbstractScrollArea *>(w)) {
        if (QWidget *child = w->childAt(x, y))
            w = child;
    }
    const QPoint inTarget = w->mapFrom(clicked, QPoint(x, y));
    x = inTarget.x();
    y = inTarget.y();
    const QPointF local(x, y);
    const QPointF global = w->mapToGlobal(QPoint(x, y));
    QEvent::Type type = QEvent::MouseMove;
    Qt::MouseButton button = Qt::NoButton;
    Qt::MouseButtons buttons = held;
    if (action == "press") {
        type = QEvent::MouseButtonPress;
        button = held;
    } else if (action == "release") {
        type = QEvent::MouseButtonRelease;
        button = held;
        buttons = Qt::NoButton;
    } else if (action == "dblclick") {
        // Qt synthesizes a double click from the timing of two platform clicks, which
        // a synthetic press/release pair never produces, so the whole sequence is sent.
        QMouseEvent press(
            QEvent::MouseButtonPress, local, global, held, held, Qt::NoModifier);
        QMouseEvent release(
            QEvent::MouseButtonRelease, local, global, held, Qt::NoButton, Qt::NoModifier);
        QMouseEvent doubleClick(
            QEvent::MouseButtonDblClick, local, global, held, held, Qt::NoModifier);
        applyClickFocus(w);
        const QPointer<QWidget> guard(w);
        for (QMouseEvent *ev : {&press, &release, &doubleClick, &release}) {
            if (!guard)
                break;
            runNoticingBlock([&] { QApplication::sendEvent(w, ev); }, onBlocked);
        }
        return ResultOk;
    } else if (action == "tooltip") {
        // The window makes the tool tip event out of a pointer resting on the platform
        // window, which a synthetic move never does.
        QHelpEvent help(QEvent::ToolTip, local.toPoint(), global.toPoint());
        runNoticingBlock([&] { QApplication::sendEvent(w, &help); }, onBlocked);
        return ResultOk;
    } else if (action != "move") {
        return ResultError(
            QString("Unknown mouse action \"%1\" (use press, move, release, dblclick or "
                    "tooltip).")
                .arg(action));
    }
    if (type == QEvent::MouseButtonPress)
        applyClickFocus(w);
    const QPointer<QWidget> guard(w);
    QMouseEvent ev(type, local, global, button, buttons, Qt::NoModifier);
    runNoticingBlock([&] { QApplication::sendEvent(w, &ev); }, onBlocked);
    // The window makes the context menu event out of the platform's right click,
    // which a synthetic one never passes through.
    const QEvent::Type menuTrigger = QGuiApplication::styleHints()->contextMenuTrigger()
                                             == Qt::ContextMenuTrigger::Press
                                         ? QEvent::MouseButtonPress
                                         : QEvent::MouseButtonRelease;
    if (guard && button == Qt::RightButton && type == menuTrigger) {
        QContextMenuEvent menu(
            QContextMenuEvent::Mouse, local.toPoint(), global.toPoint(), Qt::NoModifier);
        runNoticingBlock([&] { QApplication::sendEvent(w, &menu); }, onBlocked);
    }
    return ResultOk;
}

// Delivers text as key events so widgets that react to typing (line edits,
// text editors) update as if the user typed. Sent synchronously so the
// widget state is settled before the tool returns.
static void sendKey(
    QWidget *target, Qt::Key key, Qt::KeyboardModifiers modifiers, const QString &text = {})
{
    QKeyEvent press(QEvent::KeyPress, key, modifiers, text);
    QKeyEvent release(QEvent::KeyRelease, key, modifiers, text);
    QApplication::sendEvent(target, &press);
    QApplication::sendEvent(target, &release);
}

// Where select-all plus delete edits text. In an item view those keys act on
// the items instead - Delete in the Breakpoints view deletes the breakpoints.
static bool isTextInput(const QWidget *w)
{
    if (auto combo = qobject_cast<const QComboBox *>(w))
        return combo->isEditable();
    return qobject_cast<const QLineEdit *>(w) || qobject_cast<const QAbstractSpinBox *>(w)
           || qobject_cast<const QTextEdit *>(w) || qobject_cast<const QPlainTextEdit *>(w)
           || qobject_cast<const Utils::PlainTextEdit *>(w);
}

// Empties the widget the way a user would, by selecting everything and deleting it. Line
// edits and the editors all match Ctrl+A against QKeySequence::SelectAll.
static void clearText(QWidget *target)
{
    sendKey(target, Qt::Key_A, Qt::ControlModifier, "a");
    sendKey(target, Qt::Key_Delete, Qt::NoModifier);
}

static void typeText(QWidget *target, const QString &text)
{
    for (const QChar &ch : text) {
        QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(ch));
        QKeyEvent release(QEvent::KeyRelease, 0, Qt::NoModifier, QString(ch));
        QApplication::sendEvent(target, &press);
        QApplication::sendEvent(target, &release);
        waitPainting(demoPace().keyDelayMs);
    }
}

// Keeps only the last maxLines lines of text (all of it when maxLines <= 0),
// so a caller reading a large output pane can ask for just the recent tail.
static QString lastLines(const QString &text, int maxLines)
{
    if (maxLines <= 0)
        return text;
    const QStringList lines = text.split('\n');
    if (lines.size() <= maxLines)
        return text;
    return QStringList(lines.mid(lines.size() - maxLines)).join('\n');
}

// QMessageBox popups (QMessageBox::warning/question/..., or a non-modal box shown
// via new QMessageBox(...) + show()) do not reach the log or message panes, so a
// headless client cannot otherwise see them. Record each one as it is shown, via
// an application-wide event filter, so ui_get_message_boxes can report it.
static QString messageBoxIconName(QMessageBox::Icon icon)
{
    switch (icon) {
    case QMessageBox::NoIcon: return "none";
    case QMessageBox::Information: return "information";
    case QMessageBox::Warning: return "warning";
    case QMessageBox::Critical: return "critical";
    case QMessageBox::Question: return "question";
    }
    return "none";
}

class MessageBoxCapture : public QObject
{
public:
    static MessageBoxCapture &instance()
    {
        static MessageBoxCapture theCapture;
        return theCapture;
    }

    class Entry
    {
    public:
        QPointer<QMessageBox> box;
        qint64 timestamp = 0;
        QString title;
        QString text;
        QString informativeText;
        QString icon;
        QStringList buttons;
        bool modal = false;
    };

    QList<Entry> entries;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Show) {
            if (auto *box = qobject_cast<QMessageBox *>(watched)) {
                Entry entry;
                entry.box = box;
                entry.timestamp = QDateTime::currentMSecsSinceEpoch();
                entry.title = box->windowTitle();
                entry.text = box->text();
                entry.informativeText = box->informativeText();
                entry.icon = messageBoxIconName(box->icon());
                const QList<QAbstractButton *> buttons = box->buttons();
                for (const QAbstractButton *button : buttons)
                    entry.buttons << button->text();
                entry.modal = box->isModal();
                entries.append(entry);
                static constexpr int maxEntries = 100; // bound the buffer
                if (entries.size() > maxEntries)
                    entries.removeFirst();
            }
        }
        return QObject::eventFilter(watched, event);
    }
};

// Button text with the mnemonic "&" removed and case folded, for matching.
static QString normalizedButtonText(const QString &text)
{
    QString result = text;
    result.remove('&');
    return result.trimmed().toLower();
}

// The untranslated name of a standard button ("yes", "no", "ok", ...). Matching
// on the visible text alone only works in an English UI: a translated box offers
// "Ja"/"Nein", which no caller naming the button in English would hit.
static QString standardButtonName(QMessageBox *box, QAbstractButton *button)
{
    const QMessageBox::StandardButton standard = box->standardButton(button);
    if (standard == QMessageBox::NoButton)
        return {};
    const char *key = QMetaEnum::fromType<QMessageBox::StandardButton>().valueToKey(standard);
    return key ? QString::fromLatin1(key).toLower() : QString();
}

// The message box to act on: the active modal one, else the most recently shown
// box that is still visible.
static QMessageBox *currentMessageBox()
{
    if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
        return box;
    const QList<MessageBoxCapture::Entry> &entries = MessageBoxCapture::instance().entries;
    for (auto it = entries.crbegin(); it != entries.crend(); ++it) {
        if (!it->box.isNull() && it->box->isVisible())
            return it->box;
    }
    return nullptr;
}

void McpCommands::registerCommands()
{
    using namespace Mcp::Schema;
    using ExtensionSystem::PluginManager;
    using ExtensionSystem::PluginSpec;

    static McpCommands commands;

    qApp->installEventFilter(&MessageBoxCapture::instance());

    using SimplifiedCallback = std::function<QJsonObject(const QJsonObject &)>;

    static const auto wrap = [](const SimplifiedCallback &cb) {
        return [cb](const CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            return CallToolResult{}.structuredContent(cb(params.argumentsAsObject())).isError(false);
        };
    };

    using Callback = std::function<void(const QJsonObject &response)>;
    using SimplifiedAsyncCallback = std::function<void(const QJsonObject &, const Callback &)>;
    static const auto wrapAsync =
        [](SimplifiedAsyncCallback asyncFunc) -> Mcp::Server::ToolInterfaceCallback {
        return [asyncFunc](
                   const Schema::CallToolRequestParams &params,
                   const ToolInterface &toolInterface) -> Utils::Result<> {
            asyncFunc(params.argumentsAsObject(), [toolInterface](QJsonObject result) {
                toolInterface.finish(CallToolResult{}.isError(false).structuredContent(result));
            });
            return ResultOk;
        };
    };

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_get_message_boxes")
            .title("Get message box popups")
            .description(
                "Returns the QMessageBox popups (warnings, errors, questions, ...) shown since "
                "startup, including transient or non-modal ones that never reach the log or "
                "message panes. Each entry has the title, text, informative_text, icon, buttons, "
                "modality, and openness. Pass open_only=true to get "
                "only the currently-visible ones.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}.addProperty(
                    "open_only",
                    QJsonObject{
                        {"type", "boolean"},
                        {"default", false},
                        {"description", "Only return message boxes that are still open."}}))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("message_boxes", QJsonObject{{"type", "array"}})
                    .addRequired("message_boxes")),
        wrap([](const QJsonObject &args) {
            const bool openOnly = args.value("open_only").toBool(false);
            QJsonArray boxes;
            for (const MessageBoxCapture::Entry &entry :
                 std::as_const(MessageBoxCapture::instance().entries)) {
                const bool open = !entry.box.isNull() && entry.box->isVisible();
                if (openOnly && !open)
                    continue;
                boxes.append(QJsonObject{
                    {"title", entry.title},
                    {"text", entry.text},
                    {"informative_text", entry.informativeText},
                    {"icon", entry.icon},
                    {"buttons", QJsonArray::fromStringList(entry.buttons)},
                    {"modal", entry.modal},
                    {"open", open},
                    {"timestamp", entry.timestamp}});
            }
            return QJsonObject{{"message_boxes", boxes}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_answer_message_box")
            .title("Answer a message box")
            .description(
                "Clicks a button on the currently-open message box - the active modal one, or the "
                "most recently shown box still visible - to dismiss it. The button is matched by "
                "its text with the mnemonic '&' and case ignored, or by the untranslated "
                "standard-button name, so \"Yes\", \"No\", \"Ok\", \"Cancel\" work whatever the UI "
                "language. See ui_get_message_boxes for the available buttons. Returns an error "
                "(with available_buttons) if there is no open box or no match.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "button",
                        QJsonObject{
                            {"type", "string"},
                            {"description",
                             "Text of the button to click (mnemonic '&' and case ignored)."}})
                    .addRequired("button"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addProperty("clicked", QJsonObject{{"type", "string"}})
                    .addProperty("error", QJsonObject{{"type", "string"}})
                    .addProperty("available_buttons", QJsonObject{{"type", "array"}})
                    .addRequired("success")),
        wrap([](const QJsonObject &args) -> QJsonObject {
            QMessageBox *box = currentMessageBox();
            if (!box)
                return {{"success", false}, {"error", "No open message box."}};
            const QString want = normalizedButtonText(args.value("button").toString());
            QJsonArray available;
            const QList<QAbstractButton *> buttons = box->buttons();
            for (QAbstractButton *button : buttons) {
                available.append(button->text());
                if (normalizedButtonText(button->text()) == want
                    || standardButtonName(box, button) == want) {
                    const QString clicked = button->text();
                    button->click();
                    return {{"success", true}, {"clicked", clicked}};
                }
            }
            return {{"success", false},
                    {"error", QString("No button matching \"%1\".")
                                  .arg(args.value("button").toString())},
                    {"available_buttons", available}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_activate_mode")
            .title("Activate a mode")
            .description(
                "Switches Qt Creator to a top-level mode (the left mode bar) and returns the "
                "current mode ID. Omit \"mode\" to just query. A mode only activates when it is "
                "available (for example, \"Project\" needs an open project). Common IDs: "
                "\"Welcome\", \"Edit\", \"Design\", \"Project\" (the Projects/build-run-settings "
                "mode), \"Mode.Debug\", \"Help\".")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}.addProperty(
                    "mode",
                    QJsonObject{
                        {"type", "string"},
                        {"description", "Mode ID to activate (optional, omit to just query)."}}))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addProperty("current_mode", QJsonObject{{"type", "string"}})
                    .addRequired("current_mode")),
        wrap([](const QJsonObject &args) -> QJsonObject {
            const QString requested = args.value("mode").toString();
            bool success = true;
            if (!requested.isEmpty()) {
                Core::ModeManager::activateMode(Utils::Id::fromString(requested));
                success = Core::ModeManager::currentModeId() == Utils::Id::fromString(requested);
            }
            return {{"success", success},
                    {"current_mode", Core::ModeManager::currentModeId().toString()}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_open")
            .title("Open a file in Qt Creator")
            .description("Opens a file in Qt Creator, optionally jumping to a specific line and column.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Absolute path of the file to open."}})
                    .addProperty(
                        "line",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "1-based line number to jump to (optional)."}})
                    .addProperty(
                        "column",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "1-based column number to jump to (optional, requires line)."}})
                    .addRequired("path"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addRequired("success")),
        wrap([](const QJsonObject &p) {
            const QString path = p.value("path").toString();
            const int line = p.value("line").toInt(0);
            const int column = p.value("column").toInt(0);
            bool ok = commands.openFile(path, line, column);
            return QJsonObject{{"success", ok}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("fs_read_text")
            .title("file plain text")
            .description(
                "Returns the content of the file as plain text. Optionally restrict to a line "
                "range with start_line/end_line (1-based, inclusive). For binary content use "
                "fs_read_bytes instead. Local and remote files are both supported through Qt "
                "Creator URL-like paths such as ssh://user@host/path or docker://id/path. Remote "
                "access is transparent.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description",
                             "Path of the file. May be a local path or a remote URL-like path "
                             "(ssh://user@host/path, docker://id/path)."}})
                    .addProperty(
                        "start_line",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "First line to return, 1-based inclusive (optional)."}})
                    .addProperty(
                        "end_line",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "Last line to return, 1-based inclusive (optional)."}})
                    .addRequired("path"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("text", QJsonObject{{"type", "string"}})
                    .addRequired("text")),
        wrap([](const QJsonObject &p) {
            const QString path = p.value("path").toString();
            const int startLine = p.value("start_line").toInt(0);
            const int endLine = p.value("end_line").toInt(0);
            const QString text = commands.getFilePlainText(path, startLine, endLine);
            return QJsonObject{{"text", text}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("fs_write_text")
            .title("Overwrite the contents of a text file")
            .description(
                "Overwrites the file's text content with the provided string. "
                "Behavior depends on whether the file is currently open in a Qt "
                "Creator editor:\n"
                "  - Not open: writes directly to disk.\n"
                "  - Open with an unchanged buffer: updates the editor's in-memory "
                "    buffer (visible to the user immediately). The change is not "
                "    persisted to disk until editor_save is called.\n"
                "  - Open with unsaved changes: refused with reason "
                "    'file_open_with_unsaved_changes' to avoid silently "
                "    overwriting the user's edits. Caller should ask the user to "
                "    save (or call editor_save) and retry.\n"
                "For binary content use fs_write_bytes instead. Also supports files "
                "on remote devices with URIs like docker://... or ssh:// and others.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Absolute path of the file."}})
                    .addProperty(
                        "plain_text",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Text to write into the file."}})
                    .addRequired("path")
                    .addRequired("plain_text"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addProperty(
                        "reason",
                        QJsonObject{
                            {"type", "string"},
                            {"enum",
                             QJsonArray{"ok_buffer_updated", "ok_disk_write",
                                        "empty_path", "file_not_found",
                                        "file_open_with_unsaved_changes",
                                        "not_text_file", "write_failed"}},
                            {"description",
                             "Outcome category. Success values: "
                             "'ok_buffer_updated' (file open, buffer overwritten "
                             "- call editor_save to persist) or 'ok_disk_write' "
                             "(file not open, written to disk). Failure values "
                             "explain why the write was refused or failed."}})
                    .addProperty(
                        "message",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Human-readable detail for the reason."}})
                    .addRequired("success")
                    .addRequired("reason")
                    .addRequired("message")),
        wrap([](const QJsonObject &p) {
            const QString path = p.value("path").toString();
            const QString text = p.value("plain_text").toString();
            return commands.setFilePlainText(path, text);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("fs_read_bytes")
            .title("Read raw bytes from a file")
            .description(
                "Reads raw file contents and returns them base64-encoded - use this for binary "
                "files. For text use fs_read_text. Optionally restrict to a byte range with "
                "offset/length. Local and remote files are both supported through Qt Creator "
                "URL-like paths such as ssh://user@host/path or docker://id/path. Remote access is "
                "transparent. 'reason' distinguishes an empty directory from one that could not be "
                "read: device_unavailable, not_found, not_a_directory.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Path of the file (local or remote URL-like path)."}})
                    .addProperty(
                        "offset",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "Byte offset to start reading from (optional)."}})
                    .addProperty(
                        "length",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "Maximum number of bytes to read (optional)."}})
                    .addRequired("path"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addProperty("base64", QJsonObject{{"type", "string"}})
                    .addProperty("size", QJsonObject{{"type", "integer"}})
                    .addProperty("error", QJsonObject{{"type", "string"}})
                    .addRequired("success")),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            const QString path = p.value("path").toString();
            const qint64 offset = qint64(p.value("offset").toDouble(0));
            const qint64 length = qint64(p.value("length").toDouble(-1));
            runFileOpOffThread(
                [path, offset, length]() -> QJsonObject {
                    const Utils::Result<QByteArray> contents
                        = urlishToFilePath(path).fileContents(length, offset);
                    if (!contents)
                        return QJsonObject{{"success", false}, {"error", contents.error()}};
                    return QJsonObject{
                        {"success", true},
                        {"base64", QString::fromLatin1(contents->toBase64())},
                        {"size", double(contents->size())},
                    };
                },
                callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("fs_write_bytes")
            .title("Write raw bytes to a file")
            .description(
                "Writes base64-decoded raw bytes to a file, creating or overwriting it - use this "
                "for binary files. For text use fs_write_text. This writes directly to disk and "
                "does not route through the editor. Local and remote files are both supported "
                "through Qt Creator URL-like paths such as ssh://user@host/path or "
                "docker://id/path.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Path of the file (local or remote URL-like path)."}})
                    .addProperty(
                        "base64",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Raw bytes to write, base64-encoded."}})
                    .addRequired("path")
                    .addRequired("base64"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addProperty(
                        "reason",
                        QJsonObject{
                            {"type", "string"},
                            {"enum", QJsonArray{"ok_disk_write", "empty_path", "write_failed"}}})
                    .addProperty("message", QJsonObject{{"type", "string"}})
                    .addRequired("success")),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            const QString path = p.value("path").toString();
            const QString base64 = p.value("base64").toString();
            runFileOpOffThread(
                [path, base64]() -> QJsonObject {
                    return commands.writeFileContentsBase64(path, base64);
                },
                callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("fs_list_directory")
            .title("List a directory")
            .description(
                "Lists directory entries using Utils::FilePath, with name, path, type, size, "
                "modification time and executable bit. Optionally filter by glob name patterns and "
                "recurse. Local and remote directories are both supported through Qt Creator "
                "URL-like paths such as ssh://user@host/path or docker://id/path. Remote access is "
                "transparent.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Path of the directory (local or remote URL-like path)."}})
                    .addProperty(
                        "name_filters",
                        QJsonObject{
                            {"type", "array"},
                            {"items", QJsonObject{{"type", "string"}}},
                            {"description",
                             "Glob patterns to match, such as ['*.txt'] (optional)."}})
                    .addProperty(
                        "recursive",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Recurse into subdirectories (optional)."}})
                    .addRequired("path"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("entries", QJsonObject{{"type", "array"}})
                    .addProperty("reason", QJsonObject{{"type", "string"}})
                    .addProperty("message", QJsonObject{{"type", "string"}})
                    .addRequired("entries")),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            const QString path = p.value("path").toString();
            QStringList nameFilters;
            for (const QJsonValue &v : p.value("name_filters").toArray())
                nameFilters.append(v.toString());
            const bool recursive = p.value("recursive").toBool(false);
            runFileOpOffThread(
                [path, nameFilters, recursive]() -> QJsonObject {
                    const FilePath dir = urlishToFilePath(path);
                    // An empty directory, a wrong path and a device that is
                    // not configured or not reachable all yield no entries, so
                    // say which it was: a caller that cannot tell them apart
                    // reads "cannot look" as "nothing there".
                    if (const Utils::Result<> access = dir.checkDeviceAccess(); !access) {
                        return QJsonObject{{"entries", QJsonArray{}},
                                           {"reason", "device_unavailable"},
                                           {"message", access.error()}};
                    }
                    if (!dir.exists()) {
                        return QJsonObject{{"entries", QJsonArray{}},
                                           {"reason", "not_found"},
                                           {"message", QString("No such directory: %1.")
                                                           .arg(dir.toUserOutput())}};
                    }
                    if (!dir.isDir()) {
                        return QJsonObject{{"entries", QJsonArray{}},
                                           {"reason", "not_a_directory"},
                                           {"message", QString("Not a directory: %1.")
                                                           .arg(dir.toUserOutput())}};
                    }
                    const FileFilter filter(
                        nameFilters,
                        DirFilterFlag::AllEntries | DirFilterFlag::NoDotAndDotDot,
                        recursive ? DirIteratorFlag::Subdirectories
                                  : DirIteratorFlag::NoIteratorFlags);
                    QJsonArray entries;
                    for (const FilePath &entry : dir.dirEntries(filter)) {
                        const FilePathInfo info = entry.filePathInfo();
                        entries.append(QJsonObject{
                            {"name", entry.fileName()},
                            {"path", entry.toUrlishString()},
                            {"isDir", bool(info.fileFlags & FilePathInfo::DirectoryType)},
                            {"size", double(info.fileSize)},
                            {"lastModified", info.lastModified.toString(Qt::ISODate)},
                            {"isExecutable", bool(info.fileFlags & FilePathInfo::ExeOwnerPerm)},
                        });
                    }
                    return QJsonObject{{"entries", entries}, {"reason", "ok"}};
                },
                callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("fs_get_info")
            .title("Get metadata for a path")
            .description(
                "Returns metadata for a path using Utils::FilePath: existence, type, size, "
                "modification time, executable bit and permissions. Local and remote paths are "
                "both supported through Qt Creator URL-like paths such as ssh://user@host/path or "
                "docker://id/path. Remote access is transparent.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Path to inspect (local or remote URL-like path)."}})
                    .addRequired("path"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("exists", QJsonObject{{"type", "boolean"}})
                    .addRequired("exists")),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            const QString path = p.value("path").toString();
            runFileOpOffThread(
                [path]() -> QJsonObject {
                    const FilePath fp = urlishToFilePath(path);
                    const FilePathInfo info = fp.filePathInfo();
                    const bool exists = bool(info.fileFlags & FilePathInfo::ExistsFlag);
                    return QJsonObject{
                        {"exists", exists},
                        {"isFile", bool(info.fileFlags & FilePathInfo::FileType)},
                        {"isDir", bool(info.fileFlags & FilePathInfo::DirectoryType)},
                        {"size", double(info.fileSize)},
                        {"lastModified", info.lastModified.toString(Qt::ISODate)},
                        {"isExecutable", bool(info.fileFlags & FilePathInfo::ExeOwnerPerm)},
                        {"permissions", int(info.fileFlags & FilePathInfo::PermsMask)},
                    };
                },
                callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("fs_make_directory")
            .title("Create a directory")
            .description(
                "Creates a directory and any missing parents with "
                "Utils::FilePath::ensureWritableDir(). Local and remote paths are both supported "
                "through Qt Creator URL-like paths such as ssh://user@host/path or "
                "docker://id/path.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description",
                             "Path of the directory to create (local or remote URL-like path)."}})
                    .addRequired("path"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addProperty("error", QJsonObject{{"type", "string"}})
                    .addRequired("success")),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            const QString path = p.value("path").toString();
            runFileOpOffThread(
                [path]() -> QJsonObject {
                    const Utils::Result<> res = urlishToFilePath(path).ensureWritableDir();
                    if (!res)
                        return QJsonObject{{"success", false}, {"error", res.error()}};
                    return QJsonObject{{"success", true}};
                },
                callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("fs_remove")
            .title("Remove a file or directory")
            .description(
                "Removes a file, or a directory when 'recursive' is true, with "
                "Utils::FilePath::removeFile() / removeRecursively(). Local and remote paths are "
                "both supported through Qt Creator URL-like paths such as ssh://user@host/path or "
                "docker://id/path.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Path to remove (local or remote URL-like path)."}})
                    .addProperty(
                        "recursive",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Remove directories and their contents (optional)."}})
                    .addRequired("path"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addProperty("error", QJsonObject{{"type", "string"}})
                    .addRequired("success")),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            const QString path = p.value("path").toString();
            const bool recursive = p.value("recursive").toBool(false);
            runFileOpOffThread(
                [path, recursive]() -> QJsonObject {
                    const FilePath fp = urlishToFilePath(path);
                    const Utils::Result<> res = recursive ? fp.removeRecursively() : fp.removeFile();
                    if (!res)
                        return QJsonObject{{"success", false}, {"error", res.error()}};
                    return QJsonObject{{"success", true}};
                },
                callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_save")
            .title("Save a file in Qt Creator")
            .description("Saves a file in Qt Creator.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Absolute path of the file to save."}})
                    .addRequired("path"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addRequired("success")),
        wrap([](const QJsonObject &p) {
            const QString path = p.value("path").toString();
            bool ok = commands.saveFile(path);
            return QJsonObject{{"success", ok}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_close")
            .title("Close a file in Qt Creator")
            .description("Closes a file in Qt Creator.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Absolute path of the file to close."}})
                    .addRequired("path"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addRequired("success")),
        wrap([](const QJsonObject &p) {
            const QString path = p.value("path").toString();
            bool ok = commands.closeFile(path);
            return QJsonObject{{"success", ok}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("search_file")
            .title("Search for pattern in a single file")
            .description(
                "Searches for a text pattern in a single file and returns all matches with "
                "line, column, and matched text.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Absolute path of the file to search."}})
                    .addProperty(
                        "pattern",
                        QJsonObject{{"type", "string"}, {"description", "Text pattern to search for."}})
                    .addProperty(
                        "regex",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Whether the pattern is a regular expression."}})
                    .addProperty(
                        "case_sensitive",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Whether the search should be case sensitive."}})
                    .addRequired("path")
                    .addRequired("pattern"))
            .outputSchema(McpCommands::searchResultsSchema()),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            const QString path = p.value("path").toString();
            const QString pattern = p.value("pattern").toString();
            const bool isRegex = p.value("regex").toBool(false);
            const bool caseSensitive = p.value("case_sensitive").toBool(false);
            commands.searchInFile(path, pattern, isRegex, caseSensitive, callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("search_directory")
            .title("Search for pattern in a directory")
            .description(
                "Searches for a text pattern recursively in all files within a directory "
                "and returns all matches.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "directory",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Absolute path of the directory to search in."}})
                    .addProperty(
                        "pattern",
                        QJsonObject{{"type", "string"}, {"description", "Text pattern to search for."}})
                    .addProperty(
                        "regex",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Whether the pattern is a regular expression."}})
                    .addProperty(
                        "case_sensitive",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Whether the search should be case sensitive."}})
                    .addRequired("directory")
                    .addRequired("pattern"))
            .outputSchema(McpCommands::searchResultsSchema()),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            const QString directory = p.value("directory").toString();
            const QString pattern = p.value("pattern").toString();
            const bool isRegex = p.value("regex").toBool(false);
            const bool caseSensitive = p.value("case_sensitive").toBool(false);
            commands.searchInDirectory(directory, pattern, isRegex, caseSensitive, callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("fs_replace_in_file")
            .title("Replace pattern in a single file")
            .description(
                "Replaces all matches of a text pattern in a single file with replacement text.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Absolute path of the file to modify."}})
                    .addProperty(
                        "pattern",
                        QJsonObject{{"type", "string"}, {"description", "Text pattern to search for."}})
                    .addProperty(
                        "replacement",
                        QJsonObject{{"type", "string"}, {"description", "Replacement text."}})
                    .addProperty(
                        "regex",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Whether the pattern is a regular expression."}})
                    .addProperty(
                        "case_sensitive",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Whether the search should be case sensitive."}})
                    .addRequired("path")
                    .addRequired("pattern")
                    .addRequired("replacement"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("ok", QJsonObject{{"type", "boolean"}})
                    .addRequired("ok")),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            const QString path = p.value("path").toString();
            const QString pattern = p.value("pattern").toString();
            const QString replacement = p.value("replacement").toString();
            const bool isRegex = p.value("regex").toBool(false);
            const bool caseSensitive = p.value("case_sensitive").toBool(false);
            commands.replaceInFile(path, pattern, replacement, isRegex, caseSensitive, callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("fs_replace_in_directory")
            .title("Replace pattern in a directory")
            .description(
                "Replaces all matches of a text pattern recursively in all files within "
                "a directory with replacement text.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "directory",
                        QJsonObject{
                            {"type", "string"},
                            {"format", "uri"},
                            {"description", "Absolute path of the directory to search in."}})
                    .addProperty(
                        "pattern",
                        QJsonObject{{"type", "string"}, {"description", "Text pattern to search for."}})
                    .addProperty(
                        "replacement",
                        QJsonObject{{"type", "string"}, {"description", "Replacement text."}})
                    .addProperty(
                        "regex",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Whether the pattern is a regular expression."}})
                    .addProperty(
                        "case_sensitive",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Whether the search should be case sensitive."}})
                    .addRequired("directory")
                    .addRequired("pattern")
                    .addRequired("replacement"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("ok", QJsonObject{{"type", "boolean"}})
                    .addRequired("ok")),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            const QString directory = p.value("directory").toString();
            const QString pattern = p.value("pattern").toString();
            const QString replacement = p.value("replacement").toString();
            const bool isRegex = p.value("regex").toBool(false);
            const bool caseSensitive = p.value("case_sensitive").toBool(false);
            commands.replaceInDirectory(
                directory, pattern, replacement, isRegex, caseSensitive, callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_list_open")
            .title("List currently open files")
            .description(
                "Lists currently open files. \"editors\" additionally reports, per open editor, "
                "the editor factory id, the document mime type, the editor widget class and "
                "where the text cursor is, so which editor a file was opened in and where it "
                "looks are both assertable.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty(
                        "open_files",
                        QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}})
                    .addProperty("editors", QJsonObject{{"type", "array"}})
                    .addRequired("open_files")),
        wrap([](const QJsonObject &) {
            const QStringList files = commands.listOpenFiles();
            QJsonArray arr;
            for (const QString &f : files)
                arr.append(f);
            QJsonArray editors;
            for (Core::IDocument *doc : Core::DocumentModel::openedDocuments()) {
                for (Core::IEditor *editor : Core::DocumentModel::editorsForDocument(doc)) {
                    editors.append(QJsonObject{
                        {"path", doc->filePath().toUserOutput()},
                        {"editor_id", doc->id().toString()},
                        {"mime_type", doc->mimeType()},
                        {"line", editor->currentLine()},
                        {"column", editor->currentColumn()},
                        {"widget_class",
                         QString::fromLatin1(editor->widget()->metaObject()->className())}});
                }
            }
            return QJsonObject{{"open_files", arr}, {"editors", editors}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_list_visible")
            .title("List currently visible files")
            .description("Lists all files that are currently visible to the user in an editor.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty(
                        "visible_files",
                        QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}})
                    .addRequired("visible_files")),
        wrap([](const QJsonObject &) {
            const QStringList files = commands.listVisibleFiles();
            QJsonArray arr;
            for (const QString &f : files)
                arr.append(f);
            return QJsonObject{{"visible_files", arr}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("session_list")
            .title("List available sessions")
            .description("Lists available sessions.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty(
                        "sessions",
                        QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}})
                    .addRequired("sessions")),
        wrap([](const QJsonObject &) {
            const QStringList sessions = commands.listSessions();
            QJsonArray arr;
            for (const QString &s : sessions)
                arr.append(s);
            return QJsonObject{{"sessions", arr}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("session_load")
            .title("Load a specific session")
            .description("Loads a specific session.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "session_name",
                        QJsonObject{
                            {"type", "string"}, {"description", "Name of the session to load."}})
                    .addRequired("session_name"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addRequired("success")),
        wrap([](const QJsonObject &p) {
            const QString name = p.value("session_name").toString();
            bool ok = commands.loadSession(name);
            return QJsonObject{{"success", ok}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("app_quit")
            .title("Quit Qt Creator")
            .description("Quits Qt Creator.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addRequired("success")),
        wrap([](const QJsonObject &) {
            bool ok = commands.quit();
            return QJsonObject{{"success", ok}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("session_get_current")
            .title("Get the currently active session")
            .description("Gets the currently active session.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("session", QJsonObject{{"type", "string"}})
                    .addRequired("session")),
        wrap([](const QJsonObject &) {
            QString sess = commands.getCurrentSession();
            return QJsonObject{{"session", sess}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("session_save")
            .title("Save the current session")
            .description("Saves the current session.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addRequired("success")),
        wrap([](const QJsonObject &) {
            bool ok = commands.saveSession();
            return QJsonObject{{"success", ok}};
        }));

    ToolRegistry::registerTool(
        Tool()
            .name("process_run")
            .title("Execute a command")
            .description(
                "Executes the command and returns the exit code as well as standard output and "
                "error.")
            .inputSchema(
                Tool::InputSchema()
                    .addRequired("command")
                    .addProperty(
                        "command",
                        QJsonObject{{"type", "string"}, {"description", "Command to execute."}})
                    .addProperty(
                        "arguments",
                        QJsonObject{
                            {"type", "string"}, {"description", "Arguments passed to the command."}})
                    .addProperty(
                        "working_dir",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Directory in which the command is executed."}}))
            .outputSchema(
                Tool::OutputSchema()
                    .addRequired("exit_code")
                    .addProperty(
                        "exit_code",
                        QJsonObject{{"type", "integer"}, {"description", "Exit code of the command."}})
                    .addProperty(
                        "exit_message",
                        QJsonObject{
                            {"type", "string"},
                            {"description",
                             "Verbose exit message of the command, useful for error reporting."}})
                    .addProperty(
                        "stdout",
                        QJsonObject{
                            {"type", "string"}, {"description", "Standard output of the command."}})
                    .addProperty(
                        "stderr",
                        QJsonObject{
                            {"type", "string"}, {"description", "Standard error of the command."}})),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            commands.executeCommand(
                p["command"].toString(),
                p["arguments"].toString(),
                p["working_dir"].toString(),
                callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_find_actions")
            .title("Find actions")
            .description("Finds actions matching a query string.")
            .inputSchema(
                Tool::InputSchema{}.addProperty(
                    "query",
                    QJsonObject{
                        {"type", "string"},
                        {"description", "String to search for in action names."}}))
            .outputSchema(
                Tool::OutputSchema{}.addProperty(
                    "actions",
                    QJsonObject{
                        {"type", "array"},
                        {"items",
                         QJsonObject{
                             {"type", "object"},
                             {"properties",
                              QJsonObject{
                                  {"id", QJsonObject{{"type", "string"}}},
                                  {"text", QJsonObject{{"type", "string"}}},
                                  {"description", QJsonObject{{"type", "string"}}},
                                  {"shortcut", QJsonObject{{"type", "string"}}},
                                  {"keys", QJsonObject{{"type", "array"},
                                                       {"items", QJsonObject{
                                                            {"type", "string"}}}}},
                                  {"visible", QJsonObject{{"type", "boolean"}}},
                                  {"enabled", QJsonObject{{"type", "boolean"}}},
                              }},
                             {"required", QJsonArray{"id", "text"}}}},
                        {"description", "List of matching actions."}})),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QString query = params.argumentsAsObject().value("query").toString();
            QList<Core::Command *> matches;
            for (Core::Command *cmd : Core::ActionManager::commands()) {
                const QString text = cmd->action() ? cmd->action()->text() : QString();
                if (text.contains(query, Qt::CaseInsensitive))
                    matches.append(cmd);
            }
            QJsonArray actions;
            for (const auto &m : matches) {
                const QString text = m->action() ? m->action()->text() : QString();
                const QString description = m->description();
                // PortableText, as "shortcut" has it: the native spelling of a
                // sequence is a different string for the same keys. One entry per
                // sequence, because toString() already puts ", " between the steps
                // of a single one.
                QJsonArray keys;
                for (const QKeySequence &sequence : m->keySequences()) {
                    // A command can carry an unset slot beside a real sequence.
                    if (!sequence.isEmpty())
                        keys.append(sequence.toString(QKeySequence::PortableText));
                }
                actions.append(QJsonObject{
                    {"id", m->id().toString()},
                    {"text", text},
                    {"description", description},
                    {"shortcut", m->keySequence().toString(QKeySequence::PortableText)},
                    {"keys", keys},
                    {"visible", m->action() && m->action()->isVisible()},
                    {"enabled", m->action() && m->action()->isEnabled()}});
            }
            return CallToolResult{}.isError(false).structuredContent(
                QJsonObject{{"actions", actions}});
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_call_action")
            .title("Call an action")
            .description("Calls an action by its ID.")
            .inputSchema(
                Tool::InputSchema{}.addProperty(
                    "id",
                    QJsonObject{{"type", "string"}, {"description", "ID of the action to call."}})),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QJsonObject p = params.argumentsAsObject();
            const QString id = p.value("id").toString();
            Core::Command *cmd = Core::ActionManager::command(Id::fromString(id));
            if (!cmd)
                return ResultError(Tr::tr("No action found with ID \"%1\".").arg(id));
            if (!cmd->action())
                return ResultError(Tr::tr("Command \"%1\" has no associated action.").arg(id));
            if (!cmd->action()->isEnabled())
                return ResultError(Tr::tr("Action \"%1\" is disabled.").arg(cmd->action()->text()));

            cmd->action()->trigger();
            return CallToolResult{}.isError(false);
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_create_file")
            .title("Create a new file")
            .description(
                "Creates a new file at the specified path and optionally populates it with text. "
                "Creates parent directories automatically. Fails if the file already exists.")
            .annotations(ToolAnnotations{}.readOnlyHint(false).destructiveHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Absolute path where the file should be created."}})
                    .addProperty(
                        "text",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Optional content to write into the new file."}})
                    .addRequired("path"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addRequired("success")),
        wrap([](const QJsonObject &p) {
            const QString path = p.value("path").toString();
            const QString text = p.value("text").toString();
            bool ok = commands.createNewFile(path, text);
            return QJsonObject{{"success", ok}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("fs_apply_patch")
            .title("Apply a unified diff")
            .description(
                "Applies a unified diff to files on disk using the configured patch command. "
                "Give the diff in \"patch\". \"strip\" is the number of leading path components "
                "to drop from each file in the diff (like patch -p): use 1 for git-style diffs "
                "with a/ and b/ prefixes (the default), 0 for diffs with plain paths. Paths are "
                "resolved against \"working_directory\", which defaults to the startup project's "
                "directory. Set \"revert\" to true to undo the diff instead. On failure nothing "
                "is left half-applied only if the patch command rejects atomically. Check "
                "\"output\" for the tool's own messages (including rejected hunks).")
            .annotations(ToolAnnotations{}.readOnlyHint(false).destructiveHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "patch",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "The unified diff to apply."}})
                    .addProperty(
                        "working_directory",
                        QJsonObject{
                            {"type", "string"},
                            {"description",
                             "Directory the diff paths are relative to. Defaults to the startup "
                             "project's directory."}})
                    .addProperty(
                        "strip",
                        QJsonObject{
                            {"type", "integer"},
                            {"description",
                             "Leading path components to strip (patch -p). Default 1."}})
                    .addProperty(
                        "revert",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Revert the diff instead of applying it."}})
                    .addRequired("patch"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("applied", QJsonObject{{"type", "boolean"}})
                    .addProperty("working_directory", QJsonObject{{"type", "string"}})
                    .addProperty(
                        "files",
                        QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}})
                    .addProperty("output", QJsonObject{{"type", "string"}})
                    .addRequired("applied")),
        wrap([](const QJsonObject &p) {
            const int strip = p.contains("strip") ? p.value("strip").toInt() : 1;
            return commands.applyPatch(
                p.value("patch").toString(),
                p.value("working_directory").toString(),
                strip,
                p.value("revert").toBool());
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_reformat")
            .title("Reformat a file")
            .description(
                "Formats a file with the formatter the user chose for its type in Qt Creator, "
                "such as ClangFormat for C++, qmlformat for QML, or the language server for "
                "languages whose server can format, and saves it, so the result is on disk. "
                "Answers once formatting is done, which can take a while for a language "
                "server. The user's cursor and selection stay as they are. A file that is not "
                "open in Qt Creator is not left open. Fails without changing anything if the "
                "file has unsaved changes in Qt Creator, if it is not writable (reason "
                "\"read_only\") or if saving it fails, and with reason \"format_failed\" if "
                "there is no formatter for the file or the formatter fails.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Absolute path to the file to reformat."}})
                    .addRequired("path"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addProperty(
                        "reason",
                        QJsonObject{
                            {"type", "string"},
                            {"enum",
                             QJsonArray{"ok", "unchanged", "empty_path", "not_found",
                                        "open_failed", "modified", "read_only",
                                        "format_failed", "save_failed"}}})
                    .addProperty("message", QJsonObject{{"type", "string"}})
                    .addProperty(
                        "changed",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Whether formatting changed the text."}})
                    .addRequired("success")
                    .addRequired("reason")
                    .addRequired("changed")),
        wrapAsync([](const QJsonObject &p, const Callback &callback) {
            commands.reformatFile(p.value("path").toString(), callback);
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("plugin_list")
            .title("List the installed plugins")
            .description("Lists all installed plugins together with their current run state and "
                         "whether they can be loaded at runtime without a restart.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty(
                        "plugins",
                        QJsonObject{
                            {"type", "array"},
                            {"items", QJsonObject{{"type", "object"}}},
                            {"description", "The installed plugins."}})
                    .addRequired("plugins")),
        wrap([](const QJsonObject &) {
            QJsonArray plugins;
            for (PluginSpec *spec : PluginManager::plugins()) {
                plugins.append(QJsonObject{
                    {"name", spec->name()},
                    {"version", spec->version()},
                    {"state", pluginStateName(spec->state())},
                    {"running", spec->state() == PluginSpec::Running},
                    {"softLoadable", spec->isEffectivelySoftloadable()}});
            }
            return QJsonObject{{"plugins", plugins}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("plugin_load")
            .title("Load a plugin at runtime")
            .description("Soft-loads a plugin, and its soft-loadable dependencies, into the running "
                         "Qt Creator without a restart. Only works for plugins marked as "
                         "soft-loadable. There is no matching unload.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "name",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Name of the plugin to load, as reported by "
                                            "plugin_list."}})
                    .addRequired("name"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addProperty("state", QJsonObject{{"type", "string"}})
                    .addProperty("message", QJsonObject{{"type", "string"}})
                    .addRequired("success")),
        wrap([](const QJsonObject &p) {
            const QString name = p.value("name").toString();
            PluginSpec *spec = Utils::findOrDefault(PluginManager::plugins(), [&name](PluginSpec *s) {
                return s->name().compare(name, Qt::CaseInsensitive) == 0;
            });
            if (!spec) {
                return QJsonObject{
                    {"success", false}, {"message", QString("No plugin named \"%1\".").arg(name)}};
            }
            if (spec->state() == PluginSpec::Running)
                return QJsonObject{{"success", true}, {"state", pluginStateName(spec->state())}};
            if (!spec->isEffectivelySoftloadable()) {
                return QJsonObject{
                    {"success", false},
                    {"state", pluginStateName(spec->state())},
                    {"message", QString("Plugin \"%1\" is not soft-loadable.").arg(name)}};
            }
            // A plugin is only loaded up to the Loaded state if it is effectively enabled, so
            // enable it first. Unlike the About Plugins dialog, this deliberately does not
            // persist the change via PluginManager::writeSettings(): loading a plugin from an
            // MCP client exercises it in the running session without permanently rewriting the
            // user's plugin configuration. Use plugin_save_settings to make it stick.
            spec->setEnabledBySettings(true);
            PluginManager::loadPluginsAtRuntime({spec});
            return QJsonObject{
                {"success", spec->state() == PluginSpec::Running},
                {"state", pluginStateName(spec->state())}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("plugin_save_settings")
            .title("Persist the enabled plugins")
            .description("Writes the current enabled/disabled state of all plugins to disk so it "
                         "survives a restart. Use after plugin_load to make a runtime-loaded "
                         "plugin load again on the next start.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("success", QJsonObject{{"type", "boolean"}})
                    .addRequired("success")),
        wrap([](const QJsonObject &) {
            PluginManager::writeSettings();
            return QJsonObject{{"success", true}};
        }));

    // Generic access to aspect-backed settings pages (the Preferences dialog).
    const auto findOptionsPage = [](const QString &id) -> Core::IOptionsPage * {
        for (Core::IOptionsPage *p : Core::IOptionsPage::allOptionsPages()) {
            if (p->id().toString() == id)
                return p;
        }
        return nullptr;
    };

    // Resolve a settings "page" id to a live AspectContainer from three sources:
    // an aspect-backed IOptionsPage; the "activeRunConfiguration" anchor (the
    // active project's active run config, whose aspects include e.g. "Run in
    // terminal" and are not reachable as an IOptionsPage); or, in test builds,
    // any registered AspectContainer addressed by its id().
    struct ResolvedSettings
    {
        AspectContainer *container = nullptr;
        QString name;
        QString reason;
    };
    const auto resolveContainer = [findOptionsPage](const QString &id) -> ResolvedSettings {
        if (Core::IOptionsPage *page = findOptionsPage(id)) {
            const std::optional<AspectContainer *> ac = page->aspects();
            if (ac && *ac)
                return {*ac, page->displayName(), "ok"};
            return {nullptr, {}, "not_aspect_backed"};
        }
        if (id == "activeRunConfiguration") {
            using namespace ProjectExplorer;
            if (Project *pr = ProjectManager::startupProject())
                if (Target *t = pr->activeTarget())
                    if (RunConfiguration *rc = t->activeRunConfiguration())
                        return {rc, QString("Active run configuration"), "ok"};
            return {nullptr, {}, "no_active_run_config"};
        }
#ifdef WITH_TESTS
        for (AspectContainer *c : AspectContainer::registeredContainers()) {
            if (!c->id().toString().isEmpty() && c->id().toString() == id)
                return {c, id, "ok"};
        }
#endif
        return {nullptr, {}, "page_not_found"};
    };

    ToolRegistry::registerTool(
        Tool{}
            .name("settings_show_page")
            .title("Open a preferences page")
            .description(
                "Opens Preferences on the given page, so that its widgets can be driven with "
                "ui_find_widgets, ui_click_widget and the item tools. Pages build their widgets "
                "lazily, so a page that has never been shown has none to find. Give the page "
                "id from settings_list_pages, or none to open Preferences where it last was.")
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("page_id",
                                 QJsonObject{{"type", "string"},
                                             {"description",
                                              "Page ID, such as \"Alien.Settings\" (optional)."}}))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("reason", QJsonObject{{"type", "string"}})
                    .addProperty("page", QJsonObject{{"type", "string"}})
                    .addProperty("available_pages", QJsonObject{{"type", "array"}})
                    .addRequired("reason")),
        wrap([](const QJsonObject &p) -> QJsonObject {
            const QString pageId = p.value("page_id").toString();
            QJsonArray available;
            bool known = pageId.isEmpty();
            for (Core::IOptionsPage *page : Core::IOptionsPage::allOptionsPages()) {
                available.append(page->id().toString());
                known = known || page->id().toString() == pageId;
            }
            if (!known) {
                return {{"reason", "page_not_found"},
                        {"available_pages", available},
                        {"message", "Pick one of available_pages as 'page_id'."}};
            }
            Core::ICore::showSettings(Utils::Id::fromString(pageId));
            return {{"reason", "ok"}, {"page", pageId}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("settings_list_pages")
            .title("List aspect-backed settings pages")
            .description(
                "Lists Qt Creator preference pages whose settings are exposed as aspects, "
                "so they can be read with settings_get and changed with settings_set. Pages "
                "with hand-rolled widgets (no aspect container) are omitted. Read-only.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .outputSchema(
                Tool::OutputSchema{}.addProperty("pages", QJsonObject{{"type", "array"}})),
        wrap([](const QJsonObject &) {
            QJsonArray pages;
            for (Core::IOptionsPage *p : Core::IOptionsPage::allOptionsPages()) {
                const std::optional<AspectContainer *> ac = p->aspects();
                if (!ac || !*ac)
                    continue;
                pages.append(QJsonObject{
                    {"id", p->id().toString()},
                    {"displayName", p->displayName()},
                    {"category", p->category().toString()},
                    {"settingCount", int((*ac)->aspects().size())}});
            }
            // Per-instance anchor: the active run configuration's aspects (e.g.
            // "Run in terminal"), which are an AspectContainer but not an
            // IOptionsPage. Addressable as page id "activeRunConfiguration".
            {
                using namespace ProjectExplorer;
                if (Project *pr = ProjectManager::startupProject())
                    if (Target *t = pr->activeTarget())
                        if (RunConfiguration *rc = t->activeRunConfiguration())
                            pages.append(QJsonObject{
                                {"id", "activeRunConfiguration"},
                                {"displayName", "Active run configuration"},
                                {"category", "ProjectExplorer"},
                                {"settingCount", int(rc->aspects().size())}});
            }
            return QJsonObject{{"pages", pages}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("settings_get")
            .title("Read the settings of a settings page")
            .description(
                "Returns the individual settings (aspects) of a preference page: key, "
                "label, current value and default value. Use the page ID from "
                "settings_list_pages. Read-only.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "page",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Settings page ID (see settings_list_pages)."}})
                    .addRequired("page"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("page", QJsonObject{{"type", "string"}})
                    .addProperty("settings", QJsonObject{{"type", "array"}})
                    .addProperty("reason", QJsonObject{{"type", "string"}})
                    .addProperty("message", QJsonObject{{"type", "string"}})),
        wrap([resolveContainer](const QJsonObject &p) -> QJsonObject {
            const ResolvedSettings r = resolveContainer(p.value("page").toString());
            if (!r.container)
                return {{"reason", r.reason},
                        {"message", "No aspect-backed settings for that page id (see "
                                    "settings_list_pages; try \"activeRunConfiguration\")."}};
            QJsonArray settings;
            for (BaseAspect *a : r.container->aspects()) {
                if (a->settingsKey().isEmpty())
                    continue;
                settings.append(QJsonObject{
                    {"key", stringFromKey(a->settingsKey())},
                    {"id", a->id().toString()},
                    {"label", a->labelText()},
                    {"value", QJsonValue::fromVariant(a->variantValue())},
                    {"defaultValue", QJsonValue::fromVariant(a->defaultVariantValue())}});
            }
            return {{"page", r.name},
                    {"settings", settings},
                    {"reason", "ok"},
                    {"message", "ok"}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("settings_set")
            .title("Change a setting on a settings page")
            .description(
                "Sets a single aspect-based setting to a new value and persists it. The "
                "change takes effect immediately (the aspect emits its change signal), so "
                "this is the programmatic equivalent of toggling the setting in the "
                "Preferences dialog. Identify the setting by its 'key' (settingsKey from "
                "settings_get). The value is coerced to the setting's current type.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "page",
                        QJsonObject{{"type", "string"}, {"description", "Settings page ID."}})
                    .addProperty(
                        "key",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "settingsKey of the setting (see settings_get)."}})
                    .addProperty(
                        "value",
                        QJsonObject{
                            {"description",
                             "New value (bool/number/string), coerced to the setting's type."}})
                    .addRequired("page")
                    .addRequired("key")
                    .addRequired("value"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("applied", QJsonObject{{"type", "boolean"}})
                    .addProperty("key", QJsonObject{{"type", "string"}})
                    .addProperty("reason", QJsonObject{{"type", "string"}})
                    .addProperty("message", QJsonObject{{"type", "string"}})),
        wrap([resolveContainer](const QJsonObject &p) -> QJsonObject {
            const ResolvedSettings r = resolveContainer(p.value("page").toString());
            if (!r.container)
                return {{"applied", false},
                        {"reason", r.reason},
                        {"message", "No aspect-backed settings for that page id (see "
                                    "settings_list_pages; try \"activeRunConfiguration\")."}};
            const QString key = p.value("key").toString();
            BaseAspect *target = nullptr;
            for (BaseAspect *a : r.container->aspects()) {
                if (stringFromKey(a->settingsKey()) == key) {
                    target = a;
                    break;
                }
            }
            if (!target)
                return {{"applied", false},
                        {"reason", "key_not_found"},
                        {"message", QString("No setting with key '%1' on this page.").arg(key)}};

            QVariant newValue = p.value("value").toVariant();
            const QVariant cur = target->variantValue();
            if (cur.isValid() && newValue.metaType() != cur.metaType()) {
                if (!newValue.convert(cur.metaType()))
                    return {{"applied", false},
                            {"reason", "type_mismatch"},
                            {"message",
                             QString("Value could not be coerced to the setting's type (%1).")
                                 .arg(QString::fromUtf8(cur.typeName()))}};
            }
            target->setVariantValue(newValue);
            // Applying is what tells the owner to act on the new value, the way clicking
            // "Apply" in the settings page does.
            r.container->apply();
            r.container->writeSettings();
            return {{"applied", true},
                    {"key", key},
                    {"value", QJsonValue::fromVariant(target->variantValue())},
                    {"reason", "ok"},
                    {"message", QString("Set '%1' on page '%2'.").arg(key, r.name)}};
        }));

    // The four query fields shared by every widget-addressing tool. A tool's
    // effective query is the conjunction of the fields the caller provides.
    const auto addWidgetQueryProps = [](Tool::InputSchema schema) {
        return schema
            .addProperty(
                "object_name",
                QJsonObject{
                    {"type", "string"},
                    {"description", "Exact objectName(). The most robust selector: stable "
                                    "across translation and layout changes."}})
            .addProperty(
                "text",
                QJsonObject{
                    {"type", "string"},
                    {"description", "Visible text (button/label/combo/groupbox), or, for an "
                                    "input like a line edit, its buddy label's text. Matched "
                                    "exactly after trimming and stripping '&' accelerators. "
                                    "Readable but translation-sensitive."}})
            .addProperty(
                "class_name",
                QJsonObject{
                    {"type", "string"},
                    {"description", "Meta-object class name, such as \"QPushButton\". Matches the "
                                    "exact class or any subclass (QAbstractButton matches "
                                    "QPushButton)."}})
            .addProperty(
                "window_title",
                QJsonObject{
                    {"type", "string"},
                    {"description", "Restrict to widgets whose top-level window title contains "
                                    "this (case-insensitive), for example, to disambiguate an "
                                    "OK button by its dialog."}})
            .addProperty(
                "include_invisible",
                QJsonObject{
                    {"type", "boolean"},
                    {"description", "Also match hidden widgets (default false)."}})
            .addProperty(
                "index",
                QJsonObject{
                    {"type", "integer"},
                    {"description", "Pick the nth match, 0-based and in on-screen order (top to "
                                    "bottom, then left to right), instead of failing when the "
                                    "query matches several widgets. Listing tools report just "
                                    "that match."}});
    };

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_find_widgets")
            .title("Find widgets in the running UI")
            .description(
                "Resolves a semantic widget query against the live Qt Creator UI by walking "
                "all widgets (including dialogs and popups). Returns every match with its "
                "class, objectName, visible text - an excerpt for a long one, with "
                "text_truncated set - enabled/visible state, checked state where "
                "the widget has one - with the three-way check_state for a tristate check box, "
                "whose \"checked\" is true for the partial state too - geometry in root "
                "coordinates and top-level window ID. This is the addressing layer for "
                "ui_click_widget / ui_type_text / ui_select_combo_item: use it to discover selectors "
                "and to check that a query is unambiguous before acting on it. Read-only.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(addWidgetQueryProps(Tool::InputSchema{}))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("count", QJsonObject{{"type", "integer"}})
                    .addProperty("widgets", QJsonObject{{"type", "array"}})
                    .addProperty("error", QJsonObject{{"type", "string"}})
                    .addRequired("count")
                    .addRequired("widgets")),
        wrap([](const QJsonObject &p) -> QJsonObject {
            const WidgetQuery q = widgetQueryFromJson(p);
            if (widgetQueryIsEmpty(q)) {
                return {{"count", 0},
                        {"widgets", QJsonArray{}},
                        {"error", "Empty widget query; specify at least one of object_name, "
                                  "text, class_name, window_title."}};
            }
            const Utils::Result<QList<QWidget *>> matches = applyQueryIndex(resolveWidgets(q), q);
            if (!matches)
                return {{"count", 0}, {"widgets", QJsonArray{}}, {"error", matches.error()}};
            QJsonArray arr;
            for (QWidget *w : *matches)
                arr.append(describeWidget(w));
            return {{"count", arr.size()}, {"widgets", arr}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_click_widget")
            .title("Click a widget")
            .description(
                "Clicks the single widget matching the query with a synthetic left press and "
                "release, the events a real click produces - a widget is free to act on the "
                "mouse itself, and some do. The click lands on the widget's center, except on a "
                "check box or radio button, where only the indicator reacts to one. The query "
                "must resolve to exactly one visible widget - zero or multiple matches are an "
                "error, so the tool never silently picks a widget. The result describes the "
                "widget as ui_find_widgets does, so a toggle can be told from a miss. A widget "
                "the click destroyed is described as it was before, with \"destroyed\": true. "
                "A click "
                "whose handler runs the event loop of a popup menu or modal dialog "
                "(QMenu::exec(), QDialog::exec()) is answered while that loop runs, with "
                "\"blocking\": true in the result, so the next call can act on it. A popup or "
                "dialog shown without such a loop (a combo box drop-down, QMenu::popup(), "
                "QDialog::open()) gives a plain result.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(addWidgetQueryProps(Tool::InputSchema{})),
        [](const Schema::CallToolRequestParams &params,
           const ToolInterface &toolInterface) -> Utils::Result<> {
            const WidgetQuery q = widgetQueryFromJson(params.argumentsAsObject());
            const Utils::Result<QWidget *> w = resolveSingleWidget(q);
            if (!w)
                return ResultError(w.error());
            if (!(*w)->isEnabled())
                return ResultError(QString("Widget is disabled: %1.").arg(describeWidgetShort(*w)));
            const QPointer<QWidget> widget(*w);
            const QJsonObject before = describeWidget(widget);
            const QString beforeShort = describeWidgetShort(widget);
            const auto answered = std::make_shared<bool>(false);
            const auto answer = [toolInterface, widget, before, answered](bool blocking) {
                if (std::exchange(*answered, true))
                    return;
                QJsonObject result = widget ? describeWidget(widget) : before;
                if (!widget)
                    result.insert("destroyed", true);
                if (blocking)
                    result.insert("blocking", true);
                toolInterface.finish(CallToolResult{}.isError(false).structuredContent(result));
            };
            if (!clickWidget(widget, [answer] { answer(true); })) {
                return ResultError(QString("Widget went away before it could be clicked: %1.")
                                       .arg(beforeShort));
            }
            answer(false);
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_mouse_event")
            .title("Send a single mouse press/move/release/dblclick/tooltip")
            .description(
                "Delivers one mouse press, move, release or double click to the widget matching "
                "the query at widget-local coordinates (x, y). Because press, move and release "
                "are separate calls, a caller can press, do something else, then move and release "
                "- for example, hold a drag on a QMainWindow dock separator across a relayout. A "
                "right button also brings up the context menu, on the press or the release as "
                "the platform does. A double click is sent as the whole press, release, double "
                "click, release sequence: Qt derives it from the timing of two platform clicks, "
                "which synthetic events never produce. A tooltip asks the widget for its tool "
                "tip at the point, as a pointer resting there would. describeWidget in the "
                "result gives the "
                "widget's screen geometry to compute coordinates from. For a scroll area the "
                "event goes to the viewport, header or scroll bar under the point, as a real "
                "one would. An event whose handler runs the event loop of a popup menu or modal "
                "dialog is answered while that loop runs, with \"blocking\": true in the "
                "result, as ui_click_widget does.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty(
                        "action",
                        QJsonObject{
                            {"type", "string"},
                            {"enum",
                             QJsonArray{"press", "move", "release", "dblclick", "tooltip"}},
                            {"description", "Which mouse action to send."}})
                    .addProperty("x", QJsonObject{{"type", "integer"},
                                                  {"description", "Widget-local x."}})
                    .addProperty("y", QJsonObject{{"type", "integer"},
                                                  {"description", "Widget-local y."}})
                    .addProperty(
                        "button",
                        QJsonObject{
                            {"type", "string"},
                            {"enum", QJsonArray{"left", "right", "middle"}},
                            {"description",
                             "The button pressed, released or held while moving (default "
                             "left)."}})
                    .addRequired("action")
                    .addRequired("x")
                    .addRequired("y")),
        [](const Schema::CallToolRequestParams &params,
           const ToolInterface &toolInterface) -> Utils::Result<> {
            const QJsonObject p = params.argumentsAsObject();
            const Utils::Result<QWidget *> w = resolveSingleWidget(widgetQueryFromJson(p));
            if (!w)
                return ResultError(w.error());
            const QString buttonName = p.value("button").toString("left");
            const Qt::MouseButton button = buttonName == "right"    ? Qt::RightButton
                                           : buttonName == "middle" ? Qt::MiddleButton
                                                                    : Qt::LeftButton;
            const QPointer<QWidget> widget(*w);
            const QJsonObject before = describeWidget(widget);
            const auto answered = std::make_shared<bool>(false);
            const auto answer = [toolInterface, widget, before, answered](bool blocking) {
                if (std::exchange(*answered, true))
                    return;
                QJsonObject result = widget ? describeWidget(widget) : before;
                if (!widget)
                    result.insert("destroyed", true);
                if (blocking)
                    result.insert("blocking", true);
                toolInterface.finish(CallToolResult{}.isError(false).structuredContent(result));
            };
            const Utils::Result<> sent = sendMouseEventTo(
                widget,
                p.value("action").toString(),
                p.value("x").toInt(),
                p.value("y").toInt(),
                button,
                [answer] { answer(true); });
            if (!sent)
                return ResultError(sent.error());
            answer(false);
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_select_combo_item")
            .title("Select an item in a combo box")
            .description(
                "Selects an item by its text in the single QComboBox matching the query, as a "
                "user picking it would: the index is set and activated() is emitted, which many "
                "combo boxes act on rather than currentIndexChanged. This avoids the pitfall "
                "that pressing Return on a focused combo box opens its dropdown instead of "
                "choosing. The query must resolve to exactly one QComboBox.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty(
                        "item",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Exact text of the item to select."}})
                    .addRequired("item")),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QJsonObject p = params.argumentsAsObject();
            const Utils::Result<QWidget *> w = resolveSingleWidget(widgetQueryFromJson(p));
            if (!w)
                return ResultError(w.error());
            auto combo = qobject_cast<QComboBox *>(*w);
            if (!combo) {
                return ResultError(
                    QString("Widget is not a QComboBox: %1.").arg(describeWidgetShort(*w)));
            }
            const QString item = p.value("item").toString();
            const int index = combo->findText(item);
            if (index < 0) {
                QStringList items;
                for (int i = 0; i < combo->count(); ++i)
                    items << QString("\"%1\"").arg(combo->itemText(i));
                return ResultError(QString("Combo box has no item \"%1\". Items: [%2].")
                                       .arg(item, items.join(", ")));
            }
            combo->setCurrentIndex(index);
            // Picking an entry also emits activated(), which many combo boxes
            // listen to instead of currentIndexChanged - setCurrentIndex()
            // alone leaves those untouched, and the tool would report success
            // while nothing happened.
            QMetaObject::invokeMethod(combo, "activated", Qt::DirectConnection, Q_ARG(int, index));
            QMetaObject::invokeMethod(combo, "textActivated", Qt::DirectConnection,
                                      Q_ARG(QString, combo->itemText(index)));
            return CallToolResult{}.isError(false).structuredContent(describeWidget(combo));
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_find_items")
            .title("Find items in a view")
            .description(
                "Lists the items of the single item view matching the widget query - a tree, "
                "list or table - with the path of labels leading to each row, its text, whether "
                "it has children, is expanded, selected or enabled, and its geometry in root "
                "coordinates. This is the addressing layer for ui_click_item and "
                "ui_set_item_expanded, and the way to assert what a view actually shows. A view "
                "that fills lazily only has the children of rows that were expanded, so expand "
                "first and look again.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty(
                        "item",
                        QJsonObject{
                            {"type", "string"},
                            {"description",
                             "Only report items whose full path or label is exactly this."}})),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QJsonObject p = params.argumentsAsObject();
            const Utils::Result<QAbstractItemView *> view
                = resolveSingleView(widgetQueryFromJson(p));
            if (!view)
                return ResultError(view.error());
            const QString filter = p.value("item").toString();
            QList<QModelIndex> all;
            collectItems((*view)->model(), (*view)->rootIndex(), &all);
            QJsonArray items;
            for (const QModelIndex &index : std::as_const(all)) {
                if (!filter.isEmpty() && itemPath(index) != filter
                    && index.data(Qt::DisplayRole).toString() != filter) {
                    continue;
                }
                items.append(describeItem(*view, index));
            }
            return CallToolResult{}.isError(false).structuredContent(
                QJsonObject{{"count", items.size()}, {"items", items}});
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_click_item")
            .title("Click an item in a view")
            .description(
                "Clicks one item of the item view matching the widget query, by delivering a "
                "left click at its center, so the view reacts exactly as it would to the user - "
                "selection, activation and any command the item carries. Name the item by its "
                "full path (\"Outgoing / Fix the thing\") or, when unambiguous, by its label. "
                "Zero or multiple matches are an error.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty(
                        "item",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Full path or label of the item to click."}})
                    .addProperty(
                        "context_menu",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description",
                             "Ask the row for its context menu instead of clicking it. The "
                             "menu is then driven with ui_activate_menu_item."}})
                    .addProperty(
                        "double_click",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description",
                             "Double-click the row. Some views act only on that (opening what "
                             "the row stands for), and a single click then does nothing."}})
                    .addProperty(
                        "modifiers",
                        QJsonObject{
                            {"type", "string"},
                            {"description",
                             "Keyboard modifiers held while clicking, \"+\"-separated out of "
                             "\"ctrl\", \"shift\", \"alt\" and \"meta\". This is how a "
                             "multi-selection is built: ctrl adds the row to the selection, "
                             "shift extends it to the row."}})
                    .addProperty(
                        "check_box",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description",
                             "Click the row's check box instead of the row, at the place the "
                             "style puts it. Clicking the row itself only selects it, and "
                             "pressing Space does not toggle a check box in every view."}})
                    .addRequired("item")),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QJsonObject p = params.argumentsAsObject();
            const Utils::Result<QAbstractItemView *> view
                = resolveSingleView(widgetQueryFromJson(p));
            if (!view)
                return ResultError(view.error());
            const Utils::Result<QModelIndex> index
                = resolveSingleItem(*view, p.value("item").toString());
            if (!index)
                return ResultError(index.error());
            if (!index->flags().testFlag(Qt::ItemIsEnabled)) {
                return ResultError(
                    QString("Item is disabled: \"%1\".").arg(itemPath(*index)));
            }
            const Utils::Result<Qt::KeyboardModifiers> modifiers
                = modifiersFromString(p.value("modifiers").toString());
            if (!modifiers)
                return ResultError(modifiers.error());
            // Scroll it into view first: a click outside the viewport lands
            // nowhere, and visualRect() of an off-screen row is empty.
            (*view)->scrollTo(*index);
            QRect rect = (*view)->visualRect(*index);
            if (p.value("check_box").toBool(false)) {
                const QModelIndex checkable = checkableIndex(*index);
                if (!checkable.isValid()) {
                    return ResultError(
                        QString("Item has no check box: \"%1\".").arg(itemPath(*index)));
                }
                (*view)->scrollTo(checkable);
                QStyleOptionViewItem option;
                option.initFrom(*view);
                option.rect = (*view)->visualRect(checkable);
                option.features |= QStyleOptionViewItem::HasCheckIndicator;
                rect = (*view)->style()->subElementRect(QStyle::SE_ItemViewItemCheckIndicator,
                                                        &option,
                                                        *view);
            }
            const QPointF center = rect.center();
            const QPointF global = (*view)->viewport()->mapToGlobal(rect.center());
            if (p.value("context_menu").toBool(false)) {
                // A synthetic right click does not produce one: the context
                // menu event comes from the platform, so send that instead.
                // setCurrentIndex() would clear a multi-selection, while a real
                // right click on a selected row leaves the selection alone, so
                // only make the row current when it is not selected already.
                if ((*view)->selectionModel()->isSelected(*index)) {
                    (*view)->selectionModel()->setCurrentIndex(*index,
                                                               QItemSelectionModel::NoUpdate);
                } else {
                    (*view)->setCurrentIndex(*index);
                }
                QContextMenuEvent event(QContextMenuEvent::Mouse, rect.center(),
                                        global.toPoint());
                QApplication::sendEvent((*view)->viewport(), &event);
                return CallToolResult{}.isError(false).structuredContent(
                    describeItem(*view, *index));
            }
            QMouseEvent press(QEvent::MouseButtonPress, center, global, Qt::LeftButton,
                              Qt::LeftButton, *modifiers);
            QMouseEvent release(QEvent::MouseButtonRelease, center, global, Qt::LeftButton,
                                Qt::NoButton, *modifiers);
            glidePointerToGlobal(global.toPoint());
            const HeldModifiers held((*view)->viewport(), *modifiers);
            QApplication::sendEvent((*view)->viewport(), &press);
            waitPainting(demoPace().clickHoldMs);
            QApplication::sendEvent((*view)->viewport(), &release);
            if (p.value("double_click").toBool(false)) {
                // The second press of a double click arrives as its own event
                // type; a view that only reacts to that ignores two singles.
                QMouseEvent doubleClick(QEvent::MouseButtonDblClick, center, global,
                                        Qt::LeftButton, Qt::LeftButton, *modifiers);
                QApplication::sendEvent((*view)->viewport(), &doubleClick);
                QApplication::sendEvent((*view)->viewport(), &release);
            }
            return CallToolResult{}.isError(false).structuredContent(describeItem(*view, *index));
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_set_item_expanded")
            .title("Expand or collapse an item in a tree")
            .description(
                "Expands or collapses one item of the QTreeView matching the widget query. "
                "Needed to reach nested items at all: a view that fills lazily asks its source "
                "for the children only when a row is expanded, so the children appear in "
                "ui_find_items a moment later, not immediately.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty(
                        "item",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Full path or label of the item."}})
                    .addProperty(
                        "expanded",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Expand it (default), or collapse it when false."}})
                    .addRequired("item")),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QJsonObject p = params.argumentsAsObject();
            const Utils::Result<QAbstractItemView *> view
                = resolveSingleView(widgetQueryFromJson(p));
            if (!view)
                return ResultError(view.error());
            auto tree = qobject_cast<QTreeView *>(*view);
            if (!tree) {
                return ResultError(QString("View is not a QTreeView: %1.")
                                       .arg(describeWidgetShort(*view)));
            }
            const Utils::Result<QModelIndex> index
                = resolveSingleItem(tree, p.value("item").toString());
            if (!index)
                return ResultError(index.error());
            tree->setExpanded(*index, p.value("expanded").toBool(true));
            return CallToolResult{}.isError(false).structuredContent(describeItem(tree, *index));
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_resize_dock")
            .title("Resize a dock widget")
            .description(
                "Resizes the docked QDockWidget that is or contains the widget matching the "
                "query, as dragging the separator next to it would, and returns the dock. A "
                "dock's width does not follow its contents, so a view in a narrow dock can keep "
                "a column out of sight however wide the main window is.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty("width", QJsonObject{{"type", "integer"},
                                                      {"description", "The new width."}})
                    .addProperty("height", QJsonObject{{"type", "integer"},
                                                       {"description", "The new height."}})),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QJsonObject p = params.argumentsAsObject();
            if (!p.contains("width") && !p.contains("height"))
                return ResultError(QString("Give a width, a height, or both."));
            const Utils::Result<QWidget *> w = resolveSingleWidget(widgetQueryFromJson(p));
            if (!w)
                return ResultError(w.error());
            QWidget *widget = *w;
            while (widget && !qobject_cast<QDockWidget *>(widget))
                widget = widget->parentWidget();
            auto dock = static_cast<QDockWidget *>(widget);
            if (!dock) {
                return ResultError(
                    QString("No dock widget around %1.").arg(describeWidgetShort(*w)));
            }
            auto mainWindow = qobject_cast<QMainWindow *>(dock->parentWidget());
            if (!mainWindow || dock->isFloating()) {
                return ResultError(
                    QString("The dock is not docked in a main window: %1.")
                        .arg(describeWidgetShort(dock)));
            }
            // Work around QTBUG-149228: a debug build of Qt 6.12 before the fix
            // asserts that the index of the dock's area is below the number of
            // docks passed, so pass this one once per area.
            const QList<QDockWidget *> docks(4, dock);
            if (p.contains("width")) {
                mainWindow->resizeDocks(docks, QList<int>(4, p.value("width").toInt()),
                                        Qt::Horizontal);
            }
            if (p.contains("height")) {
                mainWindow->resizeDocks(docks, QList<int>(4, p.value("height").toInt()),
                                        Qt::Vertical);
            }
            // Apply it now, so the answer reports the new size.
            mainWindow->layout()->activate();
            return CallToolResult{}.isError(false).structuredContent(describeWidget(dock));
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_resize_window")
            .title("Resize a window")
            .description(
                "Resizes the window that is or contains the widget matching the query, and "
                "returns the window. The size is that of the window's contents, without the "
                "frame. It may exceed the screen: the tool also makes it the window's maximum "
                "size, and on Windows that keeps the system from shrinking the window to fit.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty("width", QJsonObject{{"type", "integer"},
                                                      {"description", "The new width."}})
                    .addProperty("height", QJsonObject{{"type", "integer"},
                                                       {"description", "The new height."}})
                    .addRequired("width")
                    .addRequired("height")),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QJsonObject p = params.argumentsAsObject();
            const QSize size(p.value("width").toInt(), p.value("height").toInt());
            if (size.width() <= 0 || size.height() <= 0)
                return ResultError(QString("Give a positive width and height."));
            const Utils::Result<QWidget *> w = resolveSingleWidget(widgetQueryFromJson(p));
            if (!w)
                return ResultError(w.error());
            QWidget *window = (*w)->window();
            if (window->layout())
                window->layout()->activate();
            const QSize min = window->minimumSize();
            if (size.width() < min.width() || size.height() < min.height()) {
                return ResultError(QString("The window cannot be smaller than %1x%2.")
                                       .arg(min.width())
                                       .arg(min.height()));
            }
            if (window->isMaximized() || window->isFullScreen())
                window->showNormal();
            window->setMaximumSize(size);
            window->resize(size);
            if (window->layout())
                window->layout()->activate();
            return CallToolResult{}.isError(false).structuredContent(describeWidget(window));
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_type_text")
            .title("Type text into a widget")
            .description(
                "Types text by delivering key events, so widgets that react to typing (line "
                "edits, text editors) update as if the user typed. If widget query fields are "
                "given they select and focus the target (which must resolve to exactly one "
                "widget). Otherwise the current focus widget receives the input. "
                "It types text: a special key has no notation here, so a \"\\n\" in the input "
                "is a newline character rather than a Return press - use press_keys for a key "
                "sequence, or fakevim_send_keys for Vim notation such as \":w<CR>\".")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty(
                        "input",
                        QJsonObject{
                            {"type", "string"},
                            {"description",
                             "The text to type. Typed as characters - see the tool description "
                             "for how to send a key instead."}})
                    .addProperty(
                        "mode",
                        QJsonObject{
                            {"type", "string"},
                            {"enum", QJsonArray{"append", "set"}},
                            {"description",
                             "\"append\" (the default) types at the cursor and keeps what is "
                             "already there. \"set\" replaces the content, so the widget ends up "
                             "holding exactly the input - use it for a filter or a line edit that "
                             "a previous call left non-empty. An empty input then clears it. "
                             "Only text inputs accept it."}})
                    .addRequired("input")),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QJsonObject p = params.argumentsAsObject();
            const QString input = p.value("input").toString();
            const WidgetQuery q = widgetQueryFromJson(p);
            const Utils::Result<QWidget *> t = resolveKeyTarget(q);
            if (!t)
                return ResultError(t.error());
            QWidget *target = *t;
            const bool replace = p.value("mode").toString() == "set";
            if (replace && !isTextInput(target)) {
                return ResultError(
                    QString("Mode \"set\" empties the target with select-all and delete, which "
                            "only a text input handles as text editing: %1.")
                        .arg(describeWidgetShort(target)));
            }
            if (QWidget *window = target->window())
                window->activateWindow();
            target->setFocus(Qt::OtherFocusReason);
            if (replace)
                clearText(target);
            typeText(target, input);
            return CallToolResult{}.isError(false).structuredContent(describeWidget(target));
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_show_caption")
            .title("Show a caption over the window")
            .description(
                "Puts a line of text over the main window for a while, and returns once it is "
                "gone, or at once when seconds is 0. For a screen recording of a driven session: "
                "a step with no visible trigger, a mode being switched or a run being started "
                "from a tool, otherwise just happens. An empty text removes the caption right "
                "away.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("text",
                                 QJsonObject{{"type", "string"},
                                             {"description", "What the caption says."}})
                    .addProperty("seconds",
                                 QJsonObject{{"type", "number"},
                                             {"description", "How long it stays, 2 by default. "
                                                             "Zero returns at once and leaves it "
                                                             "up, which is how a step is labelled "
                                                             "while it happens: the next caption "
                                                             "replaces it, an empty one removes "
                                                             "it."}})
                    .addRequired("text")),
        wrap([](const QJsonObject &p) -> QJsonObject {
            static QPointer<QLabel> caption;
            delete caption;
            const QString text = p.value("text").toString();
            if (text.isEmpty())
                return {{"shown", false}};

            QWidget *window = Core::ICore::mainWindow();
            auto label = new QLabel(text, window);
            caption = label;
            label->setObjectName("mcpCaption");
            label->setFont(Utils::StyleHelper::uiFont(Utils::StyleHelper::UiElementH2));
            label->setAlignment(Qt::AlignCenter);
            label->setAutoFillBackground(true);
            QPalette palette = label->palette();
            palette.setColor(QPalette::Window, Utils::creatorColor(Utils::Theme::Token_Accent_Muted));
            palette.setColor(QPalette::WindowText,
                             Utils::creatorColor(Utils::Theme::Token_Text_Default));
            label->setPalette(palette);
            label->setMargin(Utils::StyleHelper::SpacingTokens::PaddingHM);
            label->adjustSize();
            label->move((window->width() - label->width()) / 2, Utils::StyleHelper::SpacingTokens::PaddingVXxl);
            label->show();
            label->raise();

            const double seconds = p.contains("seconds") ? p.value("seconds").toDouble() : 2.0;
            if (seconds > 0) {
                const QPointer<QLabel> ownCaption = label;
                waitPainting(int(seconds * 1000));
                delete ownCaption;
            }
            return {{"shown", true}, {"text", text}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_click_tab")
            .title("Click a tab by its label")
            .description(
                "Clicks one tab of the QTabBar matching the widget query, by the text on it. A "
                "tab is not a widget of its own, so it cannot be reached with ui_click_widget.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty("tab",
                                 QJsonObject{{"type", "string"},
                                             {"description", "Text on the tab, matched after "
                                                             "trimming and stripping '&'."}})
                    .addRequired("tab")),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QJsonObject p = params.argumentsAsObject();
            WidgetQuery q = widgetQueryFromJson(p);
            if (q.className.isEmpty())
                q.className = "QTabBar";
            const Utils::Result<QWidget *> w = resolveSingleWidget(q);
            if (!w)
                return ResultError(w.error());
            auto bar = qobject_cast<QTabBar *>(*w);
            if (!bar)
                return ResultError(QString("Not a tab bar: %1").arg(QLatin1String((*w)->metaObject()->className())));

            const QString wanted = p.value("tab").toString();
            QStringList labels;
            for (int i = 0; i < bar->count(); ++i) {
                const QString label = bar->tabText(i).remove('&').trimmed();
                labels << label;
                if (label != wanted.trimmed())
                    continue;
                if (!bar->isTabEnabled(i))
                    return ResultError(QString("Tab is disabled: \"%1\".").arg(label));
                const QRect rect = bar->tabRect(i);
                glidePointerToGlobal(bar->mapToGlobal(rect.center()));
                const QPointF center = rect.center();
                const QPointF global = bar->mapToGlobal(rect.center());
                QMouseEvent press(QEvent::MouseButtonPress, center, global, Qt::LeftButton,
                                  Qt::LeftButton, Qt::NoModifier);
                QMouseEvent release(QEvent::MouseButtonRelease, center, global, Qt::LeftButton,
                                    Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(bar, &press);
                waitPainting(demoPace().clickHoldMs);
                QApplication::sendEvent(bar, &release);
                return CallToolResult{}.isError(false).structuredContent(
                    QJsonObject{{"tab", label}, {"index", i}});
            }
            return ResultError(QString("No tab \"%1\". Tabs: %2")
                                   .arg(wanted, labels.join(", ")));
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_get_pointer_position")
            .title("Where the pointer is")
            .description("Returns the pointer position in screen coordinates, which is what a "
                         "screen recording shows. Useful to check that a paced click actually "
                         "moved it.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(Tool::InputSchema{}),
        wrap([](const QJsonObject &) -> QJsonObject {
            const QPoint pos = QCursor::pos();
            return {{"x", pos.x()}, {"y", pos.y()}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_set_demo_pace")
            .title("Pace the driving tools for a screen recording")
            .description(
                "Slows the widget tools down so a screen capture of a driven session looks "
                "like someone using the IDE: the pointer travels to what ui_click_widget clicks "
                "at a set speed, "
                "buttons show as held down, and ui_type_text arrives character by character. All "
                "delays are in milliseconds. Zero everywhere (the default) restores the "
                "immediate behavior that tests want.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("key_delay_ms",
                                 QJsonObject{{"type", "integer"},
                                             {"description", "Pause after each typed character, "
                                                             "for example, 60."}})
                    .addProperty("pointer_speed",
                                 QJsonObject{{"type", "integer"},
                                             {"description", "How fast the pointer travels to a "
                                                             "target, in pixels per second, for "
                                                             "example, 700, so that the time it "
                                                             "takes follows the distance. Zero "
                                                             "leaves the pointer alone."}})
                    .addProperty("click_hold_ms",
                                 QJsonObject{{"type", "integer"},
                                             {"description", "How long a click is held, for example, 120."}})),
        wrap([](const QJsonObject &p) -> QJsonObject {
            DemoPace &pace = demoPace();
            if (p.contains("key_delay_ms"))
                pace.keyDelayMs = p.value("key_delay_ms").toInt();
            if (p.contains("pointer_speed"))
                pace.pointerPixelsPerSecond = p.value("pointer_speed").toInt();
            if (p.contains("click_hold_ms"))
                pace.clickHoldMs = p.value("click_hold_ms").toInt();
            return {{"key_delay_ms", pace.keyDelayMs},
                    {"pointer_speed", pace.pointerPixelsPerSecond},
                    {"click_hold_ms", pace.clickHoldMs},
                    {"paced", pace.isSet()}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_press_keys")
            .title("Press a key or keyboard shortcut")
            .description(
                "Sends a key chord parsed with QKeySequence (such as \"Ctrl+K\", \"Escape\", "
                "\"Return\", \"Ctrl+Shift+P\", \"Down\") to the focused widget, or to the single "
                "widget matching the query. Use it for keys a widget handles directly (Return, "
                "Escape, Tab, arrows) and to demonstrate a shortcut being pressed. To reliably "
                "trigger an action's effect regardless of focus, prefer ui_call_action - a synthetic "
                "key event does not always drive application-wide shortcuts.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty(
                        "keys",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Key sequence, such as \"Ctrl+K\" or \"Escape\"."}})
                    .addRequired("keys")),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QJsonObject p = params.argumentsAsObject();
            const QString keys = p.value("keys").toString();
            if (keys.isEmpty())
                return ResultError(QString("No key sequence given."));
            const QKeySequence seq(keys, QKeySequence::PortableText);
            if (seq.isEmpty())
                return ResultError(QString("Could not parse key sequence \"%1\".").arg(keys));
            const QKeyCombination combo = seq[0];
            const Qt::Key key = combo.key();
            const Qt::KeyboardModifiers mods = combo.keyboardModifiers();

            const WidgetQuery q = widgetQueryFromJson(p);
            const Utils::Result<QWidget *> t = resolveKeyTarget(q);
            if (!t)
                return ResultError(t.error());
            QWidget *target = *t;
            if (QWidget *window = target->window())
                window->activateWindow();
            target->setFocus(Qt::OtherFocusReason);

            // Printable, unmodified keys carry their text so line edits insert them;
            // chords and named keys deliver an empty text and rely on key+modifiers.
            QString text;
            if (!(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
                && key >= Qt::Key_Space && key <= Qt::Key_AsciiTilde) {
                QChar ch{char16_t(key)};
                if (!(mods & Qt::ShiftModifier))
                    ch = ch.toLower();
                text = QString(ch);
            }
            QKeyEvent press(QEvent::KeyPress, key, mods, text);
            QKeyEvent release(QEvent::KeyRelease, key, mods, text);
            QApplication::sendEvent(target, &press);
            QApplication::sendEvent(target, &release);
            return CallToolResult{}.isError(false).structuredContent(
                QJsonObject{{"keys", seq.toString(QKeySequence::PortableText)},
                            {"target", describeWidget(target)}});
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_find_menu_item")
            .title("Locate a menu bar entry or open-menu item")
            .description(
                "Returns the geometry, in root coordinates, of a menu bar entry (such as "
                "\"Help\") or of an item in a currently-open menu (such as \"About Qt Creator\"), "
                "matched by visible text ('&' and a trailing \"...\" are ignored). Menu items "
                "are QActions, not addressable widgets, so this is how a scenario drives menus "
                "with the cursor. Read-only.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "title",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Visible text of the menu or item."}})
                    .addRequired("title"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("found", QJsonObject{{"type", "boolean"}})
                    .addProperty("source", QJsonObject{{"type", "string"}})
                    .addRequired("found")),
        wrap([](const QJsonObject &p) -> QJsonObject {
            const auto norm = [](QString t) {
                t.remove('&');
                while (t.endsWith('.'))
                    t.chop(1);
                return t.trimmed();
            };
            const QString title = norm(p.value("title").toString());
            if (title.isEmpty())
                return {{"found", false}};
            const auto entry = [&](QWidget *w, QAction *a, const QRect &r, const QString &src) {
                const QPoint tl = w->mapToGlobal(r.topLeft());
                return QJsonObject{{"found", true},
                                   {"source", src},
                                   {"text", norm(a->text())},
                                   {"x", tl.x()},
                                   {"y", tl.y()},
                                   {"width", r.width()},
                                   {"height", r.height()}};
            };
            for (QWidget *w : QApplication::allWidgets()) {
                auto menuBar = qobject_cast<QMenuBar *>(w);
                if (!menuBar || !menuBar->isVisible())
                    continue;
                for (QAction *a : menuBar->actions()) {
                    if (!a->isSeparator()
                        && norm(a->text()).compare(title, Qt::CaseInsensitive) == 0) {
                        return entry(menuBar, a, menuBar->actionGeometry(a), "menubar");
                    }
                }
            }
            for (QWidget *w : QApplication::allWidgets()) {
                auto menu = qobject_cast<QMenu *>(w);
                if (!menu || !menu->isVisible())
                    continue;
                for (QAction *a : menu->actions()) {
                    if (!a->isSeparator()
                        && norm(a->text()).compare(title, Qt::CaseInsensitive) == 0) {
                        return entry(menu, a, menu->actionGeometry(a), "menu");
                    }
                }
            }
            return {{"found", false}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_widget_exists")
            .title("Check whether a widget exists")
            .description(
                "Reports whether the widget query matches any live widget, and how many. Use it "
                "as an assertion (for example, \"the preview opened\") without failing on zero "
                "matches the way ui_click_widget does. Read-only.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(addWidgetQueryProps(Tool::InputSchema{}))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("exists", QJsonObject{{"type", "boolean"}})
                    .addProperty("count", QJsonObject{{"type", "integer"}})
                    .addRequired("exists")
                    .addRequired("count")),
        wrap([](const QJsonObject &p) -> QJsonObject {
            const WidgetQuery q = widgetQueryFromJson(p);
            if (widgetQueryIsEmpty(q)) {
                return {{"exists", false},
                        {"count", 0},
                        {"error", "Empty widget query; specify at least one of object_name, "
                                  "text, class_name, window_title."}};
            }
            const QList<QWidget *> all = resolveWidgets(q);
            const Utils::Result<QList<QWidget *>> matches = applyQueryIndex(all, q);
            if (!matches)
                return {{"exists", false}, {"count", all.size()}, {"error", matches.error()}};
            QJsonObject result{{"exists", !matches->isEmpty()}, {"count", all.size()}};
            if (!matches->isEmpty())
                result["first"] = describeWidget(matches->first());
            return result;
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_read_widget_text")
            .title("Read a widget's text")
            .description(
                "Returns up to max_chars characters of the text of the widget the query "
                "resolves to, where ui_find_widgets answers with a 400 character excerpt. "
                "\"length\" is the size of the whole text. Meant for a log view or another "
                "document whose end is the interesting part: set \"tail\" to read the last "
                "characters rather than the first. Read-only.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty(
                        "max_chars",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "At most this many characters, 20000 by default."}})
                    .addProperty(
                        "tail",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Read the last max_chars characters instead of the "
                                            "first."}}))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("text", QJsonObject{{"type", "string"}})
                    .addProperty("length", QJsonObject{{"type", "integer"}})
                    .addProperty("truncated", QJsonObject{{"type", "boolean"}})
                    .addProperty("error", QJsonObject{{"type", "string"}})
                    .addRequired("text")
                    .addRequired("length")
                    .addRequired("truncated")),
        wrap([](const QJsonObject &p) -> QJsonObject {
            const Utils::Result<QWidget *> w = resolveSingleWidget(widgetQueryFromJson(p));
            if (!w) {
                return {{"text", QString()},
                        {"length", 0},
                        {"truncated", false},
                        {"error", w.error()}};
            }
            const QString text = widgetVisibleText(*w);
            const int maxChars = p.value("max_chars").toInt(20000);
            const QString part = p.value("tail").toBool() ? text.right(maxChars)
                                                          : text.left(maxChars);
            return {{"text", part},
                    {"length", text.size()},
                    {"truncated", part.size() < text.size()}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_list_windows")
            .title("List top-level windows")
            .description(
                "Lists the top-level windows of the running Qt Creator - the main window and any "
                "open dialogs or popups - each with its class, objectName, title, geometry, "
                "window ID, and whether it is active or modal. Use it to see which dialog is up "
                "before addressing widgets inside it. Read-only.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}.addProperty(
                    "include_invisible",
                    QJsonObject{
                        {"type", "boolean"},
                        {"description", "Also list hidden windows (default false)."}}))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("count", QJsonObject{{"type", "integer"}})
                    .addProperty("windows", QJsonObject{{"type", "array"}})
                    .addRequired("count")
                    .addRequired("windows")),
        wrap([](const QJsonObject &p) -> QJsonObject {
            const bool includeInvisible = p.value("include_invisible").toBool(false);
            QJsonArray windows;
            for (QWidget *w : QApplication::topLevelWidgets()) {
                if (!w->isWindow())
                    continue;
                if (!includeInvisible && !w->isVisible())
                    continue;
                QJsonObject o = describeWidget(w);
                o["active"] = w->isActiveWindow();
                o["modal"] = w->isModal();
                windows.append(o);
            }
            return {{"count", windows.size()}, {"windows", windows}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_read_output_pane")
            .title("Read the text of an output pane")
            .description(
                "Returns the plain text of an output pane (such as \"Application Output\", "
                "\"General Messages\", \"Compile Output\"), identified by its display name. "
                "This is the text the user sees in the pane, distinct from log_read "
                "which returns Qt Creator's own log stream. Call without a name (or with an "
                "unknown one) to get the list of available panes. Panes that are not plain-text "
                "(such as Issues) report 'pane_has_no_text_output'. Read-only.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "name",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Display name of the pane (see available_panes)."}})
                    .addProperty(
                        "max_lines",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "Return only the last N lines (optional)."}}))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("reason", QJsonObject{{"type", "string"}})
                    .addProperty("text", QJsonObject{{"type", "string"}})
                    .addProperty("pane", QJsonObject{{"type", "string"}})
                    .addProperty("available_panes", QJsonObject{{"type", "array"}})
                    .addRequired("reason")),
        wrap([](const QJsonObject &p) -> QJsonObject {
            const QString name = p.value("name").toString();
            const int maxLines = p.value("max_lines").toInt(0);
            QJsonArray available;
            Core::IOutputPane *match = nullptr;
            for (Core::IOutputPane *pane : Core::IOutputPane::allOutputPanes()) {
                available.append(pane->displayName());
                if (!name.isEmpty() && pane->displayName().compare(name, Qt::CaseInsensitive) == 0)
                    match = pane;
            }
            if (!match) {
                return {{"reason", name.isEmpty() ? "no_name_given" : "pane_not_found"},
                        {"available_panes", available},
                        {"message", "Pick one of available_panes as 'name'."}};
            }
            const QList<Core::OutputWindow *> outputWindows = match->outputWindows();
            if (outputWindows.isEmpty()) {
                return {{"reason", "pane_has_no_text_output"},
                        {"pane", match->displayName()},
                        {"available_panes", available},
                        {"message", "This pane is not a plain-text output pane."}};
            }
            QStringList parts;
            for (Core::OutputWindow *window : outputWindows)
                parts << window->toPlainText();
            return {{"reason", "ok"},
                    {"pane", match->displayName()},
                    {"text", lastLines(parts.join('\n'), maxLines)}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_get_cursor_position")
            .title("Get the text cursor position in the current editor")
            .description(
                "Returns where the text cursor sits in the editor the user is working in: the "
                "\"path\" of that editor, the 1-based \"line\" and \"column\", and the "
                "\"line_text\" of the line it is on, cut to 400 characters with "
                "\"line_text_truncated\" set when the line is longer. When the cursor has a "
                "selection, \"has_selection\" is true and it spans "
                "\"selection_start_line\"/\"selection_start_column\" to "
                "\"selection_end_line\"/\"selection_end_column\", which editor_select_text "
                "turns back into the selected text. \"cursor_count\" is above 1 when the "
                "editor holds several cursors, in which case the position reported is the main "
                "one. This is how to resolve a request phrased as \"the current line\" or "
                "\"the method the cursor is in\": the coordinates are the 1-based line and "
                "column that editor_open, editor_select_text and the cpp_* and lsp_* tools "
                "take, so cpp_get_symbol_info resolves the symbol under the cursor and "
                "cpp_get_file_symbols the one it sits inside. This is the text cursor: the "
                "mouse pointer is ui_get_pointer_position, and editor_move_cursor moves that "
                "pointer rather than the caret. Read-only.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("path", QJsonObject{{"type", "string"}})
                    .addProperty("line", QJsonObject{{"type", "integer"}})
                    .addProperty("column", QJsonObject{{"type", "integer"}})
                    .addProperty("line_text", QJsonObject{{"type", "string"}})
                    .addProperty("line_text_truncated", QJsonObject{{"type", "boolean"}})
                    .addProperty("cursor_count", QJsonObject{{"type", "integer"}})
                    .addProperty("has_selection", QJsonObject{{"type", "boolean"}})
                    .addProperty("selection_start_line", QJsonObject{{"type", "integer"}})
                    .addProperty("selection_start_column", QJsonObject{{"type", "integer"}})
                    .addProperty("selection_end_line", QJsonObject{{"type", "integer"}})
                    .addProperty("selection_end_column", QJsonObject{{"type", "integer"}})
                    .addProperty("reason", QJsonObject{{"type", "string"}})
                    .addRequired("reason")),
        wrap([](const QJsonObject &) -> QJsonObject {
            Core::IEditor *editor = Core::EditorManager::currentEditor();
            auto *textEditor = editor ? TextEditor::TextEditorWidget::fromEditor(editor) : nullptr;
            if (!textEditor) {
                Core::IDocument *document = editor ? editor->document() : nullptr;
                if (!document)
                    return {{"reason", "no_text_editor"}, {"message", "No editor is current."}};
                return {
                    {"reason", "no_text_editor"},
                    {"path", document->filePath().toUserOutput()},
                    {"message", "The current editor is not a text editor."}};
            }

            const Utils::MultiTextCursor cursors = textEditor->multiTextCursor();
            const QTextCursor cursor = cursors.mainCursor();
            const QTextBlock block = cursor.block();
            const QString lineText = block.text();
            QJsonObject result{
                {"reason", "ok"},
                {"path", textEditor->textDocument()->filePath().toUserOutput()},
                {"line", block.blockNumber() + 1},
                {"column", cursor.positionInBlock() + 1},
                {"line_text", lineText.left(maxReportedTextLength)},
                {"cursor_count", cursors.cursorCount()},
                {"has_selection", cursor.hasSelection()}};
            if (lineText.size() > maxReportedTextLength)
                result.insert("line_text_truncated", true);
            if (cursor.hasSelection()) {
                const QTextDocument *doc = textEditor->document();
                const QTextBlock first = doc->findBlock(cursor.selectionStart());
                const QTextBlock last = doc->findBlock(cursor.selectionEnd());
                result["selection_start_line"] = first.blockNumber() + 1;
                result["selection_start_column"] = cursor.selectionStart() - first.position() + 1;
                result["selection_end_line"] = last.blockNumber() + 1;
                result["selection_end_column"] = cursor.selectionEnd() - last.position() + 1;
            }
            return result;
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_get_folds")
            .title("Get the code-folding structure of the current editor")
            .description(
                "Returns the code-folding structure of the current text editor, one entry per "
                "line: the 1-based \"line\", the \"fold_indent\" (nesting level behind the fold "
                "markers - a line starts a foldable region when the next line has a greater "
                "indent, and the region extends until the indent drops back), whether the line "
                "is currently \"folded\", whether it is \"ifdefed_out\" (inactive/greyed "
                "preprocessor code), and a trimmed \"text\" snippet. Use it to check which "
                "lines are foldable, how far each fold region reaches, and how folding "
                "interacts with inactive code. Read-only.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .outputSchema(Tool::OutputSchema{}
                              .addProperty("lines", QJsonObject{{"type", "array"}})
                              .addProperty("count", QJsonObject{{"type", "integer"}})
                              .addProperty("reason", QJsonObject{{"type", "string"}})
                              .addRequired("reason")),
        wrap([](const QJsonObject &) -> QJsonObject {
            Core::IEditor *editor = Core::EditorManager::currentEditor();
            auto *textEditor = editor
                ? qobject_cast<TextEditor::TextEditorWidget *>(editor->widget()) : nullptr;
            if (!textEditor)
                return {{"reason", "no_text_editor"}, {"message", "No text editor is current."}};
            QJsonArray lines;
            const QTextDocument *doc = textEditor->document();
            for (QTextBlock block = doc->begin(); block.isValid(); block = block.next()) {
                lines.append(QJsonObject{
                    {"line", block.blockNumber() + 1},
                    {"fold_indent", TextEditor::TextBlockUserData::foldingIndent(block)},
                    {"folded", TextEditor::TextBlockUserData::isFolded(block)},
                    {"ifdefed_out", TextEditor::TextBlockUserData::ifdefedOut(block)},
                    {"text", block.text().trimmed().left(60)}});
            }
            return {{"reason", "ok"}, {"count", int(lines.size())}, {"lines", lines}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_select_text")
            .title("Select a text range in the current editor")
            .description(
                "Selects text in the current text editor, from \"start_line\"/\"start_column\" "
                "to \"end_line\"/\"end_column\" (1-based, the columns default to the start of "
                "the first and the end of the last line). Sets up the selection that behavior "
                "like printing a selection, commenting or an external tool replacing the "
                "selection depends on - typing cannot produce it, and the incremental find "
                "highlights matches without moving the cursor. Returns the selected text.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "start_line",
                        QJsonObject{{"type", "integer"},
                                    {"description", "1-based line the selection starts on."}})
                    .addProperty(
                        "start_column",
                        QJsonObject{{"type", "integer"},
                                    {"description", "1-based column, defaults to 1."}})
                    .addProperty(
                        "end_line",
                        QJsonObject{{"type", "integer"},
                                    {"description", "1-based line the selection ends on."}})
                    .addProperty(
                        "end_column",
                        QJsonObject{{"type", "integer"},
                                    {"description",
                                     "1-based column, defaults to the end of the line."}})
                    .addRequired("start_line")
                    .addRequired("end_line"))
            .outputSchema(Tool::OutputSchema{}
                              .addProperty("text", QJsonObject{{"type", "string"}})
                              .addProperty("reason", QJsonObject{{"type", "string"}})
                              .addRequired("reason")),
        wrap([](const QJsonObject &p) -> QJsonObject {
            Core::IEditor *editor = Core::EditorManager::currentEditor();
            auto *textEditor = editor
                ? qobject_cast<TextEditor::TextEditorWidget *>(editor->widget()) : nullptr;
            if (!textEditor)
                return {{"reason", "no_text_editor"}, {"message", "No text editor is current."}};

            QTextDocument *doc = textEditor->document();
            const QTextBlock first = doc->findBlockByNumber(p.value("start_line").toInt() - 1);
            const QTextBlock last = doc->findBlockByNumber(p.value("end_line").toInt() - 1);
            if (!first.isValid() || !last.isValid() || last < first) {
                const QString message = QString("Expected 1 <= start_line <= end_line <= %1.")
                                            .arg(doc->blockCount());
                return {{"reason", "invalid_range"}, {"message", message}};
            }
            const int startColumn = qBound(1, p.value("start_column").toInt(1), first.length());
            const int endColumn = p.contains("end_column")
                ? qBound(1, p.value("end_column").toInt(), last.length())
                : last.length();

            QTextCursor cursor(doc);
            cursor.setPosition(first.position() + startColumn - 1);
            cursor.setPosition(last.position() + endColumn - 1, QTextCursor::KeepAnchor);
            textEditor->setTextCursor(cursor);
            QString text = cursor.selectedText();
            text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
            return {{"reason", "ok"}, {"text", text}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_get_text")
            .title("Get the text of the current editor")
            .description(
                "Returns the text of the current text editor as the user sees it, including "
                "unsaved changes. Optionally restrict to a line range via start_line/end_line "
                "(1-based, inclusive). Also works for editors without a file path, such as diff "
                "views or other temporary editors, which fs_read_text cannot read; \"path\" is "
                "empty for those and \"display_name\" names the editor. Unlike editor_select_text "
                "this leaves the cursor and selection alone. Read-only.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "start_line",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "First line to return, 1-based inclusive (optional)"}})
                    .addProperty(
                        "end_line",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "Last line to return, 1-based inclusive (optional)"}}))
            .outputSchema(Tool::OutputSchema{}
                              .addProperty("path", QJsonObject{{"type", "string"}})
                              .addProperty("display_name", QJsonObject{{"type", "string"}})
                              .addProperty("text", QJsonObject{{"type", "string"}})
                              .addProperty("reason", QJsonObject{{"type", "string"}})
                              .addRequired("reason")),
        wrap([](const QJsonObject &p) -> QJsonObject {
            auto currentDoc = qobject_cast<Core::BaseTextDocument *>(Core::EditorManager::currentDocument());
            if (!currentDoc)
                return {{"reason", "no_text_editor"}, {"message", "No text editor is current."}};

            const QString text = sliceLines(currentDoc->plainText(),
                                            p.value("start_line").toInt(0),
                                            p.value("end_line").toInt(0));
            return {
                {"reason", "ok"},
                {"path", currentDoc->filePath().toUserOutput()},
                {"display_name", currentDoc->displayName()},
                {"text", text}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_get_completions")
            .title("Get code completions")
            .description(
                "Returns the code-completion proposals at a position in a file, as the editor "
                "would offer them, from the engine that editor uses there - the language server "
                "when one serves the file, otherwise the editor's own model - so it works for any "
                "kind of file that completes in the editor: C++, QML, CMake, Python and so on. "
                "Useful before writing code. Give the file and a 1-based line and column (the "
                "cursor point, for example, just after a \".\" or \"::\"). Returns the candidate "
                "completions, each with its text and any detail (signature/type), filtered and "
                "ranked by the prefix already typed. The file is opened in an editor if it is not "
                "already. An engine still loading the file proposes what it knows so far, as it "
                "would to a user.")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "file",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Absolute path to the file."}})
                    .addProperty(
                        "line",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "1-based line of the cursor position."}})
                    .addProperty(
                        "column",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "1-based column of the cursor position."}})
                    .addProperty(
                        "limit",
                        QJsonObject{
                            {"type", "integer"},
                            {"description",
                             "Maximum number of completions to return (default 200, at most "
                             "1000)."}})
                    .addRequired("file")
                    .addRequired("line")
                    .addRequired("column"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty(
                        "completions",
                        QJsonObject{{"type", "array"},
                                    {"items", QJsonObject{{"type", "object"}}}})
                    .addProperty("total", QJsonObject{{"type", "integer"}})
                    .addProperty("truncated", QJsonObject{{"type", "boolean"}})
                    .addRequired("completions")),
        [](const CallToolRequestParams &params,
           const ToolInterface &toolInterface) -> Utils::Result<> {
            const QJsonObject args = params.argumentsAsObject();
            const QString file = args.value("file").toString();
            const int line = args.value("line").toInt();
            const int column = args.value("column").toInt();
            const int requestedLimit = args.value("limit").toInt();
            const int limit = std::clamp(requestedLimit > 0 ? requestedLimit : 200, 1, 1000);
            const auto fail = [toolInterface](const QString &message) {
                toolInterface.finish(
                    CallToolResult{}.isError(true).addContent(TextContent{}.text(message)));
                return ResultOk;
            };
            if (file.isEmpty() || line <= 0 || column <= 0)
                return fail("Requires \"file\" and 1-based \"line\" and \"column\".");

            const FilePath filePath = urlishToFilePath(file);
            // Opening a file that cannot be read puts up a modal message box.
            if (!Core::DocumentModel::documentForFilePath(filePath)
                && !filePath.isReadableFile()) {
                return fail(QString("\"%1\" is not a readable file.")
                                .arg(filePath.toUserOutput()));
            }
            Core::IEditor *editor = Core::EditorManager::openEditor(
                filePath, Utils::Id(),
                Core::EditorManager::DoNotChangeCurrentEditor
                    | Core::EditorManager::DoNotMakeVisible);
            TextEditor::TextEditorWidget *widget
                = TextEditor::TextEditorWidget::fromEditor(editor);
            if (!widget) {
                return fail(QString("Could not open \"%1\" in a text editor.")
                                .arg(filePath.toUserOutput()));
            }

            QTextDocument *doc = widget->document();
            const QTextBlock block = doc->findBlockByNumber(line - 1);
            if (!block.isValid()) {
                return fail(QString("Line %1 is out of range in \"%2\".")
                                .arg(line).arg(filePath.toUserOutput()));
            }

            TextEditor::CompletionAssistProvider * const provider
                = widget->textDocument()->completionAssistProvider();
            if (!provider) {
                return fail(QString("No completions are offered for \"%1\".")
                                .arg(filePath.toUserOutput()));
            }

            // The interface takes its position from the widget's cursor and keeps a
            // copy, so the caret moves there and straight back.
            const int cursorPos = block.position() + qMin(column - 1, block.length() - 1);
            const QTextCursor savedCursor = widget->textCursor();
            QTextCursor cursor(doc);
            cursor.setPosition(cursorPos);
            widget->setTextCursor(cursor);
            std::unique_ptr<TextEditor::AssistInterface> interface
                = widget->createAssistInterface(TextEditor::Completion,
                                                TextEditor::ExplicitlyInvoked);
            widget->setTextCursor(savedCursor);

            TextEditor::IAssistProcessor * const processor = provider->createProcessor(
                interface.get());
            const auto report = [toolInterface, limit, cursorPos, processor,
                                 widget = QPointer(widget),
                                 answered = std::make_shared<bool>(false)](
                                    TextEditor::IAssistProposal *proposal) {
                const std::unique_ptr<TextEditor::IAssistProposal> proposalHolder(proposal);
                // The handler runs from inside the processor, which may still use
                // itself after it returns, so the processor goes once the event
                // loop is back and nothing of it is running.
                if (!processor->running()) {
                    QMetaObject::invokeMethod(
                        QCoreApplication::instance(), [processor] { delete processor; },
                        Qt::QueuedConnection);
                }
                // An immediate proposal followed by the final one arrives here
                // twice; the call is answered once.
                if (std::exchange(*answered, true))
                    return;

                QJsonArray completions;
                int total = 0;
                if (proposal) {
                    // A position inside a call's argument list yields a function-hint
                    // proposal, whose model holds no completion items.
                    if (const auto model
                        = proposal->model().dynamicCast<TextEditor::GenericProposalModel>()) {
                        const int base = proposal->basePosition();
                        const QString prefix = widget
                            ? Utils::Text::textAt(widget->document(), base, cursorPos - base)
                            : QString();
                        if (!prefix.isEmpty())
                            model->filter(prefix);
                        if (model->isSortable(prefix))
                            model->sort(prefix);
                        total = model->size();
                        for (int i = 0; i < total && completions.size() < limit; ++i) {
                            QJsonObject item{{"text", model->text(i)}};
                            if (const TextEditor::AssistProposalItemInterface *p
                                = model->proposalItem(i)) {
                                const QString detail = p->detail();
                                if (!detail.isEmpty())
                                    item.insert("detail", detail);
                            }
                            completions.append(item);
                        }
                    }
                }
                toolInterface.finish(CallToolResult{}.isError(false).structuredContent(
                    QJsonObject{{"completions", completions},
                                {"total", total},
                                {"truncated", total > completions.size()}}));
            };
            processor->setAsyncCompletionAvailableHandler(report);
            TextEditor::IAssistProposal * const proposal = processor->start(std::move(interface));
            // A processor that returned nothing and is not running will never call
            // back, so that is the answer.
            if (proposal || !processor->running())
                report(proposal);
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_screenshot")
            .title("Capture a window as a PNG")
            .description(
                "Captures a window and returns it as a PNG. If widget query fields are given, the "
                "target's top-level window is captured (for example, window_title of a dialog). "
                "Otherwise the active window, falling back to the main window. Rendering is done "
                "in-process with QWidget::grab(), so the image is deterministic and never blank - "
                "no compositor or retry needed, unlike an external screen grab. Pass 'widget' to "
                "capture only the widget the query matches, plus 'margin' pixels of its "
                "surroundings. Pass 'path' to also save the PNG to disk. The base64 is embedded in "
                "the result only when no path is given (or embed=true).")
            .annotations(ToolAnnotations{}.readOnlyHint(true))
            .inputSchema(
                addWidgetQueryProps(Tool::InputSchema{})
                    .addProperty(
                        "widget",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Capture the single matched widget instead of its "
                                            "window (default: false)."}})
                    .addProperty(
                        "margin",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "With widget=true: pixels of the surrounding window "
                                            "to include on each side (default: 0)."}})
                    .addProperty(
                        "path",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Optional file path to save the PNG to."}})
                    .addProperty(
                        "embed",
                        QJsonObject{
                            {"type", "boolean"},
                            {"description", "Embed base64 PNG in the result (default: true unless "
                                            "a path is given)."}})),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const QJsonObject p = params.argumentsAsObject();
            const WidgetQuery q = widgetQueryFromJson(p);
            const bool widgetOnly = p.value("widget").toBool(false);
            QWidget *target = nullptr;
            if (widgetOnly) {
                const Utils::Result<QWidget *> w = resolveSingleWidget(q);
                if (!w)
                    return ResultError(w.error());
                target = *w;
                if (!target->isVisibleTo(target->window())) {
                    return ResultError(
                        QString("The matched widget is hidden in its window. Show it first."));
                }
            } else if (!widgetQueryIsEmpty(q)) {
                // The query names a window, not a single widget, so collapse
                // the matches to their distinct top-level windows: capturing
                // is unambiguous as long as they all live in the same window
                // (e.g. window_title matches every widget in a dialog).
                const Utils::Result<QList<QWidget *>> matches
                    = applyQueryIndex(resolveWidgets(q), q);
                if (!matches)
                    return ResultError(matches.error());
                QWidgetList windows;
                for (QWidget *w : *matches) {
                    if (QWidget *win = w->window(); win && !windows.contains(win))
                        windows.append(win);
                }
                if (windows.isEmpty())
                    return ResultError(QString("No window matched the query."));
                if (windows.size() > 1) {
                    return ResultError(QString("Query spans %1 windows; narrow it with "
                                               "window_title.").arg(windows.size()));
                }
                target = windows.first();
            } else {
                target = QApplication::activeWindow();
                if (!target)
                    target = Core::ICore::mainWindow();
            }
            if (!target)
                return ResultError(QString("No window to capture."));
            QPixmap pixmap;
            if (widgetOnly) {
                QWidget *window = target->window();
                const int margin = qMax(0, p.value("margin").toInt(0));
                const QRect rect = QRect(target->mapTo(window, QPoint(0, 0)), target->size())
                                       .adjusted(-margin, -margin, margin, margin)
                                       .intersected(window->rect());
                pixmap = window->grab(rect);
            } else {
                pixmap = target->grab();
            }
            if (pixmap.isNull())
                return ResultError(QString("Captured image is null."));
            QByteArray bytes;
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::WriteOnly);
            pixmap.save(&buffer, "PNG");

            const QString path = p.value("path").toString();
            const bool embed = p.value("embed").toBool(path.isEmpty());
            QJsonObject out{
                {"width", pixmap.width()},
                {"height", pixmap.height()},
                {"window_title", target->window()->windowTitle()}};
            if (embed)
                out["base64_png"] = QString::fromLatin1(bytes.toBase64());
            if (!path.isEmpty()) {
                const Utils::Result<qint64> written = urlishToFilePath(path).writeFileContents(bytes);
                out["saved"] = written.has_value();
                out["path"] = path;
                if (!written)
                    out["error"] = written.error();
            }
            return CallToolResult{}.isError(false).structuredContent(out);
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("editor_move_cursor")
            .title("Move the mouse cursor")
            .description(
                "Warps the real mouse pointer to a root coordinate with QCursor::setPos, so a "
                "screen recording shows the cursor. By default it glides over a few steps. Pass "
                "steps=1 to jump. This only moves the pointer - it does not click.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("x", QJsonObject{{"type", "integer"}})
                    .addProperty("y", QJsonObject{{"type", "integer"}})
                    .addProperty(
                        "steps",
                        QJsonObject{
                            {"type", "integer"},
                            {"description", "Interpolation steps for the glide (default 20)."}})
                    .addRequired("x")
                    .addRequired("y")),
        wrap([](const QJsonObject &p) -> QJsonObject {
            const QPoint target(p.value("x").toInt(), p.value("y").toInt());
            const int steps = qMax(1, p.value("steps").toInt(20));
            const QPoint start = QCursor::pos();
            for (int i = 1; i <= steps; ++i) {
                QCursor::setPos(start + (target - start) * i / steps);
                if (steps > 1 && i < steps)
                    QThread::msleep(12);
            }
            return {{"x", target.x()}, {"y", target.y()}};
        }));

    ToolRegistry::registerTool(
        Tool{}
            .name("ui_activate_menu_item")
            .title("Open or trigger a menu item")
            .description(
                "Finds a menu bar entry or an item in a currently-open menu by visible text and "
                "activates it through the menu API. Shows a submenu (QMenu::popup) so a scenario "
                "can navigate into it, and triggers a leaf item. The trigger is posted "
                "asynchronously, so this does not block even when it opens a modal dialog. Pair "
                "with ui_find_menu_item and editor_move_cursor to drive a menu with the cursor.")
            .annotations(ToolAnnotations{}.readOnlyHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "title",
                        QJsonObject{
                            {"type", "string"},
                            {"description", "Visible text of the menu or item."}})
                    .addRequired("title"))
            .outputSchema(
                Tool::OutputSchema{}
                    .addProperty("opened", QJsonObject{{"type", "boolean"}})
                    .addProperty("triggered", QJsonObject{{"type", "boolean"}})),
        [](const Schema::CallToolRequestParams &params) -> Utils::Result<CallToolResult> {
            const auto norm = [](QString t) {
                t.remove('&');
                while (t.endsWith('.'))
                    t.chop(1);
                return t.trimmed();
            };
            const QString title = norm(params.argumentsAsObject().value("title").toString());
            if (title.isEmpty())
                return ResultError(QString("No menu title given."));

            QAction *action = nullptr;
            QWidget *owner = nullptr;
            QRect rect;
            for (QWidget *w : QApplication::allWidgets()) {
                auto menuBar = qobject_cast<QMenuBar *>(w);
                if (!menuBar || !menuBar->isVisible())
                    continue;
                for (QAction *a : menuBar->actions()) {
                    if (!a->isSeparator() && norm(a->text()).compare(title, Qt::CaseInsensitive) == 0) {
                        action = a;
                        owner = menuBar;
                        rect = menuBar->actionGeometry(a);
                    }
                }
            }
            if (!action) {
                for (QWidget *w : QApplication::allWidgets()) {
                    auto menu = qobject_cast<QMenu *>(w);
                    if (!menu || !menu->isVisible())
                        continue;
                    for (QAction *a : menu->actions()) {
                        if (!a->isSeparator()
                            && norm(a->text()).compare(title, Qt::CaseInsensitive) == 0) {
                            action = a;
                            owner = menu;
                            rect = menu->actionGeometry(a);
                        }
                    }
                }
            }
            if (!action)
                return ResultError(QString("No menu item \"%1\".").arg(title));
            if (!action->isEnabled()) {
                // Activating it would do nothing at all, and a caller driving
                // the menu blind cannot tell that apart from a command that ran.
                return ResultError(QString("Menu item is disabled: \"%1\".").arg(title));
            }

            if (QMenu *submenu = action->menu()) {
                // A menu bar entry drops its menu below it; a submenu inside an
                // open menu opens to the right.
                const bool inBar = qobject_cast<QMenuBar *>(owner) != nullptr;
                const QPoint pos = owner->mapToGlobal(inBar ? rect.bottomLeft() : rect.topRight());
                submenu->popup(pos);
                return CallToolResult{}.isError(false).structuredContent(QJsonObject{{"opened", true}});
            }
            // Leaf in an open menu: let the menu activate it, by making it
            // current and posting Return. QAction::trigger() would bypass the
            // menu, and a menu run with QMenu::exec() reports no action at all
            // then. The event is posted, not sent, so a modal dialog opened by
            // the item does not block this call.
            if (auto menu = qobject_cast<QMenu *>(owner)) {
                menu->setActiveAction(action);
                QCoreApplication::postEvent(
                    menu, new QKeyEvent(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier));
                QCoreApplication::postEvent(
                    menu, new QKeyEvent(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier));
                return CallToolResult{}.isError(false).structuredContent(
                    QJsonObject{{"triggered", true}});
            }
            // A menu bar entry without a menu of its own: nothing to navigate,
            // so trigger it directly, asynchronously for the same reason.
            QMetaObject::invokeMethod(action, "trigger", Qt::QueuedConnection);
            return CallToolResult{}.isError(false).structuredContent(QJsonObject{{"triggered", true}});
        });
}

} // namespace Mcp::Internal
