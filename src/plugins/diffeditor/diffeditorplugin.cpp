// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "diffalgorithm.h"
#include "diffeditorconstants.h"
#include "diffeditorcontroller.h"
#include "diffeditordocument.h"
#include "diffeditor.h"
#include "diffeditortr.h"
#include "inlinediff.h"
#include "mergeeditor.h"
#include "sidebysidediffeditorwidget.h"
#include "unifieddiffeditorwidget.h"

#include <coreplugin/actionmanager/actioncontainer.h>
#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/command.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/diffservice.h>
#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/iversioncontrol.h>
#include <coreplugin/vcsmanager.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/icore.h>
#include <coreplugin/idocument.h>
#include <coreplugin/icore.h>

#include <extensionsystem/iplugin.h>

#include <texteditor/displaysettings.h>
#include <texteditor/fontsettings.h>
#include <texteditor/syntaxhighlighter.h>
#include <texteditor/textdocument.h>
#include <texteditor/textdocumentlayout.h>
#include <texteditor/texteditorconstants.h>
#include <texteditor/texteditor.h>
#include <texteditor/textmark.h>

#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/differ.h>
#include <utils/fileutils.h>
#include <utils/mimeutils.h>
#include <utils/qtcassert.h>
#include <utils/plaintextedit/plaintextedit.h>
#include <utils/widgets.h>

#include <QAbstractButton>
#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QMenu>
#include <QPointer>
#include <QScopeGuard>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QUuid>

#include <memory>
#include <utility>

using namespace Core;
using namespace TextEditor;
using namespace Utils;

namespace DiffEditor::Internal {

class ReloadInput {
public:
    std::array<QString, SideCount> text{};
    DiffFileInfoArray fileInfo{};
    FileData::FileOperation fileOperation = FileData::ChangeFile;
    bool binaryFiles = false;
};

static void applyLineOffsets(FileData &fileData);

class DiffFile
{
public:
    DiffFile(bool ignoreWhitespace, int contextLineCount)
        : m_contextLineCount(contextLineCount),
          m_ignoreWhitespace(ignoreWhitespace)
    {}

    void operator()(QPromise<FileData> &promise, const ReloadInput &reloadInput) const
    {
        if (promise.isCanceled())
            return;
        if (reloadInput.text[LeftSide] == reloadInput.text[RightSide])
            return; // We show "No difference" in this case, regardless if it's binary or not

        const QFuture<void> future(promise.future());
        Differ differ(future);

        FileData fileData;
        if (!reloadInput.binaryFiles) {
            // Anchor on whole lines before refining the changed blocks.
            const QList<Diff> diffList
                = differ.unifiedDiff(reloadInput.text[LeftSide], reloadInput.text[RightSide]);

            QList<Diff> leftDiffList;
            QList<Diff> rightDiffList;
            Differ::splitDiffList(diffList, &leftDiffList, &rightDiffList);
            QList<Diff> outputLeftDiffList;
            QList<Diff> outputRightDiffList;

            if (m_ignoreWhitespace) {
                const QList<Diff> leftIntermediate
                        = Differ::moveWhitespaceIntoEqualities(leftDiffList);
                const QList<Diff> rightIntermediate
                        = Differ::moveWhitespaceIntoEqualities(rightDiffList);
                Differ::ignoreWhitespaceBetweenEqualities(
                    leftIntermediate, rightIntermediate,
                    &outputLeftDiffList, &outputRightDiffList, future);
            } else {
                Differ::diffBetweenEqualities(leftDiffList, rightDiffList,
                                              &outputLeftDiffList, &outputRightDiffList, future);
            }

            if (promise.isCanceled())
                return;
            const ChunkData chunkData = DiffUtils::calculateOriginalData(
                        outputLeftDiffList, outputRightDiffList);
            fileData = DiffUtils::calculateContextData(chunkData, m_contextLineCount, 0);
        }
        fileData.fileInfo = reloadInput.fileInfo;
        applyLineOffsets(fileData);
        if (!reloadInput.binaryFiles && reloadInput.fileInfo[LeftSide].isRangeComparison) {
            bool hasChanges = false;
            for (const ChunkData &chunk : std::as_const(fileData.chunks)) {
                for (const RowData &row : std::as_const(chunk.rows)) {
                    if (!row.equal) {
                        hasChanges = true;
                        break;
                    }
                }
                if (hasChanges)
                    break;
            }
            if (!hasChanges)
                return;
        }
        fileData.fileOperation = reloadInput.fileOperation;
        fileData.binaryFiles = reloadInput.binaryFiles;
        if (!promise.isCanceled())
            promise.addResult(fileData);
    }

private:
    const int m_contextLineCount;
    const bool m_ignoreWhitespace;
};

class DiffFilesController : public DiffEditorController
{
public:
    using ReloadInputListGetter = std::function<QList<ReloadInput>()>;

    DiffFilesController(IDocument *document, const ReloadInputListGetter &getter);
};

DiffFilesController::DiffFilesController(IDocument *document, const ReloadInputListGetter &getter)
    : DiffEditorController(document)
{
    setDisplayName(Tr::tr("Diff"));
    using namespace QtTaskTree;

    struct StorageStruct
    {
        QList<ReloadInput> inputList;
        QList<std::optional<FileData>> resultList;
    };
    const Storage<StorageStruct> storage;

    const auto onSetup = [getter, storage] {
        StorageStruct *activeStorage = storage.activeStorage();
        activeStorage->inputList = getter();
        activeStorage->resultList.resize(activeStorage->inputList.size());
    };

    const UntilIterator iterator([storage](int iteration) {
        return iteration < storage->inputList.size();
    });

    const auto onDiffSetup = [this, storage, iterator](Async<FileData> &async) {
        async.setConcurrentCallData(DiffFile(ignoreWhitespace(), contextLineCount()),
                                    storage->inputList.at(iterator.iteration()));
    };
    const auto onDiffDone = [storage, iterator](const Async<FileData> &async) {
        if (async.isResultAvailable())
            storage->resultList[iterator.iteration()] = async.result();
    };

    const auto onDone = [this, storage] {
        QList<FileData> finalList;
        const QList<std::optional<FileData>> &results = storage->resultList;
        for (const std::optional<FileData> &result : results) {
            if (result.has_value())
                finalList.append(*result);
        }
        setDiffFiles(finalList);
    };

    const Group recipe = For (iterator) >> Do {
        parallelIdealThreadCountLimit,
        finishAllAndSuccess,
        storage,
        onGroupSetup(onSetup),
        AsyncTask<FileData>(onDiffSetup, onDiffDone, CallDoneFlag::OnSuccess),
        onGroupDone(onDone)
    };
    setReloadRecipe(recipe);
}

// A text file in an unexpected encoding is still diffed, only NUL bytes mark binary data.
static bool isBinary(const TextFileFormat::ReadResult &result)
{
    return result.code == TextFileFormat::ReadEncodingError
           && result.content.contains(QChar::Null);
}

static QList<ReloadInput> reloadInputHelper(IDocument *doc, bool onlyIfModified = true)
{
    auto textDocument = qobject_cast<TextDocument *>(doc);
    if (!textDocument || (onlyIfModified && !textDocument->isModified()))
        return {};

    TextFileFormat format = textDocument->format();

    const FilePath filePath = textDocument->filePath();
    const TextFileFormat::ReadResult leftResult = format.readFile(filePath, format.encoding());

    const QString rightText = textDocument->plainText();

    ReloadInput reloadInput;
    reloadInput.text = {leftResult.content, rightText};
    reloadInput.fileInfo = {DiffFileInfo(filePath.path(), Tr::tr("Saved")),
                            DiffFileInfo(filePath.path(), Tr::tr("Modified"))};
    reloadInput.fileInfo[RightSide].patchBehaviour = DiffFileInfo::PatchEditor;
    reloadInput.binaryFiles = isBinary(leftResult);
    reloadInput.fileInfo[LeftSide].notInDefaultEncoding
        = leftResult.code == TextFileFormat::ReadEncodingError;

    if (leftResult.code == TextFileFormat::ReadIOError)
        reloadInput.fileOperation = FileData::NewFile;
    return {reloadInput};
}

static QList<ReloadInput> reloadInputHelper(const FilePath &filePath, bool onlyIfModified = true)
{
    return reloadInputHelper(DocumentModel::documentForFilePath(filePath), onlyIfModified);
}

static QList<ReloadInput> openFilesReloadInputList()
{
    QList<ReloadInput> result;
    const QList<IDocument *> openedDocuments = DocumentModel::openedDocuments();
    for (IDocument *doc : openedDocuments) {
        QTC_ASSERT(doc, continue);
        result << reloadInputHelper(doc);
    }
    return result;
}

static QList<ReloadInput> modifiedFilesReloadInputList(const FilePaths &filePaths)
{
    QList<ReloadInput> result;
    for (const FilePath &filePath : filePaths)
        result << reloadInputHelper(filePath, /*onlyIfModified=*/false);
    return result;
}

static QList<ReloadInput> externalFilesReloadInputList(const FilePath &leftFilePath,
                                                       const FilePath &rightFilePath)
{
    const auto readFile = [](const FilePath &filePath) {
        TextFileFormat format;
        return format.readFile(filePath,
                               EditorManager::defaultTextEncoding(),
                               EditorManager::fallbackTextEncoding());
    };
    const TextFileFormat::ReadResult leftResult = readFile(leftFilePath);
    const TextFileFormat::ReadResult rightResult = readFile(rightFilePath);
    const auto notInDefaultEncoding = [](const TextFileFormat::ReadResult &result) {
        return result.code == TextFileFormat::ReadEncodingError || result.usedDecodingFallback;
    };

    ReloadInput reloadInput;
    reloadInput.text = {leftResult.content, rightResult.content};
    reloadInput.fileInfo[LeftSide].fileName = leftFilePath.path();
    reloadInput.fileInfo[RightSide].fileName = rightFilePath.path();
    reloadInput.binaryFiles = isBinary(leftResult) || isBinary(rightResult);
    reloadInput.fileInfo[LeftSide].notInDefaultEncoding = notInDefaultEncoding(leftResult);
    reloadInput.fileInfo[RightSide].notInDefaultEncoding = notInDefaultEncoding(rightResult);

    const bool leftFileExists = leftResult.code != TextFileFormat::ReadIOError;
    const bool rightFileExists = rightResult.code != TextFileFormat::ReadIOError;
    if (!leftFileExists && rightFileExists)
        reloadInput.fileOperation = FileData::NewFile;
    else if (leftFileExists && !rightFileExists)
        reloadInput.fileOperation = FileData::DeleteFile;

    QList<ReloadInput> result;
    if (leftFileExists || rightFileExists)
        result << reloadInput;

    return result;
}

// Diffs the in-memory contents of two documents (which may have no file on
// disk, e.g. scratch editors). See QTCREATORBUG-33271.
static QList<ReloadInput> documentsReloadInputList(
    const QString &leftTitle, const QString &leftText,
    const QString &rightTitle, const QString &rightText)
{
    ReloadInput reloadInput;
    reloadInput.text = {leftText, rightText};
    reloadInput.fileInfo[LeftSide].fileName = leftTitle;
    reloadInput.fileInfo[RightSide].fileName = rightTitle;
    return {reloadInput};
}

struct ComparisonRangeTracking
{
    QObject context;
    QTextCursor start;
    QTextCursor end;
    int previousStart = 0;
    int previousEnd = 0;
    bool includeInsertionsAtStart = false;
};

struct ComparisonRange
{
    QString text;
    QString fileName;
    int firstLine = 1;
    int lastLine = 1;
    int firstColumn = 0;
    QTextCursor cursor;
    QPointer<QTextDocument> sourceDocument;
    QPointer<TextDocument> sourceTextDocument;
    std::shared_ptr<ComparisonRangeTracking> tracking;
    bool wholeLines = false;
    bool tracksSourceDocument = false;
    bool trackingStopped = false;
    bool jumpToSource = false;
};

enum class EmptySelection { Reject, Allow };

static std::optional<ComparisonRange> comparisonRange(QTextCursor cursor,
                                                      const QString &fileName,
                                                      QTextDocument *sourceDocument = nullptr,
                                                      EmptySelection emptySelection = EmptySelection::Reject,
                                                      TextDocument *sourceTextDocument = nullptr)
{
    if (!cursor.hasSelection() && emptySelection == EmptySelection::Reject)
        return std::nullopt;

    if (cursor.hasSelection()) {
        const QTextBlock first = cursor.document()->findBlock(cursor.selectionStart());
        const QTextBlock last = cursor.document()->findBlock(cursor.selectionEnd() - 1);
        if (first != last) {
            cursor.setPosition(first.position());
            const int lastPosition = last.position() + last.text().size();
            cursor.setPosition(lastPosition + (last.text().isEmpty() ? 1 : 0),
                               QTextCursor::KeepAnchor);
        }
    }

    QString text = cursor.selectedText();
    text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    text.replace(QChar::LineSeparator, QLatin1Char('\n'));

    const int firstLine = cursor.document()->findBlock(cursor.selectionStart()).blockNumber() + 1;
    int lastLine = firstLine + text.count(QLatin1Char('\n'));
    if (text.endsWith(QLatin1Char('\n')))
        --lastLine;

    ComparisonRange range;
    range.text = text;
    range.fileName = fileName;
    range.firstLine = firstLine;
    range.lastLine = qMax(firstLine, lastLine);
    range.firstColumn = cursor.selectionStart()
                        - cursor.document()->findBlock(cursor.selectionStart()).position();
    range.wholeLines = range.firstColumn == 0 && text.endsWith(QLatin1Char('\n'));
    range.cursor = cursor;
    range.sourceDocument = sourceDocument;
    range.sourceTextDocument = sourceTextDocument;
    range.jumpToSource = sourceTextDocument && !sourceTextDocument->filePath().isEmpty()
                         && sourceTextDocument->filePath().isLocal();
    return range;
}

static QTextCursor comparisonCursor(QTextCursor cursor, const ComparisonRange &reference)
{
    if (!cursor.hasSelection()) {
        const int lineCount = reference.lastLine - reference.firstLine + 1;
        if (lineCount > 1)
            cursor.movePosition(QTextCursor::StartOfBlock);
        QTextBlock lastBlock = cursor.block();
        for (int line = 1; line < lineCount && lastBlock.next().isValid(); ++line)
            lastBlock = lastBlock.next();
        int end = lastBlock.position() + lastBlock.text().size();
        if (reference.text.endsWith(QLatin1Char('\n')) && lastBlock.next().isValid())
            ++end;
        cursor.setPosition(end, QTextCursor::KeepAnchor);
    }
    return cursor;
}

static QString titleOfDocument(IDocument *document);

static ComparisonRange currentComparisonRange(const ComparisonRange &range)
{
    if (range.trackingStopped)
        return range;
    if (range.sourceDocument && range.tracksSourceDocument) {
        QTextDocument *document = range.sourceDocument;
        const QString fileName = range.sourceTextDocument
                                     ? titleOfDocument(range.sourceTextDocument)
                                     : range.fileName;
        QTextCursor cursor(document);
        cursor.setPosition(qBound(0, range.tracking->start.position(),
                                  document->characterCount() - 1));
        if (range.wholeLines)
            cursor.setPosition(cursor.block().position());
        cursor.setPosition(qBound(0, range.tracking->end.position(),
                                  document->characterCount() - 1), QTextCursor::KeepAnchor);
        const std::optional<ComparisonRange> currentRange
            = comparisonRange(cursor, fileName, document, EmptySelection::Allow,
                              range.sourceTextDocument);
        return currentRange.value_or(range);
    }
    if (range.cursor.document()) {
        QTextCursor cursor = range.cursor;
        if (range.wholeLines) {
            const int end = cursor.selectionEnd();
            cursor.setPosition(cursor.document()->findBlock(cursor.selectionStart()).position());
            cursor.setPosition(end, QTextCursor::KeepAnchor);
        }
        return comparisonRange(cursor,
                               range.sourceTextDocument ? titleOfDocument(range.sourceTextDocument)
                                                        : range.fileName,
                               range.sourceDocument,
                               EmptySelection::Reject, range.sourceTextDocument)
            .value_or(range);
    }
    return range;
}

static ComparisonRange trackComparisonRange(ComparisonRange range)
{
    if (!range.sourceDocument || (!range.cursor.hasSelection() && !range.text.isEmpty()))
        return range;
    range.tracking = std::make_shared<ComparisonRangeTracking>();
    range.tracking->start = QTextCursor(range.sourceDocument);
    range.tracking->start.setPosition(range.cursor.selectionStart());
    range.tracking->end = QTextCursor(range.sourceDocument);
    range.tracking->end.setPosition(range.cursor.selectionEnd());
    if (range.text.endsWith(QLatin1Char('\n'))
        && range.tracking->end.position() == range.tracking->end.block().position()) {
        range.tracking->end.setKeepPositionOnInsert(true);
    }
    ComparisonRangeTracking *tracking = range.tracking.get();
    tracking->previousStart = tracking->start.position();
    tracking->previousEnd = tracking->end.position();
    QObject::connect(range.sourceDocument, &QTextDocument::contentsChange, &tracking->context,
                     [tracking](int position, int removed, int added) {
        const int documentEnd = tracking->start.document()->characterCount() - 1;
        if ((removed > 0 || added > 0)
            && tracking->start.position() >= tracking->end.position()
            && position <= tracking->previousStart
            && position + removed >= tracking->previousEnd) {
            tracking->start.setPosition(qBound(0, position, documentEnd));
            tracking->end.setPosition(qBound(0, position + added, documentEnd));
            tracking->includeInsertionsAtStart = removed == 0 && added > 0;
        } else if (tracking->includeInsertionsAtStart && removed == 0 && added > 0
                   && position == tracking->previousStart) {
            tracking->start.setPosition(qBound(0, position, documentEnd));
        }
        tracking->previousStart = tracking->start.position();
        tracking->previousEnd = tracking->end.position();
    });
    range.tracksSourceDocument = true;
    return range;
}

static void stopTrackingComparisonRange(ComparisonRange &range)
{
    range = currentComparisonRange(range);
    range.trackingStopped = true;
}

static ReloadInput comparisonReloadInput(const ComparisonRange &left,
                                         const ComparisonRange &right)
{
    ReloadInput input;
    input.text = {left.text, right.text};
    const auto lineDescription = [](const ComparisonRange &range) {
        return range.firstLine == range.lastLine
                   ? Tr::tr("Line %1").arg(range.firstLine)
                   : Tr::tr("Lines %1-%2").arg(range.firstLine).arg(range.lastLine);
    };
    input.fileInfo[LeftSide] = DiffFileInfo(left.fileName, lineDescription(left));
    input.fileInfo[RightSide] = DiffFileInfo(right.fileName, lineDescription(right));
    input.fileInfo[LeftSide].firstLineNumber = left.firstLine;
    input.fileInfo[LeftSide].columnOffset = left.firstColumn;
    input.fileInfo[RightSide].firstLineNumber = right.firstLine;
    input.fileInfo[RightSide].columnOffset = right.firstColumn;
    input.fileInfo[LeftSide].jumpToSource = left.jumpToSource;
    input.fileInfo[RightSide].jumpToSource = right.jumpToSource;
    input.fileInfo[LeftSide].isRangeComparison = true;
    input.fileInfo[RightSide].isRangeComparison = true;
    return input;
}

static void applyLineOffsets(FileData &fileData)
{
    if (fileData.fileInfo[LeftSide].isRangeComparison
        && fileData.fileInfo[RightSide].isRangeComparison) {
        if (!fileData.chunks.isEmpty()) {
            QList<RowData> &rows = fileData.chunks.last().rows;
            for (DiffSide side : {LeftSide, RightSide}) {
                for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
                    TextLineData &line = it->line[side];
                    if (line.textLineType != TextLineData::TextLine)
                        continue;
                    if (line.text.isEmpty()) {
                        // The final empty text line represents the excerpt's trailing newline.
                        line = TextLineData(TextLineData::Separator);
                        it->equal = false;
                    }
                    break;
                }
            }
            Utils::erase(rows, [](const RowData &row) {
                return row.line[LeftSide].textLineType == TextLineData::Separator
                       && row.line[RightSide].textLineType == TextLineData::Separator;
            });
            if (rows.isEmpty())
                fileData.chunks.removeLast();
        }
        fileData.lastChunkAtTheEndOfFile = false;
    }
    for (ChunkData &chunk : fileData.chunks) {
        chunk.startingLineNumber[LeftSide] += fileData.fileInfo[LeftSide].firstLineNumber - 1;
        chunk.startingLineNumber[RightSide] += fileData.fileInfo[RightSide].firstLineNumber - 1;
    }
}

static QString textOfDocument(IDocument *document)
{
    if (auto *textDocument = qobject_cast<TextDocument *>(document))
        return textDocument->plainText();
    return QString::fromUtf8(document->contents());
}

static QString titleOfDocument(IDocument *document)
{
    return document->filePath().isEmpty() ? document->displayName()
                                          : document->filePath().path();
}

/////////////////

static TextDocument *currentTextDocument()
{
    return qobject_cast<TextDocument *>(EditorManager::currentDocument());
}

class DiffEditorServiceImpl final : public QObject, public DiffService
{
    Q_OBJECT
    Q_INTERFACES(Core::DiffService)

public:
    void diffFiles(const FilePath &leftFilePath, const FilePath &rightFilePath) final;
    void diffModifiedFiles(const FilePaths &filePaths) final;
    void diffDocuments(IDocument *leftDocument, IDocument *rightDocument) final;
};

static DiffEditorDocument *reload(const QString &vcsId, const QString &displayName,
                                  const DiffFilesController::ReloadInputListGetter &getter)
{
    auto const document = qobject_cast<DiffEditorDocument *>(
        DiffEditorController::findOrCreateDocument(vcsId, displayName));
    if (!document)
        return nullptr;
    if (!DiffEditorController::controller(document))
        new DiffFilesController(document, getter);
    EditorManager::activateEditorForDocument(document);
    document->reload();
    return document;
}

void DiffEditorServiceImpl::diffFiles(const FilePath &leftFilePath, const FilePath &rightFilePath)
{
    const QString documentId = Constants::DIFF_EDITOR_PLUGIN + QLatin1String(".DiffFiles.")
                               + leftFilePath.toUrlishString() + QLatin1Char('.')
                               + rightFilePath.toUrlishString();
    const QString title = Tr::tr("Diff Files");
    reload(documentId, title, [leftFilePath, rightFilePath] {
        return externalFilesReloadInputList(leftFilePath, rightFilePath);
    });
}

void DiffEditorServiceImpl::diffModifiedFiles(const FilePaths &filePaths)
{
    const QString documentId = Constants::DIFF_EDITOR_PLUGIN + QLatin1String(".DiffModifiedFiles");
    const QString title = Tr::tr("Diff Modified Files");
    reload(documentId, title, [filePaths] { return modifiedFilesReloadInputList(filePaths); });
}

void DiffEditorServiceImpl::diffDocuments(IDocument *leftDocument, IDocument *rightDocument)
{
    if (!leftDocument || !rightDocument)
        return;

    const QString documentId = Constants::DIFF_EDITOR_PLUGIN + QLatin1String(".DiffDocuments");
    const QPointer<IDocument> leftDoc(leftDocument);
    const QPointer<IDocument> rightDoc(rightDocument);
    // Snapshot at diff-creation time, used as a fallback once a document goes
    // away - pressing reload afterwards must not touch a destroyed IDocument.
    const QString leftInitialTitle = titleOfDocument(leftDocument);
    const QString leftInitialText = textOfDocument(leftDocument);
    const QString rightInitialTitle = titleOfDocument(rightDocument);
    const QString rightInitialText = textOfDocument(rightDocument);

    reload(documentId, Tr::tr("Diff"),
           [leftDoc, leftInitialTitle, leftInitialText,
            rightDoc, rightInitialTitle, rightInitialText] {
        const QString leftTitle = leftDoc ? titleOfDocument(leftDoc) : leftInitialTitle;
        const QString leftText = leftDoc ? textOfDocument(leftDoc) : leftInitialText;
        const QString rightTitle = rightDoc ? titleOfDocument(rightDoc) : rightInitialTitle;
        const QString rightText = rightDoc ? textOfDocument(rightDoc) : rightInitialText;
        return documentsReloadInputList(leftTitle, leftText, rightTitle, rightText);
    });
}

class DiffEditorPlugin final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QtCreatorPlugin" FILE "DiffEditor.json")

private:
    Utils::Result<> initialize(const QStringList &arguments) final;
    QObject *remoteCommand(const QStringList &options, const QString &workingDirectory,
                           const QStringList &arguments) final;
    void updateDiffCurrentFileAction();
    void updateDiffOpenFilesAction();
    void diffCurrentFile();
    void diffOpenFiles();
    void diffExternalFiles();
    void updateRangeComparisonActions();
    void selectRangeForComparison();
    void compareWithSelectedRange();

    QAction *m_diffCurrentFileAction = nullptr;
    QAction *m_diffOpenFilesAction = nullptr;
    QAction *m_selectRangeAction = nullptr;
    QAction *m_compareRangeAction = nullptr;
    QPointer<TextEditorWidget> m_rangeActionWidget;
    QMetaObject::Connection m_selectionChangedConnection;
    std::optional<ComparisonRange> m_selectedRange;
    QMetaObject::Connection m_selectedRangeDestroyedConnection;
    QMetaObject::Connection m_selectedRangeReloadConnection;

    DiffEditorServiceImpl m_service;

#ifdef WITH_TESTS
private slots:
    void testMakePatch_data();
    void testMakePatch();
    void testReadPatch_data();
    void testReadPatch();
    void testChangeSigns_data();
    void testChangeSigns();
    void testInlineDiffGhostSigns();
    void testSideBySideChangeSigns();
    void testChangeSignsToggle();
    void testOptionsMenu();
    void testHighlightChangedCharacters();
    void testHighlightChangedCharactersKeepsPosition();
    void testDuplicateKeepsHighlightChangedCharacters();
    void testMarkTrailingWhitespace();
    void testDuplicateKeepsMarkTrailingWhitespace();
    void testOpenPatch_data();
    void testOpenPatch();
    void testFilterPatch_data();
    void testFilterPatch();
    void testDiffDocuments();
    void testComparisonRange();
    void testRangeComparisonTrailingNewline();
    void testDiffFileIgnoreWhitespaceDoesNotDropFile();
    void testComparisonSelection_data();
    void testComparisonSelection();
    void testComparisonSelectionBlankLine();
    void testComparisonCursor_data();
    void testComparisonCursor();
    void testSelectionRangeReloadBeforeCompare();
    void testRangeComparisonActions();
    void testSingleLineComparisonJump();
    void testRangeComparisonPatch_data();
    void testRangeComparisonPatch();
    void testClosedRangeComparison();
    void testRangeComparisonWithoutSourceJump();
    void testUnifiedRangeComparisonFallsBackToJumpableSide();
    void testDiffFileInfoSourceColumn();
    void testLineAnnotationMapping();
    void testDiffFilesPreservesLines_data();
    void testDiffFilesPreservesLines();
    void testDiffFilesCharacterHighlights_data();
    void testDiffFilesCharacterHighlights();
    void testInlineDiff();
    void testInlineDiffCollapse();
    void testInlineDiffCollapseAddedLines();
    void testInlineDiffCollapseUnchangedFile();
    void testInlineDiffIgnoreWhitespace();
    void testInlineDiffDeclarationLine();
    void testInlineDiffEnclosingFoldLines();
    void testInlineDiffCollapseKeepsDeclaration_data();
    void testInlineDiffCollapseKeepsDeclaration();
    void testInlineDiffFoldedRows();
    void testInlineDiffFoldInCollapsedLines();
    void testInlineDiffPatience();
    void testInlineDiffHistogram();
    void testDiffAlgorithmSettings_data();
    void testDiffAlgorithmSettings();
    void testInlineDiffCopyAsPatch();
    void testInlineDiffGoToFirstChange();
    void testInlineDiffChangeNavigation();
    void testInlineDiffNavigationHistory();
    void testInlineDiffNavigationHistorySideBySide();
    void testInlineDiffNavigationHistoryReenterSide();
    void testInlineDiffNavigationHistoryScroll();
    void testInlineDiffNavigationHistoryCollapsed();
    void testInlineDiffNavigationHistoryBaselineToInline();
    void testInlineDiffScrollBarMarkers();
    void testInlineDiffGoToSource();
    void testInlineDiffGhostSelection();
    void testInlineDiffChunkActions();
    void testInlineDiffBaselineMargin();
    void testDiffFilesUndecodableText();
    void testInlineDiffShrinkingBaseline();
#endif // WITH_TESTS
};

QObject *DiffEditorPlugin::remoteCommand(const QStringList &options,
                                       const QString &workingDirectory, const QStringList &)
{
    if (options.isEmpty())
        return nullptr;
    const QStringList names = {"-merge-base", "-merge-ours", "-merge-theirs", "-merge-result"};
    std::array<Utils::FilePath, 4> files;
    for (int i = 0; i < names.size(); ++i) {
        const int index = options.indexOf(names[i]);
        if (index < 0 || index + 1 >= options.size()) {
            Utils::AsynchronousMessageBox::warning(
                Tr::tr("Cannot Open Merge"),
                Tr::tr("Specify -merge-base, -merge-ours, -merge-theirs and -merge-result."));
            return nullptr;
        }
        const QString path = options.at(index + 1);
        if (!path.isEmpty())
            files[i] = Utils::FilePath::fromString(workingDirectory)
                           .resolvePath(Utils::FilePath::fromUserInput(path));
    }
    return openMergeEditorFromFiles(files, this);
}

Utils::Result<> DiffEditorPlugin::initialize(const QStringList &arguments)
{
    connect(ICore::instance(), &ICore::coreOpened, this, [this, arguments] {
        remoteCommand(arguments, QDir::currentPath(), {});
    });
#ifdef WITH_TESTS
    addTestCreator(createMergeEditorTest);
#endif
    setupDiffEditorFactory();

    //register actions
    ActionContainer *toolsContainer = ActionManager::actionContainer(Core::Constants::M_TOOLS);
    toolsContainer->insertGroup(Core::Constants::G_TOOLS_DEBUG, Constants::G_TOOLS_DIFF);
    ActionContainer *diffContainer = ActionManager::createMenu("Diff");
    diffContainer->menu()->setTitle(Tr::tr("&Diff"));
    toolsContainer->addMenu(diffContainer, Constants::G_TOOLS_DIFF);

    m_diffCurrentFileAction = new QAction(Tr::tr("Diff Current File"), this);
    Command *diffCurrentFileCommand = ActionManager::registerAction(m_diffCurrentFileAction, "DiffEditor.DiffCurrentFile");
    diffCurrentFileCommand->setDefaultKeySequence(QKeySequence(useMacShortcuts ? Tr::tr("Meta+H") : Tr::tr("Ctrl+H")));
    connect(m_diffCurrentFileAction, &QAction::triggered, this, &DiffEditorPlugin::diffCurrentFile);
    diffContainer->addAction(diffCurrentFileCommand);

    m_diffOpenFilesAction = new QAction(Tr::tr("Diff Open Files"), this);
    Command *diffOpenFilesCommand = ActionManager::registerAction(m_diffOpenFilesAction, "DiffEditor.DiffOpenFiles");
    diffOpenFilesCommand->setDefaultKeySequence(QKeySequence(useMacShortcuts ? Tr::tr("Meta+Shift+H") : Tr::tr("Ctrl+Shift+H")));
    connect(m_diffOpenFilesAction, &QAction::triggered, this, &DiffEditorPlugin::diffOpenFiles);
    diffContainer->addAction(diffOpenFilesCommand);

    ActionContainer *textEditorMenu
        = ActionManager::actionContainer(TextEditor::Constants::M_STANDARDCONTEXTMENU);
    if (textEditorMenu) {
        const Id rangeComparisonGroup("DiffEditor.RangeComparison");
        textEditorMenu->appendGroup(rangeComparisonGroup);
        textEditorMenu->addSeparator(rangeComparisonGroup);

        m_selectRangeAction = new QAction(Tr::tr("Set Selection for Comparison"), this);
        Command *selectRangeCommand = ActionManager::registerAction(
            m_selectRangeAction, "DiffEditor.SelectRangeForComparison",
            Context(TextEditor::Constants::C_TEXTEDITOR));
        selectRangeCommand->setAttribute(Command::CA_UpdateText);
        connect(m_selectRangeAction, &QAction::triggered,
                this, &DiffEditorPlugin::selectRangeForComparison);
        textEditorMenu->addAction(selectRangeCommand, rangeComparisonGroup);

        m_compareRangeAction = new QAction(Tr::tr("Compare with Selection"), this);
        Command *compareRangeCommand = ActionManager::registerAction(
            m_compareRangeAction, "DiffEditor.CompareWithSelectedRange",
            Context(TextEditor::Constants::C_TEXTEDITOR));
        connect(m_compareRangeAction, &QAction::triggered,
                this, &DiffEditorPlugin::compareWithSelectedRange);
        textEditorMenu->addAction(compareRangeCommand, rangeComparisonGroup);
    }

    QAction *diffExternalFilesAction = new QAction(Tr::tr("Diff External Files..."), this);
    Command *diffExternalFilesCommand = ActionManager::registerAction(diffExternalFilesAction, "DiffEditor.DiffExternalFiles");
    connect(diffExternalFilesAction, &QAction::triggered, this, &DiffEditorPlugin::diffExternalFiles);
    diffContainer->addAction(diffExternalFilesCommand);

    connect(EditorManager::instance(), &EditorManager::currentEditorChanged,
            this, &DiffEditorPlugin::updateDiffCurrentFileAction);
    connect(EditorManager::instance(), &EditorManager::currentEditorChanged,
            this, &DiffEditorPlugin::updateRangeComparisonActions);
    connect(EditorManager::instance(), &EditorManager::currentDocumentStateChanged,
            this, &DiffEditorPlugin::updateDiffCurrentFileAction);
    connect(EditorManager::instance(), &EditorManager::editorOpened,
            this, &DiffEditorPlugin::updateDiffOpenFilesAction);
    connect(EditorManager::instance(), &EditorManager::editorsClosed,
            this, &DiffEditorPlugin::updateDiffOpenFilesAction);
    connect(EditorManager::instance(), &EditorManager::documentStateChanged,
            this, &DiffEditorPlugin::updateDiffOpenFilesAction);

    updateDiffCurrentFileAction();
    updateDiffOpenFilesAction();
    updateRangeComparisonActions();
    return Utils::ResultOk;
}

void DiffEditorPlugin::updateRangeComparisonActions()
{
    auto *textEditor = qobject_cast<BaseTextEditor *>(EditorManager::currentEditor());
    TextEditorWidget *widget = textEditor ? textEditor->editorWidget() : nullptr;
    if (widget != m_rangeActionWidget) {
        disconnect(m_selectionChangedConnection);
        m_rangeActionWidget = widget;
        if (widget) {
            m_selectionChangedConnection = connect(
                widget, &PlainTextEdit::selectionChanged, this,
                &DiffEditorPlugin::updateRangeComparisonActions);
        }
    }

    const bool hasSelection = widget && widget->textCursor().hasSelection();
    if (m_selectedRange && !m_selectedRange->sourceDocument)
        m_selectedRange.reset();
    if (m_selectRangeAction) {
        QString text = Tr::tr("Set Selection for Comparison");
        if (m_selectedRange) {
            text = hasSelection ? Tr::tr("Replace Selection for Comparison")
                                : Tr::tr("Clear Selection for Comparison");
        }
        m_selectRangeAction->setText(text);
        m_selectRangeAction->setEnabled(m_selectedRange.has_value() || hasSelection);
    }
    if (m_compareRangeAction)
        m_compareRangeAction->setEnabled(m_selectedRange.has_value() && widget);
}

