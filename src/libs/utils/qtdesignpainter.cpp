// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtdesignpainter.h"

#include "hostosinfo.h"
#include "icon.h"
#include "stylehelper.h"

#include <QAbstractButton>
#include <QGuiApplication>
#include <QHash>
#include <QPainter>
#include <QPixmap>
#include <QStyleOptionTab>

namespace Utils::Internal::QtDesign {

using namespace StyleHelper::SpacingTokens;

static constexpr int focusRectWidth = 1;
static constexpr int strongFocusRectWidth = 2;

QStyle::State widgetState(const QWidget *widget)
{
    QStyle::State state = QStyle::State_None;
    if (widget->isEnabled())
        state |= QStyle::State_Enabled;
    if (widget->underMouse())
        state |= QStyle::State_MouseOver;
    if (widget->hasFocus())
        state |= QStyle::State_HasFocus;
    if (auto button = qobject_cast<const QAbstractButton *>(widget)) {
        if (button->isDown())
            state |= QStyle::State_Sunken;
        if (button->isChecked())
            state |= QStyle::State_On;
    }
    return state;
}

void drawFocusRect(QPainter *painter, const QRect &rect, FocusStyle style)
{
    const bool useAccent = HostOsInfo::isMacHost() && !(style & FocusThemeColor);
    const QBrush color = useAccent ? creatorTheme()->palette().accent()
                                   : QBrush(creatorColor(Theme::Token_Stroke_Strong));
    const int width = style & FocusStrong ? strongFocusRectWidth : focusRectWidth;
    StyleHelper::drawCardBg(painter, rect, Qt::NoBrush, QPen(color, width));
}

void drawFieldBackground(QPainter *painter, const QRectF &rect, QStyle::State state)
{
    const bool enabled = state & QStyle::State_Enabled;
    const bool hovered = state & QStyle::State_MouseOver;
    const QBrush fill(creatorColor(hovered && enabled ? Theme::Token_Foreground_Subtle
                                                      : Theme::Token_Background_Muted));
    const Theme::Color stroke = enabled ? (hovered ? Theme::Token_Stroke_Muted
                                                   : Theme::Token_Stroke_Subtle)
                                        : Theme::Token_Foreground_Subtle;
    StyleHelper::drawCardBg(painter, rect, fill, QPen(creatorColor(stroke)));
    if (state & QStyle::State_HasFocus)
        drawFocusRect(painter, rect.toRect());
}

void drawButtonBackground(QPainter *painter, const QRect &rect, ButtonKind kind,
                          QStyle::State state)
{
    const bool enabled = state & QStyle::State_Enabled;
    const bool hovered = state & QStyle::State_MouseOver;
    const bool down = state & QStyle::State_Sunken;
    const bool checked = state & QStyle::State_On;

    switch (kind) {
    case ButtonKind::Primary: {
        const Theme::Color color = enabled ? (down ? Theme::Token_Accent_Subtle
                                                   : (hovered ? Theme::Token_Accent_Muted
                                                              : Theme::Token_Accent_Default))
                                           : Theme::Token_Foreground_Subtle;
        StyleHelper::drawCardBg(painter, rect, creatorColor(color));
        break;
    }
    case ButtonKind::Secondary: {
        const Theme::Color outlineColor = enabled ? Theme::Token_Stroke_Strong
                                                  : Theme::Token_Stroke_Subtle;
        const QPen outline(creatorColor(outlineColor), hovered ? 2.0 : 1.0);
        const QBrush fill = down ? creatorColor(Theme::Token_Foreground_Subtle)
                                 : QBrush(Qt::NoBrush);
        StyleHelper::drawCardBg(painter, rect, fill, outline);
        break;
    }
    case ButtonKind::Ghost:
        if (!hovered && !down)
            break;
        [[fallthrough]];
    case ButtonKind::Tertiary: {
        const Theme::Color color = enabled ? (down ? Theme::Token_Foreground_Default
                                                   : (hovered ? Theme::Token_Foreground_Muted
                                                              : Theme::Token_Foreground_Subtle))
                                           : Theme::Token_Foreground_Subtle;
        StyleHelper::drawCardBg(painter, rect, creatorColor(color));
        break;
    }
    case ButtonKind::List:
        if (hovered || down || checked) {
            const QBrush fill(creatorColor(checked ? Theme::Token_Foreground_Muted
                                                   : Theme::Token_Foreground_Subtle));
            StyleHelper::drawCardBg(painter, rect, fill);
        }
        break;
    case ButtonKind::Link:
        break;
    case ButtonKind::Tag: {
        const bool filled = hovered || down || checked;
        const QBrush fill(filled ? creatorColor(Theme::Token_Foreground_Subtle)
                                 : QBrush(Qt::NoBrush));
        const QPen outline(hovered ? QPen(Qt::NoPen) : creatorColor(Theme::Token_Stroke_Subtle));
        StyleHelper::drawCardBg(painter, rect, fill, outline);
        break;
    }
    }
}

static QBrush indicatorFill(QStyle::State state, bool on)
{
    const bool enabled = state & QStyle::State_Enabled;
    const bool down = state & QStyle::State_Sunken;
    const bool hovered = state & QStyle::State_MouseOver;
    if (on && enabled) {
        return creatorColor(down ? Theme::Token_Accent_Subtle
                                 : hovered ? Theme::Token_Accent_Muted
                                           : Theme::Token_Accent_Default);
    }
    return creatorColor(enabled && down ? Theme::Token_Foreground_Muted
                                        : Theme::Token_Foreground_Subtle);
}

static QPen indicatorOutline(QStyle::State state, bool on)
{
    const bool enabled = state & QStyle::State_Enabled;
    if (on && enabled)
        return Qt::NoPen;
    const bool hovered = state & QStyle::State_MouseOver;
    return QPen(creatorColor(hovered && enabled ? Theme::Token_Stroke_Muted
                                                : Theme::Token_Stroke_Subtle));
}

static QColor indicatorMarkColor(QStyle::State state)
{
    return creatorColor(state & QStyle::State_Enabled ? Theme::Token_Text_On_Accent
                                                      : Theme::Token_Text_Subtle);
}

void drawCheckBoxIndicator(QPainter *painter, const QRect &rect, QStyle::State state)
{
    const bool checked = state & QStyle::State_On;
    const bool partially = state & QStyle::State_NoChange;
    const bool enabled = state & QStyle::State_Enabled;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    StyleHelper::drawCardBg(painter, rect, indicatorFill(state, checked),
                            indicatorOutline(state, checked), RadiusS);
    if (checked || partially) {
        const qreal glyphScale = qreal(rect.height()) / indicatorSize.height();
        const QColor markColor = checked || !enabled ? indicatorMarkColor(state)
                                                     : creatorColor(Theme::Token_Text_Default);
        QPen pen(markColor, 2 * glyphScale);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        painter->setPen(pen);
        painter->setBrush(Qt::NoBrush);
        const QPointF topLeft = rect.topLeft();
        if (checked) {
            const QPointF check[] = {topLeft + QPointF(4, 8.5) * glyphScale,
                                     topLeft + QPointF(6.75, 11.25) * glyphScale,
                                     topLeft + QPointF(12, 5) * glyphScale};
            painter->drawPolyline(check, 3);
        } else {
            painter->drawLine(topLeft + QPointF(4, 8) * glyphScale,
                              topLeft + QPointF(12, 8) * glyphScale);
        }
    }
    painter->restore();
}

void drawRadioButtonIndicator(QPainter *painter, const QRectF &rect, QStyle::State state)
{
    const bool on = state & QStyle::State_On;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    const QPen outline = indicatorOutline(state, on);
    painter->setPen(outline);
    painter->setBrush(indicatorFill(state, on));
    // A pen strokes centered on the path, so the outline needs half of its
    // width to stay inside the rectangle.
    const qreal inset = outline.style() == Qt::NoPen ? 0. : outline.widthF() / 2.;
    painter->drawEllipse(rect.adjusted(inset, inset, -inset, -inset));
    if (on) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(indicatorMarkColor(state));
        const qreal radius = rect.width() / 4.;
        painter->drawEllipse(rect.center(), radius, radius);
    }
    painter->restore();
}

