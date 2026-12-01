// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "texteditor_global.h"

#include <utils/textutils.h>

#include <QList>
#include <QMap>
#include <QRectF>
#include <QString>
#include <QTextFormat>
#include <QTextLayout>

QT_BEGIN_NAMESPACE
class QFontMetricsF;
QT_END_NAMESPACE

namespace TextEditor {

class FontSettingsData;

class TEXTEDITOR_EXPORT InlayHint
{
public:
    enum class Kind { Other, Type, Parameter };

    Utils::Text::Position position;
    QString label;
    Kind kind = Kind::Other;
    QString tooltip;
    Qt::TextFormat tooltipFormat = Qt::PlainText;
    bool paddingLeft = false;
    bool paddingRight = false;

    friend bool operator==(const InlayHint &, const InlayHint &) = default;
};

using InlayHints = QList<InlayHint>;

class TEXTEDITOR_EXPORT InlayHintChip
{
public:
    qreal left = 0; // relative to the start of the gap the hints share
    qreal width = 0;
    InlayHint hint;
};

class TEXTEDITOR_EXPORT InlayHintChipRect
{
public:
    QRectF rect; // relative to the origin of the block's layout
    InlayHint hint;
};

TEXTEDITOR_EXPORT bool isInlayHintFormat(const QTextLayout::FormatRange &range);

TEXTEDITOR_EXPORT QString inlayHintDisplayLabel(const InlayHint &hint);

// The hints of a block keyed by the column they are shown at. Hints that cannot
// be shown - at column 0 or right after a tab - are left out.
TEXTEDITOR_EXPORT QMap<int, InlayHints> inlayHintsByColumn(
    const InlayHints &hints, const QString &blockText);
TEXTEDITOR_EXPORT QList<InlayHintChip> inlayHintChips(
    const InlayHints &hintsAtColumn, const QFontMetricsF &fontMetrics);
TEXTEDITOR_EXPORT qreal inlayHintWidth(
    const InlayHints &hintsAtColumn, const QFontMetricsF &fontMetrics);
TEXTEDITOR_EXPORT qreal inlayHintWidthAfterCursor(
    const InlayHints &hintsAtColumn, const QFontMetricsF &fontMetrics);
// Where the chips of a block's hints go in the laid out layout of the block.
TEXTEDITOR_EXPORT QList<InlayHintChipRect> inlayHintChipRects(
    const InlayHints &hints,
    const QString &blockText,
    const QTextLayout &layout,
    const QFontMetricsF &fontMetrics);
// The editor font with the inlay hint style applied. Both the room reserved in
// the document and the chips painted by the widgets are measured in it.
TEXTEDITOR_EXPORT QTextCharFormat inlayHintFormat(const FontSettingsData &fontSettings);

} // namespace TextEditor
