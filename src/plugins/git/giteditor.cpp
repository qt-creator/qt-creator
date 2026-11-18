// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "giteditor.h"

#include "annotationhighlighter.h"
#include "gitclient.h"
#include "gitconstants.h"
#include "githighlighters.h"
#include "gitsettings.h"
#include "gittr.h"
#include "instantblame.h"

#include <coreplugin/icore.h>
#include <coreplugin/vcsmanager.h>

#include <texteditor/spellchecksettings.h>
#include <texteditor/syntaxhighlighter.h>
#include <texteditor/textdocument.h>

#include <vcsbase/commonvcssettings.h>
#include <vcsbase/vcsbaseeditorconfig.h>
#include <vcsbase/vcsoutputwindow.h>

#include <utils/algorithm.h>
#include <utils/ansiescapecodehandler.h>
#include <utils/qtcassert.h>
#include <utils/temporaryfile.h>
#include <utils/tooltip/tooltip.h>

#include <QCursor>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QRegularExpression>
#include <QSet>
#include <QTextBlock>
#include <QTextCursor>
#include <QToolBar>

#include <algorithm>

#define CHANGE_PATTERN "\\b[a-f0-9]{7,40}\\b"

using namespace Core;
using namespace Utils;
using namespace VcsBase;

namespace Git::Internal {

class GitLogFilterWidget : public QToolBar
{
public:
    GitLogFilterWidget(GitEditorWidget *editor)
    {
        auto addLineEdit = [](const QString &placeholder,
                              const QString &tooltip,
                              GitEditorWidget *editor) {
            auto lineEdit = new FancyLineEdit;
            lineEdit->setFiltering(true);
            lineEdit->setToolTip(tooltip);
            lineEdit->setPlaceholderText(placeholder);
            lineEdit->setMaximumWidth(200);
            connect(lineEdit, &QLineEdit::returnPressed,
                    editor, &GitEditorWidget::refresh);
            connect(lineEdit, &FancyLineEdit::rightButtonClicked,
                    editor, &GitEditorWidget::refresh);
            return lineEdit;
        };
        grepLineEdit = addLineEdit(Tr::tr("Filter by message"),
                                   Tr::tr("Filter log entries by text in the commit message."),
                                   editor);
        pickaxeLineEdit = addLineEdit(Tr::tr("Filter by content"),
                                      Tr::tr("Filter log entries by added or removed string."),
                                      editor);
        authorLineEdit = addLineEdit(Tr::tr("Filter by author"),
                                     Tr::tr("Filter log entries by author."),
                                     editor);
        addWidget(new QLabel(Tr::tr("Filter:")));
        addSeparator();
        addWidget(grepLineEdit);
        addSeparator();
        addWidget(pickaxeLineEdit);
        addSeparator();
        addWidget(authorLineEdit);
        addSeparator();
        caseAction = new QAction(Tr::tr("Case Sensitive"), this);
        caseAction->setCheckable(true);
        caseAction->setChecked(true);
        connect(caseAction, &QAction::toggled, editor, &GitEditorWidget::refresh);
        addAction(caseAction);
        hide();
        connect(editor, &GitEditorWidget::toggleFilters, this, &QWidget::setVisible);
    }