void DiffEditorPlugin::selectRangeForComparison()
{
    auto *textEditor = qobject_cast<BaseTextEditor *>(EditorManager::currentEditor());
    if (!textEditor || !textEditor->editorWidget())
        return;

    TextDocument *document = textEditor->textDocument();
    const QString fileName = titleOfDocument(document);
    m_selectedRange = comparisonRange(textEditor->editorWidget()->textCursor(), fileName,
                                     document->document(), EmptySelection::Reject,
                                     document);
    disconnect(m_selectedRangeDestroyedConnection);
    disconnect(m_selectedRangeReloadConnection);
    if (m_selectedRange) {
        m_selectedRangeDestroyedConnection = connect(
            document->document(), &QObject::destroyed, this, [this] {
                m_selectedRange.reset();
                updateRangeComparisonActions();
            });
        m_selectedRangeReloadConnection = connect(
            document, &TextDocument::aboutToReload, this, [this] {
                if (!m_selectedRange)
                    return;
                stopTrackingComparisonRange(*m_selectedRange);
                m_selectedRange->jumpToSource = false;
                updateRangeComparisonActions();
            });
    }
    if (m_selectedRange)
        textEditor->editorWidget()->setTextCursor(m_selectedRange->cursor);
    updateRangeComparisonActions();
}

void DiffEditorPlugin::compareWithSelectedRange()
{
    if (!m_selectedRange || !m_selectedRange->sourceDocument) {
        m_selectedRange.reset();
        updateRangeComparisonActions();
        return;
    }

    auto *textEditor = qobject_cast<BaseTextEditor *>(EditorManager::currentEditor());
    if (!textEditor || !textEditor->editorWidget())
        return;

    TextDocument *document = textEditor->textDocument();
    const QString fileName = titleOfDocument(document);
    const ComparisonRange left = currentComparisonRange(*m_selectedRange);
    const QTextCursor cursor = comparisonCursor(textEditor->editorWidget()->textCursor(), left);
    const std::optional<ComparisonRange> currentRange
        = comparisonRange(cursor, fileName, document->document(), EmptySelection::Allow,
                          document);
    if (!currentRange)
        return;

    const ComparisonRange right = *currentRange;
    textEditor->editorWidget()->setTextCursor(right.cursor);
    const auto trackedLeft = std::make_shared<ComparisonRange>(trackComparisonRange(left));
    const auto trackedRight = std::make_shared<ComparisonRange>(trackComparisonRange(right));
    const QString documentId = QLatin1String(Constants::DIFF_EDITOR_PLUGIN)
                               + ".DiffTextRanges." + QUuid::createUuid().toString();
    QPointer<DiffEditorDocument> comparisonDocument = reload(
        documentId, Tr::tr("Compare Text Ranges"), [trackedLeft, trackedRight] {
            return QList<ReloadInput>{comparisonReloadInput(currentComparisonRange(*trackedLeft),
                                                           currentComparisonRange(*trackedRight))};
    });
    if (!comparisonDocument)
        return;

    auto *refreshTimer = new QTimer(comparisonDocument);
    refreshTimer->setSingleShot(true);
    refreshTimer->setInterval(250);
    connect(refreshTimer, &QTimer::timeout, comparisonDocument, [comparisonDocument] {
        if (DiffEditorController *controller = DiffEditorController::controller(comparisonDocument))
            controller->requestReload();
    });
    const auto scheduleRefresh = [refreshTimer](int, int, int) {
        refreshTimer->start();
    };
    const auto stopTrackingOnReload = [refreshTimer](
                                          const std::shared_ptr<ComparisonRange> &trackedRange) {
        return [refreshTimer, trackedRange] {
            stopTrackingComparisonRange(*trackedRange);
            trackedRange->jumpToSource = false;
            refreshTimer->stop();
        };
    };
    if (left.sourceTextDocument) {
        connect(left.sourceTextDocument, &TextDocument::aboutToReload, comparisonDocument,
                stopTrackingOnReload(trackedLeft));
    }
    if (right.sourceTextDocument) {
        connect(right.sourceTextDocument, &TextDocument::aboutToReload, comparisonDocument,
                stopTrackingOnReload(trackedRight));
    }
    connect(EditorManager::instance(), &EditorManager::documentClosed, comparisonDocument,
            [trackedLeft, trackedRight, refreshTimer](IDocument *closedDocument) {
                for (const auto &range : {trackedLeft, trackedRight}) {
                    if (range->sourceTextDocument == closedDocument) {
                        stopTrackingComparisonRange(*range);
                        range->jumpToSource = false;
                        refreshTimer->start();
                    }
                }
            });
    if (left.sourceDocument) {
        connect(left.sourceDocument, &QTextDocument::contentsChange, comparisonDocument,
                scheduleRefresh);
    }
    if (right.sourceDocument && right.sourceDocument != left.sourceDocument) {
        connect(right.sourceDocument, &QTextDocument::contentsChange, comparisonDocument,
                scheduleRefresh);
    }
    const auto schedulePathRefresh = [refreshTimer] { refreshTimer->start(); };
    if (left.sourceTextDocument) {
        connect(left.sourceTextDocument, &IDocument::filePathChanged, comparisonDocument,
                schedulePathRefresh);
    }
    if (right.sourceTextDocument && right.sourceTextDocument != left.sourceTextDocument) {
        connect(right.sourceTextDocument, &IDocument::filePathChanged, comparisonDocument,
                schedulePathRefresh);
    }
    m_selectedRange.reset();
    disconnect(m_selectedRangeDestroyedConnection);
    disconnect(m_selectedRangeReloadConnection);
    updateRangeComparisonActions();
}

void DiffEditorPlugin::updateDiffCurrentFileAction()
{
    auto textDocument = currentTextDocument();
    // files under version control can always be diffed, others only have
    // unsaved changes to show
    const bool enabled = textDocument
                         && (textDocument->isModified()
                             || (!textDocument->filePath().isEmpty()
                                 && Core::VcsManager::findVersionControlForDirectory(
                                     textDocument->filePath().parentDir())));
    m_diffCurrentFileAction->setEnabled(enabled);
}

void DiffEditorPlugin::updateDiffOpenFilesAction()
{
    const bool enabled = anyOf(DocumentModel::openedDocuments(), [](IDocument *doc) {
            QTC_ASSERT(doc, return false);
            return doc->isModified() && qobject_cast<TextDocument *>(doc);
        });
    m_diffOpenFilesAction->setEnabled(enabled);
}

void DiffEditorPlugin::diffCurrentFile()
{
    auto textDocument = currentTextDocument();
    if (!textDocument)
        return;

    const FilePath filePath = textDocument->filePath();
    if (filePath.isEmpty())
        return;

    // Files tracked by version control get the VCS diff, e.g. git's inline
    // diff against the index, which can also stage blocks of changes. Others
    // (including untracked files inside a checkout) are compared against
    // their saved contents.
    FilePath topLevel;
    Core::IVersionControl *versionControl
        = Core::VcsManager::findVersionControlForDirectory(filePath.parentDir(), &topLevel);
    if (versionControl
        && versionControl->managesFile(topLevel,
                                       filePath.relativeChildPath(topLevel).path())) {
        versionControl->vcsDiff(topLevel, filePath.relativeChildPath(topLevel));
        return;
    }

    // The inline diff editor requires a text editor for the document; custom
    // text based editors and too large documents get the classic diff view.
    IEditor *inlineEditor = nullptr;
    auto textEditor = qobject_cast<BaseTextEditor *>(EditorManager::currentEditor());
    if (textEditor && textEditor->editorWidget()
        && textEditor->document() == textDocument) {
        const TextDocumentPtr document = textEditor->editorWidget()->textDocumentPtr();
        InlineDiffBaseline baseline;
        baseline.id = "saved";
        baseline.displayName = Tr::tr("Saved");
        baseline.fetchText = [filePath, format = document->format()](
                                 const InlineDiffBaseline::TextCallback &callback) mutable {
            const TextFileFormat::ReadResult result = format.readFile(filePath,
                                                                      format.encoding());
            if (result.code == TextFileFormat::ReadSuccess)
                callback(result.content);
            else if (result.code == TextFileFormat::ReadIOError)
                callback(QString()); // file not saved yet, everything is added
            else
                callback(Utils::ResultError(
                    Tr::tr("Cannot read \"%1\".").arg(filePath.toUserOutput())));
        };
        inlineEditor = openInlineDiffEditor(
            document, baseline, Tr::tr("%1 (Modified vs. Saved)").arg(filePath.fileName()));
    }
    if (!inlineEditor) {
        const QString documentId = Constants::DIFF_EDITOR_PLUGIN + QLatin1String(".Diff.")
                + filePath.toUrlishString();
        const QString title = Tr::tr("Diff \"%1\"").arg(filePath.toUserOutput());
        reload(documentId, title, [filePath] { return reloadInputHelper(filePath); });
    }
}

void DiffEditorPlugin::diffOpenFiles()
{
    const QString documentId = Constants::DIFF_EDITOR_PLUGIN + QLatin1String(".DiffOpenFiles");
    const QString title = Tr::tr("Diff Open Files");
    reload(documentId, title, openFilesReloadInputList);
}

void DiffEditorPlugin::diffExternalFiles()
{
    const FilePath filePath1 = FileUtils::getOpenFilePath(Tr::tr("Select First File for Diff"));
    if (filePath1.isEmpty())
        return;
    if (EditorManager::skipOpeningBigTextFile(filePath1))
        return;
    const FilePath filePath2 = FileUtils::getOpenFilePath(Tr::tr("Select Second File for Diff"));
    if (filePath2.isEmpty())
        return;
    if (EditorManager::skipOpeningBigTextFile(filePath2))
        return;

    const QString documentId = QLatin1String(Constants::DIFF_EDITOR_PLUGIN)
            + ".DiffExternalFiles." + filePath1.toUrlishString() + '.' + filePath2.toUrlishString();
    const QString title = Tr::tr("Diff \"%1\", \"%2\"").arg(filePath1.toUserOutput(), filePath2.toUserOutput());
    reload(documentId, title, [filePath1, filePath2] {
        return externalFilesReloadInputList(filePath1, filePath2);
    });
}

} // namespace DiffEditor::Internal

#ifdef WITH_TESTS

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QScrollBar>
#include <QSpinBox>
#include <QTest>
#include <QTimer>

#include "diffutils.h"

#include <utils/temporarydirectory.h>

Q_DECLARE_METATYPE(DiffEditor::ChunkData)
Q_DECLARE_METATYPE(DiffEditor::FileData)
Q_DECLARE_METATYPE(DiffEditor::ChunkSelection)

static inline QString _(const char *string) { return QString::fromLatin1(string); }

void DiffEditor::Internal::DiffEditorPlugin::testChangeSigns_data()
{
    QTest::addColumn<QString>("leftText");
    QTest::addColumn<QString>("rightText");
    QTest::addColumn<bool>("whitespaceOnly");

    QTest::newRow("indentation") << QString("foo") << QString("    foo") << true;
    QTest::newRow("tabs") << QString("    foo") << QString("\tfoo") << true;
    QTest::newRow("trailing space") << QString("foo") << QString("foo ") << true;
    QTest::newRow("internal space") << QString("foo bar") << QString("foobar") << true;
    QTest::newRow("blank line") << QString("") << QString(" \t") << true;
    QTest::newRow("identical") << QString("foo") << QString("foo") << false;
    QTest::newRow("replacement") << QString("foo") << QString("bar") << false;
    QTest::newRow("nonbreaking space")
        << QString("foo") << QString("foo\u00a0") << false;
    QTest::newRow("Unicode separator")
        << QString("foo") << QString("foo\u2003") << false;
}

void DiffEditor::Internal::DiffEditorPlugin::testChangeSigns()
{
    const QChar addedSign = TextEditor::Constants::DIFF_ADDED_LINE_SIGN;
    const QChar removedSign = TextEditor::Constants::DIFF_REMOVED_LINE_SIGN;
    const QChar whitespaceSign = TextEditor::Constants::DIFF_WHITESPACE_CHANGE_SIGN;
    QFETCH(QString, leftText);
    QFETCH(QString, rightText);
    QFETCH(bool, whitespaceOnly);

    RowData row{TextLineData(leftText), TextLineData(rightText)};
    QCOMPARE(DiffUtils::isWhitespaceOnlyChange(row), whitespaceOnly);
    QCOMPARE(DiffUtils::changeSign(row, LeftSide), whitespaceOnly ? whitespaceSign : removedSign);
    QCOMPARE(DiffUtils::changeSign(row, RightSide), whitespaceOnly ? whitespaceSign : addedSign);

    DiffEditorWidgetController controller(nullptr);
    const DiffEditorInput input(&controller);
    UnifiedDiffData data;
    ChunkData chunk;
    chunk.rows = {row};
    DiffSelections selections;
    int blockNumber = 0;
    data.setChunk(input, chunk, false, &blockNumber, &selections);
    QCOMPARE(data.m_diffSigns.value(1), whitespaceOnly ? whitespaceSign : removedSign);
    QCOMPARE(data.m_diffSigns.value(2), whitespaceOnly ? whitespaceSign : addedSign);

    row.equal = true;
    QVERIFY(!DiffUtils::isWhitespaceOnlyChange(row));
    row.equal = false;
    row.line[LeftSide] = TextLineData(TextLineData::Separator);
    QVERIFY(!DiffUtils::isWhitespaceOnlyChange(row));
    QCOMPARE(DiffUtils::changeSign(row, RightSide), addedSign);
    row.line[LeftSide] = TextLineData(leftText);
    row.line[RightSide] = TextLineData(TextLineData::Separator);
    QVERIFY(!DiffUtils::isWhitespaceOnlyChange(row));
    QCOMPARE(DiffUtils::changeSign(row, LeftSide), removedSign);
}

