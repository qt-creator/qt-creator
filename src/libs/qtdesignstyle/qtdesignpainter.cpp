// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtdesignpainter.h"

#include "qtdesignicons.h"

#include <QGuiApplication>
#include <QHash>
#include <QIcon>
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPixmapCache>
#include <QStyleOptionTab>

#include <cmath>
#include <functional>

namespace QtDesign {

using namespace SpacingTokens;
using namespace SizeTokens;

// The glyphs are drawn on a grid of this size and scaled to the icon size.
static constexpr qreal glyphGrid = 16;

void drawFocusRect(QPainter *painter, const QRect &rect)
{
#ifdef Q_OS_MACOS
    const QBrush color = QGuiApplication::palette().accent();
#else
    const QBrush color(tokenColor(Token::Stroke_Strong));
#endif
    drawCardBg(painter, rect, Qt::NoBrush, QPen(color, FocusWidth));
}

// Text fields keep their fill on hover, only combo boxes change it.
void drawFieldBackground(QPainter *painter, const QRectF &rect, QStyle::State state,
                         bool fillOnHover)
{
    const bool enabled = state & QStyle::State_Enabled;
    const bool hovered = state & QStyle::State_MouseOver;
    const QBrush fill(tokenColor(hovered && enabled && fillOnHover ? Token::Foreground_Subtle
                                                                   : Token::Background_Muted));
    const Token stroke = enabled ? (hovered ? Token::Stroke_Muted : Token::Stroke_Subtle)
                                 : Token::Foreground_Subtle;
    drawCardBg(painter, rect, fill, QPen(tokenColor(stroke), StrokeWidth));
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
        const Token color = enabled ? (down ? Token::Accent_Subtle
                                            : (hovered ? Token::Accent_Muted
                                                       : Token::Accent_Default))
                                    : Token::Foreground_Subtle;
        drawCardBg(painter, rect, tokenColor(color));
        break;
    }
    case ButtonKind::Secondary: {
        const Token fill = enabled ? (down ? Token::Foreground_Muted
                                           : (hovered ? Token::Foreground_Subtle
                                                      : Token::Background_Muted))
                                   : Token::Background_Muted;
        drawCardBg(painter, rect, tokenColor(fill),
                   QPen(tokenColor(Token::Stroke_Subtle), StrokeWidth));
        break;
    }
    case ButtonKind::Ghost:
        if (!hovered && !down)
            break;
        [[fallthrough]];
    case ButtonKind::Tertiary: {
        const Token color = enabled ? (down ? Token::Foreground_Default
                                            : (hovered ? Token::Foreground_Muted
                                                       : Token::Foreground_Subtle))
                                    : Token::Foreground_Subtle;
        drawCardBg(painter, rect, tokenColor(color));
        break;
    }
    case ButtonKind::List:
        if (checked || (enabled && (hovered || down))) {
            const QBrush fill(tokenColor(checked ? Token::Foreground_Muted
                                                 : Token::Foreground_Subtle));
            drawCardBg(painter, rect, fill);
        }
        break;
    case ButtonKind::Link:
        break;
    case ButtonKind::Tag: {
        const bool filled = hovered || down || checked;
        const QBrush fill(filled ? tokenColor(Token::Foreground_Subtle) : QBrush(Qt::NoBrush));
        const QPen outline = hovered ? QPen(Qt::NoPen)
                                     : QPen(tokenColor(Token::Stroke_Subtle), StrokeWidth);
        drawCardBg(painter, rect, fill, outline);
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
        return tokenColor(down ? Token::Accent_Subtle
                               : hovered ? Token::Accent_Muted
                                         : Token::Accent_Default);
    }
    if (!enabled)
        return tokenColor(Token::Foreground_Subtle);
    return tokenColor(down ? Token::Foreground_Default
                           : hovered ? Token::Foreground_Muted
                                     : Token::Foreground_Subtle);
}

static QPen indicatorOutline(QStyle::State state, bool on)
{
    if (on || !(state & QStyle::State_Enabled))
        return Qt::NoPen;
    return QPen(tokenColor(Token::Stroke_Subtle), StrokeWidth);
}

