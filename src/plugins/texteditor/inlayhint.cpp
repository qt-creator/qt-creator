// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "inlayhint.h"

#include "fontsettings.h"
#include "texteditorconstants.h"

#include <utils/plaintextedit/texteditorlayout.h>
#include <utils/stylehelper.h>

#include <QFontMetricsF>

#include <algorithm>

namespace TextEditor {

bool isInlayHintFormat(const QTextLayout::FormatRange &range)
{
    return range.format.boolProperty(Utils::INLAY_HINT_FORMAT_PROPERTY_ID);
}

enum { MaxInlayHintLabelLength = 40 };

/*!
    The label of \a hint as it is shown in the editor: elided at the end when it
    is longer than MaxInlayHintLabelLength characters.
*/
QString inlayHintDisplayLabel(const InlayHint &hint)
{
    if (hint.label.size() <= MaxInlayHintLabelLength)
        return hint.label;
    qsizetype length = MaxInlayHintLabelLength - 1;
    if (hint.label.at(length - 1).isHighSurrogate())
        --length;
    return hint.label.left(length) + QChar(0x2026);
}

QMap<int, InlayHints> inlayHintsByColumn(const InlayHints &hints, const QString &blockText)
{
    QMap<int, InlayHints> result;
    for (const InlayHint &hint : hints) {
        const int column = hint.position.column;
        if (column <= 0 || column > blockText.size() || blockText.at(column - 1) == '\t')
            continue;
        result[column].append(hint);
    }
    return result;
}

QList<InlayHintChip> inlayHintChips(
    const InlayHints &hintsAtColumn, const QFontMetricsF &fontMetrics)
{
    const qreal padding = fontMetrics.horizontalAdvance(' ');
    QList<InlayHintChip> chips;
    qreal x = 0;
    for (const InlayHint &hint : hintsAtColumn) {
        if (hint.paddingLeft)
            x += padding;
        InlayHintChip chip;
        chip.left = x;
        chip.width = fontMetrics.horizontalAdvance(inlayHintDisplayLabel(hint))
                     + 2 * Utils::StyleHelper::SpacingTokens::PaddingHXxs;
        chip.hint = hint;
        chips.append(chip);
        x += chip.width;
        if (hint.paddingRight)
            x += padding;
    }
    return chips;
}

qreal inlayHintWidth(const InlayHints &hintsAtColumn, const QFontMetricsF &fontMetrics)
{
    const QList<InlayHintChip> chips = inlayHintChips(hintsAtColumn, fontMetrics);
    if (chips.isEmpty())
        return 0;
    const InlayHintChip &last = chips.last();
    qreal width = last.left + last.width;
    if (last.hint.paddingRight)
        width += fontMetrics.horizontalAdvance(' ');
    return width;
}

/*!
    The width of the hints at a column that a cursor at that column is drawn in
    front of: the hints from the first one that moves behind a letter typed
    there. Parameter hints stay in front of their argument, so a cursor at a
    parameter hint is drawn behind it.
*/
qreal inlayHintWidthAfterCursor(const InlayHints &hintsAtColumn, const QFontMetricsF &fontMetrics)
{
    const QList<InlayHintChip> chips = inlayHintChips(hintsAtColumn, fontMetrics);
    const auto firstMoving = std::find_if(chips.cbegin(), chips.cend(), [](const InlayHintChip &chip) {
        return chip.hint.kind != InlayHint::Kind::Parameter;
    });
    if (firstMoving == chips.cend())
        return 0;
    qreal left = firstMoving->left;
    if (firstMoving->hint.paddingLeft)
        left -= fontMetrics.horizontalAdvance(' ');
    return inlayHintWidth(hintsAtColumn, fontMetrics) - left;
}

QList<InlayHintChipRect> inlayHintChipRects(
    const InlayHints &hints,
    const QString &blockText,
    const QTextLayout &layout,
    const QFontMetricsF &fontMetrics)
{
    QList<InlayHintChipRect> chipRects;
    const QMap<int, InlayHints> hintsByColumn = inlayHintsByColumn(hints, blockText);
    for (auto it = hintsByColumn.cbegin(), end = hintsByColumn.cend(); it != end; ++it) {
        // The room is the letter spacing on the preceding character, which ends the
        // previous line where the line wraps at the hint.
        const QTextLine line = layout.lineForTextPosition(it.key() - 1);
        if (!line.isValid())
            continue;
        const qreal gapLeft = line.cursorToX(it.key()) - inlayHintWidth(it.value(), fontMetrics);
        for (const InlayHintChip &chip : inlayHintChips(it.value(), fontMetrics)) {
            chipRects.append(
                {QRectF(gapLeft + chip.left, line.y(), chip.width, line.height()), chip.hint});
        }
    }
    return chipRects;
}

QTextCharFormat inlayHintFormat(const FontSettingsData &fontSettings)
{
    return fontSettings.toTextCharFormat(TextStyles{C_TEXT, {C_INLAY_TEXT}});
}

} // namespace TextEditor
