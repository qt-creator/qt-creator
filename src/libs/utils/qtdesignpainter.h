// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "theme/theme.h"

#include <QStyle>

QT_BEGIN_NAMESPACE
class QPainter;
class QPixmap;
class QRect;
class QRectF;
class QStyleOptionTab;
class QWidget;
QT_END_NAMESPACE

namespace Utils::Internal::QtDesign {

enum class ButtonKind {
    Primary,
    Secondary,
    Tertiary,
    Ghost,
    List,
    Link,
    Tag,
};

enum FocusStyleFlag {
    FocusDefault = 0,   // Thin, accent color on macOS
    FocusStrong = 1,    // Thick
    FocusThemeColor = 2 // Theme color on macOS too
};
Q_DECLARE_FLAGS(FocusStyle, FocusStyleFlag)

enum class ArrowDirection { Up, Down };

constexpr QSize indicatorSize(16, 16);
constexpr qreal disabledIconOpacity = 0.3;

QStyle::State widgetState(const QWidget *widget);

void drawFocusRect(QPainter *painter, const QRect &rect, FocusStyle style = FocusDefault);
void drawFieldBackground(QPainter *painter, const QRectF &rect, QStyle::State state);
void drawButtonBackground(QPainter *painter, const QRect &rect, ButtonKind kind,
                          QStyle::State state);
void drawCheckBoxIndicator(QPainter *painter, const QRect &rect, QStyle::State state);
void drawRadioButtonIndicator(QPainter *painter, const QRectF &rect, QStyle::State state);
void drawProgressTrack(QPainter *painter, const QRect &trackRect, qreal progress,
                       Theme::Color fillColor, Theme::Color backgroundColor, bool enabled,
                       bool reverse = false);
void drawTabShape(QPainter *painter, const QStyleOptionTab *option, bool hovered);
void drawTabBarBase(QPainter *painter, const QRect &rect, QStyle::State state);
Theme::Color tabTextColor(QStyle::State state);
QPixmap arrowPixmap(ArrowDirection direction, QStyle::State state);

} // namespace Utils::Internal::QtDesign

Q_DECLARE_OPERATORS_FOR_FLAGS(Utils::Internal::QtDesign::FocusStyle)
