// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "qtdesigntokens.h"

#include <QStyle>

QT_BEGIN_NAMESPACE
class QIcon;
class QMargins;
class QPainter;
class QPixmap;
class QRect;
class QRectF;
class QStyleOptionTab;
QT_END_NAMESPACE

namespace QtDesign {

enum class ButtonKind {
    Primary,
    Secondary,
    Tertiary,
    Ghost,
    List,
    Link,
    Tag,
};

enum class ArrowDirection { Up, Down };

void drawFocusRect(QPainter *painter, const QRect &rect);
void drawFieldBackground(QPainter *painter, const QRectF &rect, QStyle::State state,
                         bool fillOnHover = true);
void drawButtonBackground(QPainter *painter, const QRect &rect, ButtonKind kind,
                          QStyle::State state);
void drawCheckBoxIndicator(QPainter *painter, const QRect &rect, QStyle::State state);
void drawRadioButtonIndicator(QPainter *painter, const QRectF &rect, QStyle::State state);
void drawProgressTrack(QPainter *painter, const QRect &trackRect, qreal progress,
                       Token fillColor, Token backgroundColor, bool enabled,
                       bool reverse = false);
void drawBusyProgressTrack(QPainter *painter, const QRect &trackRect, qreal phase,
                           Token fillColor, Token backgroundColor, bool enabled,
                           bool reverse = false);
QMargins tabMargins(const QStyleOptionTab *tab, int before, int after);
void drawTabShape(QPainter *painter, const QStyleOptionTab *option, bool hovered);
void drawFilledTabShape(QPainter *painter, const QRect &rect, QStyle::State state);
void drawTabBarBase(QPainter *painter, const QRect &rect, QStyle::State state);
QPixmap arrowPixmap(ArrowDirection direction, QStyle::State state);
QIcon closeIcon();
QIcon tintedIcon(const QString &id, Token color, Qt::Orientations flips = {},
                 const QString &onId = {});

} // namespace QtDesign
