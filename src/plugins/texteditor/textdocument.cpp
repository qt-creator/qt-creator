// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "textdocument.h"

#include "displaysettings.h"
#include "editorconfig.h"
#include "extraencodingsettings.h"
#include "fontsettings.h"
#include "formattexteditor.h"
#include "icodestylepreferences.h"
#include "refactoringchanges.h"
#include "storagesettings.h"
#include "syntaxhighlighter.h"
#include "tabsettings.h"
#include "textdocumentlayout.h"
#include "texteditor.h"
#include "texteditorconstants.h"
#include "texteditortr.h"
#include "textindenter.h"
#include "typingsettings.h"

#include <coreplugin/diffservice.h>
#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/documentmanager.h>
#include <coreplugin/icore.h>
#include <coreplugin/messagemanager.h>
#include <coreplugin/progressmanager/progressmanager.h>

#include <utils/guard.h>
#include <utils/mimeutils.h>
#include <utils/qtcassert.h>
#include <utils/textutils.h>

#include <QAction>
#include <QApplication>
#include <QFontMetricsF>
#include <QFutureInterface>
#include <QPointer>
#include <QScrollBar>
#include <QStringList>

#include <optional>
#include <tuple>
#include <utility>

using namespace Core;
using namespace Utils;

/*!
    \class TextEditor::BaseTextDocument
    \brief The BaseTextDocument class is the base class for QTextDocument based documents.

    It is the base class for documents used by implementations of the BaseTextEditor class,
    and contains basic functions for retrieving text content and markers (like bookmarks).

    Subclasses of BaseTextEditor can either use BaseTextDocument as is (and this is the default),
    or created subclasses of BaseTextDocument if they have special requirements.
*/

namespace TextEditor {

class TextDocumentPrivate
{
public:
    TextDocumentPrivate()
        : m_indenter(new PlainTextIndenter(&m_document))
    {
    }

    ~TextDocumentPrivate()
    {
    }

    MultiTextCursor indentOrUnindent(const MultiTextCursor &cursor, bool doIndent, const TabSettingsData &tabSettings);
    void resetRevisions();
    void updateRevisions();
    void applyEditorConfig();
    void moveInlayHints(int position, int charsRemoved, int charsAdded);
    void updateInlayHintFormats();

public:
    FilePath m_defaultPath;
    QString m_suggestedFileName;
    TypingSettingsData m_typingSettings;
    StorageSettingsData m_storageSettings;
    StorageSettingsData m_configuredStorageSettings;
    ICodeStylePreferences *m_codeStylePreferences = nullptr;
    TabSettingsData m_tabSettings;
    ExtraEncodingSettingsData m_extraEncodingSettings;
    ExtraEncodingSettingsData m_configuredExtraEncodingSettings;
    EditorConfigProperties m_editorConfig;
    bool m_opening = false;
    FontSettingsData m_fontSettings;
    bool m_fontSettingsNeedsApply = false; // for applying font settings delayed till an editor becomes visible
    QTextDocument m_document;
    CompletionAssistProvider *m_completionAssistProvider = nullptr;
    CompletionAssistProvider *m_functionHintAssistProvider = nullptr;
    IAssistProvider *m_quickFixProvider = nullptr;
    QScopedPointer<Indenter> m_indenter;
    QScopedPointer<Formatter> m_formatter;
    struct PlainTextCache
    {
        int revision = -1;
        QString plainText;
    };

    PlainTextCache m_plainTextCache;

    int m_autoSaveRevision = -1;
    bool m_silentReload = false;

    TextMarks m_marksCache; // Marks not owned
    std::optional<QStringList> m_markLeadingTexts; // Reset when the marks change
    Utils::Guard m_modificationChangedGuard;