static QColor indicatorMarkColor(QStyle::State state)
{
    return tokenColor(state & QStyle::State_Enabled ? Token::Text_On_Accent
                                                    : Token::Text_Subtle);
}

void drawCheckBoxIndicator(QPainter *painter, const QRect &rect, QStyle::State state)
{
    const bool checked = state & QStyle::State_On;
    const bool partially = state & QStyle::State_NoChange;
    const bool enabled = state & QStyle::State_Enabled;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    drawCardBg(painter, rect, indicatorFill(state, checked), indicatorOutline(state, checked),
               RadiusS);
    if (checked || partially) {
        const qreal glyphScale = rect.height() / glyphGrid;
        const QColor markColor = checked || !enabled ? indicatorMarkColor(state)
                                                     : tokenColor(Token::Text_Default);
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
        const qreal radius = 4 * rect.width() / glyphGrid;
        painter->drawEllipse(rect.center(), radius, radius);
    }
    painter->restore();
}

void drawProgressTrack(QPainter *painter, const QRect &trackRect, qreal progress,
                       Token fillColor, Token backgroundColor, bool enabled, bool reverse)
{
    const int rounding = trackRect.height() / 2;
    drawCardBg(painter, trackRect, tokenColor(backgroundColor), Qt::NoPen, rounding);
    if (progress <= 0)
        return;
    const int fillWidth = qMax(qRound(qMin(progress, 1.0) * trackRect.width()),
                               trackRect.height());
    const int fillX = reverse ? trackRect.right() + 1 - fillWidth : trackRect.x();
    const QRect fillR(fillX, trackRect.y(), fillWidth, trackRect.height());
    const QBrush fill = tokenColor(enabled ? fillColor : Token::Foreground_Default);
    drawCardBg(painter, fillR, fill, Qt::NoPen, rounding);
}

// A segment of a third of the track enters at one end of the track, runs through it
// and leaves at the other end while the phase goes from 0 to 1. The track clips the
// segment, so it keeps the rounded ends of the track while it enters and leaves.
void drawBusyProgressTrack(QPainter *painter, const QRect &trackRect, qreal phase,
                           Token fillColor, Token backgroundColor, bool enabled, bool reverse)
{
    const int rounding = trackRect.height() / 2;
    drawCardBg(painter, trackRect, tokenColor(backgroundColor), Qt::NoPen, rounding);
    if (!enabled)
        return;
    const qreal segmentWidth = qMax(trackRect.width() / 3., qreal(trackRect.height()));
    const qreal progress = phase - std::floor(phase);
    const qreal offset = progress * (trackRect.width() + segmentWidth) - segmentWidth;
    const qreal segmentX = reverse ? trackRect.right() + 1 - offset - segmentWidth
                                   : trackRect.x() + offset;
    QPainterPath track;
    track.addRoundedRect(trackRect, rounding, rounding);
    QPainterPath segment;
    segment.addRoundedRect(QRectF(segmentX, trackRect.y(), segmentWidth, trackRect.height()),
                           rounding, rounding);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    painter->setBrush(tokenColor(fillColor));
    painter->drawPath(track.intersected(segment));
    painter->restore();
}

// The margins of a tab with the space before and after it in the order of the tabs, on the sides
// of its rect where they are on the screen.
QMargins tabMargins(const QStyleOptionTab *tab, int before, int after)
{
    switch (tab->shape) {
    case QTabBar::RoundedWest:
    case QTabBar::RoundedEast:
    case QTabBar::TriangularWest:
    case QTabBar::TriangularEast:
        return {0, before, 0, after};
    default:
        break;
    }
    // QTabBar mirrors the rects of horizontal tabs, but not their positions.
    return tab->direction == Qt::RightToLeft ? QMargins(after, 0, before, 0)
                                             : QMargins(before, 0, after, 0);
}

