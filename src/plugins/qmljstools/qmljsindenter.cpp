// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qmljsindenter.h"

#include <qmljstools/qmljsqtstylecodeformatter.h>
#include <texteditor/tabsettings.h>

#include <QTextDocument>
#include <QTextBlock>

using namespace TextEditor;

namespace QmlJSEditor {
namespace Internal {

class QmlJsIndenter final : public TextEditor::TextIndenter
{
public:
    explicit QmlJsIndenter(QTextDocument *doc)
        : TextEditor::TextIndenter(doc)
    {
        setElectricCharacters("{}]:");
    }

    void indentBlock(const QTextBlock &block,
                     const QChar &typedChar,
                     const TextEditor::TabSettingsData &tabSettings,
                     int cursorPositionInEditor = -1) final;
    void invalidateCache() final;

    int indentFor(const QTextBlock &block,
                  const TextEditor::TabSettingsData &tabSettings,
                  int cursorPositionInEditor = -1) final;
    TextEditor::IndentationForBlock indentationForBlocks(const QVector<QTextBlock> &blocks,
                                                         const TextEditor::TabSettingsData &tabSettings,
                                                         int cursorPositionInEditor = -1) final;
};

void QmlJsIndenter::indentBlock(const QTextBlock &block,
                           const QChar &typedChar,
                           const TextEditor::TabSettingsData &tabSettings,
                           int /*cursorPositionInEditor*/)
{
    QmlJSTools::CreatorCodeFormatter codeFormatter(tabSettings);
    codeFormatter.updateStateUntil(block);

    int indent;
    int padding;
    codeFormatter.indentFor(block, &indent, &padding);
    if (indent == -1)
        return;

    if (isElectricCharacter(typedChar)) {
        // only reindent the current line when typing electric characters if the
        // indent is the same it would be if the line were empty
        int newlineIndent;
        int newlinePadding;
        codeFormatter.indentForNewLineAfter(block.previous(), &newlineIndent, &newlinePadding);
        if (tabSettings.m_continuationAlignBehavior != TabSettingsData::NoContinuationAlign)
            newlineIndent += newlinePadding;
        if (tabSettings.indentationColumn(block.text()) != newlineIndent)
            return;
    }

    tabSettings.indentLine(block, indent + padding, padding);
}

void QmlJsIndenter::invalidateCache()
{
    QmlJSTools::CreatorCodeFormatter codeFormatter;
    codeFormatter.invalidateCache(m_doc);
}

int QmlJsIndenter::indentFor(const QTextBlock &block,
                        const TextEditor::TabSettingsData &tabSettings,
                        int /*cursorPositionInEditor*/)
{
    QmlJSTools::CreatorCodeFormatter codeFormatter(tabSettings);
    codeFormatter.updateStateUntil(block);
    int indent;
    int padding;
    codeFormatter.indentFor(block, &indent, &padding);
    return indent;
}

TextEditor::IndentationForBlock QmlJsIndenter::indentationForBlocks(
    const QVector<QTextBlock> &blocks,
    const TextEditor::TabSettingsData &tabSettings,
    int /*cursorPositionInEditor*/)
{
    QmlJSTools::CreatorCodeFormatter codeFormatter(tabSettings);

    codeFormatter.updateStateUntil(blocks.last());

    TextEditor::IndentationForBlock ret;
    for (const QTextBlock &block : blocks) {
        int indent;
        int padding;
        codeFormatter.indentFor(block, &indent, &padding);
        ret.insert(block.blockNumber(), indent);
    }
    return ret;
}

} // Internal

TextEditor::TextIndenter *createQmlJsIndenter(QTextDocument *doc)
{
    return new Internal::QmlJsIndenter(doc);
}

void indentQmlJs(QTextDocument *doc, int startLine, int endLine, const TextEditor::TabSettingsData &tabSettings)
{
    if (startLine <= 0)
        return;

    QTextCursor tc(doc);

    tc.beginEditBlock();
    for (int i = startLine; i <= endLine; i++) {
        // FIXME: block.next() should be faster.
        QTextBlock block = doc->findBlockByNumber(i);
        if (block.isValid()) {
            Internal::QmlJsIndenter indenter(doc);
            indenter.indentBlock(block, QChar::Null, tabSettings);
        }
    }
    tc.endEditBlock();
}

} // QmlJsEditor