    SyntaxHighlighter *m_highlighter = nullptr;
    bool m_externalFoldingIndent = false;
    int m_blockCount = 1;
    bool m_hasInlayHints = false;
};

MultiTextCursor TextDocumentPrivate::indentOrUnindent(const MultiTextCursor &cursors,
                                                      bool doIndent,
                                                      const TabSettingsData &tabSettings)
{
    MultiTextCursor result;
    bool first = true;
    for (const QTextCursor &textCursor : cursors) {
        QTextCursor cursor = textCursor;
        if (first) {
            cursor.beginEditBlock();
            first = false;
        } else {
            cursor.joinPreviousEditBlock();
        }

        // Indent or unindent the selected lines
        int pos = cursor.position();
        int column = tabSettings.columnAt(cursor.block().text(), cursor.positionInBlock());
        int anchor = cursor.anchor();
        int start = qMin(anchor, pos);
        int end = qMax(anchor, pos);

        QTextBlock startBlock = m_document.findBlock(start);
        QTextBlock endBlock = m_document.findBlock(qMax(end - 1, 0)).next();
        const bool cursorAtBlockStart = (cursor.position() == startBlock.position());
        const bool anchorAtBlockStart = (cursor.anchor() == startBlock.position());
        const bool oneLinePartial = (startBlock.next() == endBlock)
                                    && (start > startBlock.position()
                                        || end < endBlock.position() - 1)
                                    && !cursors.hasMultipleCursors();

        // Make sure one line selection will get processed in "for" loop
        if (startBlock == endBlock)
            endBlock = endBlock.next();

        if (cursor.hasSelection()) {
            if (oneLinePartial) {
                cursor.removeSelectedText();
            } else {
                for (QTextBlock block = startBlock; block != endBlock; block = block.next()) {
                    QTC_ASSERT(block.isValid(), break);
                    const QString text = block.text();
                    const int fnsPos = tabSettings.firstNonSpace(text);
                    const int fnsCol = tabSettings.columnAt(text, fnsPos);
                    const int indentColumn = fnsCol / tabSettings.m_indentSize * tabSettings.m_indentSize;
                    const int indentPosition = tabSettings.positionAtColumn(text, indentColumn);
                    if (!doIndent && indentColumn == 0) {
                        if (fnsPos == 0)
                            continue;
                        // Unindent line that has no indentation but leading spaces, just remove
                        // everything from beginning of line until first non-space character
                        cursor.setPosition(block.position());
                        cursor.setPosition(block.position() + fnsPos, QTextCursor::KeepAnchor);
                        cursor.removeSelectedText();
                        continue;
                    }
                    const int targetColumn = tabSettings.indentedColumn(indentColumn, doIndent);
                    const QString indentationString = tabSettings.indentationString(0, targetColumn, 0);
                    cursor.setPosition(block.position());
                    cursor.setPosition(block.position() + indentPosition, QTextCursor::KeepAnchor);
                    cursor.insertText(indentationString);
                }
                // make sure that selection that begins in first column stays at first column
                // even if we insert text at first column
                cursor = textCursor;
                if (cursorAtBlockStart) {
                    cursor.setPosition(startBlock.position(), QTextCursor::KeepAnchor);
                } else if (anchorAtBlockStart) {
                    cursor.setPosition(startBlock.position(), QTextCursor::MoveAnchor);
                    cursor.setPosition(textCursor.position(), QTextCursor::KeepAnchor);
                }
            }
        } else {
            const QString text = startBlock.text();
            int indentPosition = tabSettings.positionAtColumn(text, column, nullptr, true);
            int spaces = TabSettingsData::spacesLeftFromPosition(text, indentPosition);
            if (!doIndent && spaces == 0) {
                indentPosition = tabSettings.firstNonSpace(text);
                spaces = TabSettingsData::spacesLeftFromPosition(text, indentPosition);
            }
            const int startColumn = tabSettings.columnAt(text, indentPosition - spaces);
            const int targetColumn
                = tabSettings.indentedColumn(tabSettings.columnAt(text, indentPosition), doIndent);
            cursor.setPosition(startBlock.position() + indentPosition);
            cursor.setPosition(startBlock.position() + indentPosition - spaces,
                               QTextCursor::KeepAnchor);
            cursor.removeSelectedText();
            cursor.insertText(
                tabSettings.indentationString(startColumn, targetColumn, 0));
        }

        cursor.endEditBlock();
        result.addCursor(cursor);
    }

    return result;
}

// Qt scales an absolute letter spacing from the default DPI to the DPI of the
// layout's paint device, so the room for inlay hints is measured without one.
static QFontMetricsF inlayHintFontMetrics(const FontSettingsData &fontSettings)
{
    return QFontMetricsF(inlayHintFormat(fontSettings).font());
}

// Whether a hint at the position where text is inserted moves behind the text: a
// parameter hint precedes its argument, other hints follow what they describe.
static bool movesWithInsertion(const InlayHint &hint, QChar first)
{
    if (hint.kind == InlayHint::Kind::Parameter)
        return first.isSpace();
    return first.isLetterOrNumber() || first == '_';
}

// The hints of edited lines move along with the text they are attached to, so that
// they keep their place until the provider sends new ones. Hints in removed text are
// dropped, and so are those of lines that were joined, which cannot be told apart.
void TextDocumentPrivate::moveInlayHints(int position, int charsRemoved, int charsAdded)
{
    const int previousBlockCount = std::exchange(m_blockCount, m_document.blockCount());
    if (!m_hasInlayHints)
        return;
    const QTextBlock first = m_document.findBlock(position);
    const QTextBlock last = m_document.findBlock(position + charsAdded);
    if (!first.isValid() || !last.isValid())
        return;

    InlayHints hints;
    for (QTextBlock block = first; block.isValid(); block = block.next()) {
        hints << TextBlockUserData::inlayHints(block);
        if (block == last)
            break;
    }
    if (hints.isEmpty())
        return;

    const int offset = position - first.position();
    // A line break inserted at a hint starts with a paragraph separator, which is a space.
    const QChar firstInserted = charsAdded > 0 ? m_document.characterAt(position) : QChar();
    InlayHints firstHints;
    InlayHints lastHints;
    if (first == last && m_blockCount == previousBlockCount) {
        for (InlayHint hint : std::as_const(hints)) {
            int &column = hint.position.column;
            if (column == offset) {
                if (charsRemoved == 0 && charsAdded > 0 && movesWithInsertion(hint, firstInserted))
                    column += charsAdded;
            } else if (column > offset) {
                if (column < offset + charsRemoved)
                    continue;
                column += charsAdded - charsRemoved;
            }
            firstHints << hint;
        }
    } else if (last.blockNumber() - first.blockNumber() == m_blockCount - previousBlockCount) {
        // No line break was removed, so the change replaced text of the first line only,
        // like an auto-indented line break that also removes the spaces behind it.
        const int lastOffset = position + charsAdded - last.position();
        for (InlayHint hint : std::as_const(hints)) {
            const int column = hint.position.column;
            if (column < offset
                || (column == offset
                    && (charsRemoved > 0 || !movesWithInsertion(hint, firstInserted)))) {
                firstHints << hint;
            } else if (column >= offset + charsRemoved) {
                hint.position = {last.blockNumber() + 1,
                                 column - offset - charsRemoved + lastOffset};
                lastHints << hint;
            }
        }
    }

    const QFontMetricsF fontMetrics = inlayHintFontMetrics(m_fontSettings);
    for (QTextBlock block = first; block.isValid(); block = block.next()) {
        const InlayHints &blockHints = block == first ? firstHints
                                       : block == last ? lastHints
                                                       : InlayHints();
        TextBlockUserData::setInlayHints(block, blockHints);
        TextBlockUserData::updateInlayHintFormats(block, fontMetrics);
        if (block == last)
            break;
    }
}

void TextDocumentPrivate::updateInlayHintFormats()
{
    const QFontMetricsF fontMetrics = inlayHintFontMetrics(m_fontSettings);
    for (QTextBlock block = m_document.firstBlock(); block.isValid(); block = block.next()) {
        if (!TextBlockUserData::inlayHints(block).isEmpty())
            TextBlockUserData::updateInlayHintFormats(block, fontMetrics);
    }
}

void TextDocumentPrivate::resetRevisions()
{
    auto documentLayout = qobject_cast<TextDocumentLayout*>(m_document.documentLayout());
    QTC_ASSERT(documentLayout, return);
    documentLayout->lastSaveRevision = m_document.revision();

    for (QTextBlock block = m_document.begin(); block.isValid(); block = block.next())
        block.setRevision(documentLayout->lastSaveRevision);
}

void TextDocumentPrivate::applyEditorConfig()
{
    m_storageSettings = m_configuredStorageSettings;
    m_editorConfig.applyTo(m_storageSettings);
    m_extraEncodingSettings = m_configuredExtraEncodingSettings;
    m_editorConfig.applyTo(m_extraEncodingSettings);
}

void TextDocumentPrivate::updateRevisions()
{
    auto documentLayout = qobject_cast<TextDocumentLayout*>(m_document.documentLayout());
    QTC_ASSERT(documentLayout, return);
    int oldLastSaveRevision = documentLayout->lastSaveRevision;
    documentLayout->lastSaveRevision = m_document.revision();

    if (oldLastSaveRevision != documentLayout->lastSaveRevision) {
        for (QTextBlock block = m_document.begin(); block.isValid(); block = block.next()) {
            if (block.revision() < 0 || block.revision() != oldLastSaveRevision)
                block.setRevision(-documentLayout->lastSaveRevision - 1);
            else
                block.setRevision(documentLayout->lastSaveRevision);
        }
    }
}

///////////////////////////////////////////////////////////////////////
//
// BaseTextDocument
//
///////////////////////////////////////////////////////////////////////

TextDocument::TextDocument(Id id)
    : d(new TextDocumentPrivate)
{
    setDecodingFallbackEnabled(true);
    setCollectDecodingErrorDetails(true);
    d->m_document.setParent(this);
    connect(&d->m_document, &QTextDocument::modificationChanged,
            this, &TextDocument::modificationChanged);
    connect(&d->m_document, &QTextDocument::contentsChanged,
            this, &Core::IDocument::contentsChanged);
    connect(&d->m_document, &QTextDocument::contentsChange,
            this, &TextDocument::contentsChangedWithPosition);
    connect(&globalFontSettings(), &FontSettings::changed, this, [this] {
        setFontSettings(globalFontSettings().data());
    });
    connect(&d->m_document, &QTextDocument::contentsChange, this,
            [this](int position, int charsRemoved, int charsAdded) {
                d->moveInlayHints(position, charsRemoved, charsAdded);
            });
    connect(&displaySettings().displayInlayHints, &BaseAspect::changed, this, [this] {
        d->updateInlayHintFormats();
    });

    // set new document layout
    QTextOption opt = d->m_document.defaultTextOption();
    opt.setTextDirection(Qt::LeftToRight);
    opt.setFlags(opt.flags() | QTextOption::IncludeTrailingSpaces
            | QTextOption::AddSpaceForLineAndParagraphSeparators
            );
    d->m_document.setDefaultTextOption(opt);
    d->m_document.setDocumentLayout(new TextDocumentLayout(&d->m_document));

    if (id.isValid())
        setId(id);

    setSuspendAllowed(true);
}

TextDocument::~TextDocument()
{
    delete d;
}

QMap<FilePath, QString> TextDocument::openedTextDocumentContents()
{
    QMap<FilePath, QString> workingCopy;
    const QList<IDocument *> documents = DocumentModel::openedDocuments();
    for (IDocument *document : documents) {
        auto textEditorDocument = qobject_cast<TextDocument *>(document);
        if (!textEditorDocument)
            continue;
        const FilePath fileName = textEditorDocument->filePath();
        workingCopy[fileName] = textEditorDocument->plainText();
    }
    return workingCopy;
}

QMap<FilePath, TextEncoding> TextDocument::openedTextDocumentEncodings()
{
    QMap<FilePath, TextEncoding> workingCopy;
    const QList<IDocument *> documents = DocumentModel::openedDocuments();
    for (IDocument *document : documents) {
        auto textEditorDocument = qobject_cast<TextDocument *>(document);
        if (!textEditorDocument)
            continue;
        const FilePath fileName = textEditorDocument->filePath();
        workingCopy[fileName] = textEditorDocument->encoding();
    }
    return workingCopy;
}

TextDocument *TextDocument::currentTextDocument()
{
    return qobject_cast<TextDocument *>(EditorManager::currentDocument());
}

TextDocument *TextDocument::textDocumentForFilePath(const Utils::FilePath &filePath)
{
    if (filePath.isEmpty())
        return nullptr;
    return qobject_cast<TextDocument *>(DocumentModel::documentForFilePath(filePath));
}

QString TextDocument::convertToPlainText(const QString &rawText)
{
    // This is basically a copy of QTextDocument::toPlainText but since toRawText returns a
    // text containing formating characters and toPlainText replaces non breaking spaces, we
    // provide our own plain text conversion to be able to save and copy document content
    // containing non breaking spaces.

    QString txt = rawText;
    QChar *uc = txt.data();
    QChar *e = uc + txt.size();

    for (; uc != e; ++uc) {
        switch (uc->unicode()) {
        case 0xfdd0: // QTextBeginningOfFrame
        case 0xfdd1: // QTextEndOfFrame
        case QChar::ParagraphSeparator:
        case QChar::LineSeparator:
            *uc = QLatin1Char('\n');
            break;
        default:;
        }
    }
    return txt;
}

QString TextDocument::plainText() const
{
    if (d->m_plainTextCache.revision != d->m_document.revision()) {
        d->m_plainTextCache.plainText = convertToPlainText(d->m_document.toRawText());
        d->m_plainTextCache.revision = d->m_document.revision();
    }
    return d->m_plainTextCache.plainText;
}

QString TextDocument::textAt(int pos, int length) const
{
    return Utils::Text::textAt(document(), pos, length);
}

QChar TextDocument::characterAt(int pos) const
{
    return document()->characterAt(pos);
}

QString TextDocument::blockText(int blockNumber) const
{
    return document()->findBlockByNumber(blockNumber).text();
}

void TextDocument::setTypingSettings(const TypingSettingsData &typingSettings)
{
    d->m_typingSettings = typingSettings;
}

void TextDocument::setStorageSettings(const StorageSettingsData &storageSettings)
{
    d->m_configuredStorageSettings = storageSettings;
    d->m_storageSettings = storageSettings;
    d->m_editorConfig.applyTo(d->m_storageSettings);
}

const TypingSettingsData &TextDocument::typingSettings() const
{
    return d->m_typingSettings;
}

const StorageSettingsData &TextDocument::storageSettings() const
{
    return d->m_storageSettings;
}

/*!
    Returns the storage settings as last set with setStorageSettings(), without
    the settings from \c .editorconfig files applied.

    Use this rather than storageSettings() to restore the settings after a
    temporary change.
*/
const StorageSettingsData &TextDocument::configuredStorageSettings() const
{
    return d->m_configuredStorageSettings;
}

void TextDocument::setTabSettings(const TabSettingsData &tabSettings)
{
    TabSettingsData candidate = tabSettings.autoDetect(document());
    // Makefiles are tab-sensitive: recipe lines must be indented with a real
    // tab, so enforce tab indentation regardless of the configured code style
    // (QTCREATORBUG-3408). This also covers files that only inherit the type,
    // e.g. debian/rules, which is recognized via its "#!/usr/bin/make -f"
    // shebang rather than a name or suffix.
    // An editor with no file - a code style preview, a snippet editor - has no
    // mime type to inherit from, and asking anyway pulls in the whole mime
    // database (some 60 ms on the first call).
    if (!mimeType().isEmpty()
        && Utils::mimeTypeForName(mimeType()).inherits("text/x-makefile"))
        candidate.m_tabPolicy = TabSettingsData::TabsOnlyTabPolicy;
    if (candidate != d->m_tabSettings) {
        d->m_tabSettings = candidate;
        emit tabSettingsChanged();
    }
}

TabSettingsData TextDocument::tabSettings() const
{
    return d->m_tabSettings;
}

void TextDocument::setCodeStyleTabSettings(const TabSettingsData &tabSettings)
{
    TabSettingsData candidate = tabSettings;
    d->m_editorConfig.applyTo(candidate);
    setTabSettings(candidate);
}

void TextDocument::setFontSettings(const FontSettingsData &fontSettings)
{
    if (fontSettings == d->m_fontSettings)
        return;
    bool emitDocumentSizeChanged = fontSettings.lineSpacing() != d->m_fontSettings.lineSpacing();
    d->m_fontSettings = fontSettings;
    d->m_fontSettingsNeedsApply = true;
    emit fontSettingsChanged();
    if (emitDocumentSizeChanged) {
        auto documentLayout = qobject_cast<TextDocumentLayout*>(d->m_document.documentLayout());
        QTC_ASSERT(documentLayout, return);
        emit documentLayout->blockSizeChanged(document()->firstBlock());
        documentLayout->emitDocumentSizeChanged();
    }
}

void TextDocument::setFoldingIndentExternallyProvided(bool ext)
{
    d->m_externalFoldingIndent = ext;
    if (d->m_highlighter)
        d->m_highlighter->setIgnoreFolding(ext);
}

bool TextDocument::isFoldingIndentExternallyProvided() const
{
    return d->m_externalFoldingIndent;
}

void TextDocument::setInlayHints(const InlayHints &hints)
{
    if (hints.isEmpty() && !d->m_hasInlayHints)
        return;
    d->m_hasInlayHints = !hints.isEmpty();

    const QFontMetricsF fontMetrics = inlayHintFontMetrics(d->m_fontSettings);
    QHash<int, InlayHints> hintsByLine;
    for (const InlayHint &hint : hints)
        hintsByLine[hint.position.line].append(hint);
    for (QTextBlock block = d->m_document.firstBlock(); block.isValid(); block = block.next()) {
        const InlayHints blockHints = hintsByLine.value(block.blockNumber() + 1);
        if (blockHints == TextBlockUserData::inlayHints(block))
            continue;
        TextBlockUserData::setInlayHints(block, blockHints);
        // Hints with other labels can take up the same room.
        if (!TextBlockUserData::updateInlayHintFormats(block, fontMetrics))
            d->m_document.markContentsDirty(block.position(), block.length() - 1);
    }
}

#ifdef WITH_TESTS
void TextDocument::setSilentReload()
{
    d->m_silentReload = true;
}
#endif

void TextDocument::triggerPendingUpdates()
{
    if (d->m_fontSettingsNeedsApply)
        applyFontSettings();
}

void TextDocument::setCompletionAssistProvider(CompletionAssistProvider *provider)
{
    d->m_completionAssistProvider = provider;
}

CompletionAssistProvider *TextDocument::completionAssistProvider() const
{
    return d->m_completionAssistProvider;
}

void TextDocument::setFunctionHintAssistProvider(CompletionAssistProvider *provider)
{
    d->m_functionHintAssistProvider = provider;
}

CompletionAssistProvider *TextDocument::functionHintAssistProvider() const
{
    return d->m_functionHintAssistProvider;
}

void TextDocument::setQuickFixAssistProvider(IAssistProvider *provider) const
{
    d->m_quickFixProvider = provider;
}

IAssistProvider *TextDocument::quickFixAssistProvider() const
{
    return d->m_quickFixProvider;
}

void TextDocument::setCodeStyle(ICodeStylePreferences *preferences)
{
    indenter()->setCodeStylePreferences(preferences);
    if (d->m_codeStylePreferences) {
        disconnect(d->m_codeStylePreferences, &ICodeStylePreferences::currentTabSettingsChanged,
                   this, &TextDocument::setCodeStyleTabSettings);
        disconnect(d->m_codeStylePreferences, &ICodeStylePreferences::currentValueChanged,
                   this, &TextDocument::slotCodeStyleSettingsChanged);
    }
    d->m_codeStylePreferences = preferences;
    if (d->m_codeStylePreferences) {
        connect(d->m_codeStylePreferences, &ICodeStylePreferences::currentTabSettingsChanged,
                this, &TextDocument::setCodeStyleTabSettings);
        connect(d->m_codeStylePreferences, &ICodeStylePreferences::currentValueChanged,
                this, &TextDocument::slotCodeStyleSettingsChanged);
        setCodeStyleTabSettings(d->m_codeStylePreferences->currentTabSettings());
        slotCodeStyleSettingsChanged();
    }
}

ICodeStylePreferences *TextDocument::codeStyle() const
{
    return d->m_codeStylePreferences;
}

void TextDocument::applyFontSettings()
{
    d->m_fontSettingsNeedsApply = false;
    const QFontMetricsF fontMetrics = inlayHintFontMetrics(d->m_fontSettings);
    QTextBlock block = document()->firstBlock();
    while (block.isValid()) {
        TextBlockUserData::updateSuggestionFormats(block, fontSettings());
        if (!TextBlockUserData::inlayHints(block).isEmpty())
            TextBlockUserData::updateInlayHintFormats(block, fontMetrics);
        block = block.next();
    }
    updateLayout();
    if (d->m_highlighter) {
        d->m_highlighter->setFontSettings(d->m_fontSettings);
        d->m_highlighter->scheduleRehighlight();
    }
}

void TextDocument::slotCodeStyleSettingsChanged() { }

const FontSettingsData &TextDocument::fontSettings() const
{
    return d->m_fontSettings;
}

void TextDocument::setExtraEncodingSettings(const ExtraEncodingSettingsData &extraEncodingSettings)
{
    d->m_configuredExtraEncodingSettings = extraEncodingSettings;
    d->m_extraEncodingSettings = extraEncodingSettings;
    d->m_editorConfig.applyTo(d->m_extraEncodingSettings);
}

void TextDocument::autoIndent(const QTextCursor &cursor, QChar typedChar, int currentCursorPosition)
{
    d->m_indenter->indent(cursor, typedChar, tabSettings(), currentCursorPosition);
}

void TextDocument::autoReindent(const QTextCursor &cursor, int currentCursorPosition)
{
    d->m_indenter->reindent(cursor, tabSettings(), currentCursorPosition);
}

void TextDocument::autoFormatOrIndent(const QTextCursor &cursor)
{
    d->m_indenter->autoIndent(cursor, tabSettings());
}

Utils::MultiTextCursor TextDocument::indent(const Utils::MultiTextCursor &cursor)
{
    return d->indentOrUnindent(cursor, true, tabSettings());
}

Utils::MultiTextCursor TextDocument::unindent(const Utils::MultiTextCursor &cursor)
{
    return d->indentOrUnindent(cursor, false, tabSettings());
}

Formatter *TextDocument::formatter() const
{
    return d->m_formatter.get();
}

void TextDocument::setFormatter(Formatter *formatter)
{
    d->m_formatter.reset(formatter);
}

void TextDocument::setFormatterMode(Formatter::FormatMode mode)
{
    if (d->m_formatter)
        d->m_formatter->setMode(mode);
}

void TextDocument::autoFormat(const QTextCursor &cursor)
{
    using namespace Utils::Text;
    if (!d->m_formatter)
        return;
    d->m_formatter->format(cursor, tabSettings(), [this](const ChangeSet &result) {
        applyChangeSet(result);
    });
}

bool TextDocument::applyChangeSet(const ChangeSet &changeSet)
{
    if (changeSet.isEmpty())
        return true;
    return PlainRefactoringFileFactory().file(filePath())->apply(changeSet);
}

const ExtraEncodingSettingsData &TextDocument::extraEncodingSettings() const
{
    return d->m_extraEncodingSettings;
}

/*!
    Returns the settings from \c .editorconfig files that apply to the file of
    the document. They take precedence over the storage, tab and encoding
    settings set on the document.
*/
const EditorConfigProperties &TextDocument::editorConfig() const
{
    return d->m_editorConfig;
}

void TextDocument::setIndenter(Indenter *indenter)
{
    // clear out existing code formatter data
    for (QTextBlock it = document()->begin(); it.isValid(); it = it.next())
        TextBlockUserData::setCodeFormatterData(it, nullptr);
    d->m_indenter.reset(indenter);
}

Indenter *TextDocument::indenter() const
{
    return d->m_indenter.data();
}

bool TextDocument::isSaveAsAllowed() const
{
    return true;
}

FilePath TextDocument::fallbackSaveAsPath() const
{
    return d->m_defaultPath;
}

QString TextDocument::fallbackSaveAsFileName() const
{
    return d->m_suggestedFileName;
}

void TextDocument::setFallbackSaveAsPath(const FilePath &defaultPath)
{
    d->m_defaultPath = defaultPath;
}

void TextDocument::setFallbackSaveAsFileName(const QString &suggestedFileName)
{
    d->m_suggestedFileName = suggestedFileName;
}

QTextDocument *TextDocument::document() const
{
    return &d->m_document;
}

/*!
 * Saves the document to the file specified by \a fileName. If errors occur,
 * the return value will be Result::Error that contains their cause.
 * If \a option is \c SaveOption::AutoSave, the cursor will be restored and some signals suppressed
 * and we do not clean up the text file (cleanWhitespace(), ensureFinalNewLine()).
 */
Result<> TextDocument::saveImpl(const FilePath &filePath, SaveOption option)
{
    QTextCursor cursor(&d->m_document);

    // When autosaving, we don't want to modify the document/location under the user's fingers.
    TextEditorWidget *editorWidget = nullptr;
    int savedPosition = 0;
    int savedAnchor = 0;
    int savedVScrollBarValue = 0;
    int savedHScrollBarValue = 0;
    int undos = d->m_document.availableUndoSteps();

    // When saving the current editor, make sure to maintain the cursor and scroll bar
    // positions for undo
    if (BaseTextEditor *editor = BaseTextEditor::currentTextEditor()) {
        if (editor->document() == this) {
            editorWidget = editor->editorWidget();
            QTextCursor cur = editor->textCursor();
            savedPosition = cur.position();
            savedAnchor = cur.anchor();
            savedVScrollBarValue = editorWidget->verticalScrollBar()->value();
            savedHScrollBarValue = editorWidget->horizontalScrollBar()->value();
            cursor.setPosition(cur.position());
        }
    }

    // Save As cleans up and encodes according to the .editorconfig settings of the new location.
    const FilePath target = filePath.absoluteFilePath().cleanPath();
    const bool savesAs = option != SaveOption::AutoSave && target != this->filePath();
    const EditorConfigProperties previousEditorConfig = d->m_editorConfig;
    const TabSettingsData previousTabSettings = d->m_tabSettings;
    const TextFileFormat previousFormat = format();
    const TextEncoding previousFailedPrimaryEncoding = failedPrimaryEncoding();
    if (savesAs)
        applyEditorConfigForSaveAs(target);

    if (option != SaveOption::AutoSave && option != SaveOption::PreserveContent) {
        cursor.beginEditBlock();
        cursor.movePosition(QTextCursor::Start);

        if (d->m_storageSettings.m_cleanWhitespace) {
            cleanWhitespace(cursor,
                            d->m_storageSettings.m_inEntireDocument,
                            d->m_storageSettings.m_cleanIndentation);
        }
        if (d->m_storageSettings.m_addFinalNewLine)
          ensureFinalNewLine(cursor);
        cursor.endEditBlock();
    }

    // check if UTF8-BOM has to be added or removed
    TextFileFormat saveFormat = format();
    if (saveFormat.encoding().isUtf8() && supportsUtf8Bom()) {
        switch (d->m_extraEncodingSettings.m_utf8BomSetting) {
        case ExtraEncodingSettingsData::AlwaysAdd:
            saveFormat.hasUtf8Bom = true;
            break;
        case ExtraEncodingSettingsData::OnlyKeep:
            break;
        case ExtraEncodingSettingsData::AlwaysDelete:
            saveFormat.hasUtf8Bom = false;
            break;
        }
    }

    const Result<> res = write(filePath, saveFormat, plainText());

    // restore text cursor and scroll bar positions
    if ((option == SaveOption::AutoSave || (savesAs && !res))
        && undos < d->m_document.availableUndoSteps()) {
        d->m_document.undo();
        if (editorWidget) {
            QTextCursor cur = editorWidget->textCursor();
            cur.setPosition(savedAnchor);
            cur.setPosition(savedPosition, QTextCursor::KeepAnchor);
            editorWidget->verticalScrollBar()->setValue(savedVScrollBarValue);
            editorWidget->horizontalScrollBar()->setValue(savedHScrollBarValue);
            editorWidget->setTextCursor(cur);
        }
    }

    if (!res) {
        if (savesAs) {
            setEncoding(previousFormat.encoding());
            setLineTerminationMode(previousFormat.lineTerminationMode);
            d->m_editorConfig = previousEditorConfig;
            d->applyEditorConfig();
            restoreDecodingFallbackState(previousFailedPrimaryEncoding);
            if (previousTabSettings != d->m_tabSettings) {
                d->m_tabSettings = previousTabSettings;
                emit tabSettingsChanged();
            }
        }
        return res;
    }

    d->m_autoSaveRevision = d->m_document.revision();
    if (option == SaveOption::AutoSave)
        return ResultOk;

    if (savesAs && d->m_editorConfig.encoding)
        restoreDecodingFallbackState({});

    // inform about the new filename
    d->m_document.setModified(false); // also triggers update of the block revisions
    setFilePath(filePath.absoluteFilePath());
    emit changed();
    return ResultOk;
}

QByteArray TextDocument::contents() const
{
    return plainText().toUtf8();
}

Result<> TextDocument::setContents(const QByteArray &contents)
{
    return setPlainText(QString::fromUtf8(contents));
}

void TextDocument::formatContents()
{
    d->m_indenter->format({{document()->firstBlock().blockNumber() + 1,
                            document()->lastBlock().blockNumber() + 1}});
}

/*!
    Formats the document with its indenter if that can format code, such as the
    one for ClangFormat. Otherwise asks the document's formatter, such as a
    language server, for the edits that format the whole document.
*/
void TextDocument::reformat(const ReformatCallback &onDone)
{
    if (d->m_indenter->canFormat()) {
        QTextCursor cursor(document());
        cursor.beginEditBlock();
        formatContents();
        cursor.endEditBlock();
        onDone(ResultOk);
        return;
    }
    if (!reformatWithFormatter(onDone))
        IDocument::reformat(onDone);
}

/*!
    Asks the formatter() for the edits that format the whole document and
    applies them. Returns false, without calling \a onDone, if there is no
    formatter or it cannot format the whole document. Otherwise \a onDone is
    called once the edits arrive.
*/
bool TextDocument::reformatWithFormatter(const ReformatCallback &onDone)
{
    if (!d->m_formatter)
        return false;
    QPointer<TextDocument> self(this);
    const auto apply = [self, onDone](const Result<ChangeSet> &edits) {
        if (!edits) {
            onDone(ResultError(edits.error()));
            return;
        }
        if (!self) {
            onDone(ResultError(Tr::tr("The document was closed while it was being formatted.")));
            return;
        }
        QString text = self->plainText();
        ChangeSet changeSet = *edits;
        changeSet.apply(&text);
        updateDocumentText(self->document(), text);
        onDone(ResultOk);
    };
    return d->m_formatter->formatDocument(tabSettings(), apply);
}

bool TextDocument::shouldAutoSave() const
{
    return d->m_autoSaveRevision != d->m_document.revision();
}

void TextDocument::setFilePath(const Utils::FilePath &newName)
{
    if (const FilePath newPath = newName.absoluteFilePath().cleanPath(); newPath != filePath()) {
        if (d->m_indenter)
            d->m_indenter->setFileName(newPath);
        // open() has looked up the .editorconfig settings for the path already.
        if (!d->m_opening)
            updateEditorConfig(newPath);
        IDocument::setFilePath(newPath);
    }
}

// For a rename. The content is decoded already and keeps its line endings, so an
// encoding taken from .editorconfig still applies.
void TextDocument::updateEditorConfig(const FilePath &filePath)
{
    EditorConfigProperties properties = EditorConfigProperties::forFile(filePath);
    properties.encoding = d->m_editorConfig.encoding;
    properties.lineTerminationMode.reset();
    setEditorConfig(properties);
}

// For Save As. The content is encoded again, so the encoding and line endings of the new
// location apply.
void TextDocument::applyEditorConfigForSaveAs(const FilePath &filePath)
{
    EditorConfigProperties properties = EditorConfigProperties::forFile(filePath);
    if (properties.encoding && *properties.encoding != encoding()) {
        const TextEncoding &target = *properties.encoding;
        const QString text = plainText();
        if (supportsEncoding(target) && target.decode(target.encode(text)) == text) {
            setEncoding(target);
        } else {
            MessageManager::writeFlashing(
                Tr::tr("\"%1\" cannot be saved with the encoding %2 that .editorconfig "
                       "specifies. Saving it with %3 instead.")
                    .arg(filePath.toUserOutput(),
                         target.displayName(),
                         encoding().displayName()));
            properties.encoding.reset();
        }
    }
    if (properties.lineTerminationMode)
        setLineTerminationMode(*properties.lineTerminationMode);
    setEditorConfig(properties);
}

void TextDocument::setEditorConfig(const EditorConfigProperties &properties)
{
    const auto indentation = [](const EditorConfigProperties &properties) {
        return std::tuple(properties.indentWithTabs,
                          properties.indentSize,
                          properties.indentSizeIsTabWidth,
                          properties.tabWidth);
    };
    const EditorConfigProperties previous = d->m_editorConfig;
    d->m_editorConfig = properties;
    d->applyEditorConfig();
    // Keep tab settings chosen for this document unless .editorconfig changes them.
    if (d->m_codeStylePreferences && indentation(previous) != indentation(d->m_editorConfig))
        setCodeStyleTabSettings(d->m_codeStylePreferences->currentTabSettings());
}

IDocument::ReloadBehavior TextDocument::reloadBehavior(ChangeTrigger state, ChangeType type) const
{
    if (d->m_silentReload)
        return IDocument::BehaviorSilent;
    return BaseTextDocument::reloadBehavior(state, type);
}

bool TextDocument::isModified() const
{
    return d->m_document.isModified();
}

Result<> TextDocument::open(const FilePath &filePath, const FilePath &realFilePath)
{
    d->m_editorConfig = EditorConfigProperties::forFile(filePath);
    if (d->m_editorConfig.encoding) {
        if (supportsEncoding(*d->m_editorConfig.encoding))
            setEncoding(*d->m_editorConfig.encoding);
        else
            d->m_editorConfig.encoding.reset();
    }
    const TextEncoding encodingBeforeAboutToOpen = encoding();
    emit aboutToOpen(filePath, realFilePath);
    // An editor that picks the encoding itself, like the one for git commit messages, wins.
    const bool editorSelectedEncoding = encoding() != encodingBeforeAboutToOpen;
    if (d->m_editorConfig.encoding && editorSelectedEncoding)
        d->m_editorConfig.encoding.reset();
    setDecodingFallbackEnabled(isDecodingFallbackEnabled()
                               && !editorSelectedEncoding);
    d->m_opening = true;
    const Result<> result = openImpl(filePath, realFilePath, /*reload =*/ false);
    d->m_opening = false;
    if (result) {
        setMimeType(Utils::mimeTypeForFile(filePath, MimeMatchMode::MatchDefaultAndRemote).name());
        d->applyEditorConfig();
        TabSettingsData tabSettings = d->m_tabSettings;
        d->m_editorConfig.applyTo(tabSettings);
        setTabSettings(tabSettings);
        emit openFinishedSuccessfully();
    }
    return result;
}

Result<> TextDocument::openImpl(const FilePath &filePath,
                                const FilePath &realFilePath,
                                bool reload,
                                DecodingFallback fallback)
{
    ReadResult readResult = TextFileFormat::ReadIOError;

    if (!filePath.isEmpty()) {
        readResult = read(realFilePath, d->m_editorConfig.encoding
                                            ? DecodingFallback::Disabled : fallback);
        if (d->m_editorConfig.lineTerminationMode)
            setLineTerminationMode(*d->m_editorConfig.lineTerminationMode);

        // Don't call setUndoRedoEnabled(true) when reload is true and filenames are different,
        // since it will reset the undo's clear index
        if (!reload || filePath == realFilePath)
            d->m_document.setUndoRedoEnabled(reload);

        QTextCursor c(&d->m_document);
        c.beginEditBlock();
        if (reload) {
            c.select(QTextCursor::Document);
            c.removeSelectedText();
        } else {
            d->m_document.clear();
        }

        const int textChunkSize = 65536;
        if (readResult.content.size() <= textChunkSize) {
            c.insertText(readResult.content);
        } else {
            const int chunks = readResult.content.size() / textChunkSize;
            QFutureInterface<void> interface;
            interface.setProgressRange(0, chunks);
            ProgressManager::addTask(interface.future(), Tr::tr("Opening File"),
                                     Constants::TASK_OPEN_FILE);
            interface.reportStarted();

            QStringView view(readResult.content);
            for (int i = 0; !view.isEmpty(); ++i, view = view.mid(textChunkSize)) {
                c.insertText(view.left(textChunkSize).toString());
                interface.setProgressValue(i + 1);
                // The layouts learn about the text only when the edit block ends, and the
                // views paint while the events are processed.
                c.endEditBlock();
                QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
                c.joinPreviousEditBlock();
            }

            interface.reportFinished();
        }

        c.endEditBlock();

        // Don't call setUndoRedoEnabled(true) when reload is true and filenames are different,
        // since it will reset the undo's clear index
        if (!reload || filePath == realFilePath)
            d->m_document.setUndoRedoEnabled(true);

        auto documentLayout =
            qobject_cast<TextDocumentLayout*>(d->m_document.documentLayout());
        QTC_ASSERT(documentLayout, return ResultError(ResultAssert));
        documentLayout->lastSaveRevision = d->m_autoSaveRevision = d->m_document.revision();
        d->updateRevisions();
        d->m_document.setModified(filePath != realFilePath);
        setFilePath(filePath);
    }
    if (readResult.code == TextFileFormat::ReadIOError)
        return ResultError(readResult.error);
    return ResultOk;
}

Result<> TextDocument::reload(const TextEncoding &encoding)
{
    QTC_ASSERT(encoding.isValid(), return ResultError("No encoding given"));
    setEncoding(encoding);
    return reloadImpl(filePath(), DecodingFallback::Disabled);
}

Result<> TextDocument::reload()
{
    return reload(filePath());
}

Result<> TextDocument::reload(const FilePath &realFilePath)
{
    return reloadImpl(realFilePath, DecodingFallback::Allowed);
}

Result<> TextDocument::reloadImpl(const FilePath &realFilePath, DecodingFallback fallback)
{
    emit aboutToReload();
    auto documentLayout =
        qobject_cast<TextDocumentLayout*>(d->m_document.documentLayout());
    if (documentLayout)
        documentLayout->documentAboutToReload(this); // removes text marks non-permanently

    const Result<> result = openImpl(filePath(), realFilePath, /*reload =*/true, fallback);

    if (documentLayout)
        documentLayout->documentReloaded(this); // re-adds text marks
    emit reloadFinished(result.has_value());

    return result;
}

Result<> TextDocument::setPlainText(const QString &text)
{
    if (text.size() > EditorManager::maxTextFileSize()) {
        document()->setPlainText(TextEditorWidget::msgTextTooLarge(text.size()));
        d->resetRevisions();
        document()->setModified(false);
        return ResultError(TextEditorWidget::msgTextTooLarge(text.size()));
    }
    document()->setPlainText(text);
    d->resetRevisions();
    document()->setModified(false);
    return ResultOk;
}

Result<> TextDocument::reload(ReloadFlag flag, ChangeType)
{
    if (flag == FlagIgnore) {
        const bool wasModified = document()->isModified();
        {
            GuardLocker locker(d->m_modificationChangedGuard);
            // hack to ensure we clean the clear state in QTextDocument
            document()->setModified(false);
            document()->setModified(true);
        }
        if (!wasModified)
            modificationChanged(true);
        return ResultOk;
    }
    return reload();
}

void TextDocument::resetSyntaxHighlighter(const std::function<SyntaxHighlighter *()> &creator)
{
    delete d->m_highlighter;
    d->m_highlighter = creator();
    d->m_highlighter->setParent(this);
    emit syntaxHighlighterChanged();
    d->m_highlighter->setDocument(this->document());
    d->m_highlighter->setFontSettings(globalFontSettings().data());
    d->m_highlighter->setMimeType(mimeType());
    d->m_highlighter->setIgnoreFolding(d->m_externalFoldingIndent);
}

SyntaxHighlighter *TextDocument::syntaxHighlighter() const
{
    return d->m_highlighter;
}

void TextDocument::cleanWhitespace(const QTextCursor &cursor)
{
    bool hasSelection = cursor.hasSelection();
    QTextCursor copyCursor = cursor;
    copyCursor.setVisualNavigation(false);
    copyCursor.beginEditBlock();

    cleanWhitespace(copyCursor, true, true);

    if (!hasSelection)
        ensureFinalNewLine(copyCursor);

    copyCursor.endEditBlock();
}

void TextDocument::cleanWhitespace(QTextCursor &cursor, bool inEntireDocument,
                                   bool cleanIndentation)
{
    auto documentLayout = qobject_cast<TextDocumentLayout*>(d->m_document.documentLayout());
    Q_ASSERT(cursor.visualNavigation() == false);

    QTextBlock block = d->m_document.findBlock(cursor.selectionStart());
    QTextBlock end;
    if (cursor.hasSelection())
        end = d->m_document.findBlock(cursor.selectionEnd()-1).next();

    QList<QTextBlock> blocks;
    while (block.isValid() && block != end) {
        if (inEntireDocument || block.revision() != documentLayout->lastSaveRevision) {
            blocks.append(block);
        }
        block = block.next();
    }
    if (blocks.isEmpty())
        return;

    const TabSettingsData currentTabSettings = tabSettings();
    const IndentationForBlock &indentations
        = d->m_indenter->indentationForBlocks(blocks, currentTabSettings);

    // "Skip clean whitespace for file types" exempts matching files (e.g.
    // Makefile) from all whitespace cleanup - both trailing-whitespace removal
    // and indentation rewriting. The latter matters for Makefiles, whose tab
    // indentation must be preserved (QTCREATORBUG-32894).
    const bool cleanFileWhitespace
        = d->m_storageSettings.removeTrailingWhitespace(filePath().fileName());
    for (const QTextBlock &block : std::as_const(blocks)) {
        QString blockText = block.text();

        if (cleanFileWhitespace)
            removeTrailingWhitespace(block);

        const int indent = indentations[block.blockNumber()];
        if (cleanFileWhitespace && cleanIndentation
                && !currentTabSettings.isIndentationClean(block, indent)) {
            cursor.setPosition(block.position());
            const int firstNonSpace = TabSettingsData::firstNonSpace(blockText);
            if (firstNonSpace == blockText.size()) {
                cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
                cursor.removeSelectedText();
            } else {
                // Under a Tabs-Only policy a leading indent made up solely of
                // tabs is already canonical; leave it untouched instead of
                // rewriting it to spaces (QTCREATORBUG-33670).
                const QString leading = blockText.left(firstNonSpace);
                if (currentTabSettings.m_tabPolicy == TabSettingsData::TabsOnlyTabPolicy
                    && !leading.contains(QLatin1Char(' '))) {
                    continue;
                }
                int column = currentTabSettings.columnAt(blockText, firstNonSpace);
                cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, firstNonSpace);
                cursor.insertText(currentTabSettings.indentationString(0, column, column - indent));
            }
        }
    }
}