void drawTabShape(QPainter *painter, const QStyleOptionTab *option, bool hovered)
{
    const bool selected = option->state & QStyle::State_Selected;
    const bool enabled = option->state & QStyle::State_Enabled;
    hovered = hovered && !selected;
    const bool first = option->position == QStyleOptionTab::Beginning
                       || option->position == QStyleOptionTab::OnlyOneTab;
    const bool last = option->position == QStyleOptionTab::End
                      || option->position == QStyleOptionTab::OnlyOneTab;
    const QRect shapeR = option->rect
                         - tabMargins(option, first ? 0 : PaddingHXxs, last ? 0 : PaddingHXxs);
    if (option->state & QStyle::State_HasFocus) // Drawn first to not overdraw the element
        drawFocusRect(painter, shapeR);
    if (!selected && !(hovered && enabled))
        return;
    const bool isMoving = option->position == QStyleOptionTab::Moving;
    if (hovered || isMoving) {
        drawCardBg(painter, shapeR.adjusted(0, 0, 0, RadiusS),
                   tokenColor(Token::Foreground_Subtle));
    }
    QRect highlightR = shapeR;
    highlightR.setTop(highlightR.bottom() + 1 - HighlightThickness);
    const QColor color = tokenColor(enabled ? (hovered ? Token::Stroke_Subtle
                                                       : Token::Accent_Default)
                                            : Token::Foreground_Subtle);
    painter->fillRect(highlightR, color);
}

// A filled tab looks like a list button that is checked while the tab is current.
void drawFilledTabShape(QPainter *painter, const QRect &rect, QStyle::State state)
{
    if (state & QStyle::State_Selected)
        state |= QStyle::State_On;
    drawButtonBackground(painter, rect, ButtonKind::List, state);
    if (state & QStyle::State_HasFocus)
        drawFocusRect(painter, rect);
}

void drawTabBarBase(QPainter *painter, const QRect &rect, QStyle::State state)
{
    QRectF borderR = rect.toRectF();
    borderR.setTop(borderR.bottom() - StrokeWidth);
    const QColor color = tokenColor(state & QStyle::State_Enabled ? Token::Stroke_Subtle
                                                                  : Token::Foreground_Subtle);
    painter->fillRect(borderR, color);
}

static QPixmap glyphPixmap(const QColor &color, qreal dpr,
                           const std::function<void(QPainter *)> &drawGlyph)
{
    QPixmap pixmap(iconSize() * dpr);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.scale(IconSize / glyphGrid, IconSize / glyphGrid);
    QPen pen(color, 1.2);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    drawGlyph(&painter);
    return pixmap;
}

QPixmap arrowPixmap(ArrowDirection direction, QStyle::State state)
{
    const bool active = state & (QStyle::State_MouseOver | QStyle::State_Sunken
                                 | QStyle::State_HasFocus);
    const Token token = !(state & QStyle::State_Enabled) ? Token::Text_Subtle
                        : active                         ? Token::Text_Default
                                                         : Token::Text_Muted;
    const bool up = direction == ArrowDirection::Up;
    const QColor color = tokenColor(token);
    // Keyed by the resolved color and the device pixel ratio, so that a scheme change
    // or a screen with a different ratio renders new pixmaps.
    const int dpr = qMax(1, qRound(qGuiApp->devicePixelRatio()));
    const quint64 key = quint64(color.rgba()) << 24 | quint64(IconSize & 0xffff) << 8
                        | quint64(dpr) << 1 | quint64(up);
    static QHash<quint64, QPixmap> cache;
    QPixmap &pixmap = cache[key];
    if (pixmap.isNull()) {
        pixmap = glyphPixmap(color, dpr, [up](QPainter *painter) {
            const qreal tipY = up ? 6 : 10;
            const qreal baseY = up ? 10 : 6;
            const QPointF chevron[] = {{4, baseY}, {8, tipY}, {12, baseY}};
            painter->drawPolyline(chevron, 3);
        });
    }
    return pixmap;
}