void drawProgressTrack(QPainter *painter, const QRect &trackRect, qreal progress,
                       Theme::Color fillColor, Theme::Color backgroundColor, bool enabled,
                       bool reverse)
{
    const int rounding = trackRect.height() / 2;
    StyleHelper::drawCardBg(painter, trackRect, creatorColor(backgroundColor), Qt::NoPen,
                            rounding);
    if (progress <= 0)
        return;
    const int fillWidth = qMax(qRound(qMin(progress, 1.0) * trackRect.width()),
                               trackRect.height());
    const int fillX = reverse ? trackRect.right() + 1 - fillWidth : trackRect.x();
    const QRect fillR(fillX, trackRect.y(), fillWidth, trackRect.height());
    const QBrush fill = creatorColor(enabled ? fillColor : Theme::Token_Foreground_Default);
    StyleHelper::drawCardBg(painter, fillR, fill, Qt::NoPen, rounding);
}

void drawTabShape(QPainter *painter, const QStyleOptionTab *option, bool hovered)
{
    const bool selected = option->state & QStyle::State_Selected;
    const bool enabled = option->state & QStyle::State_Enabled;
    hovered = hovered && !selected;
    const int paddingL = option->position == QStyleOptionTab::Beginning ? 0 : PaddingHXxs;
    const int paddingR = option->position == QStyleOptionTab::End ? 0 : PaddingHXxs;
    const QRect shapeR = option->rect.adjusted(paddingL, 0, -paddingR, 0);
    if (option->state & QStyle::State_HasFocus) // Drawn first to not overdraw the element
        drawFocusRect(painter, shapeR);
    if (!selected && !(hovered && enabled))
        return;
    const bool isMoving = option->position == QStyleOptionTab::Moving;
    if (hovered || isMoving) {
        StyleHelper::drawCardBg(painter, shapeR.adjusted(0, 0, 0, RadiusS),
                                creatorColor(Theme::Token_Foreground_Subtle));
    }
    QRect highlightR = shapeR;
    highlightR.setTop(highlightR.bottom() + 1 - StyleHelper::HighlightThickness);
    const QColor color = creatorColor(enabled ? (hovered ? Theme::Token_Text_Subtle
                                                         : Theme::Token_Accent_Default)
                                              : Theme::Token_Foreground_Subtle);
    painter->fillRect(highlightR, color);
}

