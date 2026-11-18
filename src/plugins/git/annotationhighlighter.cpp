// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "annotationhighlighter.h"

#include "gitsettings.h"

#include <texteditor/fontsettings.h>
#include <texteditor/highlighterhelper.h>
#include <texteditor/textdocumentlayout.h>

#include <utils/stylehelper.h>
#include <utils/theme/theme.h>

#include <KSyntaxHighlighting/Format>
#include <KSyntaxHighlighting/State>

#include <QTextCharFormat>

using namespace TextEditor;

namespace Git::Internal {

GitAnnotationHighlighter::GitAnnotationHighlighter(const VcsBase::Annotation &annotation,
                                                   const Utils::FilePath &source,
                                                   const QList<int> &sourceColumns,
                                                   const QList<qint64> &dates)
    : VcsBase::BaseAnnotationHighlighter(annotation)
    , m_sourceColumns(sourceColumns)
{
    const auto definitions = HighlighterHelper::definitionsForFileName(source);
    if (!definitions.isEmpty())
        setDefinition(definitions.first());
    connect(&settings().blameSyntaxHighlighting, &Utils::BaseAspect::changed,
            this, &GitAnnotationHighlighter::scheduleRehighlight);
    setFontSettings(fontSettings());
    setBlameInfo(sourceColumns, dates);
}

void GitAnnotationHighlighter::setBlameInfo(const QList<int> &sourceColumns,
                                            const QList<qint64> &dates)
{
    m_sourceColumns = sourceColumns;
    m_dates = dates;
    m_ageColors.clear();
    m_oldestDate = -1;
    m_newestDate = -1;
    for (qint64 date : m_dates) {
        if (date < 0)
            continue;
        if (m_oldestDate < 0 || date < m_oldestDate)
            m_oldestDate = date;
        if (date > m_newestDate)
            m_newestDate = date;
    }
    scheduleRehighlight();
}

void GitAnnotationHighlighter::setFontSettings(const FontSettingsData &settings)
{
    BaseAnnotationHighlighter::setFontSettings(settings);
    const QColor background = settings.toTextCharFormat(C_TEXT).background().color();
    m_backgroundLuminance = Utils::StyleHelper::luminance(background) + 0.05;
    m_ageColors.clear();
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
    const bool highlightSyntax = settings().blameSyntaxHighlighting() && definition().isValid()
                                 && m_sourceColumn > 0 && m_sourceColumn <= text.size();
    const int annotationLength = highlightSyntax ? m_sourceColumn : text.size();
    const qint64 date = m_dates.value(block.blockNumber(), -1);
    auto colorIt = m_ageColors.constFind(date);
    if (colorIt == m_ageColors.cend())
        colorIt = m_ageColors.insert(date, colorForDate(date));
    const QColor color = colorIt.value();
    if (color.isValid()) {
        QTextCharFormat format;
        format.setForeground(color);
        setFormatWithSpaces(text, 0, annotationLength, format);
    } else {
        highlightAnnotation(text, annotationLength);
    }

    if (highlightSyntax) {
        state = highlightLine(QStringView(text).mid(m_sourceColumn),
                              TextBlockUserData::syntaxState(block.previous()));
        formatSpaces(text, m_sourceColumn, text.size() - m_sourceColumn);
    }

    if (TextBlockUserData::syntaxState(block) != state) {
        TextBlockUserData::setSyntaxState(block, state);
        setCurrentBlockState(currentBlockState() ^ 1);
    }
}

QColor GitAnnotationHighlighter::colorForDate(qint64 date) const
{
    if (date < 0 || m_oldestDate < 0 || m_newestDate < 0)
        return {};

    const QColor oldest = Utils::creatorColor(Utils::Theme::IconsInfoColor);
    const QColor newest = Utils::creatorColor(Utils::Theme::TextColorError);
    const qreal ratio = m_oldestDate == m_newestDate
                            ? 0.5
                            : qreal(date - m_oldestDate) / qreal(m_newestDate - m_oldestDate);
    const auto mix = [](const QColor &from, const QColor &to, qreal amount) {
        return QColor(qRound(from.red() + amount * (to.red() - from.red())),
                      qRound(from.green() + amount * (to.green() - from.green())),
                      qRound(from.blue() + amount * (to.blue() - from.blue())));
    };
    const QColor color = mix(oldest, newest, ratio);
    const double backgroundLuminance = m_backgroundLuminance;
    const auto readable = [backgroundLuminance](const QColor &candidate) {
        const double foregroundLuminance = Utils::StyleHelper::luminance(candidate) + 0.05;
        return qMax(foregroundLuminance / backgroundLuminance,
                    backgroundLuminance / foregroundLuminance) >= 4.5;
    };
    if (readable(color))
        return color;

    const QColor target = backgroundLuminance * backgroundLuminance < 1.05 * 0.05
                              ? Qt::white : Qt::black;
    qreal low = 0;
    qreal high = 1;
    for (int i = 0; i < 8; ++i) {
        const qreal middle = (low + high) / 2;
        if (readable(mix(color, target, middle)))
            high = middle;
        else
            low = middle;
    }
    return mix(color, target, high);
}

void GitAnnotationHighlighter::applyFormat(int offset, int length,
                                          const KSyntaxHighlighting::Format &format)
{
    const TextStyle style = HighlighterHelper::categoryForKateStyle(format.textStyle());
    setFormat(m_sourceColumn + offset, length,
              HighlighterHelper::applyKateFormat(format, formatForCategory(style)));
}

} // namespace Git::Internal