QIcon closeIcon()
{
    const QColor color = tokenColor(Token::Text_Default);
    static QHash<quint64, QIcon> cache;
    QIcon &icon = cache[quint64(color.rgba()) << 16 | quint64(IconSize & 0xffff)];
    if (icon.isNull()) {
        for (const qreal dpr : {1.0, 2.0}) {
            icon.addPixmap(glyphPixmap(color, dpr, [](QPainter *painter) {
                painter->drawLine(QPointF(4.5, 4.5), QPointF(11.5, 11.5));
                painter->drawLine(QPointF(11.5, 4.5), QPointF(4.5, 11.5));
            }));
        }
    }
    return icon;
}

// Paints an icon of QtDesignIcons at any size, tinted with the color of a token, and flipped in
// the orientations of flips. Paints the icon onId instead in the QIcon::On state, if there is one.
// Takes the color at each paint, so that new pixmaps follow a change of the color scheme. Keeps the
// pixmaps in QPixmapCache, keyed by that color.
class TintedIconEngine final : public QIconEngine
{
public:
    TintedIconEngine(const QString &id, Token color, Qt::Orientations flips, const QString &onId)
        : m_id(id)
        , m_onId(onId)
        , m_color(color)
        , m_flips(flips)
    {}

    void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State state) override
    {
        const qreal scale = painter->device() ? painter->device()->devicePixelRatio() : 1.0;
        QRect target(QPoint(), actualSize(rect.size(), mode, state));
        target.moveCenter(rect.center());
        painter->drawPixmap(target, scaledPixmap(rect.size(), mode, state, scale));
    }

    QSize actualSize(const QSize &size, QIcon::Mode, QIcon::State state) override
    {
        return QtDesignIcons::size(id(state)).scaled(size, Qt::KeepAspectRatio).toSize();
    }

    QList<QSize> availableSizes(QIcon::Mode, QIcon::State state) override
    {
        return {QtDesignIcons::size(id(state)).toSize()};
    }

    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override
    {
        return scaledPixmap(size, mode, state, 1);
    }

    QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state,
                         qreal scale) override
    {
        const QSize actual = actualSize(size, mode, state);
        if (actual.isEmpty())
            return {};
        const QString &iconId = id(state);
        const QColor color = tokenColor(mode == QIcon::Disabled ? Token::Text_Subtle : m_color);
        const QString cacheKey = QString::asprintf(
            "QtDesignTintedIcon_%ls_%x_%dx%d@%g_%d",
            qUtf16Printable(iconId),
            color.rgba(),
            actual.width(),
            actual.height(),
            scale,
            m_flips.toInt());
        QPixmap pixmap;
        if (QPixmapCache::find(cacheKey, &pixmap))
            return pixmap;
        pixmap = QPixmap(actual * scale);
        pixmap.setDevicePixelRatio(scale);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        QRectF target(QPointF(), QtDesignIcons::size(iconId).scaled(actual, Qt::KeepAspectRatio));
        target.moveCenter(QRectF(QPointF(), actual).center());
        if (m_flips) {
            painter.translate(target.center());
            painter.scale(m_flips & Qt::Horizontal ? -1 : 1, m_flips & Qt::Vertical ? -1 : 1);
            painter.translate(-target.center());
        }
        QtDesignIcons::paint(&painter, iconId, target, color);
        painter.end();
        QPixmapCache::insert(cacheKey, pixmap);
        return pixmap;
    }

    QIconEngine *clone() const override { return new TintedIconEngine(*this); }
    QString key() const override { return QStringLiteral("QtDesignTintedIconEngine"); }
    bool isNull() override { return !QtDesignIcons::contains(m_id); }

private:
    const QString &id(QIcon::State state) const
    {
        return state == QIcon::On && !m_onId.isEmpty() ? m_onId : m_id;
    }

    const QString m_id;
    const QString m_onId;
    const Token m_color;
    const Qt::Orientations m_flips;
};

QIcon tintedIcon(const QString &id, Token color, Qt::Orientations flips, const QString &onId)
{
    return QIcon(new TintedIconEngine(id, color, flips, onId));
}

} // namespace QtDesign