void DiffEditor::Internal::DiffEditorPlugin::testSideBySideChangeSigns()
{
    RowData whitespace{TextLineData("foo"), TextLineData(" foo")};
    RowData replacement{TextLineData("old"), TextLineData("new")};
    RowData context{TextLineData("same"), TextLineData("same")};
    context.equal = true;
    RowData added{TextLineData(TextLineData::Separator), TextLineData("added")};
    RowData removed{TextLineData("removed"), TextLineData(TextLineData::Separator)};
    ChunkData changed;
    changed.startingLineNumber = {3, 3};
    changed.rows = {whitespace, replacement, context, added, removed};
    ChunkData skipped;
    skipped.contextChunk = true;
    skipped.rows = {context};
    FileData file;
    file.fileInfo[LeftSide].fileName = "left.txt";
    file.fileInfo[RightSide].fileName = "right.txt";
    file.chunks = {changed, skipped};
    SideBySideDiffEditorWidget widget;
    widget.setDiff({file, file});
    QTRY_COMPARE(widget.diffData(LeftSide).m_fileInfo.size(), 2);
    const QChar dot = TextEditor::Constants::DIFF_WHITESPACE_CHANGE_SIGN;
    const QChar minus = TextEditor::Constants::DIFF_REMOVED_LINE_SIGN;
    const QChar plus = TextEditor::Constants::DIFF_ADDED_LINE_SIGN;
    const QHash<int, QChar> leftSigns{{2, dot}, {3, minus}, {6, minus},
                                    {10, dot}, {11, minus}, {14, minus}};
    const QHash<int, QChar> rightSigns{{2, dot}, {3, plus}, {5, plus},
                                     {10, dot}, {11, plus}, {13, plus}};
    QCOMPARE(widget.diffData(LeftSide).m_diffSigns, leftSigns);
    QCOMPARE(widget.diffData(RightSide).m_diffSigns, rightSigns);
    for (DiffSide side : {LeftSide, RightSide}) {
        const SideDiffData data = widget.diffData(side);
        QVERIFY(data.isFileLine(0));
        QVERIFY(data.isChunkLine(1));
        QVERIFY(data.isChunkLine(7));
        QVERIFY(data.isFileLine(8));
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testChangeSignsToggle()
{
    const bool previous = TextEditor::displaySettings().markDiffChangeSigns();
    const QScopeGuard restore([previous] {
        TextEditor::displaySettings().markDiffChangeSigns.setValue(previous);
        TextEditor::displaySettings().writeSettings();
    });
    IEditor *editor = EditorManager::openEditorWithContents(
        Constants::DIFF_EDITOR_ID, nullptr, QByteArray("--- a/a.txt\n+++ b/a.txt\n"
                                                     "@@ -1 +1 @@\n-old\n+new\n"));
    QVERIFY(editor);
    const QScopeGuard close([editor] { EditorManager::closeEditors({editor}, false); });
    QAction *action = editor->toolBar()->findChild<QAction *>("DiffEditorChangeSignsAction");
    QVERIFY(action);
    QCOMPARE(action->isChecked(), previous);
    action->trigger();
    QCOMPARE(TextEditor::displaySettings().markDiffChangeSigns(), !previous);
    QCOMPARE(action->isChecked(), !previous);
    action->trigger();
    QCOMPARE(TextEditor::displaySettings().markDiffChangeSigns(), previous);
    TextEditor::displaySettings().markDiffChangeSigns.setValue(!previous);
    QCOMPARE(action->isChecked(), !previous);
}

void DiffEditor::Internal::DiffEditorPlugin::testOptionsMenu()
{
    IEditor *editor = EditorManager::openEditorWithContents(
        Constants::DIFF_EDITOR_ID, nullptr, QByteArray("--- a/a.txt\n+++ b/a.txt\n"
                                                     "@@ -1 +1 @@\n-old\n+new\n"));
    QVERIFY(editor);
    const QScopeGuard close([editor] { EditorManager::closeEditors({editor}, false); });
    QToolButton *button = editor->toolBar()->findChild<QToolButton *>("DiffEditorOptionsButton");
    QVERIFY(button);
    QCOMPARE(button->text(), QString("Options"));
    QMenu *menu = button->menu();
    QVERIFY(menu);
    const QList<QAction *> actions = menu->actions();
    QCOMPARE(actions.size(), 4);
    QCOMPARE(actions.at(0)->text(), QString("Ignore Whitespace"));
    QCOMPARE(actions.at(1)->text(), QString("Show Change Signs"));
    QCOMPARE(actions.at(2)->text(), QString("Highlight Changed Characters"));
    QCOMPARE(actions.at(3)->text(), QString("Mark Trailing Whitespace"));
    QVERIFY(Utils::allOf(actions, [](QAction *action) { return action->isCheckable(); }));
    QVERIFY(Utils::allOf(actions, [menu](QAction *action) {
        return action->parent() == menu;
    }));
}

void DiffEditor::Internal::DiffEditorPlugin::testHighlightChangedCharacters()
{
    DiffEditorWidgetController controller(nullptr);
    SelectableTextEditorWidget widget("DiffEditor.Test");
    for (DiffSide side : {LeftSide, RightSide}) {
        const DiffSelection charSelection{&controller.m_charFormat[side], 0, 3};
        const DiffSelection lineSelection{&controller.m_lineFormat[side]};
        controller.m_highlightChangedCharacters = true;
        widget.setFormatReplacements(controller.formatReplacements());
        QCOMPARE(widget.displayedFormat(charSelection), &controller.m_charFormat[side]);
        controller.m_highlightChangedCharacters = false;
        widget.setFormatReplacements(controller.formatReplacements());
        QCOMPARE(widget.displayedFormat(charSelection), &controller.m_lineFormat[side]);
        QCOMPARE(widget.displayedFormat(lineSelection), &controller.m_lineFormat[side]);
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testHighlightChangedCharactersKeepsPosition()
{
    QByteArray patch = "--- a/a.txt\n+++ b/a.txt\n@@ -1,40 +1,40 @@\n";
    for (int i = 0; i < 40; ++i)
        patch += "-old" + QByteArray::number(i) + '\n';
    for (int i = 0; i < 40; ++i)
        patch += "+new" + QByteArray::number(i) + '\n';
    TemporaryDirectory tempDir("qtc-diffeditor-XXXXXX");
    QVERIFY(tempDir.isValid());
    const FilePath filePath = tempDir.filePath("test.patch");
    QVERIFY(filePath.writeFileContents(patch));
    IEditor *editor = EditorManager::openEditor(filePath, Constants::DIFF_EDITOR_ID);
    QVERIFY(editor);
    const QScopeGuard close([editor] { EditorManager::closeEditors({editor}, false); });
    QAction *action = editor->toolBar()->findChild<QAction *>(
        "DiffEditorCharacterChangesAction");
    QVERIFY(action);
    const bool previous = action->isChecked();
    const QScopeGuard restore([action, previous] { action->setChecked(previous); });
    const auto renderedWidget = [editor]() -> SelectableTextEditorWidget * {
        const QList<SelectableTextEditorWidget *> widgets
            = editor->widget()->findChildren<SelectableTextEditorWidget *>();
        for (SelectableTextEditorWidget *widget : widgets) {
            if (widget->toPlainText().contains("new39"))
                return widget;
        }
        return nullptr;
    };
    QTRY_VERIFY(renderedWidget());
    SelectableTextEditorWidget *widget = renderedWidget();
    widget->moveCursor(QTextCursor::End);
    const int blockNumber = widget->textCursor().blockNumber();
    QVERIFY(blockNumber > 0);
    const QTextDocument *document = widget->document();
    for (int i = 0; i < 2; ++i) {
        action->toggle();
        QCOMPARE(widget->document(), document);
        QCOMPARE(widget->textCursor().blockNumber(), blockNumber);
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testMarkTrailingWhitespace()
{
    RowData context{TextLineData("same  "), TextLineData("same  ")};
    context.equal = true;
    RowData modified{TextLineData("old"), TextLineData("new \t")};
    RowData removed{TextLineData("gone "), TextLineData(TextLineData::Separator)};
    RowData added{TextLineData(TextLineData::Separator), TextLineData("added ")};
    RowData clean{TextLineData(TextLineData::Separator), TextLineData("clean")};
    RowData crlf{TextLineData(TextLineData::Separator), TextLineData("crlf \r")};
    RowData plainCrlf{TextLineData(TextLineData::Separator), TextLineData("plain\r")};
    ChunkData chunk;
    chunk.rows = {context, modified, removed, added, clean, crlf, plainCrlf};

    using Ranges = QList<std::pair<int, int>>;
    const auto rangesIn = [](const DiffSelections &selections, const QTextCharFormat *format) {
        Ranges ranges;
        for (const QList<DiffSelection> &line : selections) {
            for (const DiffSelection &selection : line) {
                if (selection.format == format)
                    ranges.append({selection.start, selection.end});
            }
        }
        return ranges;
    };

    // Unified: " same  ", "-old", "-gone ", "+new \t", "+added ", "+clean".
    DiffEditorWidgetController controller(nullptr);
    const DiffEditorInput input(&controller);
    UnifiedDiffData data;
    DiffSelections selections;
    int blockNumber = 0;
    data.setChunk(input, chunk, false, &blockNumber, &selections);
    QCOMPARE(rangesIn(selections, &controller.m_trailingWhitespaceFormat),
             Ranges({{4, 6}, {6, 7}, {5, 7}}));

    SelectableTextEditorWidget editor("DiffEditor.Test");
    const DiffSelection trailing{&controller.m_trailingWhitespaceFormat, 4, 6};
    editor.setFormatReplacements(controller.formatReplacements());
    QCOMPARE(editor.displayedFormat(trailing), &controller.m_trailingWhitespaceFormat);
    controller.m_markTrailingWhitespace = false;
    editor.setFormatReplacements(controller.formatReplacements());
    QCOMPARE(editor.displayedFormat(trailing), nullptr);

    FileData file;
    file.fileInfo[LeftSide].fileName = "left.txt";
    file.fileInfo[RightSide].fileName = "right.txt";
    file.chunks = {chunk};
    SideBySideDiffEditorWidget widget;
    const auto sideBySideRanges = [&widget] {
        const QTextCharFormat format = TextEditor::globalFontSettings().data().toTextCharFormat(
            TextEditor::C_DIFF_SOURCE_CHAR);
        Ranges ranges;
        for (const QList<DiffSelection> &line : widget.selections(RightSide)) {
            for (const DiffSelection &selection : line) {
                if (selection.format && *selection.format == format)
                    ranges.append({selection.start, selection.end});
            }
        }
        return ranges;
    };
    // Right side: "same  ", "new \t", "", "added ", "clean", "crlf \r", "plain\r".
    widget.setDiff({file});
    QTRY_COMPARE(widget.diffData(RightSide).m_fileInfo.size(), 1);
    QCOMPARE(sideBySideRanges(), Ranges({{3, 5}, {5, 6}, {4, 6}}));

    // The marker must not cut the line background out of its row.
    const QTextCharFormat lineFormat = TextEditor::globalFontSettings().data().toTextCharFormat(
        TextEditor::C_DIFF_DEST_LINE);
    int fullLines = 0;
    for (const QList<DiffSelection> &line : widget.selections(RightSide)) {
        for (const DiffSelection &selection : line) {
            if (selection.format && *selection.format == lineFormat && selection.start == -1
                && selection.end == -1) {
                ++fullLines;
            }
        }
    }
    QCOMPARE(fullLines, 5);
}

void DiffEditor::Internal::DiffEditorPlugin::testDuplicateKeepsHighlightChangedCharacters()
{
    IEditor *editor = EditorManager::openEditorWithContents(
        Constants::DIFF_EDITOR_ID, nullptr, QByteArray("--- a/a.txt\n+++ b/a.txt\n"
                                                     "@@ -1 +1 @@\n-old\n+new\n"));
    QVERIFY(editor);
    const QScopeGuard close([editor] { EditorManager::closeEditors({editor}, false); });
    const char name[] = "DiffEditorCharacterChangesAction";
    QAction *action = editor->toolBar()->findChild<QAction *>(name);
    QVERIFY(action);
    const bool previous = action->isChecked();
    const QScopeGuard restore([action, previous] { action->setChecked(previous); });
    action->setChecked(false);
    ICore::settings()->setValue("DiffEditor/HighlightChangedCharacters", true);
    IEditor *copy = editor->duplicate();
    QVERIFY(copy);
    const QScopeGuard closeCopy([copy] { EditorManager::closeEditors({copy}, false); });
    QAction *copyAction = copy->toolBar()->findChild<QAction *>(name);
    QVERIFY(copyAction);
    QVERIFY(!copyAction->isChecked());
}

void DiffEditor::Internal::DiffEditorPlugin::testDuplicateKeepsMarkTrailingWhitespace()
{
    IEditor *editor = EditorManager::openEditorWithContents(
        Constants::DIFF_EDITOR_ID, nullptr, QByteArray("--- a/a.txt\n+++ b/a.txt\n"
                                                     "@@ -1 +1 @@\n-old\n+new \n"));
    QVERIFY(editor);
    const QScopeGuard close([editor] { EditorManager::closeEditors({editor}, false); });
    const char name[] = "DiffEditorTrailingWhitespaceAction";
    QAction *action = editor->toolBar()->findChild<QAction *>(name);
    QVERIFY(action);
    const bool previous = action->isChecked();
    const QScopeGuard restore([action, previous] { action->setChecked(previous); });
    action->setChecked(false);
    ICore::settings()->setValue("DiffEditor/MarkTrailingWhitespace", true);
    IEditor *copy = editor->duplicate();
    QVERIFY(copy);
    const QScopeGuard closeCopy([copy] { EditorManager::closeEditors({copy}, false); });
    QAction *copyAction = copy->toolBar()->findChild<QAction *>(name);
    QVERIFY(copyAction);
    QVERIFY(!copyAction->isChecked());
}

void DiffEditor::Internal::DiffEditorPlugin::testMakePatch_data()
{
    QTest::addColumn<ChunkData>("sourceChunk");
    QTest::addColumn<bool>("lastChunk");
    QTest::addColumn<QString>("patchText");

    const QString fileName = "a.txt";
    const QString header = "--- " + fileName + "\n+++ " + fileName + '\n';

    QList<RowData> rows;
    rows << RowData(_("ABCD"), TextLineData::Separator);
    rows << RowData(_("EFGH"));
    ChunkData chunk;
    chunk.rows = rows;
    QString patchText = header + "@@ -1,2 +1,1 @@\n"
                                 "-ABCD\n"
                                 " EFGH\n";
    QTest::newRow("Simple not a last chunk") << chunk
                            << false
                            << patchText;

    ///////////

    // chunk the same here
    patchText = header + "@@ -1,2 +1,1 @@\n"
                         "-ABCD\n"
                         " EFGH\n"
                         "\\ No newline at end of file\n";

    QTest::newRow("Simple last chunk") << chunk
                            << true
                            << patchText;

    ///////////

    rows.clear();
    rows << RowData(_("ABCD"));
    rows << RowData(_(""), TextLineData::Separator);
    chunk.rows = rows;
    patchText = header + "@@ -1,1 +1,1 @@\n"
                         "-ABCD\n"
                         "+ABCD\n"
                         "\\ No newline at end of file\n";

    QTest::newRow("EOL in last line removed") << chunk
                            << true
                            << patchText;

    ///////////

    // chunk the same here
    patchText = header + "@@ -1,2 +1,1 @@\n"
                         " ABCD\n"
                         "-\n";

    QTest::newRow("Last empty line removed") << chunk
                            << false
                            << patchText;

    ///////////

    rows.clear();
    rows << RowData(_("ABCD"));
    rows << RowData(_(""), TextLineData::Separator);
    rows << RowData(_(""), TextLineData::Separator);
    chunk.rows = rows;
    patchText = header + "@@ -1,2 +1,1 @@\n"
                         "-ABCD\n"
                         "-\n"
                         "+ABCD\n"
                         "\\ No newline at end of file\n";

    QTest::newRow("Two last EOLs removed") << chunk
                            << true
                            << patchText;

    ///////////

    rows.clear();
    rows << RowData(_("ABCD"));
    rows << RowData(TextLineData::Separator, _(""));
    chunk.rows = rows;
    patchText = header + "@@ -1,1 +1,1 @@\n"
                         "-ABCD\n"
                         "\\ No newline at end of file\n"
                         "+ABCD\n";

    QTest::newRow("EOL to last line added") << chunk
                            << true
                            << patchText;

    ///////////

    // chunk the same here
    patchText = header + "@@ -1,1 +1,2 @@\n"
                         " ABCD\n"
                         "+\n";

    QTest::newRow("Last empty line added") << chunk
                            << false
                            << patchText;

    ///////////

    rows.clear();
    rows << RowData(_("ABCD"), _("EFGH"));
    chunk.rows = rows;
    patchText = header + "@@ -1,1 +1,1 @@\n"
                         "-ABCD\n"
                         "+EFGH\n";

    QTest::newRow("Last line with a newline modified") << chunk
                            << false
                            << patchText;

    ///////////

    rows.clear();
    rows << RowData(_("ABCD"), _("EFGH"));
    rows << RowData(_(""));
    chunk.rows = rows;
    patchText = header + "@@ -1,2 +1,2 @@\n"
                         "-ABCD\n"
                         "+EFGH\n"
                         " \n";
    QTest::newRow("Not a last line with a newline modified") << chunk
                            << false
                            << patchText;

    ///////////

    rows.clear();
    rows << RowData(_("ABCD"), _("EFGH"));
    chunk.rows = rows;
    patchText = header + "@@ -1,1 +1,1 @@\n"
                         "-ABCD\n"
                         "\\ No newline at end of file\n"
                         "+EFGH\n"
                         "\\ No newline at end of file\n";

    QTest::newRow("Last line without a newline modified") << chunk
                            << true
                            << patchText;

    ///////////

    // chunk the same here
    patchText = header + "@@ -1,1 +1,1 @@\n"
                         "-ABCD\n"
                         "+EFGH\n";
    QTest::newRow("Not a last line without a newline modified") << chunk
                            << false
                            << patchText;

    ///////////

    rows.clear();
    rows << RowData(_("ABCD"), _("EFGH"));
    rows << RowData(_("IJKL"));
    chunk.rows = rows;
    patchText = header + "@@ -1,2 +1,2 @@\n"
                         "-ABCD\n"
                         "+EFGH\n"
                         " IJKL\n"
                         "\\ No newline at end of file\n";

    QTest::newRow("Last but one line modified, last line without a newline")
            << chunk
            << true
            << patchText;

    ///////////

    // chunk the same here
    patchText = header + "@@ -1,2 +1,2 @@\n"
                         "-ABCD\n"
                         "+EFGH\n"
                         " IJKL\n";

    QTest::newRow("Last but one line modified, last line with a newline")
            << chunk
            << false
            << patchText;

    ///////////

    rows.clear();
    rows << RowData(_("ABCD"));
    rows << RowData(TextLineData::Separator, _(""));
    rows << RowData(_(""), _("EFGH"));
    chunk.rows = rows;
    patchText = header + "@@ -1,1 +1,3 @@\n"
                         " ABCD\n"
                         "+\n"
                         "+EFGH\n"
                         "\\ No newline at end of file\n";

    QTest::newRow("Blank line followed by No newline")
            << chunk
            << true
            << patchText;
}

void DiffEditor::Internal::DiffEditorPlugin::testMakePatch()
{
    QFETCH(ChunkData, sourceChunk);
    QFETCH(bool, lastChunk);
    QFETCH(QString, patchText);

    const QString fileName = "a.txt";
    const QString result = DiffUtils::makePatch(sourceChunk, fileName, fileName, lastChunk);

    QCOMPARE(result, patchText);

    const std::optional<QList<FileData>> resultList = DiffUtils::readPatch(result);
    const bool ok = resultList.has_value();

    QVERIFY(ok);
    QCOMPARE(resultList->count(), 1);
    for (int i = 0; i < resultList->count(); i++) {
        const FileData &resultFileData = resultList->at(i);
        QCOMPARE(resultFileData.fileInfo[LeftSide].fileName, fileName);
        QCOMPARE(resultFileData.fileInfo[RightSide].fileName, fileName);
        QCOMPARE(resultFileData.chunks.count(), 1);
        for (int j = 0; j < resultFileData.chunks.count(); j++) {
            const ChunkData &resultChunkData = resultFileData.chunks.at(j);
            QCOMPARE(resultChunkData.startingLineNumber[LeftSide], sourceChunk.startingLineNumber[LeftSide]);
            QCOMPARE(resultChunkData.startingLineNumber[RightSide], sourceChunk.startingLineNumber[RightSide]);
            QCOMPARE(resultChunkData.contextChunk, sourceChunk.contextChunk);
            QCOMPARE(resultChunkData.rows.count(), sourceChunk.rows.count());
            for (int k = 0; k < sourceChunk.rows.count(); k++) {
                const RowData &sourceRowData = sourceChunk.rows.at(k);
                const RowData &resultRowData = resultChunkData.rows.at(k);
                QCOMPARE(resultRowData.equal, sourceRowData.equal);
                QCOMPARE(resultRowData.line[LeftSide].text, sourceRowData.line[LeftSide].text);
                QCOMPARE(resultRowData.line[LeftSide].textLineType, sourceRowData.line[LeftSide].textLineType);
                QCOMPARE(resultRowData.line[RightSide].text, sourceRowData.line[RightSide].text);
                QCOMPARE(resultRowData.line[RightSide].textLineType, sourceRowData.line[RightSide].textLineType);
            }
        }
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testReadPatch_data()
{
    QTest::addColumn<QString>("sourcePatch");
    QTest::addColumn<QList<FileData>>("fileDataList");

    QString patch = "diff --git a/src/plugins/diffeditor/diffeditor.cpp b/src/plugins/diffeditor/diffeditor.cpp\n"
                    "index eab9e9b..082c135 100644\n"
                    "--- a/src/plugins/diffeditor/diffeditor.cpp\n"
                    "+++ b/src/plugins/diffeditor/diffeditor.cpp\n"
                    "@@ -187,9 +187,6 @@ void DiffEditor::ctor()\n"
                    "     m_controller = m_document->controller();\n"
                    "     m_guiController = new DiffEditorGuiController(m_controller, this);\n"
                    " \n"
                    "-//    m_sideBySideEditor->setDiffEditorGuiController(m_guiController);\n"
                    "-//    m_unifiedEditor->setDiffEditorGuiController(m_guiController);\n"
                    "-\n"
                    "     connect(m_controller, SIGNAL(cleared(QString)),\n"
                    "             this, SLOT(slotCleared(QString)));\n"
                    "     connect(m_controller, SIGNAL(diffContentsChanged(QList<DiffEditorController::DiffFilesContents>,QString)),\n"
                    "diff --git a/src/plugins/diffeditor/diffutils.cpp b/src/plugins/diffeditor/diffutils.cpp\n"
                    "index 2f641c9..f8ff795 100644\n"
                    "--- a/src/plugins/diffeditor/diffutils.cpp\n"
                    "+++ b/src/plugins/diffeditor/diffutils.cpp\n"
                    "@@ -464,5 +464,12 @@ QString DiffUtils::makePatch(const ChunkData &chunkData,\n"
                    "     return diffText;\n"
                    " }\n"
                    " \n"
                    "+FileData DiffUtils::makeFileData(const QString &patch)\n"
                    "+{\n"
                    "+    FileData fileData;\n"
                    "+\n"
                    "+    return fileData;\n"
                    "+}\n"
                    "+\n"
                    " } // namespace Internal\n"
                    " } // namespace DiffEditor\n"
                    "diff --git a/new b/new\n"
                    "new file mode 100644\n"
                    "index 0000000..257cc56\n"
                    "--- /dev/null\n"
                    "+++ b/new\n"
                    "@@ -0,0 +1 @@\n"
                    "+foo\n"
                    "diff --git a/deleted b/deleted\n"
                    "deleted file mode 100644\n"
                    "index 257cc56..0000000\n"
                    "--- a/deleted\n"
                    "+++ /dev/null\n"
                    "@@ -1 +0,0 @@\n"
                    "-foo\n"
                    "diff --git a/empty b/empty\n"
                    "new file mode 100644\n"
                    "index 0000000..e69de29\n"
                    "diff --git a/empty b/empty\n"
                    "deleted file mode 100644\n"
                    "index e69de29..0000000\n"
                    "diff --git a/file a.txt b/file b.txt\n"
                    "similarity index 99%\n"
                    "copy from file a.txt\n"
                    "copy to file b.txt\n"
                    "index 1234567..9876543\n"
                    "--- a/file a.txt\n"
                    "+++ b/file b.txt\n"
                    "@@ -20,3 +20,3 @@\n"
                    " A\n"
                    "-B\n"
                    "+C\n"
                    " D\n"
                    "diff --git a/file a.txt b/file b.txt\n"
                    "similarity index 99%\n"
                    "rename from file a.txt\n"
                    "rename to file b.txt\n"
                    "diff --git a/file.txt b/file.txt\n"
                    "old mode 100644\n"
                    "new mode 100755\n"
                    "index 1234567..9876543\n"
                    "--- a/file.txt\n"
                    "+++ b/file.txt\n"
                    "@@ -20,3 +20,3 @@\n"
                    " A\n"
                    "-B\n"
                    "+C\n"
                    " D\n"
                    ;

    FileData fileData1;
    fileData1.fileInfo = {DiffFileInfo("src/plugins/diffeditor/diffeditor.cpp", "eab9e9b"),
                          DiffFileInfo("src/plugins/diffeditor/diffeditor.cpp", "082c135")};
    ChunkData chunkData1;
    chunkData1.startingLineNumber = {186, 186};
    QList<RowData> rows1;
    rows1 << RowData(_("    m_controller = m_document->controller();"));
    rows1 << RowData(_("    m_guiController = new DiffEditorGuiController(m_controller, this);"));
    rows1 << RowData(_(""));
    rows1 << RowData(_("//    m_sideBySideEditor->setDiffEditorGuiController(m_guiController);"), TextLineData::Separator);
    rows1 << RowData(_("//    m_unifiedEditor->setDiffEditorGuiController(m_guiController);"), TextLineData::Separator);
    rows1 << RowData(_(""), TextLineData::Separator);
    rows1 << RowData(_("    connect(m_controller, SIGNAL(cleared(QString)),"));
    rows1 << RowData(_("            this, SLOT(slotCleared(QString)));"));
    rows1 << RowData(_("    connect(m_controller, SIGNAL(diffContentsChanged(QList<DiffEditorController::DiffFilesContents>,QString)),"));
    chunkData1.rows = rows1;
    fileData1.chunks << chunkData1;

    FileData fileData2;
    fileData2.fileInfo = {DiffFileInfo(_("src/plugins/diffeditor/diffutils.cpp"), _("2f641c9")),
                          DiffFileInfo(_("src/plugins/diffeditor/diffutils.cpp"), _("f8ff795"))};
    ChunkData chunkData2;
    chunkData2.startingLineNumber = {463, 463};
    QList<RowData> rows2;
    rows2 << RowData(_("    return diffText;"));
    rows2 << RowData(_("}"));
    rows2 << RowData(_(""));
    rows2 << RowData(TextLineData::Separator, _("FileData DiffUtils::makeFileData(const QString &patch)"));
    rows2 << RowData(TextLineData::Separator, _("{"));
    rows2 << RowData(TextLineData::Separator, _("    FileData fileData;"));
    rows2 << RowData(TextLineData::Separator, _(""));
    rows2 << RowData(TextLineData::Separator, _("    return fileData;"));
    rows2 << RowData(TextLineData::Separator, _("}"));
    rows2 << RowData(TextLineData::Separator, _(""));
    rows2 << RowData(_("} // namespace Internal"));
    rows2 << RowData(_("} // namespace DiffEditor"));
    chunkData2.rows = rows2;
    fileData2.chunks << chunkData2;

    FileData fileData3;
    fileData3.fileInfo = {DiffFileInfo("new", "0000000"), DiffFileInfo("new", "257cc56")};
    fileData3.fileOperation = FileData::NewFile;
    ChunkData chunkData3;
    chunkData3.startingLineNumber = {-1, 0};
    QList<RowData> rows3;
    rows3 << RowData(TextLineData::Separator, _("foo"));
    TextLineData textLineData3(TextLineData::TextLine);
    rows3 << RowData(TextLineData::Separator, textLineData3);
    chunkData3.rows = rows3;
    fileData3.chunks << chunkData3;

    FileData fileData4;
    fileData4.fileInfo = {DiffFileInfo("deleted", "257cc56"), DiffFileInfo("deleted", "0000000")};
    fileData4.fileOperation = FileData::DeleteFile;
    ChunkData chunkData4;
    chunkData4.startingLineNumber = {0, -1};
    QList<RowData> rows4;
    rows4 << RowData(_("foo"), TextLineData::Separator);
    TextLineData textLineData4(TextLineData::TextLine);
    rows4 << RowData(textLineData4, TextLineData::Separator);
    chunkData4.rows = rows4;
    fileData4.chunks << chunkData4;

    FileData fileData5;
    fileData5.fileInfo = {DiffFileInfo("empty", "0000000"), DiffFileInfo("empty", "e69de29")};
    fileData5.fileOperation = FileData::NewFile;

    FileData fileData6;
    fileData6.fileInfo = {DiffFileInfo("empty", "e69de29"), DiffFileInfo("empty", "0000000")};
    fileData6.fileOperation = FileData::DeleteFile;

    FileData fileData7;
    fileData7.fileInfo = {DiffFileInfo("file a.txt", "1234567"),
                          DiffFileInfo("file b.txt", "9876543")};
    fileData7.fileOperation = FileData::CopyFile;
    ChunkData chunkData7;
    chunkData7.startingLineNumber = {19, 19};
    QList<RowData> rows7;
    rows7 << RowData(_("A"));
    rows7 << RowData(_("B"), _("C"));
    rows7 << RowData(_("D"));
    chunkData7.rows = rows7;
    fileData7.chunks << chunkData7;

    FileData fileData8;
    fileData8.fileInfo = {DiffFileInfo("file a.txt"), DiffFileInfo("file b.txt")};
    fileData8.fileOperation = FileData::RenameFile;

    FileData fileData9;
    fileData9.fileInfo = {DiffFileInfo("file.txt", "1234567"), DiffFileInfo("file.txt", "9876543")};
    fileData9.chunks << chunkData7;
    QList<FileData> fileDataList1;
    fileDataList1 << fileData1 << fileData2 << fileData3 << fileData4 << fileData5
                  << fileData6 << fileData7 << fileData8 << fileData9;

    QTest::newRow("Git patch") << patch
                               << fileDataList1;

    //////////////

    patch = "diff --git a/file foo.txt b/file foo.txt\n"
            "index 1234567..9876543 100644\n"
            "--- a/file foo.txt\n"
            "+++ b/file foo.txt\n"
            "@@ -50,4 +50,5 @@ void DiffEditor::ctor()\n"
            " A\n"
            " B\n"
            " C\n"
            "+\n";

    fileData1.fileInfo = {DiffFileInfo("file foo.txt", "1234567"),
                          DiffFileInfo("file foo.txt", "9876543")};
    fileData1.fileOperation = FileData::ChangeFile;
    chunkData1.startingLineNumber = {49, 49};
    rows1.clear();
    rows1 << RowData(_("A"));
    rows1 << RowData(_("B"));
    rows1 << RowData(_("C"));
    rows1 << RowData(TextLineData::Separator, _(""));
    chunkData1.rows = rows1;
    fileData1.chunks.clear();
    fileData1.chunks << chunkData1;

    QList<FileData> fileDataList2;
    fileDataList2 << fileData1;

    QTest::newRow("Added line") << patch
                                << fileDataList2;

    //////////////

    patch = "diff --git a/file foo.txt b/file foo.txt\n"
            "index 1234567..9876543 100644\n"
            "--- a/file foo.txt\n"
            "+++ b/file foo.txt\n"
            "@@ -1,1 +1,1 @@\n"
            "-ABCD\n"
            "\\ No newline at end of file\n"
            "+ABCD\n";

    fileData1.fileInfo = {DiffFileInfo("file foo.txt", "1234567"),
                          DiffFileInfo("file foo.txt", "9876543")};
    fileData1.fileOperation = FileData::ChangeFile;
    chunkData1.startingLineNumber = {0, 0};
    rows1.clear();
    rows1 << RowData(_("ABCD"));
    rows1 << RowData(TextLineData::Separator, _(""));
    chunkData1.rows = rows1;
    fileData1.chunks.clear();
    fileData1.chunks << chunkData1;

    QList<FileData> fileDataList3;
    fileDataList3 << fileData1;

    QTest::newRow("Last newline added to a line without newline") << patch
                                << fileDataList3;

    patch = "diff --git a/difftest.txt b/difftest.txt\n"
            "index 1234567..9876543 100644\n"
            "--- a/difftest.txt\n"
            "+++ b/difftest.txt\n"
            "@@ -2,5 +2,5 @@ void func()\n"
            " A\n"
            " B\n"
            "-C\n"
            "+Z\n"
            " D\n"
            " \n"
            "@@ -9,2 +9,4 @@ void OtherFunc()\n"
            " \n"
            " D\n"
            "+E\n"
            "+F\n"
            ;

    fileData1.fileInfo = {DiffFileInfo("difftest.txt", "1234567"),
                          DiffFileInfo("difftest.txt", "9876543")};
    fileData1.fileOperation = FileData::ChangeFile;
    chunkData1.startingLineNumber = {1, 1};
    rows1.clear();
    rows1 << RowData(_("A"));
    rows1 << RowData(_("B"));
    rows1 << RowData(_("C"), _("Z"));
    rows1 << RowData(_("D"));
    rows1 << RowData(_(""));
    chunkData1.rows = rows1;

    chunkData2.startingLineNumber = {8, 8};
    rows2.clear();
    rows2 << RowData(_(""));
    rows2 << RowData(_("D"));
    rows2 << RowData(TextLineData::Separator, _("E"));
    rows2 << RowData(TextLineData::Separator, _("F"));
    chunkData2.rows = rows2;
    fileData1.chunks.clear();
    fileData1.chunks << chunkData1;
    fileData1.chunks << chunkData2;

    QList<FileData> fileDataList4;
    fileDataList4 << fileData1;

    QTest::newRow("2 chunks - first ends with blank line") << patch
                                << fileDataList4;

    //////////////

    patch = "diff --git a/file foo.txt b/file foo.txt\n"
            "index 1234567..9876543 100644\n"
            "--- a/file foo.txt\n"
            "+++ b/file foo.txt\n"
            "@@ -1,1 +1,3 @@ void DiffEditor::ctor()\n"
            " ABCD\n"
            "+\n"
            "+EFGH\n"
            "\\ No newline at end of file\n";

    fileData1.fileInfo = {DiffFileInfo("file foo.txt", "1234567"),
                          DiffFileInfo("file foo.txt", "9876543")};
    fileData1.fileOperation = FileData::ChangeFile;
    chunkData1.startingLineNumber = {0, 0};
    rows1.clear();
    rows1 << RowData(_("ABCD"));
    rows1 << RowData(TextLineData::Separator, _(""));
    rows1 << RowData(_(""), _("EFGH"));
    chunkData1.rows = rows1;
    fileData1.chunks.clear();
    fileData1.chunks << chunkData1;

    QList<FileData> fileDataList5;
    fileDataList5 << fileData1;

    QTest::newRow("Blank line followed by No newline") << patch
                                << fileDataList5;

    //////////////

    // Based on 953cdb97
    patch = "diff --git a/src/plugins/texteditor/basetextdocument.h b/src/plugins/texteditor/textdocument.h\n"
            "similarity index 100%\n"
            "rename from src/plugins/texteditor/basetextdocument.h\n"
            "rename to src/plugins/texteditor/textdocument.h\n"
            "diff --git a/src/plugins/texteditor/basetextdocumentlayout.cpp b/src/plugins/texteditor/textdocumentlayout.cpp\n"
            "similarity index 79%\n"
            "rename from src/plugins/texteditor/basetextdocumentlayout.cpp\n"
            "rename to src/plugins/texteditor/textdocumentlayout.cpp\n"
            "index 0121933..01cc3a0 100644\n"
            "--- a/src/plugins/texteditor/basetextdocumentlayout.cpp\n"
            "+++ b/src/plugins/texteditor/textdocumentlayout.cpp\n"
            "@@ -2,5 +2,5 @@ void func()\n"
            " A\n"
            " B\n"
            "-C\n"
            "+Z\n"
            " D\n"
            " \n"
            ;

    fileData1 = {};
    fileData1.fileInfo = {DiffFileInfo("src/plugins/texteditor/basetextdocument.h"),
                          DiffFileInfo("src/plugins/texteditor/textdocument.h")};
    fileData1.fileOperation = FileData::RenameFile;
    fileData2 = {};
    fileData2.fileInfo = {DiffFileInfo("src/plugins/texteditor/basetextdocumentlayout.cpp", "0121933"),
                          DiffFileInfo("src/plugins/texteditor/textdocumentlayout.cpp", "01cc3a0")};
    fileData2.fileOperation = FileData::RenameFile;
    chunkData2.startingLineNumber = {1, 1};
    rows2.clear();
    rows2 << RowData(_("A"));
    rows2 << RowData(_("B"));
    rows2 << RowData(_("C"), _("Z"));
    rows2 << RowData(_("D"));
    rows2 << RowData(_(""));
    chunkData2.rows = rows2;
    fileData2.chunks.clear();
    fileData2.chunks << chunkData2;

    QList<FileData> fileDataList6;
    fileDataList6 << fileData1 << fileData2;

    QTest::newRow("Multiple renames") << patch
                                      << fileDataList6;

    //////////////

    // Dirty submodule
    patch = "diff --git a/src/shared/qbs b/src/shared/qbs\n"
            "--- a/src/shared/qbs\n"
            "+++ b/src/shared/qbs\n"
            "@@ -1 +1 @@\n"
            "-Subproject commit eda76354077a427d692fee05479910de31040d3f\n"
            "+Subproject commit eda76354077a427d692fee05479910de31040d3f-dirty\n"
            ;
    fileData1 = {};
    fileData1.fileInfo = {DiffFileInfo("src/shared/qbs"), DiffFileInfo("src/shared/qbs")};
    chunkData1.startingLineNumber = {0, 0};
    rows1.clear();
    rows1 << RowData(_("Subproject commit eda76354077a427d692fee05479910de31040d3f"),
                     _("Subproject commit eda76354077a427d692fee05479910de31040d3f-dirty"));
    chunkData1.rows = rows1;
    fileData1.chunks.clear();
    fileData1.chunks <<  chunkData1;

    QList<FileData> fileDataList7;
    fileDataList7 << fileData1;
    QTest::newRow("Dirty submodule") << patch
                                     << fileDataList7;

    //////////////
    patch = "diff --git a/demos/arthurplugin/arthurplugin.pro b/demos/arthurplugin/arthurplugin.pro\n"
            "new file mode 100644\n"
            "index 0000000..c5132b4\n"
            "--- /dev/null\n"
            "+++ b/demos/arthurplugin/arthurplugin.pro\n"
            "@@ -0,0 +1 @@\n"
            "+XXX\n"
            "diff --git a/demos/arthurplugin/bg1.jpg b/demos/arthurplugin/bg1.jpg\n"
            "new file mode 100644\n"
            "index 0000000..dfc7cee\n"
            "Binary files /dev/null and b/demos/arthurplugin/bg1.jpg differ\n"
            "diff --git a/demos/arthurplugin/flower.jpg b/demos/arthurplugin/flower.jpg\n"
            "new file mode 100644\n"
            "index 0000000..f8e022c\n"
            "Binary files /dev/null and b/demos/arthurplugin/flower.jpg differ\n"
            ;

    fileData1 = {};
    fileData1.fileInfo = {DiffFileInfo("demos/arthurplugin/arthurplugin.pro", "0000000"),
                          DiffFileInfo("demos/arthurplugin/arthurplugin.pro", "c5132b4")};
    fileData1.fileOperation = FileData::NewFile;
    chunkData1 = {};
    chunkData1.startingLineNumber = {-1, 0};
    rows1.clear();
    rows1 << RowData(TextLineData::Separator, _("XXX"));
    rows1 << RowData(TextLineData::Separator, TextLineData(TextLineData::TextLine));
    chunkData1.rows = rows1;
    fileData1.chunks << chunkData1;
    fileData2 = {};
    fileData2.fileInfo = {DiffFileInfo("demos/arthurplugin/bg1.jpg", "0000000"),
                          DiffFileInfo("demos/arthurplugin/bg1.jpg", "dfc7cee")};
    fileData2.fileOperation = FileData::NewFile;
    fileData2.binaryFiles = true;
    fileData3 = {};
    fileData3.fileInfo = {DiffFileInfo("demos/arthurplugin/flower.jpg", "0000000"),
                          DiffFileInfo("demos/arthurplugin/flower.jpg", "f8e022c")};
    fileData3.fileOperation = FileData::NewFile;
    fileData3.binaryFiles = true;

    QList<FileData> fileDataList8;
    fileDataList8 << fileData1 << fileData2 << fileData3;

    QTest::newRow("Binary files") << patch
                                  << fileDataList8;

    //////////////
    patch = "diff --git a/script.sh b/script.sh\n"
            "old mode 100644\n"
            "new mode 100755\n"
            ;

    fileData1 = {};
    fileData1.fileInfo = {DiffFileInfo("script.sh"), DiffFileInfo("script.sh")};
    fileData1.fileOperation = FileData::ChangeMode;

    QList<FileData> fileDataList9;
    fileDataList9 << fileData1;

    QTest::newRow("Mode change") << patch << fileDataList9;

    //////////////
    patch = R"(diff --git a/old.sh b/new.sh
old mode 100644
new mode 100755
similarity index 100%
rename from old.sh
rename to new.sh
)"
            ;

    fileData1 = {};
    fileData1.fileInfo = {DiffFileInfo("old.sh"), DiffFileInfo("new.sh")};
    fileData1.fileOperation = FileData::RenameFile;

    QList<FileData> fileDataList10;
    fileDataList10 << fileData1;

    QTest::newRow("Mode change + rename") << patch << fileDataList10;

    //////////////

    // Subversion New
    patch = "Index: src/plugins/subversion/subversioneditor.cpp\n"
            "===================================================================\n"
            "--- src/plugins/subversion/subversioneditor.cpp\t(revision 0)\n"
            "+++ src/plugins/subversion/subversioneditor.cpp\t(revision 0)\n"
            "@@ -0,0 +125 @@\n\n";
    fileData1 = {};
    fileData1.fileInfo = {DiffFileInfo("src/plugins/subversion/subversioneditor.cpp"),
                          DiffFileInfo("src/plugins/subversion/subversioneditor.cpp")};
    chunkData1 = {};
    chunkData1.startingLineNumber = {-1, 124};
    fileData1.chunks << chunkData1;
    QList<FileData> fileDataList21;
    fileDataList21 << fileData1;
    QTest::newRow("Subversion New") << patch
                                    << fileDataList21;

    //////////////

    // Subversion Deleted
    patch = "Index: src/plugins/subversion/subversioneditor.cpp\n"
            "===================================================================\n"
            "--- src/plugins/subversion/subversioneditor.cpp\t(revision 42)\n"
            "+++ src/plugins/subversion/subversioneditor.cpp\t(working copy)\n"
            "@@ -1,125 +0,0 @@\n\n";
    fileData1 = {};
    fileData1.fileInfo = {DiffFileInfo("src/plugins/subversion/subversioneditor.cpp"),
                          DiffFileInfo("src/plugins/subversion/subversioneditor.cpp")};
    chunkData1 = {};
    chunkData1.startingLineNumber = {0, -1};
    fileData1.chunks << chunkData1;
    QList<FileData> fileDataList22;
    fileDataList22 << fileData1;
    QTest::newRow("Subversion Deleted") << patch
                                        << fileDataList22;

    //////////////

    // Subversion Normal
    patch = "Index: src/plugins/subversion/subversioneditor.cpp\n"
            "===================================================================\n"
            "--- src/plugins/subversion/subversioneditor.cpp\t(revision 42)\n"
            "+++ src/plugins/subversion/subversioneditor.cpp\t(working copy)\n"
            "@@ -120,7 +120,7 @@\n\n";
    fileData1 = {};
    fileData1.fileInfo = {DiffFileInfo("src/plugins/subversion/subversioneditor.cpp"),
                          DiffFileInfo("src/plugins/subversion/subversioneditor.cpp")};
    chunkData1 = {};
    chunkData1.startingLineNumber = {119, 119};
    fileData1.chunks << chunkData1;
    QList<FileData> fileDataList23;
    fileDataList23 << fileData1;
    QTest::newRow("Subversion Normal") << patch
                                       << fileDataList23;
}

void DiffEditor::Internal::DiffEditorPlugin::testReadPatch()
{
    QFETCH(QString, sourcePatch);
    QFETCH(QList<FileData>, fileDataList);

    const std::optional<QList<FileData>> result = DiffUtils::readPatch(sourcePatch);
    const bool ok = result.has_value();

    QVERIFY(ok);
    QCOMPARE(result->count(), fileDataList.count());
    for (int i = 0; i < fileDataList.count(); i++) {
        const FileData &origFileData = fileDataList.at(i);
        const FileData &resultFileData = result->at(i);
        QCOMPARE(resultFileData.fileInfo[LeftSide].fileName, origFileData.fileInfo[LeftSide].fileName);
        QCOMPARE(resultFileData.fileInfo[LeftSide].typeInfo, origFileData.fileInfo[LeftSide].typeInfo);
        QCOMPARE(resultFileData.fileInfo[RightSide].fileName, origFileData.fileInfo[RightSide].fileName);
        QCOMPARE(resultFileData.fileInfo[RightSide].typeInfo, origFileData.fileInfo[RightSide].typeInfo);
        QCOMPARE(resultFileData.chunks.count(), origFileData.chunks.count());
        QCOMPARE(resultFileData.fileOperation, origFileData.fileOperation);
        for (int j = 0; j < origFileData.chunks.count(); j++) {
            const ChunkData &origChunkData = origFileData.chunks.at(j);
            const ChunkData &resultChunkData = resultFileData.chunks.at(j);
            QCOMPARE(resultChunkData.startingLineNumber[LeftSide], origChunkData.startingLineNumber[LeftSide]);
            QCOMPARE(resultChunkData.startingLineNumber[RightSide], origChunkData.startingLineNumber[RightSide]);
            QCOMPARE(resultChunkData.contextChunk, origChunkData.contextChunk);
            QCOMPARE(resultChunkData.rows.count(), origChunkData.rows.count());
            for (int k = 0; k < origChunkData.rows.count(); k++) {
                const RowData &origRowData = origChunkData.rows.at(k);
                const RowData &resultRowData = resultChunkData.rows.at(k);
                QCOMPARE(resultRowData.equal, origRowData.equal);
                QCOMPARE(resultRowData.line[LeftSide].text, origRowData.line[LeftSide].text);
                QCOMPARE(resultRowData.line[LeftSide].textLineType, origRowData.line[LeftSide].textLineType);
                QCOMPARE(resultRowData.line[RightSide].text, origRowData.line[RightSide].text);
                QCOMPARE(resultRowData.line[RightSide].textLineType, origRowData.line[RightSide].textLineType);
            }
        }
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testOpenPatch_data()
{
    QTest::addColumn<QString>("description");
    QTest::addColumn<QString>("patchBody");

    const QString gitPatch =
        "diff --git a/test.txt b/test.txt\n"
        "index 1234567..89abcde 100644\n"
        "--- a/test.txt\n"
        "+++ b/test.txt\n"
        "@@ -1 +1,2 @@\n"
        " line\n"
        "+new\n";
    const QString gitDescription =
        "From abcdef1234567890abcdef1234567890abcdef12 Mon Sep 17 00:00:00 2001\n"
        "Subject: [PATCH] Test patch\n"
        "\n"
        "---\n"
        " test.txt | 1 +\n"
        " 1 file changed, 1 insertion(+)";
    QTest::newRow("git") << gitDescription << gitPatch;

    const QString gitDescriptionWithQuotedDiff =
        "From abcdef1234567890abcdef1234567890abcdef12 Mon Sep 17 00:00:00 2001\n"
        "Subject: [PATCH] Test patch\n"
        "\n"
        "A message that quotes a diff:\n"
        "--- old/example.txt\n"
        "+++ new/example.txt\n"
        "@@ -1 +1 @@\n"
        "-old\n"
        "+new\n"
        "\n"
        "Follow-up prose must remain in the description.\n"
        "\n"
        "---\n"
        " test.txt | 1 +\n"
        " 1 file changed, 1 insertion(+)";
    QTest::newRow("git-description-with-quoted-diff")
        << gitDescriptionWithQuotedDiff << gitPatch;

    const QString mercurialDescription =
        "# HG changeset patch\n"
        "# User Test User <test@example.com>\n"
        "Test patch";
    const QString mercurialPatch =
        "diff -r 123456789abc -r 987654321def test.txt\n"
        "--- a/test.txt\n"
        "+++ b/test.txt\n"
        "@@ -1,1 +1,2 @@\n"
        " line\n"
        "+new\n";
    QTest::newRow("mercurial") << mercurialDescription << mercurialPatch;

    const QString unifiedDescription = "Description of a generic unified diff";
    const QString unifiedPatch =
        "--- old/test.txt\n"
        "+++ new/test.txt\n"
        "@@ -1,1 +1,2 @@\n"
        " line\n"
        "+new\n";
    QTest::newRow("unified") << unifiedDescription << unifiedPatch;
}

void DiffEditor::Internal::DiffEditorPlugin::testOpenPatch()
{
    QFETCH(QString, description);
    QFETCH(QString, patchBody);

    TemporaryDirectory tempDir("qtc-diffeditor-XXXXXX");
    QVERIFY(tempDir.isValid());
    const FilePath filePath = tempDir.filePath("test.patch");
    QVERIFY(filePath.writeFileContents((description + '\n' + patchBody).toUtf8()));

    DiffEditorDocument document;
    const Result<> result = document.open(filePath, filePath);
    QVERIFY2(result, result ? "" : qPrintable(result.error()));
    QCOMPARE(document.description(), description);

    const FilePath patchWithoutDescriptionPath = tempDir.filePath("without-description.patch");
    QVERIFY(patchWithoutDescriptionPath.writeFileContents(patchBody.toUtf8()));
    const Result<> resultWithoutDescription
        = document.open(patchWithoutDescriptionPath, patchWithoutDescriptionPath);
    QVERIFY2(resultWithoutDescription,
             resultWithoutDescription ? "" : qPrintable(resultWithoutDescription.error()));
    QVERIFY(document.description().isEmpty());
}

using ListOfStringPairs = QList<QPair<QString, QString>>;

void DiffEditor::Internal::DiffEditorPlugin::testFilterPatch_data()
{
    QTest::addColumn<ChunkData>("chunk");
    QTest::addColumn<ListOfStringPairs>("rows");
    QTest::addColumn<ChunkSelection>("selection");
    QTest::addColumn<PatchAction>("patchAction");

    auto createChunk = [] {
        ChunkData chunk;
        chunk.contextInfo = "void DiffEditor::ctor()";
        chunk.contextChunk = false;
        chunk.startingLineNumber = {49, 49};
        return chunk;
    };
    auto appendRow = [](ChunkData *chunk, const QString &left, const QString &right) {
        RowData row;
        row.equal = (left == right);
        row.line[LeftSide].text = left;
        row.line[LeftSide].textLineType = left.isEmpty() ? TextLineData::Separator : TextLineData::TextLine;
        row.line[RightSide].text = right;
        row.line[RightSide].textLineType = right.isEmpty() ? TextLineData::Separator : TextLineData::TextLine;
        chunk->rows.append(row);
    };
    ChunkData chunk;
    ListOfStringPairs rows;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "",  "B"); // 51 +
    appendRow(&chunk, "C", "C"); // 52
    rows = ListOfStringPairs {
        {"A", "A"},
        {"", "B"},
        {"C", "C"}
    };
    QTest::newRow("one added") << chunk << rows << ChunkSelection() << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "");  // 51 -
    appendRow(&chunk, "C", "C"); // 52
    rows = ListOfStringPairs {
        {"A", "A"},
        {"B", ""},
        {"C", "C"}
    };
    QTest::newRow("one removed") << chunk << rows << ChunkSelection() << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "",  "B"); // 51
    appendRow(&chunk, "",  "C"); // 52 +
    appendRow(&chunk, "",  "D"); // 53 +
    appendRow(&chunk, "",  "E"); // 54
    appendRow(&chunk, "F", "F"); // 55
    rows = ListOfStringPairs {
        {"A", "A"},
        {"", "C"},
        {"", "D"},
        {"F", "F"}
    };
    QTest::newRow("stage selected added") << chunk << rows << ChunkSelection({2, 3}, {2, 3})
                                          << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "",  "B"); // 51 +
    appendRow(&chunk, "C", "D"); // 52
    appendRow(&chunk, "E", "E"); // 53
    rows = ListOfStringPairs {
        {"A", "A"},
        {"", "B"},
        {"C", "C"},
        {"E", "E"}
    };
    QTest::newRow("stage selected added keep changed") << chunk << rows << ChunkSelection({1}, {1})
                                                       << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "");  // 51
    appendRow(&chunk, "C", "");  // 52 -
    appendRow(&chunk, "D", "");  // 53 -
    appendRow(&chunk, "E", "");  // 54
    appendRow(&chunk, "F", "F"); // 55
    rows = ListOfStringPairs {
        {"A", "A"},
        {"B", "B"},
        {"C", ""},
        {"D", ""},
        {"E", "E"},
        {"F", "F"}
    };
    QTest::newRow("stage selected removed") << chunk << rows << ChunkSelection({2, 3}, {2, 3})
                                            << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "");  // 51
    appendRow(&chunk, "C", "");  // 52 -
    appendRow(&chunk, "",  "D"); // 53 +
    appendRow(&chunk, "",  "E"); // 54
    appendRow(&chunk, "F", "F"); // 55
    rows = ListOfStringPairs {
        {"A", "A"},
        {"B", "B"},
        {"C", ""},
        {"", "D"},
        {"F", "F"}
    };
    QTest::newRow("stage selected added/removed") << chunk << rows << ChunkSelection({2, 3}, {2, 3})
                                                  << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "C"); // 51 -/+
    appendRow(&chunk, "D", "D"); // 52
    rows = ListOfStringPairs {
        {"A", "A"},
        {"B", "C"},
        {"D", "D"}
    };
    QTest::newRow("stage modified row") << chunk << rows << ChunkSelection({1}, {1})
                                        << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "C"); // 51 -/+
    appendRow(&chunk, "D", "D"); // 52
    rows = ListOfStringPairs {
        {"A", "A"},
        {"B", "C"},
        {"D", "D"}
    };
    QTest::newRow("stage modified and unmodified rows") << chunk << rows
                  << ChunkSelection({0, 1, 2}, {0, 1, 2}) << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "C"); // 51 -/+
    appendRow(&chunk, "D", "D"); // 52
    rows = ListOfStringPairs {
        {"A", "A"},
        {"B", "C"},
        {"D", "D"}
    };
    QTest::newRow("stage unmodified left rows") << chunk << rows << ChunkSelection({0, 1, 2}, {1})
                                                << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "C"); // 51 -/+
    appendRow(&chunk, "D", "D"); // 52
    rows = ListOfStringPairs {
        {"A", "A"},
        {"B", "C"},
        {"D", "D"}
    };
    QTest::newRow("stage unmodified right rows") << chunk << rows << ChunkSelection({1}, {0, 1, 2})
                                                 << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "C"); // 51 -/+
    appendRow(&chunk, "D", "D"); // 52
    rows = ListOfStringPairs {
        {"A", "A"},
        {"B", ""},
        {"D", "D"}
    };
    QTest::newRow("stage left only") << chunk << rows << ChunkSelection({1}, {})
                                     << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "C"); // 51 -/+
    appendRow(&chunk, "D", "D"); // 52
    rows = ListOfStringPairs {
        {"A", "A"},
        {"B", "B"},
        {"", "C"},
        {"D", "D"}
    };
    QTest::newRow("stage right only") << chunk << rows << ChunkSelection({}, {1})
                                      << PatchAction::Apply;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "C"); // 51 -/+
    appendRow(&chunk, "D", "D"); // 52
    rows = ListOfStringPairs {
        {"A", "A"},
        {"B", "C"},
        {"D", "D"}
    };
    QTest::newRow("stage modified row and revert") << chunk << rows << ChunkSelection({1}, {1})
                                                   << PatchAction::Revert;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "C"); // 51 -/+
    appendRow(&chunk, "D", "D"); // 52
    rows = ListOfStringPairs {
        {"A", "A"},
        {"B", ""},
        {"C", "C"},
        {"D", "D"}
    };
    // symmetric to: "stage right only"
    QTest::newRow("stage left only and revert") << chunk << rows << ChunkSelection({1}, {})
                                                << PatchAction::Revert;

    chunk = createChunk();
    appendRow(&chunk, "A", "A"); // 50
    appendRow(&chunk, "B", "C"); // 51 -/+
    appendRow(&chunk, "D", "D"); // 52
    rows = ListOfStringPairs {
        {"A", "A"},
        {"", "C"},
        {"D", "D"}
    };
    // symmetric to: "stage left only"
    QTest::newRow("stage right only and revert") << chunk << rows << ChunkSelection({}, {1})
                                                 << PatchAction::Revert;
}