    FancyLineEdit *grepLineEdit;
    FancyLineEdit *pickaxeLineEdit;
    FancyLineEdit *authorLineEdit;
    QAction *caseAction;
};

GitEditorWidget::GitEditorWidget() :
    m_changeNumberPattern(QRegularExpression::anchoredPattern(CHANGE_PATTERN))
{
    QTC_ASSERT(m_changeNumberPattern.isValid(), return);
    /* Diff format:
        diff --git a/src/plugins/git/giteditor.cpp b/src/plugins/git/giteditor.cpp
        index 40997ff..4e49337 100644
        --- a/src/plugins/git/giteditor.cpp
        +++ b/src/plugins/git/giteditor.cpp
    */
    setDiffFilePattern("^(?:diff --git a/|index |[+-]{3} (?:/dev/null|[ab]/(.+$)))");
    setLogEntryPattern("^commit ([0-9a-f]{8})[0-9a-f]{32}");
    setAnnotateRevisionTextFormat(Tr::tr("&Blame %1"));
    setAnnotatePreviousRevisionTextFormat(Tr::tr("Blame &Parent Revision %1"));
    setAnnotationEntryPattern("^(" CHANGE_PATTERN ") ");

    m_logTimer.setSingleShot(true);
    m_logTimer.setInterval(10);
    connect(&m_logTimer, &QTimer::timeout, this, &GitEditorWidget::appendLogText);
}

bool GitEditorWidget::viewportEvent(QEvent *event)
{
    if (contentType() != AnnotateOutput || event->type() != QEvent::ToolTip)
        return VcsBaseEditorWidget::viewportEvent(event);

    const auto *help = static_cast<QHelpEvent *>(event);
    QTextCursor cursor = cursorForPosition(help->pos());
    const QString hash = changeUnderCursor(cursor);
    const int block = cursor.blockNumber();
    const QString path = m_blamePaths.value(block);
    if (hash.isEmpty() || path.isEmpty() || hash.count('0') == hash.size())
        return VcsBaseEditorWidget::viewportEvent(event);

    cursor.select(QTextCursor::WordUnderCursor);
    QRect hashRect = cursorRect(cursor.selectionStart()).united(cursorRect(cursor.selectionEnd()));
    hashRect.moveTopLeft(viewport()->mapFromGlobal(hashRect.topLeft()));
    if (!hashRect.contains(help->pos()))
        return VcsBaseEditorWidget::viewportEvent(event);

    const int line = originalLineUnderCursor(cursor);
    if (line <= 0)
        return VcsBaseEditorWidget::viewportEvent(event);

    if (const QString *html = m_blameHoverCache.object(block)) {
        if (!html->isEmpty())
            Utils::ToolTip::show(help->globalPos(), *html, Qt::RichText, viewport(), {}, hashRect);
        return true;
    }
    if (m_pendingBlameHoverBlock == block)
        return true;

    const FilePath repository = VcsManager::findTopLevelForDirectory(workingDirectory());
    if (repository.isEmpty())
        return VcsBaseEditorWidget::viewportEvent(event);

    const TextEncoding sourceEncoding = encoding();
    QString gitPath = path;
    if (!sourceEncoding.isUtf8()) {
        // Blame decodes the source and Git's path bytes together.
        QStringDecoder utf8(QStringConverter::Utf8);
        const QString decodedPath = utf8(sourceEncoding.encode(path));
        if (!utf8.hasError())
            gitPath = decodedPath;
    }
    const QString range = QString("%1,%1:%2").arg(line).arg(gitPath);
    const QStringList arguments = {"log", "-1", "--no-color", "--no-show-signature", "--encoding=UTF-8",
                                   "--format=%H%x00%an%x00%ae%x00%aI%x00%s%x00",
                                   "-L", range, hash};
    const auto done = [this, hashRect, block, sourceEncoding](
                          const VcsBase::CommandResult &result) {
        m_pendingBlameHoverBlock = -1;
        if (result.result() != ProcessResult::FinishedWithSuccess)
            return;
        const QString html = blameHoverHtml(result.rawStdOut(), sourceEncoding);
        m_blameHoverCache.insert(block, new QString(html));
        if (html.isEmpty() || !viewport()->underMouse())
            return;
        const QPoint pos = QCursor::pos();
        const QPoint viewportPos = viewport()->mapFromGlobal(pos);
        if (!hashRect.contains(viewportPos))
            return;
        const QTextCursor cursor = cursorForPosition(viewportPos);
        if (cursor.blockNumber() == block && !changeUnderCursor(cursor).isEmpty())
            Utils::ToolTip::show(pos, html, Qt::RichText, viewport(), {}, hashRect);
    };
    m_blameHoverRunner.reset();
    m_pendingBlameHoverBlock = block;
    m_blameHoverRunner.start({gitClient().commandTask(
        {repository, arguments, RunFlag::NoOutput, {}, {}, done})});
    return true;
}

QString GitEditorWidget::changeUnderCursor(const QTextCursor &c) const
{
    QTextCursor cursor = c;
    // Any number is regarded as change number.
    cursor.select(QTextCursor::WordUnderCursor);
    if (!cursor.hasSelection())
        return {};
    if (contentType() == AnnotateOutput) {
        const QString blockText = c.block().text();
        const int hashOffset = !blockText.isEmpty() && QStringView(u"^?*").contains(blockText.front())
                                   ? 1 : 0;
        if (cursor.selectionStart() != c.block().position() + hashOffset)
            return {};
    }
    const QString change = cursor.selectedText();
    if (m_changeNumberPattern.match(change).hasMatch())
        return change;
    return {};
}

int GitEditorWidget::originalLineUnderCursor(const QTextCursor &c) const
{
    const QTextBlock block = c.block();
    const int currentLine = block.blockNumber() + 1;

    if (currentLine < 1 || currentLine >= m_originalLines.size())
        return currentLine;

    const int originalLine = m_originalLines.at(currentLine);
    return originalLine;
};

VcsBase::BaseAnnotationHighlighterCreator GitEditorWidget::annotationHighlighterCreator() const
{
    return [source = source(), columns = m_blameSourceColumns, dates = m_blameDates](
               const Annotation &annotation) {
        return new GitAnnotationHighlighter(annotation, source, columns, dates);
    };
}

static qint64 blameDate(const QString &text)
{
    const QString isoDateTime = text.left(10) + 'T' + text.mid(11, 8) + text.mid(20, 3) + ':'
                                + text.mid(23, 2);
    const QDateTime dateTime = QDateTime::fromString(isoDateTime, Qt::ISODate);
    return dateTime.isValid() ? dateTime.toSecsSinceEpoch() : -1;
}

/**
 * Optionally remove path, author or date specification from annotation, which is tabular:
 * \code
 * 8ca887aa filepath <orig line> (author YYYY-MM-DD HH:MM:SS <offset> <line>) <content>
 * \endcode
 */
static QString sanitizeBlameOutput(const QString &b, QVector<int> *lines, QList<int> *sourceColumns,
                                   QList<qint64> *dates, QStringList *paths)
{
    static const char pattern[] =
        R"(^(\S+)\s(.+?)(\s+\d+)\s\((.*)\s+(\d{4}-\d{2}-\d{2}\s\d{2}:\d{2}:\d{2}\s[+-]\d{4}).*?\)(.*)$)";
    static const QRegularExpression re(pattern, QRegularExpression::MultilineOption);

    sourceColumns->clear();
    dates->clear();
    paths->clear();
    if (b.isEmpty())
        return b;

    const bool omitPath = settings().omitAnnotationPath();
    const bool omitAuthor = settings().omitAnnotationAuthor();
    const bool omitDate = settings().omitAnnotationDate();

    lines->clear();
    lines->append(0); // Editor lines are starting with one, so skip line with index zero

    QString result;
    QRegularExpressionMatchIterator i = re.globalMatch(b);
    while (i.hasNext()) {
        static const QString sep = "  ";
        const QRegularExpressionMatch match = i.next();
        const QString hash   = match.captured(1) + sep;
        const QString line   = match.captured(3);
        const QString path   = omitPath   ? QString() : match.captured(2) + line;
        const QString author = omitAuthor ? QString() : match.captured(4) + sep;
        const QString date   = omitDate   ? QString() : match.captured(5);
        const QString code   = match.captured(6);
        dates->append(blameDate(match.captured(5)));
        paths->append(match.captured(2));
        const QString prefix = hash + path + "  (" + author + date + ")  ";
        sourceColumns->append(prefix.size() + (code.startsWith(' ') ? 1 : 0));
        result.append(prefix + code + '\n');
        lines->append(line.trimmed().toInt());
    }
    return result;
}

void GitEditorWidget::setPlainText(const QString &text)
{
    m_logTimer.stop();
    m_logText.clear();
    m_logTextPosition = 0;
    m_logChunkSize = 10000;
    m_logTimer.setInterval(10);
    m_logAnsiEscapeCodeHandler = {};

    if (contentType() == LogOutput && text.size() > m_logChunkSize) {
        m_logText = text;
        document()->clear();
        appendLogText();
        return;
    }

    QString modText = text;
    // If desired, filter out the date from annotation
    switch (contentType())
    {
    case LogOutput: {
        AnsiEscapeCodeHandler::setTextInDocument(document(), text);
        return;
    }
    case AnnotateOutput:
        m_blameHoverRunner.reset();
        m_pendingBlameHoverBlock = -1;
        m_blameHoverCache.clear();
        modText = sanitizeBlameOutput(text, &m_originalLines, &m_blameSourceColumns,
                                      &m_blameDates, &m_blamePaths);
        if (auto *highlighter = qobject_cast<GitAnnotationHighlighter *>(
                textDocument()->syntaxHighlighter())) {
            highlighter->setBlameInfo(m_blameSourceColumns, m_blameDates);
        }
        break;
    default:
        break;
    }

    textDocument()->setPlainText(modText);
}

void GitEditorWidget::appendLogText()
{
    if (m_logTextPosition >= m_logText.size())
        return;

    qsizetype end = qMin(m_logTextPosition + m_logChunkSize, m_logText.size());
    if (end < m_logText.size()) {
        const qsizetype lineEnd = m_logText.lastIndexOf('\n', end - 1);
        if (lineEnd >= m_logTextPosition)
            end = lineEnd + 1;
        if (end < m_logText.size() && end > m_logTextPosition
            && m_logText.at(end - 1).isHighSurrogate()
            && m_logText.at(end).isLowSurrogate()) {
            --end;
        }
    }

    const QString chunk = m_logText.mid(m_logTextPosition, end - m_logTextPosition);
    m_logTextPosition = end;
    const QList<FormattedText> formattedTextList
        = m_logAnsiEscapeCodeHandler.parseText(FormattedText(chunk));

    QElapsedTimer timer;
    timer.start();
    QTextCursor cursor(document());
    cursor.movePosition(QTextCursor::End);
    m_appendingLogText = true;
    cursor.beginEditBlock();
    for (const FormattedText &formattedChunk : formattedTextList)
        cursor.insertText(formattedChunk.text, formattedChunk.format);
    cursor.endEditBlock();
    m_appendingLogText = false;

    if (timer.elapsed() > m_logTimer.interval()) {
        m_logTimer.setInterval(qMin(1000, m_logTimer.interval() * 2));
        m_logChunkSize = qMax(qsizetype(1000), m_logChunkSize / 2);
    } else if (timer.elapsed() < m_logTimer.interval() / 2) {
        m_logTimer.setInterval(qMax(1, m_logTimer.interval() * 2 / 3));
        m_logChunkSize = qMin(qsizetype(100000), m_logChunkSize * 3 / 2);
    }

    if (m_logTextPosition < m_logText.size()) {
        m_logTimer.start();
    } else {
        m_logText.clear();
        m_logTextPosition = 0;
        document()->setModified(false);
    }
}

void GitEditorWidget::resetIncrementalLog()
{
    m_logTimer.stop();
    m_logText.clear();
    m_logTextPosition = 0;
}

void GitEditorWidget::applyDiffChunk(const DiffChunk& chunk, PatchAction patchAction)
{
    TemporaryFile patchFile("git-apply-chunk");
    if (!patchFile.open())
        return;

    const FilePath baseDir = workingDirectory();
    patchFile.write(chunk.header);
    patchFile.write(chunk.chunk);
    patchFile.close();

    QStringList args = {"--cached"};
    if (patchAction == PatchAction::Revert)
        args << "--reverse";
    QString errorMessage;
    if (gitClient().synchronousApplyPatch(baseDir, patchFile.filePath(), &errorMessage, args)) {
        if (errorMessage.isEmpty())
            VcsOutputWindow::appendSilently(baseDir, Tr::tr("Chunk successfully staged"));
        else
            VcsOutputWindow::appendError(baseDir, errorMessage);
        if (patchAction == PatchAction::Revert)
            emit diffChunkReverted();
    } else {
        VcsOutputWindow::appendError(baseDir, errorMessage);
    }
}

void GitEditorWidget::init()
{
    VcsBaseEditorWidget::init();
    connect(document(), &QTextDocument::contentsChange, this, [this] {
        if (m_logTimer.isActive() && !m_appendingLogText)
            resetIncrementalLog();
    });
    Id editorId = textDocument()->id();
    if (editorId == Git::Constants::GIT_LOG_EDITOR_ID)
        textDocument()->resetSyntaxHighlighter([] { return new GitLogHighlighter; });
    const bool isCommitEditor = editorId == Git::Constants::GIT_COMMIT_TEXT_EDITOR_ID;
    const bool isRebaseEditor = editorId == Git::Constants::GIT_REBASE_EDITOR_ID;
    const bool isReflogEditor = editorId == Git::Constants::GIT_REFLOG_EDITOR_ID;
    if (!isCommitEditor && !isRebaseEditor && !isReflogEditor)
        return;
    const QString commentMarker = gitClient().commentMarker(source());
    if (isCommitEditor) {
        textDocument()->resetSyntaxHighlighter([commentMarker] {
            auto highlighter = new GitSubmitHighlighter(commentMarker);
            highlighter->setSpellCheckLanguage(VcsBase::Internal::submitMessageSpellCheckLanguage());
            return highlighter;
        });
        const auto applySpellCheckLanguage = [this] {
            if (TextEditor::SyntaxHighlighter *highlighter = textDocument()->syntaxHighlighter()) {
                highlighter->setSpellCheckLanguage(
                    VcsBase::Internal::submitMessageSpellCheckLanguage());
            }
        };
        connect(&VcsBase::Internal::commonSettings(), &AspectContainer::applied,
                this, applySpellCheckLanguage);
        connect(&TextEditor::spellCheckSettings(), &AspectContainer::changed,
                this, applySpellCheckLanguage);
    } else if (isRebaseEditor) {
        textDocument()->resetSyntaxHighlighter(
            [commentMarker] { return new GitRebaseHighlighter(commentMarker); });
    } else if (isReflogEditor) {
        textDocument()->resetSyntaxHighlighter([] { return new GitReflogHighlighter; });
    }
}

void GitEditorWidget::keyPressEvent(QKeyEvent *e)
{
    if (replaceRebaseAction(e))
        return;
    VcsBaseEditorWidget::keyPressEvent(e);
}

/*!
    If the cursor is at the start of a rebase todo line, or a selection covers
    complete rebase todo lines, and the pressed key is the shortcut of a rebase
    action, this replaces the action keyword or shortcut that is already there
    with the one matching the pressed key.
*/
bool GitEditorWidget::replaceRebaseAction(QKeyEvent *e)
{
    if (textDocument()->id() != Git::Constants::GIT_REBASE_EDITOR_ID)
        return false;
    const MultiTextCursor cursor = multiTextCursor();
    if (cursor.isNull() || e->text().size() != 1)
        return false;

    const QChar key = e->text().at(0);
    const QList<GitRebaseHighlighter::RebaseAction> &actions = GitRebaseHighlighter::actions();
    const auto pressedAction = std::find_if(
        actions.begin(), actions.end(),
        [key](const GitRebaseHighlighter::RebaseAction &action) {
            return action.shortcut == key;
        });
    if (pressedAction == actions.end())
        return false;

    static const QRegularExpression firstTokenPattern("^\\S+");
    const auto isActionLine = [&actions](const QTextBlock &block) {
        const QRegularExpressionMatch firstTokenMatch = firstTokenPattern.match(block.text());
        if (!firstTokenMatch.hasMatch())
            return false;

        const QString currentToken = firstTokenMatch.captured();
        return Utils::anyOf(
            actions, [&currentToken](const GitRebaseHighlighter::RebaseAction &action) {
                return currentToken == action.action || currentToken == QString(action.shortcut);
            });
    };

    QList<QTextCursor> actionCursors;
    for (const QTextCursor &c : cursor) {
        if (!c.hasSelection()) {
            if (!c.atBlockStart())
                return false;
            actionCursors.append(c);
            continue;
        }

        const int selectionStart = c.selectionStart();
        const int selectionEnd = c.selectionEnd();
        QTextDocument *document = c.document();
        const QTextBlock firstBlock = document->findBlock(selectionStart);
        const QTextBlock lastBlock = document->findBlock(selectionEnd - 1);
        if (!firstBlock.isValid() || !lastBlock.isValid())
            return false;
        if (firstBlock.position() != selectionStart)
            return false;
        if (selectionEnd < lastBlock.position() + lastBlock.text().size())
            return false;

        const QTextBlock afterLastBlock = lastBlock.next();
        for (QTextBlock block = firstBlock; block != afterLastBlock; block = block.next())
            actionCursors.append(QTextCursor(block));
    }

    MultiTextCursor actionCursor(actionCursors);
    for (const QTextCursor &c : actionCursor) {
        if (!isActionLine(c.block()))
            return false;
    }

    // Insert the new action before removing the old token (rather than the
    // other way round) so that undoing the replacement leaves each cursor at
    // the start of its line: undo replays the insert last, and undoing an
    // insert places the cursor at its insertion point.
    actionCursor.beginEditBlock();
    for (QTextCursor &c : actionCursor) {
        const QString currentToken = firstTokenPattern.match(c.block().text()).captured();
        const int blockPosition = c.block().position();
        c.insertText(pressedAction->action);
        c.setPosition(blockPosition + pressedAction->action.size());
        c.setPosition(blockPosition + pressedAction->action.size() + currentToken.size(),
                      QTextCursor::KeepAnchor);
        c.removeSelectedText();
        c.setPosition(blockPosition);
    }
    actionCursor.endEditBlock();
    setMultiTextCursor(actionCursor);
    return true;
}

void GitEditorWidget::addDiffActions(QMenu *menu, const DiffChunk &chunk)
{
    menu->addSeparator();

    QAction *stageAction = menu->addAction(Tr::tr("Stage Chunk..."));
    connect(stageAction, &QAction::triggered, this, [this, chunk] {
        applyDiffChunk(chunk, PatchAction::Apply);
    });

    QAction *unstageAction = menu->addAction(Tr::tr("Unstage Chunk..."));
    connect(unstageAction, &QAction::triggered, this, [this, chunk] {
        applyDiffChunk(chunk, PatchAction::Revert);
    });
}

void GitEditorWidget::aboutToOpen(const FilePath &filePath, const FilePath &realFilePath)
{
    Q_UNUSED(realFilePath)
    Id editorId = textDocument()->id();
    if (editorId == Git::Constants::GIT_COMMIT_TEXT_EDITOR_ID
            || editorId == Git::Constants::GIT_REBASE_EDITOR_ID) {
        const FilePath gitPath = filePath.absolutePath();
        setSource(gitPath);
        textDocument()->setEncoding(gitClient().encoding(GitClient::EncodingCommit, gitPath));
        textDocument()->setDecodingFallbackEnabled(false);
    }
}

QString GitEditorWidget::decorateVersion(const QString &revision) const
{
    // Format verbose, hash being first token
    return gitClient().synchronousShortDescription(sourceWorkingDirectory(), revision);
}

QStringList GitEditorWidget::annotationPreviousVersions(const QString &revision) const
{
    const Utils::FilePath &repository = sourceWorkingDirectory();
    QStringList revisions;
    QString errorMessage;
    // Get the hashes of the file.
    if (!gitClient().synchronousParentRevisions(repository, revision, &revisions, &errorMessage)) {
        VcsOutputWindow::appendSilently(repository, errorMessage);
        return {};
    }
    return revisions;
}

bool GitEditorWidget::isValidRevision(const QString &revision) const
{
    return gitClient().isValidRevision(revision);
}

void GitEditorWidget::addChangeActions(QMenu *menu, const QString &change, int line)
{
    const EditorContentType type = contentType();
    if (type == OtherContent)
        return;

    if (type == LogOutput)
        line = 1;

    GitClient::addChangeActions(menu, source(), change, line);
}

QString GitEditorWidget::revisionSubject(const QTextBlock &inBlock) const
{
    for (QTextBlock block = inBlock.next(); block.isValid(); block = block.next()) {
        const QString line = block.text().trimmed();
        if (line.isEmpty()) {
            block = block.next();
            return block.text().trimmed();
        }
    }
    return {};
}

bool GitEditorWidget::supportChangeLinks() const
{
    return VcsBaseEditorWidget::supportChangeLinks()
            || (textDocument()->id() == Git::Constants::GIT_COMMIT_TEXT_EDITOR_ID)
            || (textDocument()->id() == Git::Constants::GIT_REBASE_EDITOR_ID);
}

FilePath GitEditorWidget::fileNameForLine(int line) const
{
    // 7971b6e7 share/qtcreator/dumper/dumper.py  228  (hjk
    QTextBlock block = document()->findBlockByLineNumber(line - 1);
    QTC_ASSERT(block.isValid(), return source());
    static const QRegularExpression renameExp(
        "^" CHANGE_PATTERN "\\s+(.+?)(?:\\s+\\d+)?\\s{2,}\\(");
    const QRegularExpressionMatch match = renameExp.match(block.text());
    if (match.hasMatch()) {
        const QString fileName = match.captured(1).trimmed();
        if (!fileName.isEmpty())
            return FilePath::fromString(fileName);
    }
    return source();
}

FilePath GitEditorWidget::sourceWorkingDirectory() const
{
    return GitClient::fileWorkingDirectory(source());
}

void GitEditorWidget::refresh()
{
    if (VcsBaseEditorConfig *config = editorConfig())
        config->handleArgumentsChanged();
}

void GitEditorWidget::restoreState(const QByteArray &state)
{
    Q_UNUSED(state)
    // Do nothing. We always want to start at the top without any folding etc pp.
    // That the Git editors for e.g. rebases share the same name doesn't mean that
    // they should share editing state.
}

QWidget *GitEditorWidget::addFilterWidget()
{
    if (!m_logFilterWidget)
        m_logFilterWidget = new GitLogFilterWidget(this);
    return m_logFilterWidget;
}

QString GitEditorWidget::grepValue() const
{
    if (!m_logFilterWidget)
        return {};
    return m_logFilterWidget->grepLineEdit->text();
}

QString GitEditorWidget::pickaxeValue() const
{
    if (!m_logFilterWidget)
        return {};
    return m_logFilterWidget->pickaxeLineEdit->text();
}

QString GitEditorWidget::authorValue() const
{
    if (!m_logFilterWidget)
        return {};
    return m_logFilterWidget->authorLineEdit->text();
}

bool GitEditorWidget::caseSensitive() const
{
    return m_logFilterWidget && m_logFilterWidget->caseAction->isChecked();
}

void GitEditorWidget::jumpToDiffTarget(const FilePath &filePath,
                                       int lineNumber,
                                       const QTextBlock &contextBlock)
{
    const QString revision = revisionForLine(contextBlock.blockNumber());

    const FilePath contextPath = !workingDirectory().isEmpty()
            ? workingDirectory()
            : sourceWorkingDirectory();
    const FilePath topLevel = VcsManager::findTopLevelForDirectory(contextPath);
    if (topLevel.isEmpty() || revision.isEmpty()) {
        VcsBaseEditorWidget::jumpToDiffTarget(filePath, lineNumber, contextBlock);
        return;
    }

    const FilePath relativePath = filePath.relativeChildPath(topLevel);
    if (relativePath.isEmpty()) {
        VcsBaseEditorWidget::jumpToDiffTarget(filePath, lineNumber, contextBlock);
        return;
    }

    gitClient().resolveLine(topLevel,
                            relativePath.path(),
                            lineNumber,
                            revision,
                            [this, topLevel, lineNumber, contextBlock]
                            (const QString &resolvedFilePath, int resolvedLine) {
        const FilePath newPath = topLevel.pathAppended(resolvedFilePath);
        const int newLine = resolvedLine > 0 ? resolvedLine : lineNumber;
        VcsBaseEditorWidget::jumpToDiffTarget(newPath, newLine, contextBlock);
    });
}

} // Git::Internal