void TextDocument::ensureFinalNewLine(QTextCursor& cursor)
{
    if (!d->m_storageSettings.m_addFinalNewLine)
        return;

    cursor.movePosition(QTextCursor::End, QTextCursor::MoveAnchor);
    bool emptyFile = !cursor.movePosition(QTextCursor::PreviousCharacter, QTextCursor::KeepAnchor);

    if (!emptyFile && cursor.selectedText().at(0) != QChar::ParagraphSeparator)
    {
        cursor.movePosition(QTextCursor::End, QTextCursor::MoveAnchor);
        cursor.insertText(QLatin1String("\n"));
    }
}

void TextDocument::modificationChanged(bool modified)
{
    if (d->m_modificationChangedGuard.isLocked())
        return;
    // we only want to update the block revisions when going back to the saved version,
    // e.g. with undo
    if (!modified)
        d->updateRevisions();
    emit changed();
}

void TextDocument::removeTrailingWhitespace(const QTextBlock &block)
{
    TabSettingsData::removeTrailingWhitespace(block);
}

void TextDocument::updateLayout() const
{
    auto documentLayout = qobject_cast<TextDocumentLayout*>(d->m_document.documentLayout());
    QTC_ASSERT(documentLayout, return);
    documentLayout->requestUpdate();
}