void DiffEditor::Internal::DiffEditorPlugin::testFilterPatch()
{
    QFETCH(ChunkData, chunk);
    QFETCH(ListOfStringPairs, rows);
    QFETCH(ChunkSelection, selection);
    QFETCH(PatchAction, patchAction);

    const ChunkData result = DiffEditorDocument::filterChunk(chunk, selection, patchAction);
    QCOMPARE(result.rows.size(), rows.size());
    for (int i = 0; i < rows.size(); ++i) {
        QCOMPARE(result.rows.at(i).line[LeftSide].text, rows.at(i).first);
        QCOMPARE(result.rows.at(i).line[RightSide].text, rows.at(i).second);
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testDiffFilesPreservesLines_data()
{
    QTest::addColumn<bool>("reverse");
    QTest::addColumn<bool>("ignoreWhitespace");
    QTest::addColumn<bool>("trailingNewline");
    QTest::addColumn<bool>("crlf");
    for (bool reverse : {false, true}) {
        for (bool ignoreWhitespace : {false, true}) {
            for (bool trailingNewline : {false, true}) {
                for (bool crlf : {false, true}) {
                    QTest::addRow("reverse%d-ignore%d-newline%d-crlf%d", reverse,
                                  ignoreWhitespace, trailingNewline, crlf)
                        << reverse << ignoreWhitespace << trailingNewline << crlf;
                }
            }
        }
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testDiffFilesPreservesLines()
{
    QFETCH(bool, reverse);
    QFETCH(bool, ignoreWhitespace);
    QFETCH(bool, trailingNewline);
    QFETCH(bool, crlf);
    QString source = "1\n2\n3\n4\n5";
    QString changed = "1\nSomeone\n2\nadded\n3\nsome\n4\nlines\n5";
    if (trailingNewline) {
        source += '\n';
        changed += '\n';
    }
    if (crlf) {
        source.replace("\n", "\r\n");
        changed.replace("\n", "\r\n");
    }
    if (reverse)
        source.swap(changed);
    TemporaryDirectory directory("diff-preserve-lines");
    QVERIFY(directory.isValid());
    const FilePath left = directory.filePath("left.txt");
    const FilePath right = directory.filePath("right.txt");
    QVERIFY(left.writeFileContents(source.toUtf8()));
    QVERIFY(right.writeFileContents(changed.toUtf8()));
    const QList<ReloadInput> inputs = externalFilesReloadInputList(left, right);
    QCOMPARE(inputs.size(), 1);
    QPromise<FileData> promise;
    promise.start();
    DiffFile(ignoreWhitespace, -1)(promise, inputs.first());
    promise.finish();
    QCOMPARE(promise.future().resultCount(), 1);
    const FileData result = promise.future().result();
    QCOMPARE(result.chunks.size(), 1);
    const QList<RowData> rows = result.chunks.first().rows;
    QCOMPARE(rows.size(), trailingNewline ? 10 : 9);
    const QStringList inserted = {"Someone", "added", "some", "lines"};
    for (int i = 0; i < 5; ++i) {
        const RowData row = rows.at(2 * i);
        QVERIFY(row.equal);
        for (int side : {LeftSide, RightSide}) {
            const TextLineData &line = row.line[side];
            QCOMPARE(line.text, QString::number(i + 1));
            for (auto it = line.changedPositions.cbegin(); it != line.changedPositions.cend();
                 ++it) {
                const int start = qMax(0, it.key());
                const int end = it.value() < 0 ? line.text.size() : it.value();
                QVERIFY(start >= end);
            }
        }
        if (i < 4) {
            const RowData edit = rows.at(2 * i + 1);
            QVERIFY(!edit.equal);
            QCOMPARE(edit.line[reverse ? LeftSide : RightSide].text, inserted.at(i));
            QCOMPARE(edit.line[reverse ? RightSide : LeftSide].textLineType,
                     TextLineData::Separator);
        }
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testDiffFilesCharacterHighlights_data()
{
    QTest::addColumn<bool>("ignoreWhitespace");
    QTest::addColumn<bool>("whitespaceOnly");
    for (bool ignoreWhitespace : {false, true}) {
        QTest::addRow("replacement-ignore%d", ignoreWhitespace) << ignoreWhitespace << false;
        QTest::addRow("whitespace-ignore%d", ignoreWhitespace) << ignoreWhitespace << true;
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testDiffFilesCharacterHighlights()
{
    QFETCH(bool, ignoreWhitespace);
    QFETCH(bool, whitespaceOnly);
    ReloadInput input;
    input.text = whitespaceOnly ? std::array<QString, SideCount>{"a = 1;\n", "a  = 1;\n"}
                               : std::array<QString, SideCount>{"a=123;\nb=456;\n",
                                                                "a=124;\nb=457;\n"};
    QPromise<FileData> promise;
    promise.start();
    DiffFile(ignoreWhitespace, -1)(promise, input);
    promise.finish();
    QCOMPARE(promise.future().resultCount(), 1);
    const FileData result = promise.future().result();
    QCOMPARE(result.chunks.size(), 1);
    const QList<RowData> rows = result.chunks.first().rows;
    const QStringList leftLines = input.text[LeftSide].split('\n');
    const QStringList rightLines = input.text[RightSide].split('\n');
    QCOMPARE(rows.size(), leftLines.size());
    for (int i = 0; i + 1 < rows.size(); ++i) {
        const RowData row = rows.at(i);
        QCOMPARE(row.line[LeftSide].text, leftLines.at(i));
        QCOMPARE(row.line[RightSide].text, rightLines.at(i));
        QCOMPARE(row.equal, whitespaceOnly && ignoreWhitespace);
        if (!whitespaceOnly) {
            const QMap<int, int> expected = {{4, 5}};
            QCOMPARE(row.line[LeftSide].changedPositions, expected);
            QCOMPARE(row.line[RightSide].changedPositions, expected);
        } else {
            QVERIFY(row.line[LeftSide].changedPositions.isEmpty());
            const QMap<int, int> ranges = row.line[RightSide].changedPositions;
            if (ignoreWhitespace) {
                QVERIFY(ranges.isEmpty());
            } else {
                QCOMPARE(ranges.size(), 1);
                QCOMPARE(rightLines.at(i).mid(ranges.firstKey(),
                                             ranges.first() - ranges.firstKey()), QString(" "));
            }
        }
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testDiffDocuments()
{
    // Two scratch documents without a file path, as produced by "Copy to New
    // Editor". diffDocuments() must open a diff of their in-memory contents,
    // even though there is nothing on disk to compare. See QTCREATORBUG-33271.
    QString leftTitle = "left";
    QString rightTitle = "right";
    IEditor *left = EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &leftTitle, "a\nb\nc\n");
    IEditor *right = EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &rightTitle, "a\nB\nc\n");
    QVERIFY(left && right);
    QVERIFY(left->document()->filePath().isEmpty());

    DiffService *service = DiffService::instance();
    QVERIFY(service);
    service->diffDocuments(left->document(), right->document());

    // A diff editor for the two documents must have been opened and activated.
    auto diffDocument = qobject_cast<DiffEditorDocument *>(EditorManager::currentDocument());
    QVERIFY(diffDocument);

    EditorManager::closeDocuments({left->document(), right->document(), diffDocument}, false);
}

void DiffEditor::Internal::DiffEditorPlugin::testComparisonRange()
{
    QTextDocument document;
    document.setDocumentLayout(new Utils::PlainTextDocumentLayout(&document));
    document.setPlainText("alpha\nbeta\ngamma\ndelta");

    const QTextBlock firstBlock = document.findBlockByNumber(1);
    const QTextBlock lastBlock = document.findBlockByNumber(2);
    QTextCursor cursor(firstBlock);
    cursor.setPosition(lastBlock.position() + lastBlock.text().size(), QTextCursor::KeepAnchor);

    const std::optional<ComparisonRange> range = comparisonRange(cursor, "test.cpp");
    QVERIFY(range.has_value());
    QCOMPARE(range->text, QString("beta\ngamma"));
    QCOMPARE(range->fileName, QString("test.cpp"));
    QCOMPARE(range->firstLine, 2);
    QCOMPARE(range->lastLine, 3);

    QTextCursor editCursor(&document);
    editCursor.setPosition(range->cursor.selectionStart() + 1);
    editCursor.insertText("X");
    const ComparisonRange updatedRange = currentComparisonRange(*range);
    QVERIFY(updatedRange.text.contains('X'));
    QCOMPARE(updatedRange.firstLine, 2);

    QTextDocument replacementDocument;
    replacementDocument.setDocumentLayout(
        new Utils::PlainTextDocumentLayout(&replacementDocument));
    replacementDocument.setPlainText("alpha\nbeta\ngamma\ndelta");
    const QTextBlock replacementFirstBlock = replacementDocument.findBlockByNumber(1);
    const QTextBlock replacementLastBlock = replacementDocument.findBlockByNumber(2);
    QTextCursor replacementSelection(replacementFirstBlock);
    replacementSelection.setPosition(replacementLastBlock.position()
                                         + replacementLastBlock.text().size(),
                                     QTextCursor::KeepAnchor);
    const auto replacementRange = comparisonRange(replacementSelection, "test.cpp",
                                                 &replacementDocument);
    QVERIFY(replacementRange.has_value());
    ComparisonRange trackedRange = trackComparisonRange(*replacementRange);
    QTextCursor insertAtStart(&replacementDocument);
    insertAtStart.setPosition(trackedRange.tracking->start.position());
    insertAtStart.insertText("\n");
    QCOMPARE(currentComparisonRange(trackedRange).text, QString("beta\ngamma"));
    QCOMPARE(currentComparisonRange(trackedRange).firstLine, 3);
    insertAtStart.deletePreviousChar();
    QCOMPARE(currentComparisonRange(trackedRange).firstLine, 2);
    QTextCursor insertOutsideRange(&replacementDocument);
    insertOutsideRange.beginEditBlock();
    insertOutsideRange.setPosition(0);
    insertOutsideRange.insertText("prefix\n");
    insertOutsideRange.movePosition(QTextCursor::End);
    insertOutsideRange.insertText("\nsuffix");
    insertOutsideRange.endEditBlock();
    QCOMPARE(currentComparisonRange(trackedRange).text, QString("beta\ngamma"));
    QCOMPARE(currentComparisonRange(trackedRange).firstLine, 3);
    QTextCursor removePrefix(&replacementDocument);
    removePrefix.setPosition(0);
    removePrefix.setPosition(trackedRange.tracking->start.position(), QTextCursor::KeepAnchor);
    removePrefix.removeSelectedText();
    QCOMPARE(currentComparisonRange(trackedRange).text, QString("beta\ngamma"));
    QCOMPARE(currentComparisonRange(trackedRange).firstLine, 1);
    QTextCursor replaceCursor(&replacementDocument);
    replaceCursor.setPosition(trackedRange.tracking->start.position());
    replaceCursor.setPosition(trackedRange.tracking->end.position(), QTextCursor::KeepAnchor);
    replaceCursor.insertText("BETA\nGAMMA");
    const ComparisonRange replacedRange = currentComparisonRange(trackedRange);
    QCOMPARE(replacedRange.text, QString("BETA\nGAMMA"));
    QCOMPARE(replacedRange.firstLine, 1);
    QCOMPARE(replacedRange.lastLine, 2);

    QTextCursor deleteCursor(&replacementDocument);
    deleteCursor.setPosition(trackedRange.tracking->start.position());
    deleteCursor.setPosition(trackedRange.tracking->end.position(), QTextCursor::KeepAnchor);
    deleteCursor.removeSelectedText();
    const ComparisonRange emptiedRange = currentComparisonRange(trackedRange);
    QVERIFY(emptiedRange.text.isEmpty());
    QCOMPARE(emptiedRange.firstLine, 1);
    QCOMPARE(emptiedRange.lastLine, 1);
    QCOMPARE(emptiedRange.firstColumn, 0);
    QTextDocument undoDocument("alpha\nbeta\ngamma");
    undoDocument.setDocumentLayout(new Utils::PlainTextDocumentLayout(&undoDocument));
    QTextCursor undoSelection(&undoDocument);
    undoSelection.setPosition(6);
    undoSelection.setPosition(10, QTextCursor::KeepAnchor);
    ComparisonRange undoRange = *comparisonRange(undoSelection, "test.cpp", &undoDocument);
    undoRange = trackComparisonRange(undoRange);
    undoSelection.removeSelectedText();
    undoDocument.undo();
    QCOMPARE(currentComparisonRange(undoRange).text, QString("beta"));
    QTextCursor editRestoredRange(&undoDocument);
    editRestoredRange.setPosition(6);
    editRestoredRange.insertText("!");
    QCOMPARE(currentComparisonRange(undoRange).text, QString("!beta"));

    QTextDocument collapsedDocument("alpha\nbeta\ngamma");
    QTextCursor collapsedSelection(collapsedDocument.findBlockByNumber(1));
    collapsedSelection.setPosition(collapsedSelection.block().position()
                                       + collapsedSelection.block().text().size(),
                                   QTextCursor::KeepAnchor);
    const auto selectedRange = comparisonRange(collapsedSelection, "test.cpp",
                                               &collapsedDocument);
    QVERIFY(selectedRange);
    collapsedSelection.removeSelectedText();
    const ComparisonRange preservedRange = currentComparisonRange(*selectedRange);
    QCOMPARE(preservedRange.text, QString("beta"));
    const ComparisonRange trackedPreservedRange = trackComparisonRange(preservedRange);
    QCOMPARE(currentComparisonRange(trackedPreservedRange).text, QString("beta"));

    for (const bool tracked : {false, true}) {
        QTextDocument document;
        document.setDocumentLayout(new Utils::PlainTextDocumentLayout(&document));
        document.setPlainText("alpha\nbeta\ngamma");
        QTextCursor selection(&document);
        selection.setPosition(6);
        selection.setPosition(11, QTextCursor::KeepAnchor);
        ComparisonRange range = *comparisonRange(selection, "test.cpp", &document);
        if (tracked)
            range = trackComparisonRange(range);
        QTextCursor indentation(&document);
        indentation.setPosition(6);
        indentation.insertText("  ");
        const ComparisonRange current = currentComparisonRange(range);
        QCOMPARE(current.text, QString("  beta\n"));
        QCOMPARE(current.firstColumn, 0);
    }

    QTextDocument newlineDocument;
    newlineDocument.setDocumentLayout(new Utils::PlainTextDocumentLayout(&newlineDocument));
    newlineDocument.setPlainText("alpha\nbeta\ngamma");
    QTextCursor newlineSelection(&newlineDocument);
    newlineSelection.setPosition(6);
    newlineSelection.setPosition(11, QTextCursor::KeepAnchor);
    const auto newlineRange = comparisonRange(newlineSelection, "test.cpp", &newlineDocument);
    QVERIFY(newlineRange);
    ComparisonRange trackedNewlineRange = trackComparisonRange(*newlineRange);
    QTextCursor insertAtNextLine(&newlineDocument);
    insertAtNextLine.setPosition(11);
    insertAtNextLine.insertText("X");
    QCOMPARE(currentComparisonRange(trackedNewlineRange).text, QString("beta\n"));

    newlineSelection.setPosition(6);
    newlineSelection.setPosition(11, QTextCursor::KeepAnchor);
    newlineSelection.insertText("BETA\n");
    QCOMPARE(currentComparisonRange(trackedNewlineRange).text, QString("BETA\n"));
    insertAtNextLine.setPosition(11);
    insertAtNextLine.insertText("Y");
    QCOMPARE(currentComparisonRange(trackedNewlineRange).text, QString("BETA\n"));

    ComparisonRange staleRange = currentComparisonRange(trackedNewlineRange);
    stopTrackingComparisonRange(staleRange);
    newlineDocument.setPlainText("entirely replaced document contents");
    QCOMPARE(currentComparisonRange(staleRange).text, QString("BETA\n"));

    const ReloadInput input = comparisonReloadInput(*range, *range);
    QCOMPARE(input.text[LeftSide], QString("beta\ngamma"));
    QCOMPARE(input.fileInfo[LeftSide].typeInfo, QString("Lines 2-3"));
    QVERIFY(!input.fileInfo[LeftSide].jumpToSource);
    QVERIFY(input.fileInfo[LeftSide].isRangeComparison);
    QCOMPARE(input.fileInfo[LeftSide].firstLineNumber, 2);

    FileData fileData;
    fileData.fileInfo[LeftSide].firstLineNumber = 2;
    fileData.fileInfo[RightSide].firstLineNumber = 5;
    ChunkData chunk;
    chunk.startingLineNumber = {0, 0};
    fileData.chunks.append(chunk);
    applyLineOffsets(fileData);
    QCOMPARE(fileData.chunks.first().startingLineNumber[LeftSide], 1);
    QCOMPARE(fileData.chunks.first().startingLineNumber[RightSide], 4);

    for (const bool contextChunk : {false, true}) {
        FileData trailingChunk;
        trailingChunk.fileInfo[LeftSide].isRangeComparison = true;
        trailingChunk.fileInfo[RightSide].isRangeComparison = true;
        ChunkData emptyTrailingChunk;
        emptyTrailingChunk.contextChunk = contextChunk;
        emptyTrailingChunk.rows.append(RowData(TextLineData(""), TextLineData("")));
        trailingChunk.chunks.append(emptyTrailingChunk);
        applyLineOffsets(trailingChunk);
        QVERIFY(trailingChunk.chunks.isEmpty());
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testRangeComparisonTrailingNewline()
{
    const QList<QPair<QString, QString>> inputs{{"foo\n", "foo"}, {"foo", "foo\n"}};
    for (const QPair<QString, QString> &texts : inputs) {
        ReloadInput input;
        input.text = {texts.first, texts.second};
        for (DiffSide side : {LeftSide, RightSide})
            input.fileInfo[side].isRangeComparison = true;

        QPromise<FileData> promise;
        promise.start();
        DiffFile(false, 3)(promise, input);
        promise.finish();
        QVERIFY(promise.future().results().isEmpty());
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testComparisonSelection_data()
{
    QTest::addColumn<int>("start");
    QTest::addColumn<int>("end");
    QTest::addColumn<int>("expectedStart");
    QTest::addColumn<int>("expectedEnd");
    QTest::addColumn<QString>("expected");

    QTest::newRow("single line") << 7 << 9 << 7 << 9 << QString("et");
    QTest::newRow("single line backwards") << 9 << 7 << 7 << 9 << QString("et");
    QTest::newRow("partial multiline") << 8 << 13 << 6 << 16 << QString("beta\ngamma");
    QTest::newRow("multiline backwards") << 13 << 8 << 6 << 16 << QString("beta\ngamma");
    QTest::newRow("end at next line start") << 8 << 17 << 6 << 16
                                           << QString("beta\ngamma");
    QTest::newRow("single line with newline") << 7 << 11 << 7 << 11 << QString("eta\n");
    QTest::newRow("last line") << 13 << 19 << 11 << 22 << QString("gamma\ndelta");
}

void DiffEditor::Internal::DiffEditorPlugin::testComparisonSelection()
{
    QFETCH(int, start);
    QFETCH(int, end);
    QFETCH(int, expectedStart);
    QFETCH(int, expectedEnd);
    QFETCH(QString, expected);

    QTextDocument document("alpha\nbeta\ngamma\ndelta");
    QTextCursor cursor(&document);
    cursor.setPosition(start);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    const auto range = comparisonRange(cursor, "test.txt");
    QVERIFY(range);
    QCOMPARE(range->text, expected);
    QCOMPARE(range->cursor.selectionStart(), expectedStart);
    QCOMPARE(range->cursor.selectionEnd(), expectedEnd);
}

void DiffEditor::Internal::DiffEditorPlugin::testComparisonSelectionBlankLine()
{
    QTextDocument document("alpha\nbeta\n\ndelta");
    QTextCursor selection(&document);
    selection.setPosition(8);
    selection.setPosition(12, QTextCursor::KeepAnchor);

    const auto range = comparisonRange(selection, "test.cpp");
    QVERIFY(range);
    QCOMPARE(range->text, QString("beta\n\n"));
    QCOMPARE(range->cursor.selectionEnd(), 12);
    QCOMPARE(range->lastLine, 3);
}

void DiffEditor::Internal::DiffEditorPlugin::testDiffFileIgnoreWhitespaceDoesNotDropFile()
{
    ReloadInput input;
    input.text = {"foo bar", "foo  bar"};

    QPromise<FileData> promise;
    promise.start();
    DiffFile(true, 3)(promise, input);
    promise.finish();

    const QList<FileData> files = promise.future().results();
    QCOMPARE(files.size(), 1);
}

void DiffEditor::Internal::DiffEditorPlugin::testComparisonCursor_data()
{
    QTest::addColumn<QString>("referenceText");
    QTest::addColumn<int>("start");
    QTest::addColumn<int>("end");
    QTest::addColumn<QString>("expected");

    QTest::newRow("one line") << QString("x") << 6 << 6 << QString("beta");
    QTest::newRow("two lines") << QString("x\ny") << 6 << 6 << QString("beta\ngamma");
    QTest::newRow("trailing newline") << QString("x\ny\n") << 6 << 6
                                      << QString("beta\ngamma");
    QTest::newRow("middle of line") << QString("x\ny") << 8 << 8 << QString("beta\ngamma");
    QTest::newRow("end of document") << QString("x\ny\nz\n") << 11 << 11
                                     << QString("gamma\ndelta");
    QTest::newRow("multiline cursor on last line") << QString("x\ny") << 19 << 19
                                                  << QString("delta");
    QTest::newRow("single-line cursor within line") << QString("x") << 8 << 8
                                                   << QString("ta");
    QTest::newRow("cursor at end") << QString("x") << 22 << 22 << QString();
    QTest::newRow("shorter selection") << QString("x\ny") << 6 << 10 << QString("beta");
    QTest::newRow("longer selection") << QString("x") << 6 << 16 << QString("beta\ngamma");
    QTest::newRow("backward selection") << QString("x") << 16 << 6 << QString("beta\ngamma");
}

void DiffEditor::Internal::DiffEditorPlugin::testComparisonCursor()
{
    QFETCH(QString, referenceText);
    QFETCH(int, start);
    QFETCH(int, end);
    QFETCH(QString, expected);

    QTextDocument referenceDocument(referenceText);
    QTextCursor referenceCursor(&referenceDocument);
    referenceCursor.select(QTextCursor::Document);
    const auto reference = comparisonRange(referenceCursor, "left.txt");
    QVERIFY(reference);

    QTextDocument document("alpha\nbeta\ngamma\ndelta");
    QTextCursor cursor(&document);
    cursor.setPosition(start);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    const auto range = comparisonRange(comparisonCursor(cursor, *reference), "right.txt",
                                      &document, EmptySelection::Allow);
    QVERIFY(range);
    QCOMPARE(range->text, expected);
}

void DiffEditor::Internal::DiffEditorPlugin::testRangeComparisonPatch_data()
{
    QTest::addColumn<QString>("left");
    QTest::addColumn<QString>("right");
    QTest::addColumn<int>("context");
    for (int context : {3, -1}) {
        QTest::newRow(qPrintable(QString("partial %1").arg(context)))
            << QString("old") << QString("new") << context;
        QTest::newRow(qPrintable(QString("lines %1").arg(context)))
            << QString("old\nmore") << QString("new\nMORE") << context;
        QTest::newRow(qPrintable(QString("terminated %1").arg(context)))
            << QString("old\n") << QString("new\n") << context;
        QTest::newRow(qPrintable(QString("mixed %1").arg(context)))
            << QString("old\n") << QString("new") << context;
        QTest::newRow(qPrintable(QString("blank line %1").arg(context)))
            << QString("old\n\n") << QString("new\n\n") << context;
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testRangeComparisonPatch()
{
    QFETCH(QString, left);
    QFETCH(QString, right);
    QFETCH(int, context);
    ReloadInput input;
    input.text = {left, right};
    for (DiffSide side : {LeftSide, RightSide}) {
        input.fileInfo[side].fileName = "source.txt";
        input.fileInfo[side].isRangeComparison = true;
    }
    QPromise<FileData> promise;
    promise.start();
    DiffFile(false, context)(promise, input);
    promise.finish();
    const QList<FileData> files = promise.future().results();
    QCOMPARE(files.size(), 1);
    const QString patch = DiffUtils::makePatch(files);
    QVERIFY(!patch.contains("No newline at end of file"));
    for (DiffSide side : {LeftSide, RightSide}) {
        int lines = 0;
        for (const ChunkData &chunk : files.first().chunks) {
            for (const RowData &row : chunk.rows)
                lines += row.line[side].textLineType == TextLineData::TextLine;
        }
        const QString text = input.text[side];
        QCOMPARE(lines, text.count('\n') + (text.endsWith('\n') ? 0 : 1));
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testClosedRangeComparison()
{
    TemporaryDirectory directory("closed-range-comparison");
    QVERIFY(directory.isValid());
    const FilePath path = directory.filePath("source.txt");
    QVERIFY(path.writeFileContents("old\nnew\n"));
    QPointer<BaseTextEditor> editor = qobject_cast<BaseTextEditor *>(
        EditorManager::openEditor(path));
    QVERIFY(editor);
    QPointer<DiffEditorDocument> comparison;
    const QScopeGuard cleanup([&] {
        if (comparison)
            EditorManager::closeDocuments({comparison}, false);
        if (editor)
            EditorManager::closeEditors({editor}, false);
        m_selectedRange.reset();
        updateRangeComparisonActions();
    });
    TextEditorWidget *widget = editor->editorWidget();
    QTextCursor cursor(widget->document());
    cursor.insertText("unsaved\n");
    cursor.setPosition(8);
    cursor.setPosition(11, QTextCursor::KeepAnchor);
    widget->setTextCursor(cursor);
    updateRangeComparisonActions();
    m_selectRangeAction->trigger();
    cursor.setPosition(12);
    cursor.setPosition(15, QTextCursor::KeepAnchor);
    widget->setTextCursor(cursor);
    m_compareRangeAction->trigger();
    comparison = qobject_cast<DiffEditorDocument *>(EditorManager::currentDocument());
    QVERIFY(comparison);
    QTRY_COMPARE(comparison->state(), DiffEditorDocument::LoadOK);
    QVERIFY(comparison->diffFiles().first().fileInfo[LeftSide].jumpToSource);
    QVERIFY(editor->document()->isModified());
    EditorManager::closeEditors({editor}, false);
    QTRY_VERIFY(!comparison->diffFiles().isEmpty()
                && !comparison->diffFiles().first().fileInfo[LeftSide].jumpToSource);
    QVERIFY(!comparison->diffFiles().first().fileInfo[RightSide].jumpToSource);
    QCOMPARE(comparison->diffFiles().first().fileInfo[LeftSide].firstLineNumber, 2);
}

void DiffEditor::Internal::DiffEditorPlugin::testSingleLineComparisonJump()
{
    TemporaryDirectory directory("single-line-comparison-jump");
    QVERIFY(directory.isValid());
    const FilePath sourceFile = directory.filePath("source.txt");
    QVERIFY(sourceFile.writeFileContents("    int value = 1;\n    int value = 2;"));
    auto *source = qobject_cast<BaseTextEditor *>(EditorManager::openEditor(
        sourceFile, Core::Constants::K_DEFAULT_TEXT_EDITOR_ID));
    QVERIFY(source);
    QPointer<IEditor> comparisonEditor;
    const QScopeGuard cleanup([&] {
        if (comparisonEditor)
            EditorManager::closeEditors({comparisonEditor}, false);
        EditorManager::closeEditors({source}, false);
        m_selectedRange.reset();
        updateRangeComparisonActions();
    });
    TextEditorWidget *sourceWidget = source->editorWidget();
    QTextCursor selection(sourceWidget->document());
    selection.setPosition(8);
    selection.setPosition(17, QTextCursor::KeepAnchor);
    sourceWidget->setTextCursor(selection);
    updateRangeComparisonActions();
    m_selectRangeAction->trigger();
    const int secondLineStart = sourceWidget->document()->lastBlock().position();
    selection.setPosition(secondLineStart + 8);
    selection.setPosition(secondLineStart + 17, QTextCursor::KeepAnchor);
    sourceWidget->setTextCursor(selection);
    m_compareRangeAction->trigger();
    comparisonEditor = EditorManager::currentEditor();
    QVERIFY(comparisonEditor);
    auto *comparison = qobject_cast<DiffEditorDocument *>(comparisonEditor->document());
    QVERIFY(comparison);
    QTRY_COMPARE(comparison->state(), DiffEditorDocument::LoadOK);
    QCOMPARE(comparison->diffFiles().first().fileInfo[LeftSide].columnOffset, 8);
    QCOMPARE(comparison->diffFiles().first().fileInfo[LeftSide].typeInfo, QString("Line 1"));
    QCOMPARE(comparison->diffFiles().first().fileInfo[RightSide].typeInfo, QString("Line 2"));

    for (bool unified : {false, true}) {
        EditorManager::activateEditor(comparisonEditor);
        const QString targetView = unified ? Tr::tr("Switch to Unified Diff Editor")
                                           : Tr::tr("Switch to Side By Side Diff Editor");
        for (QAction *action : comparisonEditor->toolBar()->actions()) {
            if (action->toolTip().contains(targetView)) {
                action->trigger();
                break;
            }
        }
        for (bool left : {true, false}) {
            const QList<int> cursorOffsets = unified ? QList<int>{0, 1} : QList<int>{0};
            for (int cursorOffset : cursorOffsets) {
                EditorManager::activateEditor(comparisonEditor);
                TextEditorWidget *diffView = nullptr;
                QTextBlock removedLine;
                const QString expectedLine = (unified ? (left ? "-" : "+") : "")
                                             + QString(left ? "value = 1" : "value = 2");
                QTRY_VERIFY(([&] {
                    for (TextEditorWidget *candidate : comparisonEditor->widget()
                                                           ->findChildren<TextEditorWidget *>()) {
                        for (QTextBlock block = candidate->document()->begin(); block.isValid();
                             block = block.next()) {
                            if (block.text() == expectedLine) {
                                diffView = candidate;
                                removedLine = block;
                                return true;
                            }
                        }
                    }
                    return false;
                })());
                if (unified)
                    QVERIFY(!diffView->toPlainText().contains("No newline at end of file"));
                QTextCursor cursor(removedLine);
                cursor.setPosition(removedLine.position() + cursorOffset);
                diffView->setTextCursor(cursor);
                QTest::keyClick(diffView, Qt::Key_Return);
                QTRY_COMPARE(EditorManager::currentEditor(), source);
                QCOMPARE(sourceWidget->textCursor().blockNumber(), left ? 0 : 1);
                QCOMPARE(sourceWidget->textCursor().positionInBlock(), 8);
            }
        }
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testRangeComparisonWithoutSourceJump()
{
    class JumpTrackingController final : public DiffEditorController
    {
    public:
        using DiffEditorController::DiffEditorController;
        int attempts = 0;

        void resolveCurrentLine(const QString &, int,
                                const std::function<void(const QString &, int)> &) override
        {
            ++attempts;
        }
    };

    DiffEditorDocument document;
    auto *controller = new JumpTrackingController(&document);
    FileData file;
    for (DiffSide side : {LeftSide, RightSide}) {
        file.fileInfo[side].fileName = "scratch";
        file.fileInfo[side].isRangeComparison = true;
        file.fileInfo[side].firstLineNumber = side == LeftSide ? 50 : 80;
    }
    ChunkData chunk;
    chunk.startingLineNumber = {49, 79};
    chunk.rows = {RowData(TextLineData("old"), TextLineData("new"))};
    file.chunks = {chunk};
    document.setDiffFiles({file});

    for (bool unified : {false, true}) {
        std::unique_ptr<QWidget> view;
        if (unified) {
            auto *widget = new UnifiedDiffEditorWidget;
            widget->setDocument(&document);
            widget->setDiff({file});
            view.reset(widget);
        } else {
            auto *widget = new SideBySideDiffEditorWidget;
            widget->setDocument(&document);
            widget->setDiff({file});
            view.reset(widget);
        }
        for (const QString &line : {QString("old"), QString("new")}) {
            TextEditorWidget *editor = nullptr;
            QTextBlock content;
            QTRY_VERIFY(([&] {
                QList<TextEditorWidget *> editors = view->findChildren<TextEditorWidget *>();
                if (auto *widget = qobject_cast<TextEditorWidget *>(view.get()))
                    editors.append(widget);
                for (TextEditorWidget *candidate : editors) {
                    for (QTextBlock block = candidate->document()->begin(); block.isValid();
                         block = block.next()) {
                        if (block.text() == (unified ? (line == "old" ? "-" : "+") : "") + line) {
                            editor = candidate;
                            content = block;
                            return true;
                        }
                    }
                }
                return false;
            })());
            editor->setTextCursor(QTextCursor(content));
            QTest::keyClick(editor, Qt::Key_Return);
            QCOMPARE(controller->attempts, 0);
        }
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testUnifiedRangeComparisonFallsBackToJumpableSide()
{
    class JumpTrackingController final : public DiffEditorController
    {
    public:
        using DiffEditorController::DiffEditorController;
        int attempts = 0;
        QString fileName;
        int lineNumber = -1;

        void resolveCurrentLine(const QString &file, int line,
                                const std::function<void(const QString &, int)> &) override
        {
            ++attempts;
            fileName = file;
            lineNumber = line;
        }
    };

    DiffEditorDocument document;
    auto *controller = new JumpTrackingController(&document);
    FileData file;
    file.fileInfo[LeftSide].fileName = "source.cpp";
    file.fileInfo[LeftSide].isRangeComparison = true;
    file.fileInfo[LeftSide].jumpToSource = true;
    file.fileInfo[LeftSide].firstLineNumber = 50;
    file.fileInfo[RightSide].fileName = "scratch";
    file.fileInfo[RightSide].isRangeComparison = true;
    file.fileInfo[RightSide].firstLineNumber = 80;
    ChunkData chunk;
    chunk.startingLineNumber = {49, 79};
    chunk.rows = {RowData(TextLineData("context")),
                  RowData(TextLineData("old"), TextLineData("new"))};
    file.chunks = {chunk};
    document.setDiffFiles({file});

    UnifiedDiffEditorWidget widget;
    widget.setDocument(&document);
    widget.setDiff({file});
    QTextBlock context;
    QTRY_VERIFY(([&] {
        for (QTextBlock block = widget.document()->begin(); block.isValid(); block = block.next()) {
            if (block.text().trimmed() == "context") {
                context = block;
                return true;
            }
        }
        return false;
    })());

    QTextCursor cursor(context);
    cursor.setPosition(context.position() + 1);
    widget.setTextCursor(cursor);
    QTest::keyClick(&widget, Qt::Key_Return);
    QCOMPARE(controller->attempts, 1);
    QCOMPARE(controller->fileName, QString("source.cpp"));
    QCOMPARE(controller->lineNumber, 50);
}

void DiffEditor::Internal::DiffEditorPlugin::testDiffFileInfoSourceColumn()
{
    DiffFileInfo info;
    QCOMPARE(info.sourceColumn(5, 3).value_or(-1), 3);

    info.isRangeComparison = true;
    QVERIFY(!info.sourceColumn(5, 3));

    info.jumpToSource = true;
    info.firstLineNumber = 5;
    info.columnOffset = 8;
    QCOMPARE(info.sourceColumn(5, 3).value_or(-1), 11);
    QCOMPARE(info.sourceColumn(5, -1).value_or(-1), 8);
    QCOMPARE(info.sourceColumn(6, 3).value_or(-1), 3);
}

void DiffEditor::Internal::DiffEditorPlugin::testLineAnnotationMapping()
{
    class AnnotationController final : public DiffEditorController
    {
    public:
        using DiffEditorController::DiffEditorController;

        QString requestedFile;
        DiffSide requestedSide = LeftSide;
        int requestedLine = -1;

        void requestLineAnnotation(const QString &fileName, DiffSide side, int line,
                                   const AnnotationCallback &callback) override
        {
            requestedFile = fileName;
            requestedSide = side;
            requestedLine = line;
            callback([](TextDocument *document, int displayLine) {
                auto mark = std::make_unique<TextMark>(
                    document, displayLine,
                    TextMarkCategory{"Test annotation", Id("DiffEditor.LineAnnotation")});
                mark->setLineAnnotation("Test annotation");
                return mark;
            });
        }
    };

    FileData fileData;
    fileData.fileInfo[LeftSide].fileName = "old.cpp";
    fileData.fileInfo[RightSide].fileName = "new.cpp";
    ChunkData chunk;
    chunk.startingLineNumber = {9, 19};
    chunk.rows = {RowData(TextLineData("old text"), TextLineData("new text"))};
    fileData.chunks = {chunk};
    DiffEditorDocument document;
    auto *controller = new AnnotationController(&document);

    for (const bool unified : {false, true}) {
        std::unique_ptr<QWidget> view;
        if (unified) {
            auto *widget = new UnifiedDiffEditorWidget;
            widget->setDocument(&document);
            widget->setDiff({fileData});
            view.reset(widget);
        } else {
            auto *widget = new SideBySideDiffEditorWidget;
            widget->setDocument(&document);
            widget->setDiff({fileData});
            view.reset(widget);
        }

        TextEditorWidget *editor = nullptr;
        QTextBlock changedLine;
        QTRY_VERIFY(([&] {
            QList<TextEditorWidget *> editors = view->findChildren<TextEditorWidget *>();
            if (auto *widget = qobject_cast<TextEditorWidget *>(view.get()))
                editors.append(widget);
            for (TextEditorWidget *candidate : editors) {
                for (QTextBlock block = candidate->document()->begin(); block.isValid();
                     block = block.next()) {
                    if (block.text() == (unified ? "+new text" : "new text")) {
                        editor = candidate;
                        changedLine = block;
                        return true;
                    }
                }
            }
            return false;
        })());

        editor->setTextCursor(QTextCursor(changedLine));
        const auto hasAnnotation = [&] {
            return Utils::anyOf(editor->textDocument()->marks(), [](const TextMark *mark) {
                return mark->category().id == Id("DiffEditor.LineAnnotation")
                       && mark->lineAnnotation() == "Test annotation";
            });
        };
        QTRY_VERIFY(hasAnnotation());
        QCOMPARE(controller->requestedFile, QString("new.cpp"));
        QCOMPARE(controller->requestedSide, RightSide);
        QCOMPARE(controller->requestedLine, 20);

        editor->setTextCursor(QTextCursor(editor->document()->firstBlock()));
        QVERIFY(!hasAnnotation());
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testSelectionRangeReloadBeforeCompare()
{
    TemporaryDirectory directory("selection-range-reload-before-compare");
    QVERIFY(directory.isValid());
    const FilePath sourceFile = directory.filePath("source.txt");
    QVERIFY(sourceFile.writeFileContents("one\ntwo\nthree"));
    auto *editor = qobject_cast<BaseTextEditor *>(EditorManager::openEditor(sourceFile));
    QVERIFY(editor);
    QPointer<DiffEditorDocument> diffDocument;
    const QScopeGuard cleanup([&] {
        m_selectedRange.reset();
        if (diffDocument)
            EditorManager::closeDocuments({diffDocument}, false);
        EditorManager::closeEditors({editor}, false);
        updateRangeComparisonActions();
    });

    QTextCursor cursor(editor->editorWidget()->document());
    cursor.setPosition(0);
    cursor.setPosition(7, QTextCursor::KeepAnchor);
    editor->editorWidget()->setTextCursor(cursor);
    updateRangeComparisonActions();
    m_selectRangeAction->trigger();
    QVERIFY(m_selectedRange);
    QCOMPARE(m_selectedRange->text, QString("one\ntwo"));

    QVERIFY(sourceFile.writeFileContents("replacement\ncontents\n"));
    QVERIFY(editor->textDocument()->reload().has_value());
    QVERIFY(m_selectedRange);
    QCOMPARE(m_selectedRange->text, QString("one\ntwo"));
    QVERIFY(m_selectedRange->trackingStopped);
    QVERIFY(!m_selectedRange->jumpToSource);

    cursor = QTextCursor(editor->editorWidget()->document());
    cursor.setPosition(0);
    cursor.setPosition(20, QTextCursor::KeepAnchor);
    editor->editorWidget()->setTextCursor(cursor);
    m_compareRangeAction->trigger();
    diffDocument = qobject_cast<DiffEditorDocument *>(EditorManager::currentDocument());
    QVERIFY(diffDocument);
    QTRY_COMPARE(diffDocument->state(), DiffEditorDocument::LoadOK);
    const QList<FileData> files = diffDocument->diffFiles();
    QCOMPARE(files.size(), 1);
    QCOMPARE(files.first().fileInfo[LeftSide].typeInfo, QString("Lines 1-2"));
    QVERIFY(!files.first().fileInfo[LeftSide].jumpToSource);
    QVERIFY(files.first().fileInfo[RightSide].jumpToSource);
}

void DiffEditor::Internal::DiffEditorPlugin::testRangeComparisonActions()
{
    TemporaryDirectory directory("range-comparison-actions");
    QVERIFY(directory.isValid());
    const FilePath sourceFile = directory.filePath("source.txt");
    QVERIFY(sourceFile.writeFileContents("one\ntwo\nONE\nTWO\nextra"));
    auto *editor = qobject_cast<BaseTextEditor *>(EditorManager::openEditor(sourceFile));
    QVERIFY(editor);
    QPointer<DiffEditorDocument> diffDocument;
    QPointer<DiffEditorDocument> firstDiffDocument;
    const QScopeGuard cleanup([&] {
        m_selectedRange.reset();
        if (diffDocument)
            EditorManager::closeDocuments({diffDocument}, false);
        if (firstDiffDocument && firstDiffDocument != diffDocument)
            EditorManager::closeDocuments({firstDiffDocument}, false);
        EditorManager::closeEditors({editor}, false);
        updateRangeComparisonActions();
    });
    TextEditorWidget *widget = editor->editorWidget();
    widget->window()->activateWindow();
    widget->setFocus();
    QTextCursor cursor = widget->textCursor();
    cursor.setPosition(0);
    widget->setTextCursor(cursor);
    updateRangeComparisonActions();
    QVERIFY(!m_selectRangeAction->isEnabled());
    QVERIFY(!m_compareRangeAction->isEnabled());

    cursor.setPosition(1);
    cursor.setPosition(6, QTextCursor::KeepAnchor);
    widget->setTextCursor(cursor);
    QVERIFY(m_selectRangeAction->isEnabled());
    QTRY_VERIFY(ActionManager::command("DiffEditor.SelectRangeForComparison")->isActive());
    m_selectRangeAction->trigger();
    QVERIFY(m_selectedRange);
    QCOMPARE(m_selectedRange->text, QString("one\ntwo"));
    QCOMPARE(widget->textCursor().selectionStart(), 0);
    QCOMPARE(widget->textCursor().selectionEnd(), 7);
    QCOMPARE(m_selectRangeAction->text(), Tr::tr("Replace Selection for Comparison"));
    QTRY_COMPARE(ActionManager::command("DiffEditor.SelectRangeForComparison")->action()->text(),
                 Tr::tr("Replace Selection for Comparison"));

    cursor.setPosition(8);
    cursor.setPosition(15, QTextCursor::KeepAnchor);
    widget->setTextCursor(cursor);
    m_selectRangeAction->trigger();
    QVERIFY(m_selectedRange);
    QCOMPARE(m_selectedRange->text, QString("ONE\nTWO"));
    QCOMPARE(m_selectedRange->firstLine, 3);
    QVERIFY(m_compareRangeAction->isEnabled());

    cursor.setPosition(8);
    widget->setTextCursor(cursor);
    QVERIFY(m_selectRangeAction->isEnabled());
    QVERIFY(m_compareRangeAction->isEnabled());
    QTRY_COMPARE(ActionManager::command("DiffEditor.SelectRangeForComparison")->action()->text(),
                 Tr::tr("Clear Selection for Comparison"));
    m_selectRangeAction->trigger();
    QVERIFY(!m_selectedRange);
    QVERIFY(!m_compareRangeAction->isEnabled());

    QCOMPARE(m_selectRangeAction->text(), Tr::tr("Set Selection for Comparison"));

    cursor.setPosition(4);
    cursor.setPosition(11, QTextCursor::KeepAnchor);
    widget->setTextCursor(cursor);
    m_selectRangeAction->trigger();
    cursor.setPosition(8);
    widget->setTextCursor(cursor);
    m_compareRangeAction->trigger();
    diffDocument = qobject_cast<DiffEditorDocument *>(EditorManager::currentDocument());
    QVERIFY(diffDocument);
    QTRY_COMPARE(diffDocument->state(), DiffEditorDocument::LoadOK);
    const QList<FileData> files = diffDocument->diffFiles();
    QCOMPARE(files.size(), 1);
    QCOMPARE(files.first().fileInfo[LeftSide].typeInfo, QString("Lines 2-3"));
    QCOMPARE(files.first().fileInfo[RightSide].typeInfo, QString("Lines 3-4"));
    QVERIFY(files.first().fileInfo[LeftSide].jumpToSource);
    QVERIFY(files.first().fileInfo[LeftSide].isRangeComparison);
    QVERIFY(!m_selectedRange);
    firstDiffDocument = diffDocument;

    for (QAction *action : EditorManager::currentEditor()->toolBar()->actions()) {
        if (action->toolTip().contains(Tr::tr("Switch to Side By Side Diff Editor"))) {
            action->trigger();
            break;
        }
    }
    auto *sideBySide = EditorManager::currentEditor()->widget()
                           ->findChild<SideBySideDiffEditorWidget *>();
    QVERIFY(sideBySide);
    QTRY_VERIFY(!sideBySide->diffData(LeftSide).m_lineNumbers.isEmpty());
    const SideDiffData leftData = sideBySide->diffData(LeftSide);
    const int firstContentBlock = leftData.m_lineNumbers.firstKey();
    for (auto it = leftData.m_skippedLines.cbegin(); it != leftData.m_skippedLines.cend(); ++it)
        QVERIFY(it.key() > firstContentBlock);

    QWidget *toolBar = EditorManager::currentEditor()->toolBar();
    QVERIFY(toolBar);
    QAction *switchToUnified = nullptr;
    for (QAction *action : toolBar->actions()) {
        if (action->toolTip().contains(Tr::tr("Switch to Unified Diff Editor"))) {
            switchToUnified = action;
            break;
        }
    }
    QVERIFY(switchToUnified);
    switchToUnified->trigger();
    auto *unified = EditorManager::currentEditor()->widget()->findChild<UnifiedDiffEditorWidget *>();
    QVERIFY(unified);
    const FilePath renamedSourceFile = directory.filePath("renamed.txt");
    QVERIFY(renamedSourceFile.writeFileContents("one\ntwo\nONE\nTWO\nextra"));
    editor->textDocument()->setFilePath(renamedSourceFile);
    QTRY_VERIFY(firstDiffDocument->diffFiles().size() == 1
                && firstDiffDocument->diffFiles().first().fileInfo[LeftSide].fileName
                       == renamedSourceFile.path());
    QCOMPARE(firstDiffDocument->diffFiles().first().fileInfo[RightSide].fileName,
             renamedSourceFile.path());
    QTRY_VERIFY(unified->toPlainText().contains("-two"));
    QTextBlock removedLine;
    for (QTextBlock block = unified->document()->begin(); block.isValid(); block = block.next()) {
        if (block.text() == "-two") {
            removedLine = block;
            break;
        }
    }
    QVERIFY(removedLine.isValid());
    QTextCursor removedCursor(removedLine);
    removedCursor.setPosition(removedLine.position() + 1);
    unified->setTextCursor(removedCursor);
    QTest::keyClick(unified, Qt::Key_Return);
    QTRY_COMPARE(EditorManager::currentEditor(), editor);
    QCOMPARE(EditorManager::currentDocument()->filePath(), renamedSourceFile);
    QCOMPARE(editor->editorWidget()->textCursor().blockNumber(), 1);

    QString secondTitle = "range comparison actions second";
    auto *secondEditor = qobject_cast<BaseTextEditor *>(EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &secondTitle, "left\nright\nLEFT\nRIGHT"));
    QVERIFY(secondEditor);
    QPointer<BaseTextEditor> secondEditorGuard = secondEditor;
    const QScopeGuard closeSecond([secondEditorGuard] {
        if (secondEditorGuard)
            EditorManager::closeEditors({secondEditorGuard}, false);
    });
    QTextCursor secondCursor = secondEditor->editorWidget()->textCursor();
    secondCursor.setPosition(0);
    secondCursor.setPosition(9, QTextCursor::KeepAnchor);
    secondEditor->editorWidget()->setTextCursor(secondCursor);
    m_selectRangeAction->trigger();
    secondCursor.setPosition(10);
    secondCursor.setPosition(19, QTextCursor::KeepAnchor);
    secondEditor->editorWidget()->setTextCursor(secondCursor);
    m_compareRangeAction->trigger();
    diffDocument = qobject_cast<DiffEditorDocument *>(EditorManager::currentDocument());
    QVERIFY(diffDocument);
    QVERIFY(diffDocument != firstDiffDocument);
    QTRY_COMPARE(diffDocument->state(), DiffEditorDocument::LoadOK);
    const QList<FileData> scratchFiles = diffDocument->diffFiles();
    QCOMPARE(scratchFiles.size(), 1);
    QVERIFY(!scratchFiles.first().fileInfo[LeftSide].jumpToSource);
    QVERIFY(scratchFiles.first().fileInfo[LeftSide].isRangeComparison);

    QTextCursor prefix(widget->document());
    prefix.setPosition(0);
    prefix.insertText("prefix\n");
    QTRY_VERIFY(firstDiffDocument->diffFiles().size() == 1
                && firstDiffDocument->diffFiles().first().fileInfo[LeftSide].typeInfo
                       == "Lines 3-4");
    QVERIFY(renamedSourceFile.writeFileContents("replacement\ncontents\nfor\nthe\nwhole\nfile"));
    QVERIFY(editor->textDocument()->reload().has_value());
    firstDiffDocument->controller()->requestReload();
    QTRY_COMPARE(firstDiffDocument->state(), DiffEditorDocument::LoadOK);
    QTRY_VERIFY(firstDiffDocument->diffFiles().size() == 1
                && firstDiffDocument->diffFiles().first().fileInfo[LeftSide].typeInfo
                       == "Lines 3-4");
    QCOMPARE(firstDiffDocument->diffFiles().first().fileInfo[RightSide].typeInfo,
             QString("Lines 4-5"));
    QVERIFY(!firstDiffDocument->diffFiles().first().fileInfo[LeftSide].jumpToSource);
    QVERIFY(!firstDiffDocument->diffFiles().first().fileInfo[RightSide].jumpToSource);

    EditorManager::activateEditor(secondEditor);
    secondCursor = secondEditor->editorWidget()->textCursor();
    secondCursor.setPosition(0);
    secondCursor.setPosition(4, QTextCursor::KeepAnchor);
    secondEditor->editorWidget()->setTextCursor(secondCursor);
    m_selectRangeAction->trigger();
    QVERIFY(m_selectedRange);
    QTextCursor scratchPrefix(secondEditor->editorWidget()->document());
    scratchPrefix.setPosition(0);
    scratchPrefix.insertText("prefix\n");
    QTRY_VERIFY(diffDocument->diffFiles().size() == 1
                && diffDocument->diffFiles().first().fileInfo[LeftSide].typeInfo
                       == "Lines 2-3");
    EditorManager::closeEditors({secondEditor}, false);
    diffDocument->controller()->requestReload();
    QTRY_COMPARE(diffDocument->state(), DiffEditorDocument::LoadOK);
    QCOMPARE(diffDocument->diffFiles().size(), 1);
    QCOMPARE(diffDocument->diffFiles().first().fileInfo[LeftSide].typeInfo,
             QString("Lines 2-3"));
    QVERIFY(!m_selectedRange);
    QVERIFY(!m_compareRangeAction->isEnabled());
}

#include "inlinediff.h"
#include "mergeeditor.h"
#include "inlinediff_p.h"

#include <texteditor/fontsettings.h>
#include <texteditor/inlinediffdecorator.h>
#include <texteditor/marginsettings.h>
#include <texteditor/textdocument.h>
#include <texteditor/textdocumentlayout.h>
#include <texteditor/texteditor.h>
#include <texteditor/textindenter.h>

#include <coreplugin/find/highlightscrollbarcontroller.h>
#include <coreplugin/icore.h>

#include <utils/environment.h>
#include <utils/plaintextedit/texteditorlayout.h>

namespace DiffEditor::Internal {

// The tests below exercise the inline diff view itself, so they pin its
// persisted toolbar toggles to a known state - a toggle left behind by an
// earlier run must not change what a test sees. They are restored on the way
// out, including when a test fails midway.
class InlineDiffViewGuard
{
public:
    explicit InlineDiffViewGuard(bool hideUnchangedLines = true,
                                 Differ::DiffAlgorithm algorithm = Differ::Myers)
        : m_collapse(Core::ICore::settings()->value(Constants::INLINE_DIFF_COLLAPSE_KEY, true))
        , m_ignoreWhitespace(Core::ICore::settings()
                                 ->value(Constants::INLINE_DIFF_IGNORE_WHITESPACE_KEY, false))
        , m_contextLines(Core::ICore::settings()->value(Constants::CONTEXT_LINES_KEY, 3))
        , m_algorithm(Core::ICore::settings()->value(Constants::DIFF_ALGORITHM_KEY))
    {
        Core::ICore::settings()->setValue(Constants::INLINE_DIFF_COLLAPSE_KEY, hideUnchangedLines);
        Core::ICore::settings()->setValue(Constants::INLINE_DIFF_IGNORE_WHITESPACE_KEY, false);
        Core::ICore::settings()->setValue(Constants::CONTEXT_LINES_KEY, 3);
        saveDiffAlgorithm(algorithm);
    }
    ~InlineDiffViewGuard()
    {
        Core::ICore::settings()->setValue(Constants::INLINE_DIFF_COLLAPSE_KEY, m_collapse);
        Core::ICore::settings()->setValue(Constants::INLINE_DIFF_IGNORE_WHITESPACE_KEY,
                                          m_ignoreWhitespace);
        Core::ICore::settings()->setValue(Constants::CONTEXT_LINES_KEY, m_contextLines);
        if (m_algorithm.isValid())
            Core::ICore::settings()->setValue(Constants::DIFF_ALGORITHM_KEY, m_algorithm);
        else
            Core::ICore::settings()->remove(Constants::DIFF_ALGORITHM_KEY);
    }

private:
    const QVariant m_collapse;
    const QVariant m_ignoreWhitespace;
    const QVariant m_contextLines;
    const QVariant m_algorithm;
};

// the viewport position of a line's given column
static QPoint viewportPoint(TextEditor::TextEditorWidget *view, int line, int column)
{
    const QTextBlock block = view->document()->findBlockByNumber(line - 1);
    QTextCursor cursor(block);
    cursor.setPosition(block.position() + column);
    const QRect rect = view->cursorRect(cursor);
    return QPoint(rect.left(), rect.center().y());
}

// Hands the entry with the given object name of the view's context menu, as a
// right click at a viewport position fills it, to the given function. The menu
// is filled without being popped up: a menu that waits for input runs an event
// loop of its own, which a test cannot drive from the outside.
static void onContextMenuEntry(Core::IEditor *editor,
                               TextEditor::TextEditorWidget *view,
                               const QPoint &pos,
                               const QString &objectName,
                               const std::function<void(QAction *)> &check)
{
    QMenu menu;
    fillInlineDiffContextMenu(editor, view, &menu, view->cursorForPosition(pos));
    check(menu.findChild<QAction *>(objectName));
}

} // namespace DiffEditor::Internal

void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffGhostSigns()
{
    const QChar addedSign = TextEditor::Constants::DIFF_ADDED_LINE_SIGN;
    const QChar removedSign = TextEditor::Constants::DIFF_REMOVED_LINE_SIGN;
    const QChar whitespaceSign = TextEditor::Constants::DIFF_WHITESPACE_CHANGE_SIGN;
    ChunkData chunk;
    chunk.rows = {RowData(TextLineData("foo"), TextLineData(" foo")),
                  RowData(TextLineData("bar"), TextLineData("baz"))};
    const InlineDiffRenderModel model = mapChunkToRenderModel(chunk);
    QCOMPARE(model.ghosts.size(), 1);
    QCOMPARE(model.ghosts.first().diffSigns, (QList<QChar>{whitespaceSign, removedSign}));
    QCOMPARE(model.changes.first().diffSigns.value(1), whitespaceSign);
    QCOMPARE(model.changes.first().diffSigns.value(2), addedSign);
    QCOMPARE(model.baselineChanges.first().diffSigns.value(1), whitespaceSign);

    TextEditorWidget widget;
    widget.setupFallBackEditor(Utils::Id("DiffEditor.GhostSignsTest"));
    widget.setPlainText(" foo\nbaz");
    InlineDiffDecorator decorator(&widget);
    decorator.apply(model.ghosts, model.changes);
    const QList<Utils::LayoutItem *> items = widget.editorLayout()->layoutItemsForCategory(
        widget.document()->firstBlock(), inlineDiffGhostCategory());
    QCOMPARE(items.size(), 1);
    auto *textItem = dynamic_cast<Utils::TextLayoutItem *>(items.first());
    QVERIFY(textItem);
    const QTextLayout *layout = textItem->layout();
    QVERIFY(layout);
    QCOMPARE(inlineDiffGhostSign(layout, 0), whitespaceSign);
    QCOMPARE(inlineDiffGhostSign(layout, 4), removedSign);

    InlineDiffDecorator::GhostBlock ghost;
    ghost.lines = QStringList(102, "foo");
    ghost.diffSigns = QList<QChar>(102, whitespaceSign);
    decorator.apply({ghost}, {});
    const auto elidedItems = widget.editorLayout()->layoutItemsForCategory(
        widget.document()->firstBlock(), inlineDiffGhostCategory());
    QCOMPARE(elidedItems.size(), 1);
    auto *elidedItem = dynamic_cast<Utils::TextLayoutItem *>(elidedItems.first());
    QVERIFY(elidedItem);
    QCOMPARE(inlineDiffGhostSign(elidedItem->layout(), 99 * 4), whitespaceSign);
    QCOMPARE(inlineDiffGhostSign(elidedItem->layout(), 100 * 4), removedSign);
    decorator.clear();
}

void DiffEditor::Internal::DiffEditorPlugin::testInlineDiff()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard;

    // baseline vs editor: line 2 modified, line 3 removed, a long line added.
    // The added line is long enough to word wrap, which the side by side view
    // has to account for when it aligns the two sides row by row.
    const QString baselineText = "one\ntwo\nthree\nfour\n";
    const QString longAddedLine = QString("five ").repeated(60).trimmed();
    const QString editorText = "one\ntwo changed\nfour\n" + longAddedLine + "\n";

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiff.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };
    QString stagedEditorText;
    baseline.stageHunk = [&stagedEditorText](const InlineDiffChunk &,
                                              const QString &editorText) {
        stagedEditorText = editorText;
    };

    const QString diffTitle = "testInlineDiff.txt (Working Tree)";
    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline, diffTitle);
    QVERIFY(diffEditor);
    QVERIFY(diffEditor != sourceEditor);
    QCOMPARE(diffEditor->document()->displayName(), "Diff " + diffTitle);
    // reopening reuses the existing inline diff editor
    QCOMPARE(openInlineDiffEditor(sourceDocument, baseline, diffTitle), diffEditor);

    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    // the inline diff editor shares the text with the source document
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(800, 600);

    // added/changed line highlights arrive asynchronously
    QTRY_VERIFY(!inlineDiffChangedCharTexts(diffWidget).isEmpty());

    const auto ghostItemCount = [](TextEditorWidget *widget) {
        int count = 0;
        for (QTextBlock block = widget->document()->firstBlock(); block.isValid();
             block = block.next()) {
            count += widget->editorLayout()
                         ->layoutItemsForCategory(block, inlineDiffGhostCategory())
                         .size();
        }
        return count;
    };
    // one ghost row block for the modified "two" and the removed "three"
    QTRY_COMPARE(ghostItemCount(diffWidget), 1);

    // the ghost rows reserve additional height on their anchor block (line 2)
    const QTextBlock anchorBlock = diffWidget->document()->findBlockByNumber(1);
    QVERIFY(diffWidget->editorLayout()->additionalBlockHeight(anchorBlock, true) > 0);

    // the source editor stays free of decorations
    QCOMPARE(ghostItemCount(sourceWidget), 0);
    QVERIFY(inlineDiffChangedCharTexts(sourceWidget).isEmpty());

    const QString grabPath = Utils::qtcEnvironmentVariable("QTC_INLINE_DIFF_GRAB");
    if (!grabPath.isEmpty())
        diffWidget->grab().save(grabPath);

    // the side by side view shows the baseline in an additional read only
    // view and aligns the two sides row by row, so that mirrored pixel scroll
    // bars keep them in sync even when a line word wraps on only one side
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::SideBySide);
    QCOMPARE(inlineDiffViewMode(diffEditor), InlineDiffViewMode::SideBySide);
    const QList<TextEditorWidget *> sideBySideWidgets
        = diffEditor->widget()->findChildren<TextEditorWidget *>();
    QCOMPARE(sideBySideWidgets.size(), 2);
    TextEditorWidget *baselineWidget = sideBySideWidgets.first() == diffWidget
                                           ? sideBySideWidgets.last()
                                           : sideBySideWidgets.first();
    QVERIFY(baselineWidget->isReadOnly());
    QCOMPARE(baselineWidget->document()->toPlainText(), baselineText);
    QVERIFY(!baselineWidget->isHidden());
    // turn on word wrap and show the views at a width where the long added
    // line actually wraps - the alignment has to account for that
    for (TextEditorWidget *widget : {baselineWidget, diffWidget}) {
        DisplaySettingsData settings = widget->displaySettings();
        settings.m_textWrapping = true;
        widget->setDisplaySettings(settings);
    }
    diffEditor->widget()->resize(600, 600);
    diffEditor->widget()->show();
    QCoreApplication::processEvents();

    // Lay out all blocks so the alignment items measure real wrapped heights.
    const auto layOut = [](TextEditorWidget *widget) {
        TextEditorLayout *layout = widget->editorLayout();
        for (QTextBlock block = widget->document()->firstBlock(); block.isValid();
             block = block.next()) {
            layout->ensureBlockLayout(block);
        }
    };
    // pixel top of a line's text, including any spacer rows reserved above it
    const auto textTop = [&layOut](TextEditorWidget *widget, int lineIndex) {
        layOut(widget);
        TextEditorLayout *layout = widget->editorLayout();
        const QTextBlock block = widget->document()->findBlockByNumber(lineIndex);
        return layout->offsetForBlock(block) + layout->mainLayoutOffset(block);
    };
    // the added line wraps on the editor side; the alignment has to reserve a
    // matching multi line height on the baseline side
    QVERIFY(longAddedLine.size() > 100);
    const int lastLine = diffWidget->document()->blockCount() - 1;
    const auto hasWrappedLine = [&layOut](TextEditorWidget *widget) {
        layOut(widget);
        for (QTextBlock b = widget->document()->firstBlock(); b.isValid(); b = b.next()) {
            if (widget->editorLayout()->blockLineCount(b) > 1)
                return true;
        }
        return false;
    };
    QTRY_VERIFY(hasWrappedLine(diffWidget));
    // the trailing line follows the whole changed and wrapped region; it lines
    // up on both sides only if every row above has the same height on each side
    QCOMPARE(baselineWidget->document()->blockCount(),
             diffWidget->document()->blockCount());
    QTRY_COMPARE(textTop(baselineWidget, lastLine), textTop(diffWidget, lastLine));
    // full per-row alignment makes both sides the same total pixel height
    QCOMPARE(baselineWidget->editorLayout()->documentPixelHeight(),
             diffWidget->editorLayout()->documentPixelHeight());

    // the tool bar shows the cursor position and tab settings of the focused view
    QWidget *toolBar = diffEditor->toolBar();
    QVERIFY(diffWidget->toolBarWidget()->isVisibleTo(toolBar));
    QVERIFY(!baselineWidget->toolBarWidget()->isVisibleTo(toolBar));
    diffWidget->window()->activateWindow();
    if (QTest::qWaitForWindowActive(diffWidget->window())) {
        baselineWidget->setFocus();
        QTRY_VERIFY(baselineWidget->toolBarWidget()->isVisibleTo(toolBar));
        QVERIFY(!diffWidget->toolBarWidget()->isVisibleTo(toolBar));
        diffWidget->setFocus();
        QTRY_VERIFY(diffWidget->toolBarWidget()->isVisibleTo(toolBar));
        QVERIFY(!baselineWidget->toolBarWidget()->isVisibleTo(toolBar));
    } else {
        qWarning("Window cannot be activated, not checking the tool bar's focus tracking.");
    }

    const QString sideGrabPath
        = Utils::qtcEnvironmentVariable("QTC_INLINE_DIFF_SIDE_GRAB");
    if (!sideGrabPath.isEmpty()) {
        diffEditor->widget()->resize(800, 300);
        diffEditor->widget()->grab().save(sideGrabPath);
    }

    // switching back restores the inline decorations and hides the baseline
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    QTRY_COMPARE(ghostItemCount(diffWidget), 1);
    QVERIFY(baselineWidget->isHidden());
    QCOMPARE(ghostItemCount(baselineWidget), 0);

    // editing the shared buffer recomputes the diff (debounced)
    QTextCursor cursor(sourceWidget->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText("six\n");
    QCOMPARE(diffWidget->document()->lastBlock().previous().text(), "six");
    QTRY_VERIFY(Utils::anyOf(inlineDiffChangedCharTexts(diffWidget),
                             [](const QString &text) { return text.contains("six"); }));

    // saving through the inline diff editor's document saves the source file
    QVERIFY(diffEditor->document()->isModified());
    QVERIFY(!diffEditor->document()->isSaveAsNeeded());
    QVERIFY(EditorManager::saveDocument(diffEditor->document()));
    QVERIFY(!sourceDocument->isModified());
    QVERIFY(!diffEditor->document()->isModified());
    QVERIFY(sourceFile.fileContents().value_or(QByteArray()).contains("six"));

    // the hunk controls offer stage and revert buttons; staging hands the
    // hunk's editor lines to the baseline
    {
        QList<QAbstractButton *> buttons;
        QTRY_VERIFY((buttons = diffWidget->findChildren<QAbstractButton *>(),
                     buttons.size() >= 2));
        const QPointer<QAbstractButton> stageButton = buttons.first();
        stageButton->click(); // the stage button comes first
        QTRY_VERIFY(!stagedEditorText.isEmpty());
        QVERIFY(stagedEditorText.contains("two changed"));
        // clicking tears down the controls and schedules a debounced
        // recompute; wait for the stale buttons to go before reverting
        QTRY_VERIFY(stageButton.isNull());
    }

    // reverting all hunks through the floating controls restores the baseline
    for (int i = 0; i < 10 && sourceDocument->plainText() != baselineText; ++i) {
        QList<QAbstractButton *> buttons;
        QTRY_VERIFY((buttons = diffWidget->findChildren<QAbstractButton *>(),
                     !buttons.isEmpty()));
        // every second button is a revert button
        QVERIFY(buttons.size() % 2 == 0);
        const QPointer<QAbstractButton> revertButton = buttons.at(1);
        revertButton->click();
        // wait for the debounced recompute to tear down the stale controls,
        // so the next iteration picks up freshly rebuilt buttons
        QTRY_VERIFY(revertButton.isNull());
    }
    QCOMPARE(sourceDocument->plainText(), baselineText);

    // closing the source document also closes the inline diff editor
    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffCollapse()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard;

    // a single change surrounded by many unchanged lines, so the unchanged
    // runs before and after it are long enough to collapse
    QStringList baselineLines;
    for (int i = 1; i <= 40; ++i)
        baselineLines << QString("line %1").arg(i);
    QStringList editorLines = baselineLines;
    editorLines[19] = "line 20 changed"; // 1-based line 20
    const QString baselineText = baselineLines.join('\n') + '\n';
    const QString editorText = editorLines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiffCollapse.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline,
                                               "testInlineDiffCollapse.txt");
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(800, 600);
    diffEditor->widget()->show();

    QTextDocument *doc = diffWidget->document();
    TextEditorLayout *layout = diffWidget->editorLayout();
    const auto visibleInEditor = [&](int line1) {
        return layout->isBlockVisibleInEditor(doc->findBlockByNumber(line1 - 1));
    };

    // collapsing is on by default: the unchanged lines away from the change
    // are hidden in the diff view's layout only
    QTRY_VERIFY(!visibleInEditor(1));
    QVERIFY(layout->hasEditorHiddenBlocks());
    // three context lines are kept around the change on line 20
    QVERIFY(!visibleInEditor(16));
    QVERIFY(visibleInEditor(17));
    QVERIFY(visibleInEditor(20));
    QVERIFY(visibleInEditor(23));
    QVERIFY(!visibleInEditor(24));
    // the last line stays visible as an anchor below the trailing run
    QVERIFY(visibleInEditor(doc->blockCount()));
    // hiding lines shrinks the laid out line count and the pixel height
    QVERIFY(layout->lineCount() < doc->blockCount());

    // a clickable placeholder row is floated over each collapsed run
    QTRY_COMPARE(diffWidget->viewport()
                     ->findChildren<QWidget *>("InlineDiffCollapsedRow").size(), 2);
    const QString grabPath = Utils::qtcEnvironmentVariable("QTC_INLINE_DIFF_COLLAPSE_GRAB");
    if (!grabPath.isEmpty()) {
        QCoreApplication::processEvents();
        diffWidget->grab().save(grabPath);
    }

    // the shared source editor is unaffected: it shows the full file
    TextEditorLayout *sourceLayout = sourceWidget->editorLayout();
    QVERIFY(!sourceLayout->hasEditorHiddenBlocks());
    QVERIFY(sourceLayout->isBlockVisibleInEditor(
        sourceWidget->document()->findBlockByNumber(0)));

    QWidget *toolBar = diffEditor->toolBar();
    QVERIFY(toolBar);

    // the amount of context is configurable, like in the classic diff view: one
    // line of it leaves only line 19 and line 21 around the change on line 20
    auto contextSpinBox = toolBar->findChild<QSpinBox *>("InlineDiffContextLinesSpinBox");
    QVERIFY(contextSpinBox);
    QCOMPARE(contextSpinBox->value(), 3);
    contextSpinBox->setValue(1);
    QTRY_VERIFY(!visibleInEditor(18));
    QVERIFY(visibleInEditor(19));
    QVERIFY(visibleInEditor(21));
    QVERIFY(!visibleInEditor(22));
    contextSpinBox->setValue(3);
    QTRY_VERIFY(visibleInEditor(17));
    QVERIFY(!visibleInEditor(16));

    // turning the toggle off through the toolbar expands the whole file again
    auto collapseAction = toolBar->findChild<QAction *>("InlineDiffCollapseAction");
    QVERIFY(collapseAction);
    QVERIFY(collapseAction->isChecked());
    collapseAction->setChecked(false);
    QTRY_VERIFY(!layout->hasEditorHiddenBlocks());
    QVERIFY(visibleInEditor(1));
    QCOMPARE(layout->lineCount(), doc->blockCount());

    // and back on collapses again
    collapseAction->setChecked(true);
    QTRY_VERIFY(layout->hasEditorHiddenBlocks());
    QVERIFY(!visibleInEditor(1));

    // the side by side view collapses both sides at their corresponding lines
    // and keeps them aligned row by row
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::SideBySide);
    const QList<TextEditorWidget *> sideWidgets
        = diffEditor->widget()->findChildren<TextEditorWidget *>();
    QCOMPARE(sideWidgets.size(), 2);
    TextEditorWidget *baselineWidget = sideWidgets.first() == diffWidget ? sideWidgets.last()
                                                                         : sideWidgets.first();
    QVERIFY(baselineWidget->isReadOnly());
    diffEditor->widget()->resize(1000, 600);
    diffEditor->widget()->show();
    QCoreApplication::processEvents();

    QTRY_VERIFY(baselineWidget->editorLayout()->hasEditorHiddenBlocks());
    QVERIFY(layout->hasEditorHiddenBlocks());
    // a placeholder row on each side
    QTRY_COMPARE(diffWidget->viewport()
                     ->findChildren<QWidget *>("InlineDiffCollapsedRow").size(), 2);
    QCOMPARE(baselineWidget->viewport()
                 ->findChildren<QWidget *>("InlineDiffCollapsedRow").size(), 2);
    // lay out all blocks so the pixel heights are real, then check both sides
    // ended up the same total height (the aligner stays in sync across the
    // collapsed runs)
    const auto layOut = [](TextEditorWidget *widget) {
        TextEditorLayout *l = widget->editorLayout();
        for (QTextBlock block = widget->document()->firstBlock(); block.isValid();
             block = block.next()) {
            l->ensureBlockLayout(block);
        }
    };
    layOut(diffWidget);
    layOut(baselineWidget);
    QTRY_COMPARE(baselineWidget->editorLayout()->documentPixelHeight(),
                 diffWidget->editorLayout()->documentPixelHeight());

    const QString sideGrabPath
        = Utils::qtcEnvironmentVariable("QTC_INLINE_DIFF_COLLAPSE_SIDE_GRAB");
    if (!sideGrabPath.isEmpty()) {
        QCoreApplication::processEvents();
        diffEditor->widget()->grab().save(sideGrabPath);
    }

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

// A pure insertion diff ("only added lines"): the collapsible unchanged runs
// have different lengths on the two sides (the insertion shifts one side), so
// the side by side collapse must still hide them on both sides.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffCollapseAddedLines()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard;

    // baseline: 12 unchanged lines; editor: the same with 3 lines inserted
    // after line 5. This is a pure insertion, so the two sides produce a
    // different number of collapsible unchanged runs (the editor gets a run
    // both above and below the added block, the shorter baseline only one).
    // The collapse must still hide the unchanged lines on both sides, aligned.
    QStringList baselineLines;
    for (int i = 1; i <= 12; ++i)
        baselineLines << QString("line %1").arg(i);
    QStringList editorLines = baselineLines;
    for (int i = 0; i < 3; ++i)
        editorLines.insert(5, QString("added %1").arg(i + 1)); // after line 5
    const QString baselineText = baselineLines.join('\n') + '\n';
    const QString editorText = editorLines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiffCollapseAddedLines.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline,
                                               "testInlineDiffCollapseAddedLines.txt");
    QVERIFY(diffEditor);
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);

    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::SideBySide);
    const QList<TextEditorWidget *> sideWidgets
        = diffEditor->widget()->findChildren<TextEditorWidget *>();
    QCOMPARE(sideWidgets.size(), 2);
    TextEditorWidget *baselineWidget = sideWidgets.first() == diffWidget ? sideWidgets.last()
                                                                         : sideWidgets.first();
    QVERIFY(baselineWidget->isReadOnly());
    diffEditor->widget()->resize(1000, 600);
    diffEditor->widget()->show();
    QCoreApplication::processEvents();

    // both sides collapse their unchanged runs (a placeholder above and below
    // the inserted block on the editor side, matching runs on the baseline)
    QTRY_VERIFY(diffWidget->editorLayout()->hasEditorHiddenBlocks());
    QVERIFY(baselineWidget->editorLayout()->hasEditorHiddenBlocks());
    QCOMPARE(diffWidget->viewport()
                 ->findChildren<QWidget *>("InlineDiffCollapsedRow").size(), 2);
    QCOMPARE(baselineWidget->viewport()
                 ->findChildren<QWidget *>("InlineDiffCollapsedRow").size(), 2);

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

// A file without any difference to its baseline: with the collapsing on there
// is nothing to show, so the whole file collapses into a single placeholder
// that expands it again.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffCollapseUnchangedFile()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard;

    QStringList lines;
    for (int i = 1; i <= 20; ++i)
        lines << QString("line %1").arg(i);
    const QString text = lines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiffCollapseUnchangedFile.txt";
    QVERIFY(sourceFile.writeFileContents(text.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [text](const InlineDiffBaseline::TextCallback &callback) {
        callback(text); // identical to the editor contents
    };

    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline,
                                               "testInlineDiffCollapseUnchangedFile.txt");
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(800, 600);
    diffEditor->widget()->show();

    QTextDocument *doc = diffWidget->document();
    TextEditorLayout *layout = diffWidget->editorLayout();
    const auto visibleInEditor = [&](int line1) {
        return layout->isBlockVisibleInEditor(doc->findBlockByNumber(line1 - 1));
    };

    // every line but the anchor line at the end is hidden, behind a single
    // placeholder row
    QTRY_VERIFY(!visibleInEditor(1));
    for (int line = 1; line < doc->blockCount(); ++line)
        QVERIFY(!visibleInEditor(line));
    QVERIFY(visibleInEditor(doc->blockCount()));
    QCOMPARE(layout->lineCount(), 1);
    QList<QWidget *> rows
        = diffWidget->viewport()->findChildren<QWidget *>("InlineDiffCollapsedRow");
    QCOMPARE(rows.size(), 1);

    // the shared source editor still shows the full file
    QVERIFY(!sourceWidget->editorLayout()->hasEditorHiddenBlocks());

    // clicking the placeholder expands the file again
    QTest::mouseClick(rows.first(), Qt::LeftButton);
    QTRY_VERIFY(!layout->hasEditorHiddenBlocks());
    QVERIFY(visibleInEditor(1));
    QCOMPARE(layout->lineCount(), doc->blockCount());
    QTRY_COMPARE(diffWidget->viewport()
                     ->findChildren<QWidget *>("InlineDiffCollapsedRow").size(), 0);

    // turning the toggle off and on again collapses the file once more
    QWidget *toolBar = diffEditor->toolBar();
    QVERIFY(toolBar);
    auto collapseAction = toolBar->findChild<QAction *>("InlineDiffCollapseAction");
    QVERIFY(collapseAction);
    QVERIFY(collapseAction->isChecked());
    collapseAction->setChecked(false);
    QVERIFY(!layout->hasEditorHiddenBlocks());
    collapseAction->setChecked(true);
    QTRY_VERIFY(layout->hasEditorHiddenBlocks());
    QVERIFY(!visibleInEditor(1));

    // the side by side view collapses the identical baseline alongside
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::SideBySide);
    const QList<TextEditorWidget *> sideWidgets
        = diffEditor->widget()->findChildren<TextEditorWidget *>();
    QCOMPARE(sideWidgets.size(), 2);
    TextEditorWidget *baselineWidget = sideWidgets.first() == diffWidget ? sideWidgets.last()
                                                                        : sideWidgets.first();
    diffEditor->widget()->resize(1000, 600);
    diffEditor->widget()->show();
    QTRY_VERIFY(baselineWidget->editorLayout()->hasEditorHiddenBlocks());
    QCOMPARE(baselineWidget->editorLayout()->lineCount(), 1);
    QCOMPARE(baselineWidget->viewport()
                 ->findChildren<QWidget *>("InlineDiffCollapsedRow").size(), 1);

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

// The "Ignore Whitespace" toggle: differences that are whitespace only produce
// no hunk, no ghost row and no highlight, while the real changes stay.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffIgnoreWhitespace()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard;

    // line 2 is re-indented (whitespace only), line 4 is re-indented and
    // really changed: the change stays, its re-indentation must not be
    // highlighted along with it. Line 6 swaps its space for a no-break
    // space, which is not whitespace to the toggle: the edit is invisible
    // in the editor, so the diff is the only place it shows up.
    const QChar noBreakSpace(0xA0);
    const QString baselineText = "line 1\nline 2\nline 3\nline 4\nline 5\nline 6\n";
    const QString editorText = "line 1\n    line 2\nline 3\n    line 4 changed\nline 5\nline"
                               + QString(noBreakSpace) + "6\n";

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiffIgnoreWhitespace.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline,
                                               "testInlineDiffIgnoreWhitespace.txt");
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(800, 600);

    // one ghost row block per changed run, holding the baseline lines it replaces
    const auto ghostItemCount = [](TextEditorWidget *widget) {
        int count = 0;
        for (QTextBlock block = widget->document()->firstBlock(); block.isValid();
             block = block.next()) {
            count += widget->editorLayout()
                         ->layoutItemsForCategory(block, inlineDiffGhostCategory())
                         .size();
        }
        return count;
    };

    QWidget *toolBar = diffEditor->toolBar();
    QVERIFY(toolBar);
    auto whitespaceAction = toolBar->findChild<QAction *>("InlineDiffIgnoreWhitespaceAction");
    QVERIFY(whitespaceAction);

    const QString grabPath
        = Utils::qtcEnvironmentVariable("QTC_INLINE_DIFF_WHITESPACE_TOOLBAR_GRAB");
    if (!grabPath.isEmpty()) {
        toolBar->resize(toolBar->sizeHint());
        QCoreApplication::processEvents();
        toolBar->grab().save(grabPath);
    }

    // off: the re-indented, the really changed and the no-break space line
    // all show up
    whitespaceAction->setChecked(false);
    QTRY_COMPARE(ghostItemCount(diffWidget), 3);

    // on: the real change and the no-break space edit are left, and no
    // highlight is spaces and tabs only (not trimmed(): it would count the
    // no-break space as whitespace)
    whitespaceAction->setChecked(true);
    QTRY_COMPARE(ghostItemCount(diffWidget), 2);
    const QStringList changedTexts = inlineDiffChangedCharTexts(diffWidget);
    QVERIFY(!changedTexts.isEmpty());
    for (const QString &text : changedTexts)
        QVERIFY(Utils::anyOf(text, [](QChar c) { return c != ' ' && c != '\t'; }));
    QVERIFY(changedTexts.join(QString()).contains("changed"));
    QVERIFY(changedTexts.join(QString()).contains(noBreakSpace));

    // and off again brings the whitespace change back
    whitespaceAction->setChecked(false);
    QTRY_COMPARE(ghostItemCount(diffWidget), 3);

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

// The declaration a change is in stays visible when its run is collapsed, the
// way git puts the function name on a hunk header. See QTCREATORBUG-34836.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffDeclarationLine()
{
    QTextDocument document;
    document.setPlainText("#include <foo.h>\n"        // 1
                          "\n"                        // 2
                          "static void helper()\n"    // 3
                          "{\n"                       // 4
                          "    // comment\n"          // 5
                          "    int x = 1;\n"          // 6
                          "}\n"                       // 7
                          "\n"                        // 8
                          "void Class::method(int a)\n" // 9
                          "{\n"                       // 10
                          "    int y = 2;\n"          // 11
                          "}\n");                     // 12

    // the closest line that starts a declaration, skipping indented lines,
    // comments, braces, blank and preprocessor lines
    QCOMPARE(inlineDiffDeclarationLine(&document, 6), 3);
    QCOMPARE(inlineDiffDeclarationLine(&document, 11), 9);
    // the declaration line itself qualifies
    QCOMPARE(inlineDiffDeclarationLine(&document, 9), 9);
    // nothing above: the include is not a declaration
    QCOMPARE(inlineDiffDeclarationLine(&document, 2), 0);
    QCOMPARE(inlineDiffDeclarationLine(&document, 0), 0);
    // a line past the end looks from the last line
    QCOMPARE(inlineDiffDeclarationLine(&document, 1000), 9);

    // a declaration over several lines is named by the line with the function
    // name, not by the template header above it or the indented arguments
    QTextDocument templated;
    templated.setPlainText("template <typename T>\n"           // 1
                           "static void Foo<T>::method(int a,\n" // 2
                           "                           int b)\n" // 3
                           "{\n"                                // 4
                           "    int y = 2;\n"                   // 5
                           "}\n");                              // 6
    QCOMPARE(inlineDiffDeclarationLine(&templated, 5), 2);
    QCOMPARE(inlineDiffDeclarationLine(&templated, 3), 2);
    QCOMPARE(inlineDiffDeclarationLine(&templated, 1), 1);
}

// Outside C and C++ the lines kept with a change are where the folds the
// highlighter found around it start, which in Markdown are the headings of the
// sections it is in.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffEnclosingFoldLines()
{
    IEditor *editor = EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID,
        nullptr,
        "Intro text\n"            // 1
        "# Title\n"               // 2
        "\n"                      // 3
        "pattern: value\n"        // 4
        "## Section\n"            // 5
        "text\n"                  // 6
        "```sh\n"                 // 7
        "# a shell comment\n"     // 8
        "```\n"                   // 9
        "#nospace is no heading\n" // 10
        "# Other\n"               // 11
        "text\n");                // 12
    auto textEditor = qobject_cast<BaseTextEditor *>(editor);
    QVERIFY(textEditor);
    const QScopeGuard close([editor] { EditorManager::closeEditors({editor}, false); });
    textEditor->editorWidget()->configureGenericHighlighter(
        Utils::mimeTypeForName("text/markdown"));
    const QTextDocument *document = textEditor->textDocument()->document();
    // the last fold is the one the highlighter gets to last
    QTRY_VERIFY(TextBlockUserData::canFold(document->findBlockByNumber(10)));

    using Lines = QList<int>;
    QCOMPARE(inlineDiffEnclosingFoldLines(document, 1), Lines());
    // a heading is the start of its own section
    QCOMPARE(inlineDiffEnclosingFoldLines(document, 2), Lines({2}));
    // a line starting in column 0 does not start a section, which git's rule
    // for code would pick
    QCOMPARE(inlineDiffEnclosingFoldLines(document, 4), Lines({2}));
    QCOMPARE(inlineDiffDeclarationLine(document, 4), 4);
    // every section the line is in, innermost first
    QCOMPARE(inlineDiffEnclosingFoldLines(document, 6), Lines({5, 2}));
    // a fenced code block is a fold of its own, and a comment in it is no
    // heading, nor is a word after a #
    QCOMPARE(inlineDiffEnclosingFoldLines(document, 8), Lines({7, 5, 2}));
    QCOMPARE(inlineDiffEnclosingFoldLines(document, 10), Lines({5, 2}));
    // a heading of the same level ends both sections
    QCOMPARE(inlineDiffEnclosingFoldLines(document, 12), Lines({11}));
}

static QList<int> inlineDiffLineRange(int first, int last)
{
    QList<int> lines;
    for (int line = first; line <= last; ++line)
        lines.append(line);
    return lines;
}

// A change far below its declaration keeps that declaration out of the
// collapsed run, so the hidden lines never take the function name with them.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffCollapseKeepsDeclaration_data()
{
    QTest::addColumn<QStringList>("baselineLines");
    QTest::addColumn<QStringList>("editorLines");
    QTest::addColumn<QList<int>>("hiddenLines");
    QTest::addColumn<int>("declarationLine");
    QTest::addColumn<QString>("fileName");
    // the syntax definition the file gets only once it is collapsed
    QTest::addColumn<QString>("laterDefinition");

    const QStringList baselineLines{
        "void A()", "{", "    a();", "    a();", "    a();", "    a();", "    a();",
        "    a();", "    a();", "    a();", "}", "", "void B()", "{", "    b1();", "    b2();",
        "    b3();", "    b4();", "    b5();", "    b6();", "    b7();", "    b8();", "    b9();",
        "    b10();", "}", "    tail();", "    tail();", "    tail();", "    tail();",
        "    tail();", "    tail();"};
    {
        QStringList editorLines = baselineLines;
        editorLines[19] = "    changedB();";
        QTest::newRow("replaced line")
            << baselineLines << editorLines
            << (inlineDiffLineRange(1, 12) + inlineDiffLineRange(14, 16)
                + inlineDiffLineRange(24, 30))
            << 13 << QString("collapse.cpp") << QString();
    }
    {
        QStringList editorLines = baselineLines;
        editorLines.insert(20, "    addedB();");
        editorLines.insert(20, "    addedB();");
        QTest::newRow("added lines")
            << baselineLines << editorLines
            << (inlineDiffLineRange(1, 12) + inlineDiffLineRange(14, 17)
                + inlineDiffLineRange(26, 32))
            << 13 << QString("collapse.cpp") << QString();
    }
    {
        QStringList editorLines = baselineLines;
        editorLines.removeAt(19);
        QTest::newRow("removed line")
            << baselineLines << editorLines
            << (inlineDiffLineRange(1, 12) + inlineDiffLineRange(14, 15)
                + inlineDiffLineRange(24, 29))
            << 13 << QString("collapse.cpp") << QString();
    }
    {
        // an added function names itself, not the long one above it
        QStringList editorLines = baselineLines;
        editorLines.insert(25, "}");
        editorLines.insert(25, "    c();");
        editorLines.insert(25, "{");
        editorLines.insert(25, "void C()");
        QTest::newRow("added function")
            << baselineLines << editorLines
            << (inlineDiffLineRange(1, 22) + inlineDiffLineRange(33, 34))
            << 26 << QString("collapse.cpp") << QString();
    }

    // A declaration over several lines: the line with the function name is the
    // one that stays visible, wherever the template header, return type or
    // arguments are, the way git picks it for a hunk header.
    const auto functionFile = [](const QStringList &declaration) {
        QStringList lines{"void A()", "{"};
        for (int i = 1; i <= 8; ++i)
            lines.append(QString("    a%1();").arg(i));
        lines << "}" << "" << declaration << "{";
        for (int i = 1; i <= 10; ++i)
            lines.append(QString("    b%1();").arg(i));
        lines << "}";
        for (int i = 0; i < 6; ++i)
            lines.append("    tail();");
        return lines;
    };
    const auto changedFile = [](QStringList lines, int line) {
        lines[line - 1] = "    changed();";
        return lines;
    };
    {
        const QStringList lines = functionFile(
            {"template <typename T>", "void Foo<T>::method(int first)"});
        QTest::newRow("template function")
            << lines << changedFile(lines, 21)
            << (inlineDiffLineRange(1, 13) + inlineDiffLineRange(15, 17)
                + inlineDiffLineRange(25, 31))
            << 14 << QString("collapse.cpp") << QString();
    }
    {
        const QStringList lines = functionFile(
            {"template <typename T, typename U>",
             "static void Foo<T>::method(int first,",
             "                           QList<U> second,",
             "                           int third)"});
        QTest::newRow("arguments over several lines")
            << lines << changedFile(lines, 23)
            << (inlineDiffLineRange(1, 13) + inlineDiffLineRange(15, 19)
                + inlineDiffLineRange(27, 33))
            << 14 << QString("collapse.cpp") << QString();
    }
    {
        const QStringList lines = functionFile(
            {"template <typename T>",
             "QList<T>",
             "Foo<T>::method(",
             "    int first,",
             "    int second)"});
        QTest::newRow("return type on its own line")
            << lines << changedFile(lines, 24)
            << (inlineDiffLineRange(1, 14) + inlineDiffLineRange(16, 20)
                + inlineDiffLineRange(28, 34))
            << 15 << QString("collapse.cpp") << QString();
    }

    // Outside C and C++ every fold around the change keeps its first line: the
    // function and the block in a brace language, the headings in Markdown,
    // where git's rule would pick "pattern: value" instead.
    {
        QStringList lines{"# Title", ""};
        for (int i = 1; i <= 10; ++i)
            lines.append(QString("- intro %1").arg(i));
        lines << "## Section" << "pattern: value";
        for (int i = 1; i <= 10; ++i)
            lines.append(QString("- item %1").arg(i));
        lines << "original line";
        for (int i = 1; i <= 6; ++i)
            lines.append(QString("- tail %1").arg(i));
        QStringList editorLines = lines;
        editorLines[24] = "changed line";
        QTest::newRow("markdown sections")
            << lines << editorLines
            << (inlineDiffLineRange(2, 12) + inlineDiffLineRange(14, 21)
                + inlineDiffLineRange(29, 30))
            << 13 << QString("collapse.md") << QString();
    }
    // a file collapsed before the highlighter found its folds is collapsed
    // again once it has
    {
        QStringList lines{"# Title", ""};
        for (int i = 1; i <= 10; ++i)
            lines.append(QString("- intro %1").arg(i));
        lines << "## Section" << "pattern: value";
        for (int i = 1; i <= 10; ++i)
            lines.append(QString("- item %1").arg(i));
        lines << "original line";
        for (int i = 1; i <= 6; ++i)
            lines.append(QString("- tail %1").arg(i));
        QStringList editorLines = lines;
        editorLines[24] = "changed line";
        QTest::newRow("folds after the collapse")
            << lines << editorLines
            << (inlineDiffLineRange(2, 12) + inlineDiffLineRange(14, 21)
                + inlineDiffLineRange(29, 30))
            << 13 << QString("collapse.txt") << QString("Markdown");
    }
    {
        QStringList lines{"class Demo {", "    void run() {"};
        for (int i = 1; i <= 10; ++i)
            lines.append(QString("        int a%1 = %1;").arg(i));
        lines << "        for (int i = 0; i < 3; ++i) {";
        for (int i = 1; i <= 10; ++i)
            lines.append(QString("            int b%1 = %1;").arg(i));
        lines << "            original();" << "        }" << "    }" << "}";
        for (int i = 1; i <= 6; ++i)
            lines.append(QString("// tail %1").arg(i));
        QStringList editorLines = lines;
        editorLines[23] = "            changed();";
        QTest::newRow("java method and block")
            << lines << editorLines
            << (inlineDiffLineRange(3, 12) + inlineDiffLineRange(14, 20)
                + inlineDiffLineRange(28, 32))
            << 2 << QString("Collapse.java") << QString();
    }
}

void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffCollapseKeepsDeclaration()
{
    using namespace TextEditor;

    QFETCH(QStringList, baselineLines);
    QFETCH(QStringList, editorLines);
    QFETCH(QList<int>, hiddenLines);
    QFETCH(int, declarationLine);
    QFETCH(QString, fileName);
    QFETCH(QString, laterDefinition);

    const InlineDiffViewGuard inlineDiffViewGuard;
    // no trailing newline: the last line is the one every placeholder anchors on
    const QString baselineText = baselineLines.join('\n');
    const QString editorText = editorLines.join('\n');

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile = FilePath::fromString(temporaryDir.path()) / fileName;
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    const TextDocumentPtr sourceDocument = sourceTextEditor->editorWidget()->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline, fileName);
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(800, 600);
    diffEditor->widget()->show();

    const auto visibleLines = [](TextEditorWidget *widget) {
        QList<int> lines;
        const QTextDocument *document = widget->document();
        for (int line = 1; line <= document->blockCount(); ++line) {
            if (widget->editorLayout()->isBlockVisibleInEditor(
                    document->findBlockByNumber(line - 1))) {
                lines.append(line);
            }
        }
        return lines;
    };
    const auto placeholderCount = [](TextEditorWidget *widget) {
        return widget->viewport()->findChildren<QWidget *>("InlineDiffCollapsedRow").size();
    };
    // the hidden lines are listed as runs; every run has a placeholder
    int runCount = 0;
    for (int i = 0; i < hiddenLines.size(); ++i) {
        if (i == 0 || hiddenLines.at(i) != hiddenLines.at(i - 1) + 1)
            ++runCount;
    }
    QList<int> expectedVisible;
    for (int line = 1; line <= editorLines.size(); ++line) {
        if (!hiddenLines.contains(line))
            expectedVisible.append(line);
    }
    QVERIFY(expectedVisible.contains(declarationLine));

    if (!laterDefinition.isEmpty()) {
        QTRY_VERIFY(placeholderCount(diffWidget) > 0);
        QTRY_VERIFY(sourceDocument->syntaxHighlighter()
                    && sourceDocument->syntaxHighlighter()->syntaxHighlighterUpToDate());
        QVERIFY(!visibleLines(diffWidget).contains(declarationLine));
        QVERIFY(sourceTextEditor->editorWidget()->configureGenericHighlighter(laterDefinition));
    }
    // outside C and C++ the lines kept depend on the folds, which come in with
    // the highlighting after the first collapse
    QTRY_COMPARE(visibleLines(diffWidget), expectedVisible);
    QCOMPARE(placeholderCount(diffWidget), runCount);

    // the baseline side of the side by side view hides the matching lines, so
    // the declaration stays visible there too
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::SideBySide);
    const QList<TextEditorWidget *> sideWidgets
        = diffEditor->widget()->findChildren<TextEditorWidget *>();
    QCOMPARE(sideWidgets.size(), 2);
    TextEditorWidget *baselineWidget = sideWidgets.first() == diffWidget ? sideWidgets.last()
                                                                         : sideWidgets.first();
    QTRY_COMPARE(placeholderCount(baselineWidget), runCount);
    QVERIFY(visibleLines(baselineWidget).contains(declarationLine));
    QTRY_COMPARE(visibleLines(diffWidget), expectedVisible);

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

// Code folding is a document level flag, so the editor side of the side by side
// view inherits the folds of the file's regular editors. The baseline view has
// to hide the rows it pairs with the folded ones, or the two sides drift apart
// by the height of every fold. See QTCREATORBUG-34836.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffFoldedRows()
{
    using namespace TextEditor;

    // isolate the folding from the collapsing of unchanged lines, which hides
    // rows through the same per-view mechanism
    const InlineDiffViewGuard inlineDiffViewGuard(/*hideUnchangedLines=*/false);

    // an inserted line above the folded region, so the folded editor lines map
    // to baseline lines with a different number
    QStringList baselineLines;
    for (int i = 1; i <= 12; ++i)
        baselineLines << QString("line %1").arg(i);
    QStringList editorLines = baselineLines;
    editorLines.insert(1, "inserted"); // 1-based editor line 2
    const QString baselineText = baselineLines.join('\n') + '\n';
    const QString editorText = editorLines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiffFoldedRows.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline,
                                               "testInlineDiffFoldedRows.txt");
    QVERIFY(diffEditor);
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);

    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::SideBySide);
    const QList<TextEditorWidget *> widgets
        = diffEditor->widget()->findChildren<TextEditorWidget *>();
    QCOMPARE(widgets.size(), 2);
    TextEditorWidget *baselineWidget = widgets.first() == diffWidget ? widgets.last()
                                                                    : widgets.first();
    QTRY_COMPARE(baselineWidget->document()->toPlainText(), baselineText);
    diffEditor->widget()->resize(800, 600);
    diffEditor->widget()->show();

    QTextDocument *baselineDoc = baselineWidget->document();
    TextEditorLayout *baselineLayout = baselineWidget->editorLayout();
    const auto baselineVisible = [&](int line1) {
        return baselineLayout->isBlockVisibleInEditor(baselineDoc->findBlockByNumber(line1 - 1));
    };
    // nothing is hidden while the editor side shows every line
    QTRY_VERIFY(!baselineLayout->hasEditorHiddenBlocks());

    // fold editor lines 4 to 6, like a folded comment or function body
    QTextDocument *editorDoc = diffWidget->document();
    for (int line = 3; line <= 7; ++line) {
        TextBlockUserData::setFoldingIndent(editorDoc->findBlockByNumber(line - 1),
                                            line >= 4 && line <= 6 ? 1 : 0);
    }
    const QTextBlock header = editorDoc->findBlockByNumber(2); // editor line 3
    QVERIFY(TextBlockUserData::canFold(header));
    TextBlockUserData::doFoldOrUnfold(header, /*unfold=*/false);
    QVERIFY(!editorDoc->findBlockByNumber(3).isVisible()); // editor line 4

    // the folded editor lines 4 to 6 stand for baseline lines 3 to 5, which the
    // baseline view hides in its own layout - the document keeps them, so the
    // baseline text and any other view of it are untouched
    QTRY_VERIFY(!baselineVisible(3));
    QVERIFY(!baselineVisible(4));
    QVERIFY(!baselineVisible(5));
    QVERIFY(baselineVisible(2));
    QVERIFY(baselineVisible(6));
    QVERIFY(baselineDoc->findBlockByNumber(2).isVisible());
    QCOMPARE(baselineDoc->toPlainText(), baselineText);

    // with the same rows hidden on both sides, the views keep the same height
    QTRY_COMPARE(baselineLayout->documentPixelHeight(),
                 diffWidget->editorLayout()->documentPixelHeight());

    // unfolding reveals them again on both sides
    TextBlockUserData::doFoldOrUnfold(header, /*unfold=*/true);
    QVERIFY(editorDoc->findBlockByNumber(3).isVisible());
    QTRY_VERIFY(baselineVisible(3));
    QVERIFY(!baselineLayout->hasEditorHiddenBlocks());

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

// A folded region whose header line lies in a run of unchanged lines that the
// inline diff collapsed: the header is visible in the document but hidden in
// the diff view, so it has no laid out lines to put a fold replacement after.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffFoldInCollapsedLines()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard;

    // the change is near the top, so the collapsed run below it starts far
    // beyond the first screen, where nothing was laid out yet
    QStringList baselineLines;
    for (int i = 1; i <= 300; ++i)
        baselineLines << QString("line %1").arg(i);
    QStringList editorLines = baselineLines;
    editorLines[19] = "line 20 changed"; // 1-based line 20
    const QString baselineText = baselineLines.join('\n') + '\n';
    const QString editorText = editorLines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiffFoldInCollapsedLines.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline,
                                               "testInlineDiffFoldInCollapsedLines.txt");
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(800, 600);
    diffEditor->widget()->show();

    QTextDocument *doc = diffWidget->document();
    TextEditorLayout *layout = diffWidget->editorLayout();
    const auto visibleInEditor = [&](int line1) {
        return layout->isBlockVisibleInEditor(doc->findBlockByNumber(line1 - 1));
    };
    QTRY_VERIFY(!visibleInEditor(200));

    // fold lines 201 to 203 below the header on line 200
    for (int line = 200; line <= 204; ++line) {
        TextBlockUserData::setFoldingIndent(doc->findBlockByNumber(line - 1),
                                            line >= 201 && line <= 203 ? 1 : 0);
    }
    const QTextBlock header = doc->findBlockByNumber(199); // line 200
    QVERIFY(TextBlockUserData::canFold(header));
    TextBlockUserData::doFoldOrUnfold(header, /*unfold=*/false);
    QVERIFY(header.isVisible());
    QVERIFY(!header.next().isVisible());
    QVERIFY(!visibleInEditor(200));
    QVERIFY(!layout->existingBlockLayout(header)
            || layout->existingBlockLayout(header)->lineCount() == 0);

    // hovering looks for a fold replacement under the mouse, which must skip
    // the header the diff view does not show
    diffWidget->verticalScrollBar()->setValue(diffWidget->verticalScrollBar()->maximum());
    const QPointF pos(diffWidget->viewport()->rect().center());
    QMouseEvent move(QEvent::MouseMove, pos, diffWidget->viewport()->mapToGlobal(pos),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(diffWidget->viewport(), &move);

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

// The "Patience" toggle: repeated lines leave more than one way to line the two
// sides up, and patience anchors the alignment at the lines that occur only once
// on each side. Which lines the ghost rows hold is the visible difference. See
// QTCREATORBUG-34836.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffPatience()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard(/*hideUnchangedLines=*/false);

    const QString baselineText
        = QStringList{"delta();", "{", "alpha();", "beta();", "delta();", "delta();", "beta();"}
              .join('\n') + '\n';
    const QString editorText
        = QStringList{"delta();", "{", "beta();", "delta();", "", "delta();", "alpha();",
                      "beta();"}.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiffPatience.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline,
                                               "testInlineDiffPatience.txt");
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(800, 600);
    diffEditor->widget()->show();

    // the editor lines that carry ghost rows for the removed lines
    const auto ghostedLines = [](TextEditorWidget *widget) {
        QList<int> lines;
        for (QTextBlock block = widget->document()->firstBlock(); block.isValid();
             block = block.next()) {
            if (!widget->editorLayout()
                     ->layoutItemsForCategory(block, inlineDiffGhostCategory()).isEmpty())
                lines << block.blockNumber() + 1;
        }
        return lines;
    };

    QWidget *toolBar = diffEditor->toolBar();
    QVERIFY(toolBar);
    auto comboBox = toolBar->findChild<QComboBox *>("InlineDiffAlgorithmComboBox");
    QVERIFY(comboBox);
    QCOMPARE(comboBox->currentText(), QString("Myers"));

    // off: the repeated lines are paired up, which spreads the removal over two
    // ghost rows
    QTRY_COMPARE(ghostedLines(diffWidget), QList<int>({3, 7}));

    // on: the diff is recomputed and anchored at the unique "alpha();" line,
    // leaving a single ghost row
    comboBox->setCurrentIndex(comboBox->findData(Differ::Patience));
    QTRY_COMPARE(ghostedLines(diffWidget), QList<int>({3}));

    // and off again restores the other alignment
    comboBox->setCurrentIndex(comboBox->findData(Differ::Myers));
    QTRY_COMPARE(ghostedLines(diffWidget), QList<int>({3, 7}));

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffHistogram()
{
    using namespace TextEditor;
    const InlineDiffViewGuard guard(false, Differ::Histogram);
    const QString refresh = "void refresh()\n{\n    clearData();\n    setServer();\n\n";
    const QString tail = "\n    FilePath binary;\n    QStringList arguments;\n}\n";
    const QString before = refresh
        + "    QString realQuery = query.trimmed();\n"
          "    if (realQuery.isEmpty()) {\n"
          "        realQuery = \"status:open\";\n"
          "        const QString user = m_server->user.userName;\n"
          "        if (!user.isEmpty())\n"
          "            realQuery += user;\n"
          "    }\n" + tail;
    const QString after = "static QString gerritQuery()\n{\n"
          "    QString realQuery = query.trimmed();\n"
          "    if (realQuery.isEmpty()) {\n"
          "        realQuery = \"NOT (status:merged OR status:abandoned)\";\n"
          "        const QString user = server.user.userName;\n"
          "        if (!user.isEmpty())\n"
          "            realQuery += user;\n"
          "    }\n"
          "    return realQuery;\n}\n\n" + refresh
        + "    const QString realQuery = gerritQuery();\n" + tail;
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath file = FilePath::fromString(temporaryDir.path()) / "extraction.cpp";
    QVERIFY(file.writeFileContents(after.toUtf8()));
    auto sourceEditor = qobject_cast<BaseTextEditor *>(EditorManager::openEditor(file));
    QVERIFY(sourceEditor);
    const TextDocumentPtr source = sourceEditor->editorWidget()->textDocumentPtr();
    const QScopeGuard close([&] { EditorManager::closeDocuments({source.data()}, false); });
    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [before](const InlineDiffBaseline::TextCallback &callback) {
        callback(before);
    };
    QString stagedText;
    baseline.stageHunk = [&stagedText](const InlineDiffChunk &, const QString &text) {
        stagedText = text;
    };
    IEditor *editor = openInlineDiffEditor(source, baseline, "extraction.cpp");
    QVERIFY(editor);
    setInlineDiffViewMode(editor, InlineDiffViewMode::Inline);
    TextEditorWidget *view = Utils::findOrDefault(
        editor->widget()->findChildren<TextEditorWidget *>(), [&source](TextEditorWidget *widget) {
            return widget->document() == source->document();
        });
    QVERIFY(view);
    const auto ghostedLines = [view] {
        QList<int> lines;
        for (QTextBlock block = view->document()->firstBlock(); block.isValid();
             block = block.next()) {
            if (!view->editorLayout()
                     ->layoutItemsForCategory(block, inlineDiffGhostCategory()).isEmpty())
                lines.append(block.blockNumber() + 1);
        }
        return lines;
    };
    auto comboBox = editor->toolBar()->findChild<QComboBox *>("InlineDiffAlgorithmComboBox");
    QVERIFY(comboBox);
    QCOMPARE(comboBox->currentText(), QString("Histogram"));
    QTRY_COMPARE(ghostedLines(), QList<int>{18});
    comboBox->setCurrentIndex(comboBox->findData(Differ::Patience));
    QTRY_VERIFY(ghostedLines() != QList<int>{18});
    comboBox->setCurrentIndex(comboBox->findData(Differ::Histogram));
    QTRY_COMPARE(ghostedLines(), QList<int>{18});
    QCOMPARE(source->plainText(), after);
    QList<QAbstractButton *> buttons;
    QTRY_VERIFY(!(buttons = view->findChildren<QAbstractButton *>()).isEmpty());
    buttons.first()->click();
    QCOMPARE(stagedText, after);
}

void DiffEditor::Internal::DiffEditorPlugin::testDiffAlgorithmSettings_data()
{
    QTest::addColumn<QVariant>("algorithm");
    QTest::addColumn<QVariant>("patience");
    QTest::addColumn<int>("expected");
    QTest::newRow("new-settings")
        << QVariant() << QVariant() << int(Differ::Histogram);
    QTest::newRow("old-patience")
        << QVariant() << QVariant(true) << int(Differ::Patience);
    QTest::newRow("old-myers")
        << QVariant() << QVariant(false) << int(Differ::Default);
    QTest::newRow("explicit-myers")
        << QVariant("myers") << QVariant(true) << int(Differ::Myers);
    QTest::newRow("explicit-default")
        << QVariant("default") << QVariant(true) << int(Differ::Default);
    QTest::newRow("explicit-patience")
        << QVariant("patience") << QVariant() << int(Differ::Patience);
    QTest::newRow("explicit-histogram")
        << QVariant("histogram") << QVariant(true) << int(Differ::Histogram);
    QTest::newRow("invalid-setting")
        << QVariant("invalid") << QVariant() << int(Differ::Histogram);
}

void DiffEditor::Internal::DiffEditorPlugin::testDiffAlgorithmSettings()
{
    QFETCH(QVariant, algorithm);
    QFETCH(QVariant, patience);
    QFETCH(int, expected);
    QtcSettings *settings = ICore::settings();
    const QList<Key> keys{Constants::DIFF_ALGORITHM_KEY, Constants::PATIENCE_KEY};
    QList<QVariant> previous;
    for (const Key &key : keys)
        previous.append(settings->value(key));
    const QScopeGuard restore([&] {
        for (int i = 0; i < keys.size(); ++i) {
            if (previous.at(i).isValid())
                settings->setValue(keys.at(i), previous.at(i));
            else
                settings->remove(keys.at(i));
        }
    });
    const QList<QVariant> values{algorithm, patience};
    for (int i = 0; i < keys.size(); ++i) {
        if (values.at(i).isValid())
            settings->setValue(keys.at(i), values.at(i));
        else
            settings->remove(keys.at(i));
    }
    QCOMPARE(int(readDiffAlgorithm()), expected);
    QCOMPARE(int(readDiffAlgorithm()), expected);
    QVERIFY(settings->contains(Constants::DIFF_ALGORITHM_KEY));
}

// "Copy as Patch" in the context menu of both views: a unified diff of the
// changes, or of the selected ones. See QTCREATORBUG-34836.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffCopyAsPatch()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard(true, Differ::Histogram);

    // two changes far enough apart to end up in separate hunks, plus a
    // re-indented line next to the first one for the whitespace part below
    QStringList baselineLines;
    for (int i = 1; i <= 20; ++i)
        baselineLines << QString("line %1").arg(i);
    QStringList editorLines = baselineLines;
    editorLines[2] = "line 3 changed"; // 1-based line 3
    editorLines[4] = "    line 5";     // 1-based line 5, whitespace only
    editorLines.removeAt(17);          // 1-based line 18
    const QString baselineText = baselineLines.join('\n') + '\n';
    const QString editorText = editorLines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiffCopyAsPatch.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.contextDirectory = FilePath::fromString(temporaryDir.path());
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline,
                                               "testInlineDiffCopyAsPatch.txt");
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);

    // The entry belongs to the context menu, so the test gets at it through
    // one, opened over the first line: it acts on the selection, not on the
    // position it was opened at.
    const auto onCopyAsPatch = [](Core::IEditor *editor,
                                  TextEditorWidget *view,
                                  const std::function<void(QAction *)> &check) {
        onContextMenuEntry(editor, view, viewportPoint(view, 1, 0),
                           "InlineDiffCopyAsPatchAction", check);
    };
    const auto copyAsPatchEnabled = [&onCopyAsPatch](Core::IEditor *editor,
                                                     TextEditorWidget *view) {
        bool enabled = false;
        onCopyAsPatch(editor, view, [&enabled](QAction *copyAsPatch) {
            QVERIFY(copyAsPatch);
            enabled = copyAsPatch->isEnabled();
        });
        return enabled;
    };
    const auto triggerCopyAsPatch = [&onCopyAsPatch](Core::IEditor *editor,
                                                     TextEditorWidget *view) {
        onCopyAsPatch(editor, view, [](QAction *copyAsPatch) {
            QVERIFY(copyAsPatch);
            copyAsPatch->trigger();
        });
    };
    QTRY_VERIFY(copyAsPatchEnabled(diffEditor, diffWidget));

    QClipboard *clipboard = QGuiApplication::clipboard();
    clipboard->clear();

    // no selection: a unified diff of both changes, with three lines of context
    // and the file name relative to the baseline's context directory, so that
    // the patch applies from there
    const QString header = "--- a/testInlineDiffCopyAsPatch.txt\n"
                           "+++ b/testInlineDiffCopyAsPatch.txt\n";
    const QString firstHunk = "@@ -1,8 +1,8 @@\n"
                              " line 1\n"
                              " line 2\n"
                              "-line 3\n"
                              "+line 3 changed\n"
                              " line 4\n"
                              "-line 5\n"
                              "+    line 5\n"
                              " line 6\n"
                              " line 7\n"
                              " line 8\n";
    const QString secondHunk = "@@ -15,6 +15,5 @@\n"
                               " line 15\n"
                               " line 16\n"
                               " line 17\n"
                               "-line 18\n"
                               " line 19\n"
                               " line 20\n";
    triggerCopyAsPatch(diffEditor, diffWidget);
    QCOMPARE(clipboard->text(), header + firstHunk + secondHunk);

    // a selection covering the first change only leaves the other hunk out
    QTextCursor cursor(diffWidget->document());
    cursor.setPosition(diffWidget->document()->findBlockByNumber(2).position());
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    diffWidget->setTextCursor(cursor);
    clipboard->clear();
    triggerCopyAsPatch(diffEditor, diffWidget);
    QCOMPARE(clipboard->text(), header + firstHunk);

    // a selection without any change in it has nothing to copy
    QVERIFY(copyAsPatchEnabled(diffEditor, diffWidget));
    cursor.setPosition(diffWidget->document()->findBlockByNumber(9).position());
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    diffWidget->setTextCursor(cursor);
    QVERIFY(!copyAsPatchEnabled(diffEditor, diffWidget));
    clipboard->clear();
    triggerCopyAsPatch(diffEditor, diffWidget);
    QVERIFY(clipboard->text().isEmpty());

    // "Ignore Whitespace" takes the re-indented line out of the view, so a
    // selection holding nothing else has nothing to copy
    QWidget *toolBar = diffEditor->toolBar();
    QVERIFY(toolBar);
    auto whitespaceAction = toolBar->findChild<QAction *>("InlineDiffIgnoreWhitespaceAction");
    QVERIFY(whitespaceAction);
    cursor.setPosition(diffWidget->document()->findBlockByNumber(4).position());
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    diffWidget->setTextCursor(cursor);
    QVERIFY(copyAsPatchEnabled(diffEditor, diffWidget));
    whitespaceAction->setChecked(true);
    QTRY_VERIFY(!copyAsPatchEnabled(diffEditor, diffWidget));

    // the patch, however, is the real diff either way: its context lines have
    // to match the baseline file, or "git apply" rejects the hunk
    cursor.clearSelection();
    diffWidget->setTextCursor(cursor);
    QVERIFY(copyAsPatchEnabled(diffEditor, diffWidget));
    clipboard->clear();
    triggerCopyAsPatch(diffEditor, diffWidget);
    QCOMPARE(clipboard->text(), header + firstHunk + secondHunk);
    whitespaceAction->setChecked(false);

    // A read only snapshot has no file of its own, so the header name comes
    // from the title, the file name plus a qualifier - and the file name may
    // well contain a space itself.
    const TextDocumentPtr snapshot(new TextDocument);
    snapshot->document()->setPlainText(editorText);
    snapshot->document()->setModified(false);
    IEditor *snapshotEditor = openInlineDiffEditor(snapshot, baseline, "my file.txt (Staged)",
                                                   /*readOnlySource=*/true);
    QVERIFY(snapshotEditor);
    TextEditorWidget *snapshotWidget = inlineDiffEditorWidget(snapshotEditor);
    QVERIFY(snapshotWidget);
    QTRY_VERIFY(copyAsPatchEnabled(snapshotEditor, snapshotWidget));
    clipboard->clear();
    triggerCopyAsPatch(snapshotEditor, snapshotWidget);
    QCOMPARE(clipboard->text(), "--- a/my file.txt\n+++ b/my file.txt\n" + firstHunk
                                    + secondHunk);

    // and a baseline that names the file takes precedence over the title,
    // which carries no directory
    InlineDiffBaseline namedBaseline = baseline;
    namedBaseline.sourceFileName = "sub dir/my file.txt";
    QCOMPARE(openInlineDiffEditor(snapshot, namedBaseline, "my file.txt (Staged)",
                                  /*readOnlySource=*/true), snapshotEditor);
    QTRY_VERIFY(copyAsPatchEnabled(snapshotEditor, snapshotWidget));
    clipboard->clear();
    triggerCopyAsPatch(snapshotEditor, snapshotWidget);
    QCOMPARE(clipboard->text(), "--- a/sub dir/my file.txt\n+++ b/sub dir/my file.txt\n"
                                    + firstHunk + secondHunk);

    const QPointer<QWidget> snapshotWidgetGuard = snapshotWidget;
    QVERIFY(EditorManager::closeEditors({snapshotEditor}, false));
    QTRY_VERIFY(snapshotWidgetGuard.isNull());

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

// Opening the inline diff editor goes to the first change, unless the caller
// asks for a line of its own.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffGoToFirstChange()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard(/*hideUnchangedLines=*/false);

    QStringList baselineLines;
    for (int i = 1; i <= 40; ++i)
        baselineLines << QString("line %1").arg(i);
    QStringList editorLines = baselineLines;
    editorLines[11] = "line 12 changed"; // 1-based line 12
    editorLines[29] = "line 30 changed"; // 1-based line 30
    const QString editorText = editorLines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiffGoToFirstChange.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    const auto baselineFor = [](const QStringList &lines) {
        InlineDiffBaseline baseline;
        baseline.id = "test";
        baseline.displayName = "Test";
        baseline.fetchText = [text = lines.join('\n') + '\n'](
                                 const InlineDiffBaseline::TextCallback &callback) {
            callback(text);
        };
        return baseline;
    };

    const QString title = "testInlineDiffGoToFirstChange.txt";
    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baselineFor(baselineLines), title);
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(800, 600);

    // the editor lines carrying ghost rows for the replaced baseline lines,
    // which tell which diff the view is showing
    const auto ghostedLines = [](TextEditorWidget *widget) {
        QList<int> lines;
        for (QTextBlock block = widget->document()->firstBlock(); block.isValid();
             block = block.next()) {
            if (!widget->editorLayout()
                     ->layoutItemsForCategory(block, inlineDiffGhostCategory()).isEmpty())
                lines << block.blockNumber() + 1;
        }
        return lines;
    };

    // the cursor waits at the top of the file while the diff is computed and
    // moves to the first change once it arrives
    QCOMPARE(diffEditor->currentLine(), 1);
    QTRY_COMPARE(ghostedLines(diffWidget), QList<int>({12, 30}));
    QCOMPARE(diffEditor->currentLine(), 12);

    // editing the file recomputes the diff but leaves the cursor alone
    QTextCursor cursor(sourceWidget->document());
    cursor.setPosition(sourceWidget->document()->findBlockByNumber(39).position());
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    cursor.insertText("line 40 changed");
    QTRY_COMPARE(ghostedLines(diffWidget), QList<int>({12, 30, 40}));
    QCOMPARE(diffEditor->currentLine(), 12);

    // re-targeting the editor at another baseline with a line requested by
    // the caller keeps that line
    QStringList otherBaselineLines = editorLines; // matches the file but for
    otherBaselineLines[19] = "line 20 old";       // line 20, and line 40 above
    QCOMPARE(openInlineDiffEditor(sourceDocument, baselineFor(otherBaselineLines), title),
             diffEditor);
    diffEditor->gotoLine(5);
    QCOMPARE(diffEditor->currentLine(), 5);
    // once the new diff shows, a jump to its first change would have happened
    QTRY_COMPARE(ghostedLines(diffWidget), QList<int>({20, 40}));
    QCOMPARE(diffEditor->currentLine(), 5);

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

// The toolbar's up and down buttons go to the change above or below the
// cursor and are disabled when there is none.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffChangeNavigation()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard(/*hideUnchangedLines=*/false);

    QStringList baselineLines;
    for (int i = 1; i <= 40; ++i)
        baselineLines << QString("line %1").arg(i);
    QStringList editorLines = baselineLines;
    editorLines[11] = "line 12 changed"; // 1-based lines 12, 20 and 30
    editorLines[19] = "line 20 changed";
    editorLines[29] = "line 30 changed";
    const QString baselineText = baselineLines.join('\n') + '\n';
    const QString editorText = editorLines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiffChangeNavigation.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline,
                                               "testInlineDiffChangeNavigation.txt");
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    diffEditor->widget()->resize(800, 600);

    QWidget *toolBar = diffEditor->toolBar();
    QVERIFY(toolBar);
    const auto toolBarAction = [toolBar](const QString &objectName) {
        return toolBar->findChild<QAction *>(objectName);
    };
    QAction *previousChange = toolBarAction("InlineDiffPreviousChangeAction");
    QAction *nextChange = toolBarAction("InlineDiffNextChangeAction");
    QVERIFY(previousChange);
    QVERIFY(nextChange);

    // there is nothing to go to before the diff arrived
    QVERIFY(!previousChange->isEnabled());
    QVERIFY(!nextChange->isEnabled());

    // the cursor starts on the first change, so only the way down is left
    QTRY_COMPARE(diffEditor->currentLine(), 12);
    QVERIFY(!previousChange->isEnabled());
    QVERIFY(nextChange->isEnabled());

    nextChange->trigger();
    QCOMPARE(diffEditor->currentLine(), 20);
    QVERIFY(previousChange->isEnabled());
    nextChange->trigger();
    QCOMPARE(diffEditor->currentLine(), 30);
    QVERIFY(!nextChange->isEnabled()); // the last change

    previousChange->trigger();
    QCOMPARE(diffEditor->currentLine(), 20);
    QVERIFY(nextChange->isEnabled());
    previousChange->trigger();
    QCOMPARE(diffEditor->currentLine(), 12);
    QVERIFY(!previousChange->isEnabled());

    // from an unchanged line each button goes to its neighboring change
    diffEditor->gotoLine(25);
    QCOMPARE(diffEditor->currentLine(), 25);
    previousChange->trigger();
    QCOMPARE(diffEditor->currentLine(), 20);
    diffEditor->gotoLine(25);
    nextChange->trigger();
    QCOMPARE(diffEditor->currentLine(), 30);

    const QPointer<QWidget> diffWidgetGuard = diffEditor->widget();
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

namespace DiffEditor::Internal {

// An inline diff editor for a file of numbered lines, with some of them changed,
// for the navigation history tests. The diff is computed and the cursor is on
// the first change once open() succeeded.
class NavigationTestEditor
{
public:
    explicit NavigationTestEditor(InlineDiffViewMode viewMode = InlineDiffViewMode::Inline)
        : m_viewMode(Core::ICore::settings()->value(Constants::INLINE_DIFF_VIEW_MODE_KEY))
    {
        Core::ICore::settings()->setValue(Constants::INLINE_DIFF_VIEW_MODE_KEY, int(viewMode));
    }

    ~NavigationTestEditor()
    {
        if (sourceDocument)
            EditorManager::closeDocuments({sourceDocument.data()}, false);
        Core::ICore::settings()->setValue(Constants::INLINE_DIFF_VIEW_MODE_KEY, m_viewMode);
    }

    // The editor side has a line added after each of the addedAfterLines.
    void open(const QString &name,
              int lineCount,
              const QList<int> &changedLines,
              const QList<int> &addedAfterLines = {})
    {
        QStringList baselineLines;
        for (int i = 1; i <= lineCount; ++i)
            baselineLines << QString("line %1").arg(i);
        QStringList editorLines = baselineLines;
        for (const int line : changedLines)
            editorLines[line - 1] = QString("line %1 changed").arg(line);
        for (const int line : addedAfterLines)
            editorLines[line - 1] += QString("\nline %1 added").arg(line);
        const QString baselineText = baselineLines.join('\n') + '\n';

        QVERIFY(m_temporaryDir.isValid());
        const FilePath sourceFile = FilePath::fromString(m_temporaryDir.path()) / name;
        QVERIFY(sourceFile.writeFileContents((editorLines.join('\n') + '\n').toUtf8()));
        sourceEditor = EditorManager::openEditor(sourceFile);
        auto sourceTextEditor = qobject_cast<TextEditor::BaseTextEditor *>(sourceEditor);
        QVERIFY(sourceTextEditor);
        sourceDocument = sourceTextEditor->editorWidget()->textDocumentPtr();
        QVERIFY(sourceDocument);

        InlineDiffBaseline baseline;
        baseline.id = "test";
        baseline.displayName = "Test";
        baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
            callback(baselineText);
        };
        diffEditor = openInlineDiffEditor(sourceDocument, baseline, name);
        QVERIFY(diffEditor);
        diffEditor->widget()->resize(800, 600);
        QCOMPARE(EditorManager::currentEditor(), diffEditor);
        diffWidget = inlineDiffEditorWidget(diffEditor);
        QVERIFY(diffWidget);
        QTRY_COMPARE(diffEditor->currentLine(), changedLines.first());
    }

    // the read only view of the side by side mode
    TextEditor::TextEditorWidget *baselineWidget() const
    {
        const QList<TextEditor::TextEditorWidget *> views
            = diffEditor->widget()->findChildren<TextEditor::TextEditorWidget *>();
        return Utils::findOrDefault(views, [this](TextEditor::TextEditorWidget *view) {
            return view != diffWidget;
        });
    }

    // focus changes need an active window, which not every platform provides
    bool activateWindow() const
    {
        diffWidget->window()->activateWindow();
        return QTest::qWaitForWindowActive(diffWidget->window());
    }

    // A press gives the focus while it is delivered, before the view moves the
    // cursor for it, which a synthesized click does not do on every platform.
    static void click(TextEditor::TextEditorWidget *view, int line)
    {
        class FocusOnPress final : public QObject
        {
        public:
            explicit FocusOnPress(TextEditor::TextEditorWidget *view) : m_view(view)
            {
                view->viewport()->installEventFilter(this);
            }

            bool eventFilter(QObject *, QEvent *event) override
            {
                if (event->type() == QEvent::MouseButtonPress && !m_view->hasFocus())
                    m_view->setFocus(Qt::MouseFocusReason);
                return false;
            }

        private:
            QWidget *m_view;
        };

        const FocusOnPress focusOnPress(view);
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {},
                          view->cursorRect(
                                  QTextCursor(view->document()->findBlockByNumber(line - 1)))
                              .center());
        // the event loop runs before a real click can follow, and delivers
        // what handling the release queued
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    }

    static int line(TextEditor::TextEditorWidget *view)
    {
        return view->textCursor().blockNumber() + 1;
    }

    static bool cursorVisible(TextEditor::TextEditorWidget *view)
    {
        return view->viewport()->rect().contains(view->cursorRect());
    }

    IEditor *sourceEditor = nullptr;
    TextEditor::TextDocumentPtr sourceDocument;
    IEditor *diffEditor = nullptr;
    TextEditor::TextEditorWidget *diffWidget = nullptr;

private:
    const InlineDiffViewGuard m_inlineDiffViewGuard{/*hideUnchangedLines=*/false};
    const QVariant m_viewMode;
    QTemporaryDir m_temporaryDir;
};

} // namespace DiffEditor::Internal

// Jumps within the editor end up in the navigation history, like in a text
// editor, so "Go Back" returns to the previous location in the diff instead of
// leaving it for the previous editor.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffNavigationHistory()
{
    NavigationTestEditor editor;
    editor.open("testInlineDiffNavigationHistory.txt", 40, {12, 20, 30});
    if (QTest::currentTestFailed())
        return;

    for (const auto &[mode, line] : {std::pair(InlineDiffViewMode::Inline, 20),
                                     std::pair(InlineDiffViewMode::SideBySide, 30)}) {
        setInlineDiffViewMode(editor.diffEditor, mode);
        // leaving the target of a jump records it
        editor.diffEditor->gotoLine(line);
        editor.diffWidget->gotoDocumentStart();
        QCOMPARE(editor.diffEditor->currentLine(), 1);

        EditorManager::goBackInNavigationHistory();
        QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
        QCOMPARE(editor.diffEditor->currentLine(), line);
        EditorManager::goForwardInNavigationHistory();
        QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
        QCOMPARE(editor.diffEditor->currentLine(), 1);
    }
}

// Clicking into the other side of the side by side view records the position
// on the side that is left, and loading the baseline text records nothing.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffNavigationHistorySideBySide()
{
    using namespace TextEditor;

    NavigationTestEditor editor(InlineDiffViewMode::SideBySide);
    editor.open("testInlineDiffNavigationHistorySideBySide.txt", 40, {12});
    if (QTest::currentTestFailed())
        return;
    TextEditorWidget *diffWidget = editor.diffWidget;
    TextEditorWidget *baselineWidget = editor.baselineWidget();
    QVERIFY(baselineWidget);
    if (!editor.activateWindow())
        QSKIP("Window cannot be activated, focus changes cannot be tested.");
    diffWidget->setFocus();
    QTRY_VERIFY(diffWidget->hasFocus());

    diffWidget->gotoDocumentEnd();
    const int lastLine = NavigationTestEditor::line(diffWidget);
    QCOMPARE(lastLine, diffWidget->document()->blockCount());
    NavigationTestEditor::click(baselineWidget, 5);
    QTRY_VERIFY(baselineWidget->hasFocus());
    QCOMPARE(NavigationTestEditor::line(baselineWidget), 5);

    EditorManager::goBackInNavigationHistory();
    QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
    QTRY_VERIFY(diffWidget->hasFocus());
    QCOMPARE(NavigationTestEditor::line(diffWidget), lastLine);
    EditorManager::goBackInNavigationHistory();
    QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
    QCOMPARE(NavigationTestEditor::line(diffWidget), 12);
    // the position before opening the diff
    EditorManager::goBackInNavigationHistory();
    QCOMPARE(EditorManager::currentEditor(), editor.sourceEditor);

    EditorManager::goForwardInNavigationHistory();
    QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
    QCOMPARE(NavigationTestEditor::line(diffWidget), 12);
    EditorManager::goForwardInNavigationHistory();
    QCOMPARE(NavigationTestEditor::line(diffWidget), lastLine);
    EditorManager::goForwardInNavigationHistory();
    QTRY_VERIFY(baselineWidget->hasFocus());
    QCOMPARE(NavigationTestEditor::line(baselineWidget), 5);
    QCOMPARE(NavigationTestEditor::line(diffWidget), lastLine);
}

// The position a click into the other side lands on is recorded once the
// cursor leaves it, like a jump target. Coming back to a side records nothing
// from before it was left, which leaving it recorded already.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffNavigationHistoryReenterSide()
{
    using namespace TextEditor;

    NavigationTestEditor editor(InlineDiffViewMode::SideBySide);
    editor.open("testInlineDiffNavigationHistoryReenterSide.txt", 40, {12});
    if (QTest::currentTestFailed())
        return;
    TextEditorWidget *diffWidget = editor.diffWidget;
    TextEditorWidget *baselineWidget = editor.baselineWidget();
    QVERIFY(baselineWidget);
    if (!editor.activateWindow())
        QSKIP("Window cannot be activated, focus changes cannot be tested.");
    diffWidget->setFocus();
    QTRY_VERIFY(diffWidget->hasFocus());

    // the cursor is still on the first change, which the opening jumped to
    NavigationTestEditor::click(baselineWidget, 1);
    QTRY_VERIFY(baselineWidget->hasFocus());
    // a further click leaves the position the side was entered at, like it
    // leaves the target of a jump, and is no such position itself
    NavigationTestEditor::click(baselineWidget, 10);
    QCOMPARE(NavigationTestEditor::line(baselineWidget), 10);
    baselineWidget->gotoDocumentEnd();
    const int baselineLastLine = NavigationTestEditor::line(baselineWidget);
    const int lastLine = diffWidget->document()->blockCount();
    NavigationTestEditor::click(diffWidget, lastLine);
    QTRY_VERIFY(diffWidget->hasFocus());
    QCOMPARE(NavigationTestEditor::line(diffWidget), lastLine);

    EditorManager::goBackInNavigationHistory();
    QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
    QTRY_VERIFY(baselineWidget->hasFocus());
    QCOMPARE(NavigationTestEditor::line(baselineWidget), baselineLastLine);
    EditorManager::goBackInNavigationHistory();
    QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
    QVERIFY(baselineWidget->hasFocus());
    QCOMPARE(NavigationTestEditor::line(baselineWidget), 1);
    EditorManager::goBackInNavigationHistory();
    QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
    QTRY_VERIFY(diffWidget->hasFocus());
    QCOMPARE(NavigationTestEditor::line(diffWidget), 12);
    // the position before opening the diff
    EditorManager::goBackInNavigationHistory();
    QCOMPARE(EditorManager::currentEditor(), editor.sourceEditor);
}

// Going back to a position also restores the scroll position, so the cursor
// is where it was on the screen, on either side.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffNavigationHistoryScroll()
{
    using namespace TextEditor;

    NavigationTestEditor editor;
    editor.open("testInlineDiffNavigationHistoryScroll.txt", 200, {12, 100, 190});
    if (QTest::currentTestFailed())
        return;
    TextEditorWidget *diffWidget = editor.diffWidget;

    // jumps to the line, leaves it for the top of the document and goes back
    const auto checkGoBack = [&editor](TextEditorWidget *view, int line) {
        view->gotoLine(line, 0, /*centerLine=*/true);
        const int scrollValue = view->verticalScrollBar()->value();
        QVERIFY(scrollValue > 0);
        QVERIFY(NavigationTestEditor::cursorVisible(view));
        view->gotoDocumentStart();
        QCOMPARE(view->verticalScrollBar()->value(), 0);

        EditorManager::goBackInNavigationHistory();
        QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
        QCOMPARE(NavigationTestEditor::line(view), line);
        QCOMPARE(view->verticalScrollBar()->value(), scrollValue);
        QVERIFY(NavigationTestEditor::cursorVisible(view));
    };

    checkGoBack(diffWidget, 190);
    if (QTest::currentTestFailed())
        return;
    setInlineDiffViewMode(editor.diffEditor, InlineDiffViewMode::SideBySide);
    checkGoBack(diffWidget, 100);
    if (QTest::currentTestFailed())
        return;

    TextEditorWidget *baselineWidget = editor.baselineWidget();
    QVERIFY(baselineWidget);
    if (!editor.activateWindow())
        QSKIP("Window cannot be activated, the baseline side cannot be tested.");
    baselineWidget->setFocus();
    QTRY_VERIFY(baselineWidget->hasFocus());
    checkGoBack(baselineWidget, 150);
    if (QTest::currentTestFailed())
        return;

    // a side that is left after scrolling its cursor out of view still shows
    // the cursor when going back to it
    diffWidget->setFocus();
    QTRY_VERIFY(diffWidget->hasFocus());
    diffWidget->gotoDocumentEnd();
    const int lastLine = NavigationTestEditor::line(diffWidget);
    diffWidget->verticalScrollBar()->setValue(0);
    QVERIFY(!NavigationTestEditor::cursorVisible(diffWidget));
    baselineWidget->setFocus(Qt::MouseFocusReason);
    QTRY_VERIFY(baselineWidget->hasFocus());

    EditorManager::goBackInNavigationHistory();
    QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
    QTRY_VERIFY(diffWidget->hasFocus());
    QCOMPARE(NavigationTestEditor::line(diffWidget), lastLine);
    QVERIFY(NavigationTestEditor::cursorVisible(diffWidget));
}

// Going back to a position on unchanged lines that are hidden by now reveals
// them, on both sides.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffNavigationHistoryCollapsed()
{
    using namespace TextEditor;

    NavigationTestEditor editor;
    editor.open("testInlineDiffNavigationHistoryCollapsed.txt", 200, {12, 100, 190});
    if (QTest::currentTestFailed())
        return;
    TextEditorWidget *diffWidget = editor.diffWidget;

    auto collapseAction = editor.diffEditor->toolBar()->findChild<QAction *>(
        "InlineDiffCollapseAction");
    QVERIFY(collapseAction);
    QVERIFY(!collapseAction->isChecked());

    const auto visibleInEditor = [](TextEditorWidget *view, int line) {
        return view->editorLayout()->isBlockVisibleInEditor(
            view->document()->findBlockByNumber(line - 1));
    };

    for (const InlineDiffViewMode mode :
         {InlineDiffViewMode::Inline, InlineDiffViewMode::SideBySide}) {
        setInlineDiffViewMode(editor.diffEditor, mode);
        TextEditorWidget *baselineWidget = mode == InlineDiffViewMode::SideBySide
                                               ? editor.baselineWidget()
                                               : nullptr;

        collapseAction->setChecked(false);
        diffWidget->gotoLine(50);
        diffWidget->gotoDocumentStart();
        collapseAction->setChecked(true);
        QVERIFY(!visibleInEditor(diffWidget, 50));
        if (baselineWidget)
            QVERIFY(!visibleInEditor(baselineWidget, 50));

        EditorManager::goBackInNavigationHistory();
        QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
        QCOMPARE(NavigationTestEditor::line(diffWidget), 50);
        QVERIFY(visibleInEditor(diffWidget, 50));
        if (baselineWidget) // the sides stay aligned
            QVERIFY(visibleInEditor(baselineWidget, 50));
        QTRY_VERIFY(NavigationTestEditor::cursorVisible(diffWidget));
        // only the run with the position is revealed
        QVERIFY(!visibleInEditor(diffWidget, 150));
        QVERIFY(collapseAction->isChecked());
    }
}

// Positions recorded in the baseline view of the side by side view are gone
// back to at the editor line they correspond to after switching to the inline
// view, which does not show the baseline.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffNavigationHistoryBaselineToInline()
{
    using namespace TextEditor;

    NavigationTestEditor editor(InlineDiffViewMode::SideBySide);
    // baseline lines 12 and 13 are replaced by editor lines 12 to 14
    editor.open("testInlineDiffNavigationHistoryBaselineToInline.txt", 40, {12, 13}, {13});
    if (QTest::currentTestFailed())
        return;
    TextEditorWidget *diffWidget = editor.diffWidget;
    TextEditorWidget *baselineWidget = editor.baselineWidget();
    QVERIFY(baselineWidget);
    if (!editor.activateWindow())
        QSKIP("Window cannot be activated, the baseline side cannot be tested.");
    baselineWidget->setFocus();
    QTRY_VERIFY(baselineWidget->hasFocus());

    // a line inside the change and an unchanged line below it
    baselineWidget->gotoLine(13);
    baselineWidget->gotoDocumentStart();
    baselineWidget->gotoLine(30);
    baselineWidget->gotoDocumentStart();
    QCOMPARE(NavigationTestEditor::line(baselineWidget), 1);

    setInlineDiffViewMode(editor.diffEditor, InlineDiffViewMode::Inline);
    QTRY_VERIFY(diffWidget->hasFocus());

    EditorManager::goBackInNavigationHistory();
    QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
    QCOMPARE(NavigationTestEditor::line(diffWidget), 31);
    QVERIFY(diffWidget->hasFocus());
    EditorManager::goBackInNavigationHistory();
    QCOMPARE(EditorManager::currentEditor(), editor.diffEditor);
    // the first editor line of the change stands in for a line inside it
    QCOMPARE(NavigationTestEditor::line(diffWidget), 12);
    QVERIFY(diffWidget->hasFocus());
}

// Each change is marked on the scroll bar in the color of its band.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffScrollBarMarkers()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard(/*hideUnchangedLines=*/false);

    QStringList baselineLines;
    for (int i = 1; i <= 20; ++i)
        baselineLines << QString("line %1").arg(i);
    QStringList editorLines = baselineLines;
    editorLines[4] = "line 5 changed"; // 1-based line 5
    editorLines.removeAt(11);          // removes 1-based line 12
    const QString baselineText = baselineLines.join('\n') + '\n';
    const QString editorText = editorLines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile
        = FilePath::fromString(temporaryDir.path()) / "testInlineDiffScrollBarMarkers.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor = openInlineDiffEditor(sourceDocument, baseline,
                                               "testInlineDiffScrollBarMarkers.txt");
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget
        = Utils::findOrDefault(diffEditor->widget()->findChildren<TextEditorWidget *>(),
                               [&sourceDocument](TextEditorWidget *widget) {
        return widget->document() == sourceDocument->document();
    });
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(800, 600);

    const auto markers = [](TextEditorWidget *widget) {
        Core::HighlightScrollBarController *controller = widget->highlightScrollBarController();
        return controller
                   ? controller->highlights().value(TextEditor::Constants::SCROLL_BAR_INLINE_DIFF)
                   : QVector<Core::Highlight>();
    };

    // the changed line and, below it, the line the removed one hangs above
    QTRY_COMPARE(markers(diffWidget).size(), 2);
    const QVector<Core::Highlight> highlights = markers(diffWidget);
    QCOMPARE(highlights.first().color, Utils::Theme::Token_Notification_Neutral_Default);
    QCOMPARE(highlights.last().color, Utils::Theme::Token_Notification_Danger_Default);
    QVERIFY(highlights.first().position < highlights.last().position);

    // the source editor's scroll bar stays free of them
    QVERIFY(markers(sourceWidget).isEmpty());

    // reverting the change in the shared buffer takes its marker away
    QTextCursor cursor(sourceWidget->document());
    cursor.setPosition(sourceWidget->document()->findBlockByNumber(4).position());
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    cursor.insertText("line 5");
    QTRY_COMPARE(markers(diffWidget).size(), 1);

    const QPointer<QWidget> diffWidgetGuard = diffEditor->widget();
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

// The "Go to Source" entry of both views' context menus opens the file the diff
// is of at the position the menu was opened at, mapping a baseline line to the
// editor line it pairs with.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffGoToSource()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard(/*hideUnchangedLines=*/false);

    // a line inserted above the change, so the two sides number their lines
    // differently and the baseline side has something to map, and a removal of
    // more than one line, whose lines the editor side does not have at all
    QStringList baselineLines;
    for (int i = 1; i <= 30; ++i)
        baselineLines << QString("line %1").arg(i);
    QStringList editorLines = baselineLines;
    editorLines.remove(23, 2);           // baseline lines 24 and 25
    editorLines.insert(4, "inserted");   // 1-based editor line 5
    editorLines[12] = "line 12 changed"; // editor line 13, baseline line 12
    const QString baselineText = baselineLines.join('\n') + '\n';
    const QString editorText = editorLines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile = FilePath::fromString(temporaryDir.path())
                                / "testInlineDiffGoToSource.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor
        = openInlineDiffEditor(sourceDocument, baseline, "testInlineDiffGoToSource.txt");
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget = Utils::findOrDefault(
        diffEditor->widget()->findChildren<TextEditorWidget *>(),
        [&sourceDocument](TextEditorWidget *widget) {
            return widget->document() == sourceDocument->document();
        });
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(800, 600);
    diffEditor->widget()->show();

    const auto onGoToSourceAt = [](Core::IEditor *editor,
                                   TextEditorWidget *view,
                                   const QPoint &pos,
                                   const std::function<void(QAction *)> &check) {
        onContextMenuEntry(editor, view, pos, "InlineDiffGoToSourceAction", check);
    };
    const auto ghostedLines = [](TextEditorWidget *widget) {
        QList<int> lines;
        for (QTextBlock block = widget->document()->firstBlock(); block.isValid();
             block = block.next()) {
            if (!widget->editorLayout()
                     ->layoutItemsForCategory(block, inlineDiffGhostCategory())
                     .isEmpty())
                lines << block.blockNumber() + 1;
        }
        return lines;
    };

    // the changed line carries the ghost row of the baseline line it replaces,
    // the line below the removal the rows of the two lines it dropped
    QTRY_COMPARE(ghostedLines(diffWidget), QList<int>({13, 25}));

    // the editor side goes to the clicked line and column
    const QPoint clicked = viewportPoint(diffWidget, 13, 3);
    const int clickedColumn = diffWidget->cursorForPosition(clicked).positionInBlock();
    QVERIFY(clickedColumn > 0);
    onGoToSourceAt(diffEditor, diffWidget, clicked, [](QAction *goToSource) {
        QVERIFY(goToSource);
        QVERIFY(goToSource->isEnabled());
        goToSource->trigger();
    });
    QTRY_COMPARE(EditorManager::currentEditor(), sourceEditor);
    QCOMPARE(sourceWidget->textCursor().blockNumber() + 1, 13);
    QCOMPARE(sourceWidget->textCursor().positionInBlock(), clickedColumn);

    // the editable side keeps a double click for selecting a word
    EditorManager::activateEditor(diffEditor);
    QTest::mouseDClick(diffWidget->viewport(), Qt::LeftButton, {}, clicked);
    QCOMPARE(EditorManager::currentEditor(), diffEditor);

    // the baseline side of the side by side view counts baseline lines, which
    // the entry maps to the editor line they pair with: baseline line 18 is
    // editor line 19, one below because of the inserted line above it
    EditorManager::activateEditor(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::SideBySide);
    const QList<TextEditorWidget *> sideWidgets
        = diffEditor->widget()->findChildren<TextEditorWidget *>();
    QCOMPARE(sideWidgets.size(), 2);
    TextEditorWidget *baselineWidget = sideWidgets.first() == diffWidget ? sideWidgets.last()
                                                                         : sideWidgets.first();
    QTRY_COMPARE(baselineWidget->document()->toPlainText(), baselineText);
    // tall enough for the whole file, so that every line has a viewport position
    diffEditor->widget()->resize(1000, 1000);
    diffEditor->widget()->show();
    QCOMPARE(diffWidget->document()->findBlockByNumber(18).text(), QString("line 18"));

    sourceEditor->gotoLine(1, 0);
    onGoToSourceAt(diffEditor, baselineWidget, viewportPoint(baselineWidget, 18, 3),
                   [](QAction *goToSource) {
        QVERIFY(goToSource);
        QVERIFY(goToSource->isEnabled());
        goToSource->trigger();
    });
    QTRY_COMPARE(EditorManager::currentEditor(), sourceEditor);
    QCOMPARE(sourceWidget->textCursor().blockNumber() + 1, 19);
    QCOMPARE(sourceWidget->textCursor().positionInBlock(), 0);

    // the read only baseline side goes to the source on a double click on a
    // changed line, but not on unchanged context
    EditorManager::activateEditor(diffEditor);
    sourceEditor->gotoLine(1, 0);
    EditorManager::activateEditor(diffEditor);
    QTest::mouseDClick(baselineWidget->viewport(), Qt::LeftButton, {},
                       viewportPoint(baselineWidget, 8, 3));
    QCOMPARE(EditorManager::currentEditor(), diffEditor);
    QCOMPARE(sourceWidget->textCursor().blockNumber() + 1, 1);
    QTest::mouseDClick(baselineWidget->viewport(), Qt::LeftButton, {},
                       viewportPoint(baselineWidget, 12, 3));
    QTRY_COMPARE(EditorManager::currentEditor(), sourceEditor);
    QCOMPARE(sourceWidget->textCursor().blockNumber() + 1, 13);

    // every line of a removal counts, the unchanged line after it does not
    EditorManager::activateEditor(diffEditor);
    sourceEditor->gotoLine(1, 0);
    EditorManager::activateEditor(diffEditor);
    QTest::mouseDClick(baselineWidget->viewport(), Qt::LeftButton, {},
                       viewportPoint(baselineWidget, 26, 3));
    QCOMPARE(EditorManager::currentEditor(), diffEditor);
    QCOMPARE(sourceWidget->textCursor().blockNumber() + 1, 1);
    QTest::mouseDClick(baselineWidget->viewport(), Qt::LeftButton, {},
                       viewportPoint(baselineWidget, 25, 3));
    QTRY_COMPARE(EditorManager::currentEditor(), sourceEditor);
    QCOMPARE(sourceWidget->textCursor().blockNumber() + 1, 25);

    // the removed baseline lines have no editor line of their own, so the entry
    // goes to the line the removal is shown above: editor line 25 for both of
    // baseline lines 24 and 25, not one line further down for the second of them
    QCOMPARE(diffWidget->document()->findBlockByNumber(24).text(), QString("line 26"));
    for (int baselineLine : {24, 25}) {
        sourceEditor->gotoLine(1, 0);
        onGoToSourceAt(diffEditor, baselineWidget, viewportPoint(baselineWidget, baselineLine, 3),
                       [](QAction *goToSource) {
            QVERIFY(goToSource);
            QVERIFY(goToSource->isEnabled());
            goToSource->trigger();
        });
        QTRY_COMPARE(sourceWidget->textCursor().blockNumber() + 1, 25);
    }

    // a read only snapshot has no source to go to, not even with a baseline
    // naming the file it is a revision of, the way git's do: that file exists,
    // but its lines are not the ones the snapshot shows
    InlineDiffBaseline snapshotBaseline = baseline;
    snapshotBaseline.contextDirectory = FilePath::fromString(temporaryDir.path());
    snapshotBaseline.sourceFileName = sourceFile.fileName();
    const TextDocumentPtr snapshot(new TextDocument);
    snapshot->document()->setPlainText(editorText);
    snapshot->document()->setModified(false);
    IEditor *snapshotEditor = openInlineDiffEditor(
        snapshot,
        snapshotBaseline,
        "testInlineDiffGoToSource.txt (Staged)",
        /*readOnlySource=*/true);
    QVERIFY(snapshotEditor);
    TextEditorWidget *snapshotWidget = inlineDiffEditorWidget(snapshotEditor);
    QVERIFY(snapshotWidget);
    snapshotEditor->widget()->resize(800, 600);
    snapshotEditor->widget()->show();
    onGoToSourceAt(snapshotEditor, snapshotWidget, viewportPoint(snapshotWidget, 1, 0),
                   [](QAction *goToSource) {
        QVERIFY(goToSource);
        QVERIFY(!goToSource->isEnabled());
    });

    const QPointer<QWidget> snapshotWidgetGuard = snapshotWidget;
    QVERIFY(EditorManager::closeEditors({snapshotEditor}, false));
    QTRY_VERIFY(snapshotWidgetGuard.isNull());

    // a read only inline view of a file goes to the source on a double click on
    // a changed line, but not on unchanged context, which includes the line
    // below a removal that its ghost rows are shown above
    const FilePath readOnlyFile = FilePath::fromString(temporaryDir.path())
                                  / "testInlineDiffGoToSourceReadOnly.txt";
    QVERIFY(readOnlyFile.writeFileContents(editorText.toUtf8()));
    const TextDocumentPtr readOnlySource(new TextDocument);
    readOnlySource->setFilePath(readOnlyFile);
    readOnlySource->document()->setPlainText(editorText);
    readOnlySource->document()->setModified(false);
    IEditor *readOnlyEditor = openInlineDiffEditor(readOnlySource,
                                                   baseline,
                                                   "testInlineDiffGoToSourceReadOnly.txt",
                                                   /*readOnlySource=*/true);
    QVERIFY(readOnlyEditor);
    setInlineDiffViewMode(readOnlyEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *readOnlyWidget = inlineDiffEditorWidget(readOnlyEditor);
    QVERIFY(readOnlyWidget);
    QVERIFY(readOnlyWidget->isReadOnly());
    readOnlyEditor->widget()->resize(1000, 1000);
    readOnlyEditor->widget()->show();
    QTRY_COMPARE(ghostedLines(readOnlyWidget), QList<int>({13, 25}));
    QCOMPARE(readOnlyWidget->document()->findBlockByNumber(24).text(), QString("line 26"));

    EditorManager::activateEditor(readOnlyEditor);
    QTest::mouseDClick(readOnlyWidget->viewport(), Qt::LeftButton, {},
                       viewportPoint(readOnlyWidget, 8, 3));
    QCOMPARE(EditorManager::currentEditor(), readOnlyEditor);
    QTest::mouseDClick(readOnlyWidget->viewport(), Qt::LeftButton, {},
                       viewportPoint(readOnlyWidget, 25, 3));
    QCOMPARE(EditorManager::currentEditor(), readOnlyEditor);
    QTest::mouseDClick(readOnlyWidget->viewport(), Qt::LeftButton, {},
                       viewportPoint(readOnlyWidget, 13, 3));
    QTRY_VERIFY(EditorManager::currentEditor() != readOnlyEditor);
    auto readOnlyFileEditor = qobject_cast<BaseTextEditor *>(EditorManager::currentEditor());
    QVERIFY(readOnlyFileEditor);
    QCOMPARE(readOnlyFileEditor->document()->filePath(), readOnlyFile);
    QCOMPARE(readOnlyFileEditor->editorWidget()->textCursor().blockNumber() + 1, 13);

    const QPointer<QWidget> readOnlyWidgetGuard = readOnlyWidget;
    QVERIFY(EditorManager::closeEditors({readOnlyEditor, readOnlyFileEditor}, false));
    QTRY_VERIFY(readOnlyWidgetGuard.isNull());

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

// The removed lines shown as ghost rows are no document text, but can still be
// selected with the mouse and copied.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffGhostSelection()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard(/*hideUnchangedLines=*/false);

    QStringList baselineLines;
    for (int i = 1; i <= 100; ++i)
        baselineLines << QString("line %1").arg(i);
    baselineLines[4] = "alpha beta gamma";
    baselineLines[5] = "delta epsilon";
    QStringList editorLines = baselineLines;
    editorLines.remove(4, 2); // the ghost rows hang above editor line 5
    const QString baselineText = baselineLines.join('\n') + '\n';
    const QString editorText = editorLines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile = FilePath::fromString(temporaryDir.path())
                                / "testInlineDiffGhostSelection.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    const TextDocumentPtr sourceDocument = sourceTextEditor->editorWidget()->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor
        = openInlineDiffEditor(sourceDocument, baseline, "testInlineDiffGhostSelection.txt");
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget = inlineDiffEditorWidget(diffEditor);
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(800, 600);
    diffEditor->widget()->show();

    TextEditorLayout *layout = diffWidget->editorLayout();
    QVERIFY(layout);
    const QTextBlock anchorBlock = diffWidget->document()->findBlockByNumber(4);
    QTRY_VERIFY(!layout->layoutItemsForCategory(anchorBlock, inlineDiffGhostCategory()).isEmpty());

    // the viewport position of a character of a ghost row, from the position
    // of the anchor line the rows are stacked above
    const auto ghostPoint = [diffWidget, layout, anchorBlock](int row, int column) {
        const QRect mainRect = diffWidget->cursorRect(QTextCursor(anchorBlock));
        const QTextLine mainLine = layout->blockLayout(anchorBlock)->lineAt(0);
        qreal top = mainRect.top() - layout->mainLayoutOffset(anchorBlock);
        for (LayoutItem *item : layout->layoutItems(anchorBlock)) {
            if (item->category() == inlineDiffGhostCategory()) {
                const QTextLine line = static_cast<TextLayoutItem *>(item)->layout()->lineAt(row);
                const qreal x = mainRect.left() - mainLine.cursorToX(0)
                                + line.cursorToX(line.textStart() + column);
                return QPointF(x + 1, top + line.y() + line.height() / 2).toPoint();
            }
            top += item->height();
        }
        return QPoint();
    };
    const auto sendMouse = [diffWidget](QEvent::Type type, const QPoint &pos,
                                        Qt::MouseButtons buttons) {
        QMouseEvent event(type, pos, diffWidget->viewport()->mapToGlobal(pos), Qt::LeftButton,
                          buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(diffWidget->viewport(), &event);
    };
    const auto copied = [diffWidget] {
        QGuiApplication::clipboard()->clear();
        diffWidget->copy();
        return QGuiApplication::clipboard()->text();
    };

    // a document selection gives way to the one in the ghost rows, without
    // scrolling to the document cursor
    QTextCursor cursor = diffWidget->textCursor();
    cursor.setPosition(diffWidget->document()->findBlockByNumber(editorLines.size() - 1).position());
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    diffWidget->setTextCursor(cursor);
    QCOMPARE(copied(), QString("line 100"));
    QScrollBar *verticalScrollBar = diffWidget->verticalScrollBar();
    QVERIFY(verticalScrollBar->value() > 0);
    verticalScrollBar->setValue(0);

    // dragging across the two rows selects from the first into the second
    sendMouse(QEvent::MouseButtonPress, ghostPoint(0, 6), Qt::LeftButton);
    QCOMPARE(verticalScrollBar->value(), 0);
    sendMouse(QEvent::MouseMove, ghostPoint(1, 5), Qt::LeftButton);
    sendMouse(QEvent::MouseButtonRelease, ghostPoint(1, 5), Qt::NoButton);
    QVERIFY(!diffWidget->textCursor().hasSelection());
    QCOMPARE(copied(), QString("beta gamma\ndelta"));

    // the ghost rows cannot be removed, cutting only copies them
    QGuiApplication::clipboard()->setText("clipboard");
    diffWidget->cut();
    QCOMPARE(QGuiApplication::clipboard()->text(), QString("beta gamma\ndelta"));
    QCOMPARE(sourceDocument->plainText(), editorText);
    QCOMPARE(copied(), QString("beta gamma\ndelta"));

    // copying with HTML copies them as plain text
    QGuiApplication::clipboard()->setText("clipboard");
    diffWidget->copyWithHtml();
    QCOMPARE(QGuiApplication::clipboard()->text(), QString("beta gamma\ndelta"));

    // a right click for the context menu keeps the selection
    const QPoint rightClick = ghostPoint(0, 8);
    QMouseEvent rightPress(QEvent::MouseButtonPress, rightClick,
                           diffWidget->viewport()->mapToGlobal(rightClick), Qt::RightButton,
                           Qt::RightButton, Qt::NoModifier);
    QCoreApplication::sendEvent(diffWidget->viewport(), &rightPress);
    QCOMPARE(copied(), QString("beta gamma\ndelta"));

    // its context menu cannot paste, which would insert at the text cursor,
    // but leaves the shared action alone
    enum MenuPaste { NoPaste, SharedPaste, DisabledPaste, EnabledPaste };
    const auto menuPaste = [diffWidget](const QPoint &pos) {
        const QAction *paste = ActionManager::command(Core::Constants::PASTE)->action();
        MenuPaste result = NoPaste;
        QTimer::singleShot(0, diffWidget, [&result, paste] {
            auto menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            for (QAction *action : menu->actions()) {
                if (action == paste)
                    result = SharedPaste;
                else if (action->text() == paste->text())
                    result = action->isEnabled() ? EnabledPaste : DisabledPaste;
            }
            menu->close();
        });
        QContextMenuEvent event(QContextMenuEvent::Mouse, pos,
                                diffWidget->viewport()->mapToGlobal(pos));
        QCoreApplication::sendEvent(diffWidget->viewport(), &event);
        return result;
    };
    QCOMPARE(menuPaste(rightClick), DisabledPaste);
    QCOMPARE(menuPaste(diffWidget->cursorRect(QTextCursor(anchorBlock)).center()), SharedPaste);

    // a double click selects the word under the mouse
    const QPoint word = ghostPoint(1, 8);
    sendMouse(QEvent::MouseButtonPress, word, Qt::LeftButton);
    sendMouse(QEvent::MouseButtonRelease, word, Qt::NoButton);
    sendMouse(QEvent::MouseButtonDblClick, word, Qt::LeftButton);
    sendMouse(QEvent::MouseButtonRelease, word, Qt::NoButton);
    QCOMPARE(copied(), QString("epsilon"));

    // dragging on after a double click extends by whole words, in both
    // directions, and keeps the word clicked first
    const auto doubleClickAt = [&sendMouse](const QPoint &pos) {
        sendMouse(QEvent::MouseButtonPress, pos, Qt::LeftButton);
        sendMouse(QEvent::MouseButtonRelease, pos, Qt::NoButton);
        sendMouse(QEvent::MouseButtonDblClick, pos, Qt::LeftButton);
    };
    doubleClickAt(ghostPoint(0, 7)); // "beta"
    sendMouse(QEvent::MouseMove, ghostPoint(1, 2), Qt::LeftButton);
    sendMouse(QEvent::MouseButtonRelease, ghostPoint(1, 2), Qt::NoButton);
    QCOMPARE(copied(), QString("beta gamma\ndelta"));
    doubleClickAt(ghostPoint(0, 12)); // "gamma"
    sendMouse(QEvent::MouseMove, ghostPoint(0, 1), Qt::LeftButton);
    sendMouse(QEvent::MouseButtonRelease, ghostPoint(0, 1), Qt::NoButton);
    QCOMPARE(copied(), QString("alpha beta gamma"));

    // a triple click selects the whole line, the last one included, and
    // dragging on from there extends by whole lines
    doubleClickAt(ghostPoint(1, 2));
    sendMouse(QEvent::MouseButtonRelease, ghostPoint(1, 2), Qt::NoButton);
    sendMouse(QEvent::MouseButtonPress, ghostPoint(1, 2), Qt::LeftButton);
    sendMouse(QEvent::MouseButtonRelease, ghostPoint(1, 2), Qt::NoButton);
    QCOMPARE(copied(), QString("delta epsilon\n"));
    doubleClickAt(ghostPoint(1, 2));
    sendMouse(QEvent::MouseButtonRelease, ghostPoint(1, 2), Qt::NoButton);
    sendMouse(QEvent::MouseButtonPress, ghostPoint(1, 2), Qt::LeftButton);
    sendMouse(QEvent::MouseMove, ghostPoint(0, 3), Qt::LeftButton);
    sendMouse(QEvent::MouseButtonRelease, ghostPoint(0, 3), Qt::NoButton);
    QCOMPARE(copied(), QString("alpha beta gamma\ndelta epsilon\n"));

    // selecting document text again takes over
    cursor.setPosition(anchorBlock.position());
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    diffWidget->setTextCursor(cursor);
    QCOMPARE(copied(), QString("line 7"));

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffChunkActions()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard(/*hideUnchangedLines=*/false);

    // baseline lines 10 to 12 replaced by a single editor line 10, so that the
    // baseline side of the side by side view has lines inside the hunk that
    // pair up with no editor line of their own
    QStringList baselineLines;
    for (int i = 1; i <= 30; ++i)
        baselineLines << QString("line %1").arg(i);
    QStringList editorLines = baselineLines;
    editorLines.remove(9, 3);
    editorLines.insert(9, "lines 10 to 12 changed");
    const QString baselineText = baselineLines.join('\n') + '\n';
    const QString editorText = editorLines.join('\n') + '\n';

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile = FilePath::fromString(temporaryDir.path())
                                / "testInlineDiffChunkActions.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    const TextDocumentPtr sourceDocument = sourceTextEditor->editorWidget()->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };
    int stageCount = 0;
    baseline.stageHunk = [&stageCount](const InlineDiffChunk &, const QString &) {
        ++stageCount;
    };

    IEditor *diffEditor
        = openInlineDiffEditor(sourceDocument, baseline, "testInlineDiffChunkActions.txt");
    QVERIFY(diffEditor);
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::Inline);
    TextEditorWidget *diffWidget = Utils::findOrDefault(
        diffEditor->widget()->findChildren<TextEditorWidget *>(),
        [&sourceDocument](TextEditorWidget *widget) {
            return widget->document() == sourceDocument->document();
        });
    QVERIFY(diffWidget);
    diffEditor->widget()->resize(1000, 1000);
    diffEditor->widget()->show();

    const QString revert = "InlineDiffRevertChunkAction";
    const QString stage = "InlineDiffStageChunkAction";
    // 1 for an enabled entry, 0 for a disabled one, -1 for none
    const auto enabledAt = [diffEditor](TextEditorWidget *view, int line, const QString &name) {
        int enabled = -1;
        onContextMenuEntry(diffEditor, view, viewportPoint(view, line, 3), name,
                           [&enabled](QAction *action) {
                               if (action)
                                   enabled = action->isEnabled() ? 1 : 0;
                           });
        return enabled;
    };
    const auto triggerAt = [diffEditor](TextEditorWidget *view, int line, const QString &name) {
        onContextMenuEntry(diffEditor, view, viewportPoint(view, line, 3), name,
                           [](QAction *action) {
                               QVERIFY(action);
                               QVERIFY(action->isEnabled());
                               action->trigger();
                           });
    };

    QTRY_COMPARE(enabledAt(diffWidget, 10, revert), 1);
    QCOMPARE(enabledAt(diffWidget, 10, stage), 1);
    QCOMPARE(enabledAt(diffWidget, 5, revert), 0);

    // an edit makes the hunks' line numbers stale until the diff is recomputed,
    // so the entries must not act on them in the meantime: reverting would
    // replace the line that moved into the hunk's old place
    QTextCursor cursor(sourceDocument->document());
    cursor.insertText("inserted\n");
    QCOMPARE(sourceDocument->document()->findBlockByNumber(9).text(), QString("line 9"));
    QCOMPARE(enabledAt(diffWidget, 10, revert), 0);
    QCOMPARE(enabledAt(diffWidget, 10, stage), 0);
    QTRY_COMPARE(enabledAt(diffWidget, 11, revert), 1);
    sourceDocument->document()->undo();
    QCOMPARE(sourceDocument->plainText(), editorText);
    QTRY_COMPARE(enabledAt(diffWidget, 10, revert), 1);

    // staging a chunk does not offer it again before the recompute
    triggerAt(diffWidget, 10, stage);
    QCOMPARE(stageCount, 1);
    QCOMPARE(enabledAt(diffWidget, 10, stage), 0);
    QTRY_COMPARE(enabledAt(diffWidget, 10, stage), 1);

    // the baseline side of the side by side view: every line inside the hunk
    // belongs to it, not only the first one
    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::SideBySide);
    const QList<TextEditorWidget *> sideWidgets
        = diffEditor->widget()->findChildren<TextEditorWidget *>();
    QCOMPARE(sideWidgets.size(), 2);
    TextEditorWidget *baselineWidget = sideWidgets.first() == diffWidget ? sideWidgets.last()
                                                                         : sideWidgets.first();
    QTRY_COMPARE(baselineWidget->document()->toPlainText(), baselineText);
    diffEditor->widget()->resize(1000, 1000);
    diffEditor->widget()->show();
    QTRY_COMPARE(enabledAt(baselineWidget, 10, revert), 1);
    QCOMPARE(enabledAt(baselineWidget, 12, revert), 1);
    QCOMPARE(enabledAt(baselineWidget, 12, stage), 1);
    QCOMPARE(enabledAt(baselineWidget, 13, revert), 0);
    QCOMPARE(enabledAt(baselineWidget, 9, revert), 0);
    triggerAt(baselineWidget, 12, revert);
    QTRY_COMPARE(sourceDocument->plainText(), baselineText);

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

namespace DiffEditor::Internal {

class FixedMarginIndenter final : public TextEditor::TextIndenter
{
public:
    using TextIndenter::TextIndenter;

    std::optional<int> margin() const override { return 99; }
};

} // namespace DiffEditor::Internal

// The baseline view of the side by side mode shows the margin of the document
// side, also when that comes from the indenter of the source document, which
// the baseline document does not have.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffBaselineMargin()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard;

    const QString baselineText = "one\ntwo\nthree\n";
    const QString editorText = "one\n2\nthree\n";

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile = FilePath::fromString(temporaryDir.path())
                                / "testInlineDiffBaselineMargin.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    const TextDocumentPtr sourceDocument = sourceTextEditor->editorWidget()->textDocumentPtr();
    QVERIFY(sourceDocument);

    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(baselineText);
    };

    IEditor *diffEditor
        = openInlineDiffEditor(sourceDocument, baseline, "testInlineDiffBaselineMargin.txt");
    QVERIFY(diffEditor);
    TextEditorWidget *diffWidget = inlineDiffEditorWidget(diffEditor);
    QVERIFY(diffWidget);

    // a margin set before the baseline view exists
    MarginSettingsData margin;
    margin.m_showMargin = true;
    margin.m_marginColumn = 42;
    diffWidget->setMarginSettings(margin);

    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::SideBySide);
    const QList<TextEditorWidget *> sideWidgets
        = diffEditor->widget()->findChildren<TextEditorWidget *>();
    QCOMPARE(sideWidgets.size(), 2);
    TextEditorWidget *baselineWidget = sideWidgets.first() == diffWidget ? sideWidgets.last()
                                                                         : sideWidgets.first();
    QVERIFY(baselineWidget->isReadOnly());
    QVERIFY(baselineWidget->marginSettings().m_showMargin);
    QCOMPARE(baselineWidget->marginSettings().m_marginColumn, 42);

    // a margin set while the baseline view exists
    margin.m_marginColumn = 57;
    diffWidget->setMarginSettings(margin);
    QCOMPARE(baselineWidget->marginSettings().m_marginColumn, 57);
    margin.m_showMargin = false;
    diffWidget->setMarginSettings(margin);
    QVERIFY(!baselineWidget->marginSettings().m_showMargin);

    // the margin of the source document's indenter
    sourceDocument->setIndenter(new FixedMarginIndenter(sourceDocument->document()));
    margin.m_showMargin = true;
    margin.m_useIndenter = true;
    diffWidget->setMarginSettings(margin);
    QVERIFY(baselineWidget->marginSettings().m_showMargin);
    QVERIFY(!baselineWidget->marginSettings().m_useIndenter);
    QCOMPARE(baselineWidget->marginSettings().m_marginColumn, 99);

    // settings applied to the baseline view itself, e.g. the configured ones,
    // do not override the margin of the document side
    baselineWidget->setMarginSettings({});
    QVERIFY(baselineWidget->marginSettings().m_showMargin);
    QCOMPARE(baselineWidget->marginSettings().m_marginColumn, 99);

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

