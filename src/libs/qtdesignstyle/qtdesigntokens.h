// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "qtdesignstyle_global.h"

#include <QColor>
#include <QFont>
#include <QPen>

QT_BEGIN_NAMESPACE
class QByteArray;
class QPainter;
class QPalette;
class QRectF;
QT_END_NAMESPACE

namespace QtDesign {

// The color tokens of the Qt Design System.
enum class Token {
    Basic_Black,
    Basic_White,
    Basic_Inverted,
    Accent_Default,
    Accent_Muted,
    Accent_Subtle,
    Background_Default,
    Background_Muted,
    Background_Subtle,
    Foreground_Default,
    Foreground_Muted,
    Foreground_Subtle,
    Text_Default,
    Text_Muted,
    Text_Subtle,
    Text_Accent,
    Text_On_Accent,
    Stroke_Strong,
    Stroke_Muted,
    Stroke_Subtle,
    Notification_Alert_Default,
    Notification_Alert_Muted,
    Notification_Alert_Subtle,
    Notification_Neutral_Default,
    Notification_Neutral_Muted,
    Notification_Neutral_Subtle,
    Notification_Danger_Default,
    Notification_Danger_Muted,
    Notification_Danger_Subtle,
    Notification_Success_Default,
    Notification_Success_Muted,
    Notification_Success_Subtle,
    Gradient01_Start,
    Gradient01_End,
    Gradient02_Start,
    Gradient02_End,
};

// The integer tokens can be changed with loadTokens(). The paddings and gaps
// follow the spacing primitives unless a token file sets them.
namespace SpacingTokens {
QTDESIGNSTYLE_EXPORT extern int PrimitiveXxs;
QTDESIGNSTYLE_EXPORT extern int PrimitiveXs;
QTDESIGNSTYLE_EXPORT extern int PrimitiveS;
QTDESIGNSTYLE_EXPORT extern int PrimitiveM;
QTDESIGNSTYLE_EXPORT extern int PrimitiveL;
QTDESIGNSTYLE_EXPORT extern int PrimitiveXl;
QTDESIGNSTYLE_EXPORT extern int PrimitiveXxl;

QTDESIGNSTYLE_EXPORT extern int PaddingVXxs;
QTDESIGNSTYLE_EXPORT extern int PaddingVXs;
QTDESIGNSTYLE_EXPORT extern int PaddingVS;
QTDESIGNSTYLE_EXPORT extern int PaddingVM;
QTDESIGNSTYLE_EXPORT extern int PaddingVL;
QTDESIGNSTYLE_EXPORT extern int PaddingVXl;
QTDESIGNSTYLE_EXPORT extern int PaddingVXxl;

QTDESIGNSTYLE_EXPORT extern int PaddingHXxs;
QTDESIGNSTYLE_EXPORT extern int PaddingHXs;
QTDESIGNSTYLE_EXPORT extern int PaddingHS;
QTDESIGNSTYLE_EXPORT extern int PaddingHM;
QTDESIGNSTYLE_EXPORT extern int PaddingHL;
QTDESIGNSTYLE_EXPORT extern int PaddingHXl;
QTDESIGNSTYLE_EXPORT extern int PaddingHXxl;

QTDESIGNSTYLE_EXPORT extern int GapVXxs;
QTDESIGNSTYLE_EXPORT extern int GapVXs;
QTDESIGNSTYLE_EXPORT extern int GapVS;
QTDESIGNSTYLE_EXPORT extern int GapVM;
QTDESIGNSTYLE_EXPORT extern int GapVL;
QTDESIGNSTYLE_EXPORT extern int GapVXl;
QTDESIGNSTYLE_EXPORT extern int GapVXxl;

QTDESIGNSTYLE_EXPORT extern int GapHXxs;
QTDESIGNSTYLE_EXPORT extern int GapHXs;
QTDESIGNSTYLE_EXPORT extern int GapHS;
QTDESIGNSTYLE_EXPORT extern int GapHM;
QTDESIGNSTYLE_EXPORT extern int GapHL;
QTDESIGNSTYLE_EXPORT extern int GapHXl;
QTDESIGNSTYLE_EXPORT extern int GapHXxl;

QTDESIGNSTYLE_EXPORT extern int RadiusS;
QTDESIGNSTYLE_EXPORT extern int RadiusM;
QTDESIGNSTYLE_EXPORT extern int RadiusL;
} // namespace SpacingTokens

namespace SizeTokens {
QTDESIGNSTYLE_EXPORT extern int IconSize;
QTDESIGNSTYLE_EXPORT extern int StrokeWidth;
QTDESIGNSTYLE_EXPORT extern int FocusWidth;
QTDESIGNSTYLE_EXPORT extern int HighlightThickness;
QTDESIGNSTYLE_EXPORT extern int ScrollBarInset;
QTDESIGNSTYLE_EXPORT extern int TabMinWidth;
QTDESIGNSTYLE_EXPORT extern int SmallTabMinWidth;
} // namespace SizeTokens

// The text styles of the Qt Design System.
enum UiElement {
    UiElementH1,
    UiElementH2,
    UiElementH3,
    UiElementH4,
    UiElementH5,
    UiElementH6,
    UiElementH6Capital,
    UiElementBody1,
    UiElementBody2,
    UiElementButtonMedium,
    UiElementButtonSmall,
    UiElementLabelMedium,
    UiElementLabelMediumDefault,
    UiElementLabelSmall,
    UiElementCaptionStrong,
    UiElementCaption,
    UiElementIconStandard,
    UiElementIconActive,
};

constexpr int UiElementCount = UiElementIconActive + 1;

class QTDESIGNSTYLE_EXPORT TextFormat
{
public:
    QColor color() const;
    QFont font() const;
    int lineHeight() const;

    const Token token;
    const UiElement uiElement;
};

QTDESIGNSTYLE_EXPORT bool isDarkScheme();
QTDESIGNSTYLE_EXPORT void setColorSchemeOverride(Qt::ColorScheme scheme);
QTDESIGNSTYLE_EXPORT Qt::ColorScheme colorSchemeOverride();

QTDESIGNSTYLE_EXPORT QColor tokenColor(Token token);
QTDESIGNSTYLE_EXPORT QPalette tokenPalette();

QTDESIGNSTYLE_EXPORT bool loadTokens(const QString &fileName, QString *errorMessage = nullptr);
QTDESIGNSTYLE_EXPORT QByteArray tokensToJson();
QTDESIGNSTYLE_EXPORT QByteArray tokensSchema();

QTDESIGNSTYLE_EXPORT QFont uiFont(UiElement element);
QTDESIGNSTYLE_EXPORT QString uiElementName(UiElement element);
QTDESIGNSTYLE_EXPORT int uiFontLineHeight(UiElement element);

QTDESIGNSTYLE_EXPORT QSize iconSize();

QTDESIGNSTYLE_EXPORT void drawCardBg(QPainter *painter, const QRectF &rect, const QBrush &fill,
                                     const QPen &pen = QPen(Qt::NoPen),
                                     qreal rounding = SpacingTokens::RadiusS);

} // namespace QtDesign