void TextDocument::scheduleUpdateLayout() const
{
    auto documentLayout = qobject_cast<TextDocumentLayout*>(d->m_document.documentLayout());
    QTC_ASSERT(documentLayout, return);
    d->m_markLeadingTexts.reset();
    documentLayout->scheduleUpdate();
}

TextMarks TextDocument::marks() const
{
    return d->m_marksCache;
}

bool TextDocument::addMark(TextMark *mark)
{
    if (mark->baseTextDocument())
        return false;
    QTC_ASSERT(mark->lineNumber() >= 1, return false);
    int blockNumber = mark->lineNumber() - 1;
    auto documentLayout = qobject_cast<TextDocumentLayout*>(d->m_document.documentLayout());
    QTC_ASSERT(documentLayout, return false);
    QTextBlock block = d->m_document.findBlockByNumber(blockNumber);

    if (block.isValid()) {
        TextBlockUserData *userData = TextBlockUserData::userData(block);
        userData->addMark(mark);
        d->m_marksCache.append(mark);
        d->m_markLeadingTexts.reset();
        mark->updateLineNumber(blockNumber + 1);
        QTC_CHECK(mark->lineNumber() == blockNumber + 1); // Checks that the base class is called
        mark->updateBlock(block);
        mark->setBaseTextDocument(this);
        if (!mark->isVisible())
            return true;
        // Update document layout
        // A leading text can make the editors widen their extra area.
        bool fullUpdate = !documentLayout->hasMarks || !mark->leadingText().isEmpty();
        documentLayout->hasMarks = true;
        if (!documentLayout->hasLocationMarker && mark->isLocationMarker()) {
            documentLayout->hasLocationMarker = true;
            fullUpdate = true;
        }
        if (fullUpdate)
            documentLayout->scheduleUpdate();
        else
            documentLayout->requestExtraAreaUpdate();
        return true;
    }
    return false;
}