void DiffEditor::Internal::DiffEditorPlugin::testDiffFilesUndecodableText()
{
    const TemporaryDirectory directory("DiffFilesUndecodableText-XXXXXX");
    const FilePath left = directory.filePath("left.log");
    const FilePath right = directory.filePath("right.log");
    const FilePath plain = directory.filePath("plain.log");
    const FilePath other = directory.filePath("other.log");
    const FilePath binary = directory.filePath("binary.dat");
    QVERIFY(left.writeFileContents("one\nDatenverlust m\x94glich\nthree\n"));
    QVERIFY(right.writeFileContents("one\nDatenverlust m\x94glich\nTHREE\n"));
    QVERIFY(plain.writeFileContents("one\nthree\n"));
    QVERIFY(other.writeFileContents("one\nTHREE\n"));
    QVERIFY(binary.writeFileContents(QByteArray("one\n\0\x94\nthree\n", 13)));

    const auto diff = [this](const FilePath &leftFile, const FilePath &rightFile) {
        m_service.diffFiles(leftFile, rightFile);
        return qobject_cast<DiffEditorDocument *>(EditorManager::currentDocument());
    };
    const auto revertEnabled = [](DiffEditorDocument *document) {
        DiffEditorWidgetController controller(nullptr);
        controller.setDocument(document);
        controller.m_contextFileData = document->diffFiles();
        QMenu menu;
        controller.addPatchAction(&menu, 0, 0, PatchAction::Revert);
        return menu.actions().first()->isEnabled();
    };

    DiffEditorDocument *document = diff(left, right);
    QVERIFY(document);
    QTRY_COMPARE(document->state(), DiffEditorDocument::LoadOK);
    QCOMPARE(document->diffFiles().size(), 1);
    QVERIFY(!document->diffFiles().first().binaryFiles);
    QCOMPARE(document->diffFiles().first().chunks.size(), 1);
    QVERIFY(!revertEnabled(document));

    document = diff(plain, right);
    QVERIFY(document);
    QTRY_COMPARE(document->state(), DiffEditorDocument::LoadOK);
    QCOMPARE(document->diffFiles().first().chunks.size(), 1);
    QVERIFY(!revertEnabled(document));

    document = diff(plain, other);
    QVERIFY(document);
    QTRY_COMPARE(document->state(), DiffEditorDocument::LoadOK);
    QCOMPARE(document->diffFiles().first().chunks.size(), 1);
    QVERIFY(revertEnabled(document));

    {
        QtcSettings *settings = ICore::settings();
        const Key fallbackKey(Core::Constants::SETTINGS_FALLBACKTEXTENCODING);
        const QVariant previousFallback = settings->value(fallbackKey);
        const bool hadFallback = settings->contains(fallbackKey);
        const QScopeGuard restoreFallback([=] {
            if (hadFallback)
                settings->setValue(fallbackKey, previousFallback);
            else
                settings->remove(fallbackKey);
        });
        settings->setValue(fallbackKey, TextEncoding(TextEncoding::Latin1).name());

        document = diff(left, right);
        QVERIFY(document);
        QTRY_COMPARE(document->state(), DiffEditorDocument::LoadOK);
        QCOMPARE(document->diffFiles().first().chunks.size(), 1);
        const QList<RowData> rows = document->diffFiles().first().chunks.first().rows;
        const QString decoded = QString("Datenverlust m") + QChar(0x94) + "glich";
        QVERIFY(Utils::anyOf(rows, [decoded](const RowData &row) {
            return row.line[LeftSide].text == decoded;
        }));
        QVERIFY(!revertEnabled(document));
    }

    document = diff(left, binary);
    QVERIFY(document);
    QTRY_COMPARE(document->state(), DiffEditorDocument::LoadOK);
    QCOMPARE(document->diffFiles().size(), 1);
    QVERIFY(document->diffFiles().first().binaryFiles);

    DiffEditorWidgetController emptyController(nullptr);
    QMenu menu;
    emptyController.addPatchAction(&menu, -1, -1, PatchAction::Revert);
    QVERIFY(!menu.actions().first()->isEnabled());

    EditorManager::closeAllEditors(false);
}

