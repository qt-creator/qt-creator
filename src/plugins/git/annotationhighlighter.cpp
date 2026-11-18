// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "annotationhighlighter.h"

#include "gitsettings.h"

#include <texteditor/highlighterhelper.h>
#include <texteditor/textdocumentlayout.h>

#include <KSyntaxHighlighting/Format>
#include <KSyntaxHighlighting/State>

using namespace TextEditor;

namespace Git::Internal {

GitAnnotationHighlighter::GitAnnotationHighlighter(const VcsBase::Annotation &annotation,
                                                   const Utils::FilePath &source,
                                                   const QList<int> &sourceColumns)
    : VcsBase::BaseAnnotationHighlighter(annotation)
    , m_sourceColumns(sourceColumns)
{
    const auto definitions = HighlighterHelper::definitionsForFileName(source);
    if (!definitions.isEmpty())
        setDefinition(definitions.first());
    connect(&settings().blameSyntaxHighlighting, &Utils::BaseAspect::changed,
            this, &GitAnnotationHighlighter::scheduleRehighlight);
}

void GitAnnotationHighlighter::setSourceColumns(const QList<int> &columns)
{
    m_sourceColumns = columns;
}

QString GitAnnotationHighlighter::changeNumber(const QString &block) const
{
    const qsizetype pos = block.indexOf(' ', 4);
    return pos > 1 ? block.left(pos) : QString();
}

void GitAnnotationHighlighter::highlightBlock(const QString &text)
{
    const QTextBlock block = currentBlock();
    m_sourceColumn = m_sourceColumns.value(block.blockNumber());
    KSyntaxHighlighting::State state;
    if (settings().blameSyntaxHighlighting() && definition().isValid()
        && m_sourceColumn > 0 && m_sourceColumn <= text.size()) {
        highlightAnnotation(text, m_sourceColumn);
        state = highlightLine(QStringView(text).mid(m_sourceColumn),
                              TextBlockUserData::syntaxState(block.previous()));
        formatSpaces(text, m_sourceColumn, text.size() - m_sourceColumn);
    } else {
        highlightAnnotation(text, text.size());
    }

    if (TextBlockUserData::syntaxState(block) != state) {
        TextBlockUserData::setSyntaxState(block, state);
        setCurrentBlockState(currentBlockState() ^ 1);
    }
}

void GitAnnotationHighlighter::applyFormat(int offset, int length,
                                          const KSyntaxHighlighting::Format &format)
{
    const TextStyle style = HighlighterHelper::categoryForKateStyle(format.textStyle());
    setFormat(m_sourceColumn + offset, length,
              HighlighterHelper::applyKateFormat(format, formatForCategory(style)));
}

} // namespace Git::Internal