TextMarks TextDocument::marksAt(int line) const
{
    QTC_ASSERT(line >= 1, return TextMarks());
    int blockNumber = line - 1;
    QTextBlock block = d->m_document.findBlockByNumber(blockNumber);

    if (block.isValid()) {
        if (TextBlockUserData *userData = TextBlockUserData::textUserData(block))
            return userData->marks();
    }
    return TextMarks();
}

/*!
    Returns the texts that visible marks show in front of their lines, one
    entry per line, which decide how much room the editors leave for them.

    \sa TextMark::setLeadingText()
*/
QStringList TextDocument::markLeadingTexts() const
{
    if (d->m_markLeadingTexts)
        return *d->m_markLeadingTexts;
    QMap<int, QStringList> byLine;
    for (const TextMark *mark : std::as_const(d->m_marksCache)) {
        if (mark->isVisible() && !mark->leadingText().isEmpty())
            byLine[mark->lineNumber()].append(mark->leadingText());
    }
    QStringList result;
    for (const QStringList &texts : std::as_const(byLine))
        result.append(texts.join(' '));
    d->m_markLeadingTexts = result;
    return result;
}

void TextDocument::removeMarkFromMarksCache(TextMark *mark)
{
    auto documentLayout = qobject_cast<TextDocumentLayout*>(d->m_document.documentLayout());
    QTC_ASSERT(documentLayout, return);
    d->m_marksCache.removeOne(mark);
    d->m_markLeadingTexts.reset();

    if (mark->isLocationMarker()) {
        documentLayout->hasLocationMarker = false;
        documentLayout->scheduleUpdate();
    }

    if (d->m_marksCache.isEmpty()) {
        documentLayout->hasMarks = false;
        documentLayout->scheduleUpdate();
        return;
    }

    if (!mark->isVisible())
        return;

    documentLayout->requestExtraAreaUpdate();
}