// Reloading a baseline replaces the text of the baseline view, which frees the
// blocks of the old text and shrinks the document's block map. The change
// highlights of the old blocks must not be touched afterwards.
void DiffEditor::Internal::DiffEditorPlugin::testInlineDiffShrinkingBaseline()
{
    using namespace TextEditor;

    const InlineDiffViewGuard inlineDiffViewGuard(/*hideUnchangedLines=*/false);

    // a change far down, so its block lies far beyond the block map of a
    // short text
    const int lineCount = 50000;
    QStringList editorLines;
    for (int i = 1; i <= lineCount; ++i)
        editorLines << QString("line %1").arg(i);
    QStringList largeBaselineLines = editorLines;
    largeBaselineLines.last() += " old";
    const QString editorText = editorLines.join('\n') + '\n';
    const QString largeBaselineText = largeBaselineLines.join('\n') + '\n';
    const QString smallBaselineText = "line 1 old\n";

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath sourceFile = FilePath::fromString(temporaryDir.path())
                                / "testInlineDiffShrinkingBaseline.txt";
    QVERIFY(sourceFile.writeFileContents(editorText.toUtf8()));
    IEditor *sourceEditor = EditorManager::openEditor(sourceFile);
    QVERIFY(sourceEditor);
    auto sourceTextEditor = qobject_cast<BaseTextEditor *>(sourceEditor);
    QVERIFY(sourceTextEditor);
    TextEditorWidget *sourceWidget = sourceTextEditor->editorWidget();
    QVERIFY(sourceWidget);
    const TextDocumentPtr sourceDocument = sourceWidget->textDocumentPtr();
    QVERIFY(sourceDocument);

    auto baselineText = std::make_shared<QString>(largeBaselineText);
    InlineDiffBaseline baseline;
    baseline.id = "test";
    baseline.displayName = "Test";
    baseline.fetchText = [baselineText](const InlineDiffBaseline::TextCallback &callback) {
        callback(*baselineText);
    };

    IEditor *diffEditor
        = openInlineDiffEditor(sourceDocument, baseline, "testInlineDiffShrinkingBaseline.txt");
    QVERIFY(diffEditor);
    TextEditorWidget *diffWidget = Utils::findOrDefault(
        diffEditor->widget()->findChildren<TextEditorWidget *>(),
        [&sourceDocument](TextEditorWidget *widget) {
            return widget->document() == sourceDocument->document();
        });
    QVERIFY(diffWidget);

    setInlineDiffViewMode(diffEditor, InlineDiffViewMode::SideBySide);
    const QList<TextEditorWidget *> sideWidgets
        = diffEditor->widget()->findChildren<TextEditorWidget *>();
    QCOMPARE(sideWidgets.size(), 2);
    TextEditorWidget *baselineWidget = sideWidgets.first() == diffWidget ? sideWidgets.last()
                                                                         : sideWidgets.first();
    QTRY_COMPARE(baselineWidget->document()->toPlainText(), largeBaselineText);
    QTRY_COMPARE(inlineDiffChangedCharTexts(baselineWidget), QStringList({" old"}));

    QAction *reloadAction = diffEditor->toolBar()->findChild<QAction *>("InlineDiffReloadAction");
    QVERIFY(reloadAction);
    *baselineText = smallBaselineText;
    reloadAction->trigger();
    QTRY_COMPARE(baselineWidget->document()->toPlainText(), smallBaselineText);
    QTRY_COMPARE(inlineDiffChangedCharTexts(baselineWidget), QStringList({" old"}));
    QCOMPARE(baselineWidget->document()->blockCount(), 2);

    const QPointer<QWidget> diffWidgetGuard = diffWidget;
    QVERIFY(EditorManager::closeDocuments({sourceDocument.data()}, false));
    QTRY_VERIFY(diffWidgetGuard.isNull());
}

#endif // WITH_TESTS

#include "diffeditorplugin.moc"