void drawTabBarBase(QPainter *painter, const QRect &rect, QStyle::State state)
{
    QRectF borderR = rect.toRectF();
    borderR.setTop(borderR.bottom() - 1);
    const QColor color = creatorColor(state & QStyle::State_Enabled
                                          ? Theme::Token_Stroke_Subtle
                                          : Theme::Token_Foreground_Subtle);
    painter->fillRect(borderR, color);
}

Theme::Color tabTextColor(QStyle::State state)
{
    if (!(state & QStyle::State_Enabled))
        return Theme::Token_Text_Subtle;
    return state & QStyle::State_Selected ? Theme::Token_Text_Default : Theme::Token_Text_Muted;
}

QPixmap arrowPixmap(ArrowDirection direction, QStyle::State state)
{
    const bool active = state & (QStyle::State_MouseOver | QStyle::State_Sunken
                                 | QStyle::State_HasFocus);
    const Theme::Color color = !(state & QStyle::State_Enabled) ? Theme::Token_Text_Subtle
                               : active                         ? Theme::Token_Text_Default
                                                                : Theme::Token_Text_Muted;
    const bool up = direction == ArrowDirection::Up;
    // Keyed by the resolved color and the device pixel ratio, so that a theme change
    // or a screen with a different ratio renders new pixmaps.
    const int dpr = qRound(qGuiApp->devicePixelRatio());
    const quint64 key = quint64(creatorColor(color).rgba()) << 8 | quint64(dpr) << 1
                        | quint64(up);
    static QHash<quint64, QPixmap> cache;
    QPixmap &pixmap = cache[key];
    if (pixmap.isNull()) {
        const QPixmap down = Icon({{FilePath::fromString(":/core/images/expandarrow.png"),
                                    color}}, Icon::Tint).pixmap();
        pixmap = up ? down.transformed(QTransform::fromScale(1, -1)) : down;
    }
    return pixmap;
}

} // namespace Utils::Internal::QtDesign