static QSet<Id> &hiddenMarksIds()
{
    static QSet<Id> ids;
    return ids;
}

void TextDocument::temporaryHideMarksAnnotation(const Utils::Id &category)
{
    hiddenMarksIds().insert(category);
    const QList<IDocument *> documents = DocumentModel::openedDocuments();
    for (auto document : documents) {
        if (auto textDocument = qobject_cast<TextDocument*>(document)) {
            const TextMarks marks = textDocument->marks();
            for (const auto mark : marks) {
                if (mark->category().id == category)
                    mark->updateMarker();
            }
        }
    }
}

void TextDocument::showMarksAnnotation(const Utils::Id &category)
{
    hiddenMarksIds().remove(category);
    const QList<IDocument *> documents = DocumentModel::openedDocuments();
    for (auto document : documents) {
        if (auto textDocument = qobject_cast<TextDocument*>(document)) {
            const TextMarks marks = textDocument->marks();
            for (const auto mark : marks) {
                if (mark->category().id == category)
                    mark->updateMarker();
            }
        }
    }
}

bool TextDocument::marksAnnotationHidden(const Utils::Id &category)
{
    return hiddenMarksIds().contains(category);
}

void TextDocument::removeMark(TextMark *mark)
{
    QTextBlock block = d->m_document.findBlockByNumber(mark->lineNumber() - 1);
    if (auto data = static_cast<TextBlockUserData *>(block.userData())) {
        if (!data->removeMark(mark))
            qDebug() << "Could not find mark" << mark << "on line" << mark->lineNumber();
    }

    removeMarkFromMarksCache(mark);
    emit markRemoved(mark);
    mark->setBaseTextDocument(nullptr);
    scheduleUpdateLayout();
}

void TextDocument::updateMark(TextMark *mark)
{
    QTextBlock block = d->m_document.findBlockByNumber(mark->lineNumber() - 1);
    if (block.isValid()) {
        TextBlockUserData *userData = TextBlockUserData::userData(block);
        // re-evaluate priority
        userData->removeMark(mark);
        userData->addMark(mark);
    }
    scheduleUpdateLayout();
}

void TextDocument::moveMark(TextMark *mark, int previousLine)
{
    QTextBlock block = d->m_document.findBlockByNumber(previousLine - 1);
    if (TextBlockUserData *data = TextBlockUserData::textUserData(block)) {
        if (!data->removeMark(mark))
            qDebug() << "Could not find mark" << mark << "on line" << previousLine;
    }
    removeMarkFromMarksCache(mark);
    mark->setBaseTextDocument(nullptr);
    addMark(mark);
}

} // namespace TextEditor
