// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtdesignstyle.h"

#include "fancymainwindow.h"
#include "qtdesignpainter.h"
#include "stylehelper.h"
#include "utilsicons.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QCursor>
#include <QFrame>
#include <QHeaderView>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QSlider>
#include <QStatusBar>
#include <QStyleOption>
#include <QTabBar>
#include <QTimer>
#include <QToolBar>
#include <QVariantAnimation>

namespace Utils {

using namespace StyleHelper;
using namespace StyleHelper::SpacingTokens;
using namespace Internal::QtDesign;

/*!
    \class Utils::QtDesignStyle
    \inmodule QtCreator

    \brief The QtDesignStyle class draws standard Qt widgets the way the Qt
    Design System components look.

    It reuses the painting of the Qtc widgets from qtdesignwidgets.h, so a
    QPushButton or a QCheckBox looks like a QtcButton or a QtcCheckBox.

    Widgets that are part of a panel, such as tool bars and status bars, or
    widgets with a "panelwidget" property, are left to the base style, unless
    setDeferPanelWidgets() turns this off.
*/

constexpr TextFormat tabBarTf {Theme::Token_Text_Muted, UiElementH5};
constexpr TextFormat pushButtonTf {Theme::Token_Text_Default, UiElementButtonMedium};
constexpr TextFormat fieldTf {Theme::Token_Text_Default, UiElementBody2};
constexpr TextFormat comboBoxTf {Theme::Token_Text_Default, UiElementLabelMedium};
constexpr TextFormat menuItemTf {Theme::Token_Text_Default, UiElementLabelMedium};
constexpr TextFormat headerTf {Theme::Token_Text_Muted, UiElementLabelMedium};
constexpr TextFormat captionTf {Theme::Token_Text_Muted, UiElementCaption};

constexpr int glyphSize = 16;
constexpr int roundedFrameWidth = PrimitiveXxs;
constexpr int scrollBarExtent = PrimitiveM;
constexpr int scrollBarPadding = 1;
constexpr int scrollBarSliderMin = PrimitiveXxl;
constexpr int sliderGrooveThickness = PrimitiveXs;
constexpr int sliderHandleSize = PrimitiveL;
constexpr int sliderThickness = PrimitiveXl;
constexpr int progressTrackHeight = PrimitiveS;
constexpr int menuItemHeight = PrimitiveXxl;
constexpr int menuSeparatorHeight = PaddingVXs + 1 + PaddingVXs;
constexpr int headerHeight = PaddingVXs + glyphSize + PaddingVXs;
constexpr int itemViewRowHeight = PaddingVXxs + glyphSize + PaddingVXxs;
constexpr int treeViewIndentation = glyphSize + GapHXs;
constexpr int tabMinWidth = 50;

static bool styleEnabled(const QWidget *widget)
{
    for (const QWidget *p = widget; p; p = p->parentWidget()) {
        if (p->property("_q_custom_style_disabled").toBool())
            return false;
    }
    return true;
}

// Mirrors the panel widget detection of the Manhattan style, which draws
// these widgets in its own way.
static bool isPanelWidget(const QWidget *widget)
{
    if (!widget)
        return false;

    const QWidget *window = widget->window();
    if (!window->property(C_PANEL_WIDGET).toBool()) {
        const Qt::WindowType windowType = window->windowType();
        if (windowType == Qt::Dialog || windowType == Qt::Popup || windowType == Qt::ToolTip)
            return false;
    }

    if (qobject_cast<const FancyMainWindow *>(widget))
        return true;

    for (const QWidget *p = widget; p; p = p->parentWidget()) {
        if (qobject_cast<const QToolBar *>(p) || qobject_cast<const QStatusBar *>(p)
            || qobject_cast<const QMenuBar *>(p) || p->property(C_PANEL_WIDGET).toBool()) {
            return styleEnabled(widget);
        }
    }
    return false;
}

static int mnemonicFlag(const QStyle *style, const QStyleOption *option, const QWidget *widget)
{
    return style->styleHint(QStyle::SH_UnderlineShortcut, option, widget)
               ? Qt::TextShowMnemonic : Qt::TextHideMnemonic;
}

static QColor textColor(const TextFormat &tf, QStyle::State state)
{
    return state & QStyle::State_Enabled ? tf.color() : creatorColor(Theme::Token_Text_Subtle);
}

static int fieldHeight()
{
    return PaddingVS + fieldTf.lineHeight() + PaddingVS;
}

static QSize arrowSize()
{
    return arrowPixmap(ArrowDirection::Down, QStyle::State_Enabled)
        .deviceIndependentSize().toSize();
}

static int spinBoxButtonWidth()
{
    return GapHXs + arrowSize().width() + PaddingHM;
}

static int comboBoxArrowAreaWidth()
{
    return GapHM + arrowSize().width() + PaddingHM;
}

static void drawCenteredPixmap(QPainter *painter, const QRect &rect, const QPixmap &pixmap)
{
    const QSize size = pixmap.deviceIndependentSize().toSize();
    painter->drawPixmap(rect.x() + (rect.width() - size.width()) / 2,
                        rect.y() + (rect.height() - size.height()) / 2, pixmap);
}

static bool isTabHovered(const QWidget *tabButton)
{
    const auto tabBar = tabButton ? qobject_cast<const QTabBar *>(tabButton->parentWidget())
                                  : nullptr;
    if (!tabBar)
        return true;
    if (!tabBar->underMouse())
        return false;
    const QPoint position = tabBar->mapFromGlobal(QCursor::pos());
    for (int i = 0, count = tabBar->count(); i < count; ++i) {
        if (tabBar->tabButton(i, QTabBar::RightSide) == tabButton
            || tabBar->tabButton(i, QTabBar::LeftSide) == tabButton) {
            return tabBar->tabRect(i).contains(position);
        }
    }
    return true;
}

static QRect centeredRect(const QRect &outer, const QSize &size)
{
    return QRect(outer.x() + (outer.width() - size.width()) / 2,
                 outer.y() + (outer.height() - size.height()) / 2,
                 size.width(), size.height());
}

static void drawChevron(QPainter *painter, const QRect &rect, Qt::ArrowType direction,
                        const QColor &color)
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    QPen pen(color, 1.5);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter->setPen(pen);
    painter->setBrush(Qt::NoBrush);
    const QRect glyphR = centeredRect(rect, {glyphSize, glyphSize});
    painter->translate(QRectF(glyphR).center());
    switch (direction) {
    case Qt::DownArrow: painter->rotate(90); break;
    case Qt::LeftArrow: painter->rotate(180); break;
    case Qt::UpArrow: painter->rotate(270); break;
    default: break;
    }
    // Right pointing glyph in a 16x16 box, translated to its center.
    const QPointF chevron[] = {{-2., -5.}, {3.3, 0.}, {-2., 5.}};
    painter->drawPolyline(chevron, 3);
    painter->restore();
}

static void drawMenuCheck(QPainter *painter, const QRect &rect, bool exclusive,
                          const QColor &color)
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    const QRect glyphR = centeredRect(rect, {glyphSize, glyphSize});
    if (exclusive) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(color);
        painter->drawEllipse(QRectF(glyphR).center(), glyphSize / 8., glyphSize / 8.);
    } else {
        QPen pen(color, 1.5);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        painter->setPen(pen);
        const QPointF topLeft = glyphR.topLeft();
        const QPointF check[] = {topLeft + QPointF(3, 8.5), topLeft + QPointF(6.5, 12),
                                 topLeft + QPointF(13, 4.5)};
        painter->drawPolyline(check, 3);
    }
    painter->restore();
}

static void drawRoundedFrame(QPainter *painter, const QRect &rect)
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    StyleHelper::drawCardBg(painter, rect, Qt::NoBrush,
                            QPen(creatorColor(Theme::Token_Stroke_Subtle)), RadiusS);
    painter->restore();
}

static ButtonKind pushButtonKind(const QStyleOptionButton *option)
{
    if (option->features & QStyleOptionButton::Flat)
        return ButtonKind::Ghost;
    if (option->features & QStyleOptionButton::DefaultButton)
        return ButtonKind::Primary;
    return ButtonKind::Tertiary;
}

// Keeps the emphasis that actions and models set, like strike-out for removed entries.
static QFont menuItemFont(const QStyleOptionMenuItem &item)
{
    QFont font = menuItemTf.font();
    font.setItalic(item.font.italic());
    font.setStrikeOut(item.font.strikeOut());
    font.setUnderline(item.font.underline());
    return font;
}

// The popup of a combo box draws its items as menu items, without submenus.
static bool hasSubMenuColumn(const QWidget *widget)
{
    return !qobject_cast<const QComboBox *>(widget);
}

// The line edit of a spin box or combo box, which draws the field itself.
static bool isFieldEditor(const QWidget *widget)
{
    const QWidget *parent = widget ? widget->parentWidget() : nullptr;
    return qobject_cast<const QAbstractSpinBox *>(parent)
           || qobject_cast<const QComboBox *>(parent);
}

// The tab painting puts the selection line at the bottom edge.
static bool isNorthTab(QTabBar::Shape shape)
{
    return shape == QTabBar::RoundedNorth || shape == QTabBar::TriangularNorth;
}

static bool isVerticalTab(QTabBar::Shape shape)
{
    return shape == QTabBar::RoundedWest || shape == QTabBar::RoundedEast
           || shape == QTabBar::TriangularWest || shape == QTabBar::TriangularEast;
}

// Tertiary and ghost buttons have no checked look of their own.
static QStyle::State checkedAsSunken(QStyle::State state)
{
    return state & QStyle::State_On ? state | QStyle::State_Sunken : state;
}

static bool designedProgressBar(const QStyleOption *option)
{
    const auto bar = qstyleoption_cast<const QStyleOptionProgressBar *>(option);
    return bar && (bar->state & QStyle::State_Horizontal)
           && !(bar->minimum == 0 && bar->maximum == 0);
}

static qreal progressFraction(const QStyleOptionProgressBar *bar)
{
    const qint64 span = qint64(bar->maximum) - bar->minimum;
    if (span <= 0)
        return 0.;
    return qBound(0., qreal(qint64(bar->progress) - bar->minimum) / span, 1.);
}

static Theme::Color itemViewBackground(QStyle::State state)
{
    return state & QStyle::State_Selected ? Theme::Token_Foreground_Muted
                                          : Theme::Token_Foreground_Subtle;
}

// The sides at which a cell starts or ends the highlight of its row, in
// logical order: the left edge is the leading one.
static Qt::Edges itemHighlightEdges(const QStyleOptionViewItem &item)
{
    Qt::Edges edges;
    switch (item.viewItemPosition) {
    case QStyleOptionViewItem::Beginning:
        edges = Qt::LeftEdge;
        break;
    case QStyleOptionViewItem::End:
        edges = Qt::RightEdge;
        break;
    case QStyleOptionViewItem::Middle:
        break;
    case QStyleOptionViewItem::OnlyOne:
    case QStyleOptionViewItem::Invalid:
        edges = Qt::LeftEdge | Qt::RightEdge;
        break;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    // The branch area of a tree precedes the cell.
    if (item.features & QStyleOptionViewItem::IsDecoratedRootColumn)
        edges &= ~Qt::LeftEdge;
#endif
    return edges;
}

static void drawItemViewHighlight(QPainter *painter, const QStyleOptionViewItem &item,
                                  Qt::Edges roundedEdges, const QColor &color)
{
    const QRectF r = item.rect;
    const bool rtl = item.direction == Qt::RightToLeft;
    const bool roundLeft = roundedEdges & (rtl ? Qt::RightEdge : Qt::LeftEdge);
    const bool roundRight = roundedEdges & (rtl ? Qt::LeftEdge : Qt::RightEdge);
    QPainterPath path;
    path.addRoundedRect(r, RadiusS, RadiusS);
    if (!roundLeft)
        path.addRect(r.adjusted(0, 0, -r.width() / 2, 0));
    if (!roundRight)
        path.addRect(r.adjusted(r.width() / 2, 0, 0, 0));
    path.setFillRule(Qt::WindingFill);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    painter->setBrush(color);
    painter->drawPath(path.simplified());
    painter->restore();
}

static QRect headerArrowRect(const QStyleOptionHeader &header)
{
    if (header.sortIndicator == QStyleOptionHeader::None)
        return {};
    const QRect r = header.rect;
    const QRect arrowR(r.right() + 1 - PaddingHM - glyphSize, r.y(), glyphSize, r.height());
    return QStyle::visualRect(header.direction, r, arrowR);
}

static QRect headerLabelRect(const QStyleOptionHeader &header)
{
    const QRect r = header.rect;
    int right = PaddingHM;
    if (header.sortIndicator != QStyleOptionHeader::None)
        right += glyphSize + GapHXs;
    const QRect labelR = r.adjusted(PaddingHM, 0, -right, 0);
    return QStyle::visualRect(header.direction, r, labelR);
}

static void drawHeaderBackground(QPainter *painter, const QStyleOptionHeader *header)
{
    const QRect r = header->rect;
    const bool enabled = header->state & QStyle::State_Enabled;
    if (enabled && (header->state & QStyle::State_Sunken))
        painter->fillRect(r, creatorColor(Theme::Token_Foreground_Muted));
    else if (enabled && (header->state & QStyle::State_MouseOver))
        painter->fillRect(r, creatorColor(Theme::Token_Foreground_Subtle));

    const QColor line = creatorColor(Theme::Token_Stroke_Subtle);
    const bool last = header->position == QStyleOptionHeader::End
                      || header->position == QStyleOptionHeader::OnlyOneSection;
    if (header->orientation == Qt::Horizontal) {
        painter->fillRect(QRect(r.left(), r.bottom(), r.width(), 1), line);
        if (!last) {
            const int x = header->direction == Qt::RightToLeft ? r.left() : r.right();
            painter->fillRect(QRect(x, r.top() + PaddingVXs, 1, r.height() - 2 * PaddingVXs),
                              line);
        }
    } else {
        painter->fillRect(QRect(r.right(), r.top(), 1, r.height()), line);
        if (!last) {
            painter->fillRect(QRect(r.left() + PaddingHXs, r.bottom(),
                                    r.width() - 2 * PaddingHXs, 1), line);
        }
    }
}

static bool hasItemViewHighlight(QStyle::State state)
{
    return (state & QStyle::State_Enabled)
           && (state & (QStyle::State_Selected | QStyle::State_MouseOver));
}

QtDesignStyle::QtDesignStyle(QStyle *baseStyle)
    : QProxyStyle(baseStyle)
    , m_deferPanelWidgets(true)
{}

QtDesignStyle::~QtDesignStyle() = default;

/*!
    Sets whether widgets in panels are left to the base style to \a defer.
    This is on by default.
*/
void QtDesignStyle::setDeferPanelWidgets(bool defer)
{
    m_deferPanelWidgets = defer;
}

/*!
    Sets whether the scroll bars of scroll areas are \a transient: they float
    over the content and fade out when it is not scrolled.

    By default, they follow the base style, which makes them transient for
    overlay scroll bars on macOS.
*/
void QtDesignStyle::setTransientScrollBars(bool transient)
{
    if (m_transientScrollBars == transient)
        return;
    m_transientScrollBars = transient;
    // Scroll bars and scroll areas read the hint again on a style change.
    for (QWidget *widget : QApplication::allWidgets()) {
        if (widget->style() != this)
            continue;
        if (qobject_cast<QScrollBar *>(widget) || qobject_cast<QAbstractScrollArea *>(widget)) {
            QEvent event(QEvent::StyleChange);
            QCoreApplication::sendEvent(widget, &event);
        }
    }
}

bool QtDesignStyle::handledByBase(const QWidget *widget) const
{
    return m_deferPanelWidgets && isPanelWidget(widget);
}

void QtDesignStyle::drawPrimitive(PrimitiveElement element, const QStyleOption *option,
                                  QPainter *painter, const QWidget *widget) const
{
    if (handledByBase(widget)) {
        QProxyStyle::drawPrimitive(element, option, painter, widget);
        return;
    }

    switch (element) {
    case PE_FrameFocusRect:
        if (!qobject_cast<const QAbstractItemView *>(widget))
            drawFocusRect(painter, option->rect);
        return;
    case PE_IndicatorCheckBox:
    case PE_IndicatorItemViewItemCheck:
        drawCheckBoxIndicator(painter, centeredRect(option->rect, indicatorSize), option->state);
        return;
    case PE_IndicatorRadioButton:
        drawRadioButtonIndicator(painter, centeredRect(option->rect, indicatorSize),
                                 option->state);
        return;
    case PE_IndicatorTabClose: {
        if (widget && widget->property(StyleHelper::C_TABBAR_PINNED_DOCUMENT).toBool())
            break;
        if (!isTabHovered(widget))
            return;
        const bool enabled = option->state & State_Enabled;
        if (enabled)
            drawButtonBackground(painter, option->rect, ButtonKind::Tertiary, option->state);
        proxy()->standardIcon(SP_TabCloseButton, option, widget)
            .paint(painter, centeredRect(option->rect, {glyphSize, glyphSize}), Qt::AlignCenter,
                   enabled ? QIcon::Normal : QIcon::Disabled);
        return;
    }
    case PE_PanelButtonCommand:
        if (const auto button = qstyleoption_cast<const QStyleOptionButton *>(option)) {
            drawButtonBackground(painter, option->rect, pushButtonKind(button),
                                 checkedAsSunken(option->state));
            return;
        }
        break;
    case PE_FrameDefaultButton:
    case PE_FrameButtonTool:
    case PE_FrameLineEdit:
    case PE_FrameMenu:
        return;
    case PE_PanelButtonTool: {
        const bool autoRaise = option->state & State_AutoRaise;
        drawButtonBackground(painter, option->rect,
                             autoRaise ? ButtonKind::List : ButtonKind::Tertiary,
                             autoRaise ? option->state : checkedAsSunken(option->state));
        return;
    }
    case PE_PanelLineEdit:
        if (const auto frame = qstyleoption_cast<const QStyleOptionFrame *>(option)) {
            if (frame->lineWidth > 0) {
                drawFieldBackground(painter, option->rect, option->state);
            } else if (!isFieldEditor(widget)) {
                // Covers the cell behind an item view editor.
                painter->fillRect(option->rect, option->palette.brush(QPalette::Base));
            }
            return;
        }
        break;
    case PE_FrameTabBarBase: {
        const auto base = qstyleoption_cast<const QStyleOptionTabBarBase *>(option);
        if (base && !isNorthTab(base->shape))
            break;
        drawTabBarBase(painter, option->rect, option->state);
        return;
    }
    case PE_FrameTabWidget:
    case PE_FrameGroupBox:
    case PE_Frame:
        drawRoundedFrame(painter, option->rect);
        return;
    case PE_PanelMenu:
    case PE_PanelTipLabel:
        StyleHelper::drawCardBg(painter, option->rect,
                                creatorColor(Theme::Token_Background_Muted),
                                creatorColor(Theme::Token_Stroke_Subtle));
        return;
    case PE_PanelItemViewItem:
        if (const auto item = qstyleoption_cast<const QStyleOptionViewItem *>(option)) {
            if (item->backgroundBrush.style() != Qt::NoBrush)
                painter->fillRect(option->rect, item->backgroundBrush);
            if (hasItemViewHighlight(option->state)) {
                drawItemViewHighlight(painter, *item, itemHighlightEdges(*item),
                                      creatorColor(itemViewBackground(option->state)));
            }
            return;
        }
        break;
    case PE_PanelItemViewRow:
        if (const auto item = qstyleoption_cast<const QStyleOptionViewItem *>(option)) {
            if (item->features & QStyleOptionViewItem::Alternate)
                painter->fillRect(option->rect, option->palette.brush(QPalette::AlternateBase));
            // Only the branch area of a tree row is highlighted here. The cells
            // get theirs from PE_PanelItemViewItem. Before Qt 6.9 the branch area
            // cannot be told apart from the rest of the row and stays plain.
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
            if ((item->features & QStyleOptionViewItem::IsDecorationForRootColumn)
                && hasItemViewHighlight(option->state)) {
                drawItemViewHighlight(painter, *item, Qt::LeftEdge,
                                      creatorColor(itemViewBackground(option->state)));
            }
#endif
            return;
        }
        break;
    case PE_IndicatorHeaderArrow:
        if (const auto header = qstyleoption_cast<const QStyleOptionHeader *>(option)) {
            const Theme::Color color = option->state & State_Enabled ? Theme::Token_Text_Default
                                                                     : Theme::Token_Text_Subtle;
            // QHeaderView passes SortDown for ascending order.
            drawChevron(painter, option->rect,
                        header->sortIndicator == QStyleOptionHeader::SortDown ? Qt::UpArrow
                                                                              : Qt::DownArrow,
                        creatorColor(color));
            return;
        }
        break;
    case PE_IndicatorBranch: {
        if (!(option->state & State_Children))
            return;
        const Theme::Color color = !(option->state & State_Enabled)
                                       ? Theme::Token_Text_Subtle
                                       : (option->state & State_Selected)
                                             ? Theme::Token_Text_Default
                                             : Theme::Token_Text_Muted;
        const bool open = option->state & State_Open;
        const bool rtl = option->direction == Qt::RightToLeft;
        drawChevron(painter, option->rect,
                    open ? Qt::DownArrow : (rtl ? Qt::LeftArrow : Qt::RightArrow),
                    creatorColor(color));
        return;
    }
    default:
        break;
    }
    QProxyStyle::drawPrimitive(element, option, painter, widget);
}

void QtDesignStyle::drawControl(ControlElement element, const QStyleOption *option,
                                QPainter *painter, const QWidget *widget) const
{
    if (handledByBase(widget)) {
        QProxyStyle::drawControl(element, option, painter, widget);
        return;
    }

    switch (element) {
    case CE_PushButtonBevel:
        if (const auto button = qstyleoption_cast<const QStyleOptionButton *>(option)) {
            proxy()->drawPrimitive(PE_PanelButtonCommand, option, painter, widget);
            if (button->features & QStyleOptionButton::HasMenu) {
                const QRect arrowR(option->rect.right() + 1 - PaddingHL - arrowSize().width(),
                                   option->rect.y(), arrowSize().width(),
                                   option->rect.height());
                drawCenteredPixmap(painter, visualRect(option->direction, option->rect, arrowR),
                                   arrowPixmap(ArrowDirection::Down, option->state));
            }
            return;
        }
        break;
    case CE_PushButtonLabel:
        if (const auto button = qstyleoption_cast<const QStyleOptionButton *>(option)) {
            QRect contentsR = option->rect;
            if (button->features & QStyleOptionButton::HasMenu) {
                contentsR = visualRect(option->direction, option->rect,
                                       contentsR.adjusted(0, 0, -(GapHXs + arrowSize().width()),
                                                          0));
            }
            const QFont font = pushButtonTf.font();
            const QFontMetrics fm(font);
            const bool hasIcon = !button->icon.isNull();
            const int textWidth = fm.size(Qt::TextShowMnemonic, button->text).width();
            const int iconWidth = hasIcon ? button->iconSize.width() : 0;
            const int gap = hasIcon && !button->text.isEmpty() ? GapHXs : 0;
            const int totalWidth = qMin(iconWidth + gap + textWidth, contentsR.width());
            int x = contentsR.x() + (contentsR.width() - totalWidth) / 2;
            if (hasIcon) {
                const QIcon::Mode mode = option->state & State_Enabled ? QIcon::Normal
                                                                       : QIcon::Disabled;
                const QIcon::State iconState = option->state & State_On ? QIcon::On
                                                                        : QIcon::Off;
                const QRect iconR(x, contentsR.y(), iconWidth, contentsR.height());
                button->icon.paint(painter, visualRect(option->direction, contentsR, iconR),
                                   Qt::AlignCenter, mode, iconState);
                x += iconWidth + gap;
            }
            const bool primary = pushButtonKind(button) == ButtonKind::Primary;
            QColor color = textColor(pushButtonTf, option->state);
            if (primary && (option->state & State_Enabled))
                color = creatorColor(Theme::Token_Text_On_Accent);
            const QRect textR = visualRect(option->direction, contentsR,
                                           QRect(x, contentsR.y(), contentsR.right() + 1 - x,
                                                 contentsR.height()));
            painter->save();
            painter->setFont(font);
            painter->setPen(color);
            const QString text = fm.elidedText(button->text, Qt::ElideRight, textR.width(),
                                               Qt::TextShowMnemonic);
            painter->drawText(textR,
                              Qt::AlignLeft | Qt::AlignVCenter
                                  | mnemonicFlag(proxy(), option, widget),
                              text);
            painter->restore();
            return;
        }
        break;
    case CE_TabBarTabShape:
        if (const auto tab = qstyleoption_cast<const QStyleOptionTab *>(option);
            tab && isNorthTab(tab->shape)) {
            drawTabShape(painter, tab, option->state & State_MouseOver);
            return;
        }
        break;
    case CE_TabBarTabLabel:
        if (const auto tab = qstyleoption_cast<const QStyleOptionTab *>(option)) {
            QStyleOptionTab tabOption = *tab;
            // Keeps the color of QTabBar::setTabTextColor(), such as the VCS state of a file.
            const QPalette::ColorRole role = widget ? widget->foregroundRole()
                                                    : QPalette::WindowText;
            const bool hasTabTextColor = widget
                                         && tab->palette.color(role)
                                                != widget->palette().color(role);
            if (!hasTabTextColor) {
                const QColor color = creatorColor(tabTextColor(option->state));
                tabOption.palette.setColor(QPalette::WindowText, color);
                tabOption.palette.setColor(QPalette::ButtonText, color);
            }
            if (isNorthTab(tab->shape))
                tabOption.state &= ~State_HasFocus; // drawTabShape() draws the focus rect
            QProxyStyle::drawControl(element, &tabOption, painter, widget);
            return;
        }
        break;
    case CE_ProgressBar:
        if (designedProgressBar(option)) {
            const auto bar = qstyleoption_cast<const QStyleOptionProgressBar *>(option);
            QStyleOptionProgressBar subOption = *bar;
            subOption.rect = proxy()->subElementRect(SE_ProgressBarContents, bar, widget);
            proxy()->drawControl(CE_ProgressBarContents, &subOption, painter, widget);
            if (bar->textVisible) {
                subOption.rect = proxy()->subElementRect(SE_ProgressBarLabel, bar, widget);
                proxy()->drawControl(CE_ProgressBarLabel, &subOption, painter, widget);
            }
            return;
        }
        break;
    case CE_ProgressBarGroove:
        if (designedProgressBar(option))
            return;
        break;
    case CE_ProgressBarContents:
        if (designedProgressBar(option)) {
            const auto bar = qstyleoption_cast<const QStyleOptionProgressBar *>(option);
            const QRect contentsR = option->rect;
            const QRect trackR(contentsR.x(),
                               contentsR.y() + (contentsR.height() - progressTrackHeight) / 2,
                               contentsR.width(), progressTrackHeight);
            const qreal fraction = progressFraction(bar);
            const Theme::Color fill = fraction >= 1. ? Theme::Token_Notification_Success_Default
                                                     : Theme::Token_Text_Muted;
            const bool reverse = (bar->direction == Qt::RightToLeft) != bar->invertedAppearance;
            drawProgressTrack(painter, trackR, fraction, fill, Theme::Token_Foreground_Default,
                              option->state & State_Enabled, reverse);
            return;
        }
        break;
    case CE_ProgressBarLabel:
        if (designedProgressBar(option)) {
            const auto bar = qstyleoption_cast<const QStyleOptionProgressBar *>(option);
            if (!bar->textVisible)
                return;
            const QRect labelR = option->rect;
            QColor color = textColor(captionTf, option->state);
            if (progressFraction(bar) >= 1. && (option->state & State_Enabled))
                color = creatorColor(Theme::Token_Notification_Success_Default);
            painter->save();
            painter->setFont(captionTf.font());
            painter->setPen(color);
            painter->drawText(labelR,
                              visualAlignment(bar->direction, Qt::AlignRight | Qt::AlignVCenter),
                              bar->text);
            painter->restore();
            return;
        }
        break;
    case CE_ShapedFrame:
        if (const auto frame = qstyleoption_cast<const QStyleOptionFrame *>(option)) {
            switch (frame->frameShape) {
            case QFrame::Box:
            case QFrame::Panel:
            case QFrame::StyledPanel:
            case QFrame::WinPanel:
                drawRoundedFrame(painter, option->rect);
                return;
            default:
                break;
            }
        }
        break;
    case CE_Header:
        if (const auto header = qstyleoption_cast<const QStyleOptionHeader *>(option)) {
            painter->save();
            painter->setClipRect(option->rect);
            proxy()->drawControl(CE_HeaderSection, header, painter, widget);
            QStyleOptionHeaderV2 subOption;
            QStyleOptionHeader &v1Copy = subOption;
            if (const auto v2 = qstyleoption_cast<const QStyleOptionHeaderV2 *>(option))
                subOption = *v2;
            else
                v1Copy = *header;
            subOption.rect = proxy()->subElementRect(SE_HeaderLabel, header, widget);
            if (subOption.rect.isValid())
                proxy()->drawControl(CE_HeaderLabel, &subOption, painter, widget);
            if (header->sortIndicator != QStyleOptionHeader::None) {
                subOption.rect = proxy()->subElementRect(SE_HeaderArrow, header, widget);
                proxy()->drawPrimitive(PE_IndicatorHeaderArrow, &subOption, painter, widget);
            }
            painter->restore();
            return;
        }
        break;
    case CE_HeaderSection:
        if (const auto header = qstyleoption_cast<const QStyleOptionHeader *>(option)) {
            drawHeaderBackground(painter, header);
            return;
        }
        break;
    case CE_HeaderEmptyArea: {
        const QRect r = option->rect;
        const QColor line = creatorColor(Theme::Token_Stroke_Subtle);
        if (option->state & State_Horizontal)
            painter->fillRect(QRect(r.left(), r.bottom(), r.width(), 1), line);
        else
            painter->fillRect(QRect(r.right(), r.top(), 1, r.height()), line);
        return;
    }
    case CE_HeaderLabel:
        if (const auto header = qstyleoption_cast<const QStyleOptionHeader *>(option)) {
            QRect r = option->rect;
            if (!header->icon.isNull()) {
                const QIcon::Mode mode = option->state & State_Enabled ? QIcon::Normal
                                                                       : QIcon::Disabled;
                const QRect logicalR = visualRect(option->direction, header->rect, r);
                const QRect iconR = visualRect(option->direction, header->rect,
                                               QRect(logicalR.x(), logicalR.y(), glyphSize,
                                                     logicalR.height()));
                header->icon.paint(painter, iconR, Qt::AlignCenter, mode);
                r = visualRect(option->direction, header->rect,
                               logicalR.adjusted(glyphSize + GapHXs, 0, 0, 0));
            }
            QColor color = textColor(headerTf, option->state);
            if (header->sortIndicator != QStyleOptionHeader::None
                && (option->state & State_Enabled)) {
                color = creatorColor(Theme::Token_Text_Default);
            }
            Qt::TextElideMode elideMode = Qt::ElideRight;
            if (const auto v2 = qstyleoption_cast<const QStyleOptionHeaderV2 *>(option))
                elideMode = v2->textElideMode;
            const QFont font = headerTf.font();
            const QFontMetrics fm(font);
            painter->save();
            painter->setFont(font);
            painter->setPen(color);
            painter->drawText(r, int(header->textAlignment | Qt::AlignVCenter),
                              fm.elidedText(header->text, elideMode, r.width()));
            painter->restore();
            return;
        }
        break;
    case CE_MenuEmptyArea:
        return;
    case CE_MenuItem:
        if (const auto item = qstyleoption_cast<const QStyleOptionMenuItem *>(option)) {
            const QRect r = option->rect;
            switch (item->menuItemType) {
#if QT_VERSION < QT_VERSION_CHECK(6, 11, 0)
            case QStyleOptionMenuItem::Margin: // Deprecated in Qt 6.11 as unused.
#endif
            case QStyleOptionMenuItem::EmptyArea:
                return;
            case QStyleOptionMenuItem::Separator: {
                if (!item->text.isEmpty()) {
                    painter->save();
                    painter->setFont(captionTf.font());
                    painter->setPen(textColor(captionTf, option->state));
                    painter->drawText(r.adjusted(PaddingHXs, 0, -PaddingHXs, 0),
                                      Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                                      item->text);
                    painter->restore();
                    return;
                }
                const int y = r.y() + r.height() / 2;
                painter->fillRect(QRect(r.x() + PaddingHXs, y, r.width() - 2 * PaddingHXs, 1),
                                  creatorColor(Theme::Token_Stroke_Subtle));
                return;
            }
            case QStyleOptionMenuItem::Scroller:
            case QStyleOptionMenuItem::TearOff:
                QProxyStyle::drawControl(element, option, painter, widget);
                return;
            default:
                break;
            }

            const bool enabled = option->state & State_Enabled;
            const bool selected = enabled && (option->state & State_Selected);
            if (selected) {
                const Theme::Color bg = option->state & State_Sunken
                                            ? Theme::Token_Foreground_Muted
                                            : Theme::Token_Foreground_Subtle;
                StyleHelper::drawCardBg(painter, r, creatorColor(bg));
            }

            const bool rtl = option->direction == Qt::RightToLeft;
            const auto slot = [&](int x, int width) {
                const QRect s(x, r.y(), width, r.height());
                return visualRect(option->direction, r, s);
            };
            const QColor markColor = creatorColor(enabled ? Theme::Token_Text_Default
                                                          : Theme::Token_Text_Subtle);
            const QColor mutedColor = creatorColor(enabled ? Theme::Token_Text_Muted
                                                           : Theme::Token_Text_Subtle);
            int x = r.x() + PaddingHXs;
            // The check mark of an action without an icon shares the column of
            // the icons. A checked action with an icon gets its icon highlighted.
            if (item->menuHasCheckableItems || item->maxIconWidth > 0) {
                const QRect iconR = slot(x, glyphSize);
                const bool checked = item->checkType != QStyleOptionMenuItem::NotCheckable
                                     && item->checked;
                if (!item->icon.isNull()) {
                    if (checked) {
                        const QRect markR = centeredRect(iconR, {glyphSize, glyphSize})
                                                .adjusted(-PaddingHXxs, -PaddingVXxs,
                                                          PaddingHXxs, PaddingVXxs);
                        StyleHelper::drawCardBg(painter, markR,
                                                creatorColor(Theme::Token_Foreground_Muted));
                    }
                    const QIcon::Mode mode = enabled ? QIcon::Normal : QIcon::Disabled;
                    item->icon.paint(painter, iconR, Qt::AlignCenter, mode,
                                     checked ? QIcon::On : QIcon::Off);
                } else if (checked) {
                    drawMenuCheck(painter, iconR,
                                  item->checkType == QStyleOptionMenuItem::Exclusive,
                                  markColor);
                }
                x += glyphSize + GapHXs;
            }
            const int arrowX = r.right() + 1 - PaddingHXs - glyphSize;
            if (item->menuItemType == QStyleOptionMenuItem::SubMenu) {
                drawChevron(painter, slot(arrowX, glyphSize),
                            rtl ? Qt::LeftArrow : Qt::RightArrow,
                            selected ? markColor : mutedColor);
            }

            const int tabIndex = item->text.indexOf('\t');
            const QString label = tabIndex < 0 ? item->text : item->text.left(tabIndex);
            const QString shortcut = tabIndex < 0 ? QString() : item->text.mid(tabIndex + 1);
            const QFont font = menuItemFont(*item);
            const QFontMetrics fm(font);
            const int textRight = hasSubMenuColumn(widget) ? arrowX - GapHXs
                                                           : r.right() + 1 - PaddingHXs;
            painter->save();
            painter->setFont(font);
            int labelRight = textRight;
            if (!shortcut.isEmpty()) {
                const int shortcutWidth = fm.horizontalAdvance(shortcut);
                painter->setPen(mutedColor);
                painter->drawText(slot(textRight - shortcutWidth, shortcutWidth),
                                  Qt::AlignVCenter | Qt::AlignRight, shortcut);
                labelRight = textRight - shortcutWidth - GapHXxl;
            }
            const int labelWidth = qMax(0, labelRight - x);
            const QString elided = fm.elidedText(label, Qt::ElideRight, labelWidth,
                                                 Qt::TextShowMnemonic);
            painter->setPen(textColor(menuItemTf, option->state));
            painter->drawText(slot(x, labelWidth),
                              Qt::AlignVCenter | Qt::AlignLeft
                                  | mnemonicFlag(proxy(), option, widget),
                              elided);
            painter->restore();
            return;
        }
        break;
    case CE_ComboBoxLabel:
        if (const auto combo = qstyleoption_cast<const QStyleOptionComboBox *>(option)) {
            QRect editRect = subControlRect(CC_ComboBox, combo, SC_ComboBoxEditField, widget);
            painter->save();
            painter->setClipRect(editRect);
            if (!combo->currentIcon.isNull()) {
                const QIcon::Mode mode = option->state & State_Enabled ? QIcon::Normal
                                                                       : QIcon::Disabled;
                const QRect iconRect = alignedRect(combo->direction,
                                                   Qt::AlignLeft | Qt::AlignVCenter,
                                                   combo->iconSize, editRect);
                combo->currentIcon.paint(painter, iconRect, Qt::AlignCenter, mode);
                const int iconWidth = combo->iconSize.width() + GapHXs;
                if (combo->direction == Qt::RightToLeft)
                    editRect.setRight(editRect.right() - iconWidth);
                else
                    editRect.setLeft(editRect.left() + iconWidth);
            }
            if (!combo->currentText.isEmpty() && !combo->editable) {
                const QFont font = comboBoxTf.font();
                const QFontMetrics fm(font);
                painter->setFont(font);
                painter->setPen(textColor(comboBoxTf, option->state));
                painter->drawText(editRect,
                                  visualAlignment(combo->direction, combo->textAlignment),
                                  fm.elidedText(combo->currentText, Qt::ElideRight,
                                                editRect.width()));
            }
            painter->restore();
            return;
        }
        break;
    case CE_ItemViewItem:
        if (const auto item = qstyleoption_cast<const QStyleOptionViewItem *>(option)) {
            QStyleOptionViewItem itemOption = *item;
            for (const QPalette::ColorGroup group :
                 {QPalette::Active, QPalette::Inactive, QPalette::Disabled}) {
                itemOption.palette.setColor(group, QPalette::HighlightedText,
                                            item->palette.color(group, QPalette::Text));
            }
            QProxyStyle::drawControl(element, &itemOption, painter, widget);
            return;
        }
        break;
    default:
        break;
    }
    QProxyStyle::drawControl(element, option, painter, widget);
}

// Scroll bars of a scroll area sit inside its frame and float over the
// background without a track. Others are docked with a visible track.
static bool isFloatingScrollBar(const QWidget *widget)
{
    if (!widget)
        return false;
    const QWidget *container = widget->parentWidget();
    return container && qobject_cast<const QAbstractScrollArea *>(container->parentWidget());
}

// The part of a scroll bar of an item view that runs alongside its header,
// which sits in the margin of the viewport.
static int scrollBarHeaderMargin(const QWidget *widget, Qt::Orientation orientation)
{
    if (!isFloatingScrollBar(widget))
        return 0;
    const auto view = qobject_cast<const QAbstractItemView *>(
        widget->parentWidget()->parentWidget());
    if (!view)
        return 0;
    const QPoint viewportPos = view->viewport()->mapTo(view, QPoint());
    const QPoint scrollBarPos = widget->mapTo(view, QPoint());
    if (orientation == Qt::Vertical)
        return qMax(0, viewportPos.y() - scrollBarPos.y());
    if (widget->isRightToLeft()) {
        const int viewportEnd = viewportPos.x() + view->viewport()->width();
        return qMax(0, scrollBarPos.x() + widget->width() - viewportEnd);
    }
    return qMax(0, viewportPos.x() - scrollBarPos.x());
}

// Keeps a transient scroll bar visible for a while after it was shown, then fades it out.
class ScrollBarFader : public QObject
{
public:
    explicit ScrollBarFader(QScrollBar *scrollBar)
        : QObject(scrollBar)
        , m_scrollBar(scrollBar)
    {
        setObjectName(name());
        m_hideTimer.setSingleShot(true);
        m_hideTimer.setInterval(1000);
        connect(&m_hideTimer, &QTimer::timeout, this, [this] {
            if (m_scrollBar->underMouse() || m_scrollBar->isSliderDown())
                m_hideTimer.start();
            else
                m_fade.start();
        });
        m_fade.setStartValue(1.0);
        m_fade.setEndValue(0.0);
        m_fade.setDuration(300);
        connect(&m_fade, &QVariantAnimation::valueChanged, m_scrollBar, [this] {
            m_scrollBar->update();
        });
    }

    static QString name() { return QStringLiteral("QtDesignStyleScrollBarFader"); }

    // QScrollBar clears State_On before the repaint can see it when the event loop
    // handles its flash timer first, so changes since the last paint count, too.
    void update(const QStyleOptionSlider &option)
    {
        const bool changed = m_painted
                             && (option.sliderPosition != m_position
                                 || option.minimum != m_minimum || option.maximum != m_maximum
                                 || option.rect != m_rect || option.state != m_state
                                 || option.activeSubControls != m_activeSubControls);
        m_painted = true;
        m_position = option.sliderPosition;
        m_minimum = option.minimum;
        m_maximum = option.maximum;
        m_rect = option.rect;
        m_state = option.state;
        m_activeSubControls = option.activeSubControls;
        if (changed || option.activeSubControls != QStyle::SC_None
            || (option.state & (QStyle::State_On | QStyle::State_MouseOver | QStyle::State_Sunken))) {
            m_fade.stop();
            m_hideTimer.start();
        }
    }

    qreal opacity() const
    {
        if (m_fade.state() == QAbstractAnimation::Running)
            return m_fade.currentValue().toReal();
        return m_hideTimer.isActive() ? 1.0 : 0.0;
    }

private:
    QScrollBar *m_scrollBar;
    QTimer m_hideTimer;
    QVariantAnimation m_fade;
    bool m_painted = false;
    int m_position = 0;
    int m_minimum = 0;
    int m_maximum = 0;
    QRect m_rect;
    QStyle::State m_state;
    QStyle::SubControls m_activeSubControls;
};

static ScrollBarFader *scrollBarFader(const QWidget *widget)
{
    auto scrollBar = const_cast<QScrollBar *>(qobject_cast<const QScrollBar *>(widget));
    if (!scrollBar)
        return nullptr;
    auto fader = static_cast<ScrollBarFader *>(
        scrollBar->findChild<QObject *>(ScrollBarFader::name(), Qt::FindDirectChildrenOnly));
    return fader ? fader : new ScrollBarFader(scrollBar);
}

static void drawScrollBar(const QStyle *style, const QStyleOptionSlider *option,
                          QPainter *painter, const QWidget *widget)
{
    const bool enabled = option->state & QStyle::State_Enabled;
    const bool sliderActive = option->activeSubControls & QStyle::SC_ScrollBarSlider;
    const bool pressed = sliderActive && (option->state & QStyle::State_Sunken);
    const bool hovered = sliderActive && (option->state & QStyle::State_MouseOver);
    const bool floating = isFloatingScrollBar(widget);

    if (const int headerMargin = scrollBarHeaderMargin(widget, option->orientation)) {
        // Continues the header across the scroll bar.
        QStyleOption headerOption = *option;
        const QRect r = option->rect;
        if (option->orientation == Qt::Vertical) {
            headerOption.rect = QRect(r.x(), r.y(), r.width(), headerMargin);
            headerOption.state |= QStyle::State_Horizontal;
        } else {
            headerOption.rect = QStyle::visualRect(option->direction, r,
                                                   QRect(r.x(), r.y(), headerMargin, r.height()));
            headerOption.state &= ~QStyle::State_Horizontal;
        }
        style->drawControl(QStyle::CE_HeaderEmptyArea, &headerOption, painter, widget);
    }

    if (!floating) {
        const QRect grooveR = style->subControlRect(QStyle::CC_ScrollBar, option,
                                                    QStyle::SC_ScrollBarGroove, widget);
        painter->fillRect(grooveR, creatorColor(pressed ? Theme::Token_Foreground_Muted
                                                        : Theme::Token_Foreground_Subtle));
    }
    if (!enabled || option->maximum <= option->minimum)
        return;

    qreal opacity = 1.0;
    if (style->styleHint(QStyle::SH_ScrollBar_Transient, option, widget)) {
        if (ScrollBarFader *fader = scrollBarFader(widget)) {
            fader->update(*option);
            opacity = fader->opacity();
        }
        if (opacity <= 0)
            return;
    }

    const bool horizontal = option->orientation == Qt::Horizontal;
    const int alongPadding = scrollBarPadding;
    const int acrossPadding = floating ? 0 : scrollBarPadding;
    const int dx = horizontal ? alongPadding : acrossPadding;
    const int dy = horizontal ? acrossPadding : alongPadding;
    const QRect sliderR = style->subControlRect(QStyle::CC_ScrollBar, option,
                                                QStyle::SC_ScrollBarSlider, widget)
                              .adjusted(dx, dy, -dx, -dy);
    const int rounding = qMin(sliderR.width(), sliderR.height()) / 2;
    const Theme::Color thumb = pressed || hovered ? Theme::Token_Stroke_Muted
                                                  : Theme::Token_Foreground_Default;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setOpacity(opacity);
    StyleHelper::drawCardBg(painter, sliderR, creatorColor(thumb), Qt::NoPen, rounding);
    painter->restore();
}

static void drawSlider(const QStyle *style, const QStyleOptionSlider *option, QPainter *painter,
                       const QWidget *widget)
{
    const bool enabled = option->state & QStyle::State_Enabled;
    const bool horizontal = option->orientation == Qt::Horizontal;
    const bool handleActive = option->activeSubControls & QStyle::SC_SliderHandle;
    const bool pressed = handleActive && (option->state & QStyle::State_Sunken);
    const bool hovered = option->state & QStyle::State_MouseOver;

    Theme::Color groove = Theme::Token_Foreground_Default;
    Theme::Color fill = Theme::Token_Accent_Default;
    Theme::Color handle = Theme::Token_Accent_Default;
    if (!enabled) {
        groove = Theme::Token_Foreground_Subtle;
        fill = Theme::Token_Foreground_Default;
        handle = Theme::Token_Text_Subtle;
    } else if (pressed) {
        groove = Theme::Token_Foreground_Muted;
        fill = handle = Theme::Token_Accent_Muted;
    } else if (hovered) {
        groove = Theme::Token_Foreground_Muted;
        fill = handle = Theme::Token_Accent_Subtle;
    }

    const QRect r = option->rect;
    const QRect handleR = style->subControlRect(QStyle::CC_Slider, option,
                                                QStyle::SC_SliderHandle, widget);
    const QPointF handleCenter = QRectF(handleR).center();
    const qreal half = sliderHandleSize / 2.;
    const qreal grooveHalf = sliderGrooveThickness / 2.;
    QRectF trackR;
    QRectF fillR;
    if (horizontal) {
        const qreal cy = r.y() + r.height() / 2.;
        trackR = QRectF(QPointF(r.x() + half, cy - grooveHalf),
                        QPointF(r.right() + 1 - half, cy + grooveHalf));
        fillR = option->upsideDown ? QRectF(QPointF(handleCenter.x(), trackR.top()),
                                            trackR.bottomRight())
                                   : QRectF(trackR.topLeft(),
                                            QPointF(handleCenter.x(), trackR.bottom()));
    } else {
        const qreal cx = r.x() + r.width() / 2.;
        trackR = QRectF(QPointF(cx - grooveHalf, r.y() + half),
                        QPointF(cx + grooveHalf, r.bottom() + 1 - half));
        // QSlider sets upsideDown for a vertical slider that has its minimum at the bottom.
        fillR = option->upsideDown ? QRectF(QPointF(trackR.left(), handleCenter.y()),
                                            trackR.bottomRight())
                                   : QRectF(trackR.topLeft(),
                                            QPointF(trackR.right(), handleCenter.y()));
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    if (option->state & QStyle::State_HasFocus)
        drawFocusRect(painter, r);
    StyleHelper::drawCardBg(painter, trackR, creatorColor(groove), Qt::NoPen, grooveHalf);
    StyleHelper::drawCardBg(painter, fillR, creatorColor(fill), Qt::NoPen, grooveHalf);
    painter->setPen(Qt::NoPen);
    painter->setBrush(creatorColor(handle));
    painter->drawEllipse(handleCenter, half, half);
    painter->restore();
}

void QtDesignStyle::drawComplexControl(ComplexControl control,
                                       const QStyleOptionComplex *option, QPainter *painter,
                                       const QWidget *widget) const
{
    if (handledByBase(widget)) {
        QProxyStyle::drawComplexControl(control, option, painter, widget);
        return;
    }

    switch (control) {
    case CC_ComboBox:
        if (const auto combo = qstyleoption_cast<const QStyleOptionComboBox *>(option)) {
            if (combo->frame)
                drawFieldBackground(painter, option->rect, option->state);
            else
                painter->fillRect(option->rect, option->palette.brush(QPalette::Base));
            if (combo->subControls & SC_ComboBoxArrow) {
                const QRect arrowR = subControlRect(CC_ComboBox, option, SC_ComboBoxArrow,
                                                    widget);
                drawCenteredPixmap(painter, arrowR,
                                   arrowPixmap(ArrowDirection::Down, option->state));
            }
            return;
        }
        break;
    case CC_SpinBox:
        if (const auto spin = qstyleoption_cast<const QStyleOptionSpinBox *>(option)) {
            if (spin->frame)
                drawFieldBackground(painter, option->rect, option->state);
            else
                painter->fillRect(option->rect, option->palette.brush(QPalette::Base));
            const auto drawArrow = [&](SubControl subControl, ArrowDirection direction,
                                       QAbstractSpinBox::StepEnabledFlag stepFlag) {
                if (!(spin->subControls & subControl))
                    return;
                const bool enabled = (spin->state & State_Enabled)
                                     && (spin->stepEnabled & stepFlag);
                const bool active = enabled && (spin->activeSubControls & subControl);
                const State state = (enabled ? State_Enabled : State_None)
                                    | (active ? State_MouseOver : State_None);
                const int shift = direction == ArrowDirection::Up ? PaddingVXxs : -PaddingVXxs;
                QRect r = visualRect(option->direction, option->rect,
                                     subControlRect(CC_SpinBox, option, subControl, widget))
                              .translated(0, shift);
                // Same trailing padding as the arrow of a combo box.
                r.setLeft(r.right() + 1 - PaddingHM - arrowSize().width());
                r.setWidth(arrowSize().width());
                drawCenteredPixmap(painter, visualRect(option->direction, option->rect, r),
                                   arrowPixmap(direction, state));
            };
            drawArrow(SC_SpinBoxUp, ArrowDirection::Up, QAbstractSpinBox::StepUpEnabled);
            drawArrow(SC_SpinBoxDown, ArrowDirection::Down, QAbstractSpinBox::StepDownEnabled);
            return;
        }
        break;
    case CC_ScrollBar:
        if (const auto slider = qstyleoption_cast<const QStyleOptionSlider *>(option)) {
            drawScrollBar(this, slider, painter, widget);
            return;
        }
        break;
    case CC_Slider:
        if (const auto slider = qstyleoption_cast<const QStyleOptionSlider *>(option)) {
            drawSlider(this, slider, painter, widget);
            return;
        }
        break;
    default:
        break;
    }
    QProxyStyle::drawComplexControl(control, option, painter, widget);
}

QSize QtDesignStyle::sizeFromContents(ContentsType type, const QStyleOption *option,
                                      const QSize &size, const QWidget *widget) const
{
    if (handledByBase(widget))
        return QProxyStyle::sizeFromContents(type, option, size, widget);

    switch (type) {
    case CT_PushButton:
        if (const auto button = qstyleoption_cast<const QStyleOptionButton *>(option)) {
            const QFontMetrics fm(pushButtonTf.font());
            int width = fm.size(Qt::TextShowMnemonic, button->text).width();
            if (!button->icon.isNull()) {
                width += button->iconSize.width();
                if (!button->text.isEmpty())
                    width += GapHXs;
            }
            if (button->features & QStyleOptionButton::HasMenu)
                width += GapHXs + arrowSize().width();
            const int height = qMax(pushButtonTf.lineHeight(), button->iconSize.height());
            return {PaddingHL + width + PaddingHL, PaddingVM + height + PaddingVM};
        }
        break;
    case CT_LineEdit:
        return {size.width() + 2 * PaddingHM, qMax(size.height(), fieldHeight())};
    case CT_ComboBox: {
        int width = size.width();
        // QComboBox reserves the bounding rect of its items in its own font, which can be
        // narrower than the text drawn.
        if (const auto combo = qobject_cast<const QComboBox *>(widget)) {
            const QComboBox::SizeAdjustPolicy policy = combo->sizeAdjustPolicy();
            if (policy == QComboBox::AdjustToContents
                || policy == QComboBox::AdjustToContentsOnFirstShow) {
                const QFontMetrics fm(comboBoxTf.font());
                for (int i = 0, count = combo->count(); i < count; ++i) {
                    // Rounded up, as CT_MenuItem measures the items of the popup.
                    int itemWidth = fm.size(0, combo->itemText(i)).width();
                    if (!combo->itemIcon(i).isNull())
                        itemWidth += combo->iconSize().width() + GapHXs;
                    width = qMax(width, itemWidth);
                }
            }
        }
        int comboWidth = PaddingHM + width + comboBoxArrowAreaWidth();
        // The popup is as wide as the combo box. Its items are menu items with a check
        // column, see CT_MenuItem.
        if (proxy()->styleHint(SH_ComboBox_Popup, option, widget)) {
            comboWidth = qMax(comboWidth, roundedFrameWidth + PaddingHXs + glyphSize + GapHXs
                                              + width + PaddingHXs + roundedFrameWidth);
        }
        return {comboWidth,
                qMax(size.height(), PaddingVM + comboBoxTf.lineHeight() + PaddingVM)};
    }
    case CT_SpinBox: {
        const auto spin = qstyleoption_cast<const QStyleOptionSpinBox *>(option);
        const int buttonW = spin && spin->buttonSymbols == QAbstractSpinBox::NoButtons
                                ? 0 : spinBoxButtonWidth();
        return {PaddingHM + size.width() + buttonW, qMax(size.height(), fieldHeight())};
    }
    case CT_ProgressBar:
        if (option && (option->state & State_Horizontal)) {
            const auto bar = qstyleoption_cast<const QStyleOptionProgressBar *>(option);
            const int height = bar && bar->textVisible ? captionTf.lineHeight()
                                                       : progressTrackHeight;
            return {size.width(), qMax(height, progressTrackHeight)};
        }
        break;
    case CT_MenuItem:
        if (const auto item = qstyleoption_cast<const QStyleOptionMenuItem *>(option)) {
            if (item->menuItemType == QStyleOptionMenuItem::Separator) {
                if (item->text.isEmpty())
                    return {size.width(), menuSeparatorHeight};
                const QFontMetrics fm(captionTf.font());
                return {PaddingHXs + fm.horizontalAdvance(item->text) + PaddingHXs,
                        PaddingVXs + captionTf.lineHeight() + PaddingVXs};
            }
            const QFontMetrics fm(menuItemFont(*item));
            const int tabIndex = item->text.indexOf('\t');
            const QString label = tabIndex < 0 ? item->text : item->text.left(tabIndex);
            int width = PaddingHXs + fm.size(Qt::TextShowMnemonic, label).width();
            // QMenu adds the width of the widest shortcut itself.
            if (tabIndex >= 0)
                width += GapHXxl;
            if (item->menuHasCheckableItems || item->maxIconWidth > 0)
                width += glyphSize + GapHXs;
            width += hasSubMenuColumn(widget) ? GapHXs + glyphSize + PaddingHXs : PaddingHXs;
            return {width, menuItemHeight};
        }
        break;
    case CT_HeaderSection:
        if (const auto header = qstyleoption_cast<const QStyleOptionHeader *>(option)) {
            const QFontMetrics fm(headerTf.font());
            int width = PaddingHM + fm.horizontalAdvance(header->text) + PaddingHM;
            if (!header->icon.isNull())
                width += glyphSize + GapHXs;
            if (header->sortIndicator != QStyleOptionHeader::None)
                width += GapHXs + glyphSize;
            return {width, qMax(headerHeight, PaddingVXs + headerTf.lineHeight() + PaddingVXs)};
        }
        break;
    case CT_TabBarTab:
        if (const auto tab = qstyleoption_cast<const QStyleOptionTab *>(option)) {
            const int height = PaddingVM + tabBarTf.lineHeight() + PaddingVM;
            if (isVerticalTab(tab->shape))
                return size.expandedTo({height, tabMinWidth});
            return size.expandedTo({tabMinWidth, height});
        }
        break;
    case CT_ItemViewItem: {
        const QSize base = QProxyStyle::sizeFromContents(type, option, size, widget);
        return {base.width(), qMax(base.height(), itemViewRowHeight)};
    }
    default:
        break;
    }
    return QProxyStyle::sizeFromContents(type, option, size, widget);
}

QRect QtDesignStyle::subElementRect(SubElement element, const QStyleOption *option,
                                    const QWidget *widget) const
{
    if (handledByBase(widget))
        return QProxyStyle::subElementRect(element, option, widget);

    switch (element) {
    case SE_HeaderLabel:
        if (const auto header = qstyleoption_cast<const QStyleOptionHeader *>(option))
            return headerLabelRect(*header);
        break;
    case SE_HeaderArrow:
        if (const auto header = qstyleoption_cast<const QStyleOptionHeader *>(option))
            return headerArrowRect(*header);
        break;
    case SE_PushButtonContents:
        return option->rect.adjusted(PaddingHL, PaddingVM, -PaddingHL, -PaddingVM);
    case SE_PushButtonFocusRect:
    case SE_CheckBoxFocusRect:
    case SE_RadioButtonFocusRect:
        return option->rect;
    case SE_LineEditContents:
        if (const auto frame = qstyleoption_cast<const QStyleOptionFrame *>(option)) {
            if (frame->lineWidth > 0)
                return option->rect.adjusted(PaddingHM, 0, -PaddingHM, 0);
        }
        break;
    case SE_ProgressBarGroove:
    case SE_ProgressBarContents:
    case SE_ProgressBarLabel:
        if (designedProgressBar(option)) {
            const auto bar = qstyleoption_cast<const QStyleOptionProgressBar *>(option);
            if (!bar->textVisible)
                return element == SE_ProgressBarLabel ? QRect() : option->rect;
            const QFontMetrics fm(captionTf.font());
            // Keeps the length of the track while the percentage gains digits.
            const int labelWidth = qMax(fm.horizontalAdvance(bar->text),
                                        fm.horizontalAdvance(QString("100%")));
            const QRect r = option->rect;
            const QRect result = element == SE_ProgressBarLabel
                                     ? QRect(r.right() + 1 - labelWidth, r.y(), labelWidth,
                                             r.height())
                                     : r.adjusted(0, 0, -(labelWidth + GapHM), 0);
            return visualRect(bar->direction, r, result);
        }
        break;
    default:
        break;
    }
    return QProxyStyle::subElementRect(element, option, widget);
}

static QRect scrollBarSliderRect(const QStyleOptionSlider *option, const QRect &r)
{
    const bool horizontal = option->orientation == Qt::Horizontal;
    const int length = horizontal ? r.width() : r.height();
    const qint64 range = qint64(option->maximum) - option->minimum;
    int sliderLength = length;
    if (range > 0) {
        sliderLength = int(qint64(option->pageStep) * length / (range + option->pageStep));
        sliderLength = qBound(qMin(scrollBarSliderMin, length), sliderLength, length);
    }
    const int position = QStyle::sliderPositionFromValue(option->minimum, option->maximum,
                                                         option->sliderPosition,
                                                         length - sliderLength,
                                                         option->upsideDown);
    return horizontal ? QRect(r.x() + position, r.y(), sliderLength, r.height())
                      : QRect(r.x(), r.y() + position, r.width(), sliderLength);
}

static QRect sliderHandleRect(const QStyleOptionSlider *option)
{
    const QRect r = option->rect;
    if (option->orientation == Qt::Horizontal) {
        const int position = QStyle::sliderPositionFromValue(option->minimum, option->maximum,
                                                             option->sliderPosition,
                                                             r.width() - sliderHandleSize,
                                                             option->upsideDown);
        return {r.x() + position, r.y() + (r.height() - sliderHandleSize) / 2,
                sliderHandleSize, sliderHandleSize};
    }
    const int position = QStyle::sliderPositionFromValue(option->minimum, option->maximum,
                                                         option->sliderPosition,
                                                         r.height() - sliderHandleSize,
                                                         option->upsideDown);
    return {r.x() + (r.width() - sliderHandleSize) / 2, r.y() + position,
            sliderHandleSize, sliderHandleSize};
}

QRect QtDesignStyle::subControlRect(ComplexControl control, const QStyleOptionComplex *option,
                                    SubControl subControl, const QWidget *widget) const
{
    if (handledByBase(widget))
        return QProxyStyle::subControlRect(control, option, subControl, widget);

    const QRect r = option->rect;
    switch (control) {
    case CC_ComboBox: {
        const auto combo = qstyleoption_cast<const QStyleOptionComboBox *>(option);
        const int arrowAreaWidth = comboBoxArrowAreaWidth();
        switch (subControl) {
        case SC_ComboBoxFrame:
        case SC_ComboBoxListBoxPopup:
            return r;
        case SC_ComboBoxArrow:
            return visualRect(option->direction, r,
                              {r.right() + 1 - arrowAreaWidth, r.y(), arrowAreaWidth,
                               r.height()});
        case SC_ComboBoxEditField: {
            const int frame = combo && combo->frame ? 1 : 0;
            return visualRect(option->direction, r,
                              r.adjusted(PaddingHM, frame, -arrowAreaWidth, -frame));
        }
        default:
            break;
        }
        break;
    }
    case CC_SpinBox: {
        const auto spin = qstyleoption_cast<const QStyleOptionSpinBox *>(option);
        const bool frame = spin && spin->frame;
        const int buttonW = spin && spin->buttonSymbols == QAbstractSpinBox::NoButtons
                                ? 0 : spinBoxButtonWidth();
        switch (subControl) {
        case SC_SpinBoxFrame:
            return r;
        case SC_SpinBoxEditField:
            return visualRect(option->direction, r,
                              frame ? r.adjusted(PaddingHM, 1, -buttonW, -1)
                                    : r.adjusted(0, 0, -buttonW, 0));
        case SC_SpinBoxUp:
            return visualRect(option->direction, r,
                              {r.right() + 1 - buttonW, r.y(), buttonW, r.height() / 2});
        case SC_SpinBoxDown:
            return visualRect(option->direction, r,
                              {r.right() + 1 - buttonW, r.y() + r.height() / 2, buttonW,
                               r.height() - r.height() / 2});
        default:
            break;
        }
        break;
    }
    case CC_ScrollBar:
        if (const auto slider = qstyleoption_cast<const QStyleOptionSlider *>(option)) {
            const bool horizontal = slider->orientation == Qt::Horizontal;
            const int headerMargin = scrollBarHeaderMargin(widget, slider->orientation);
            const QRect grooveR = horizontal ? r.adjusted(headerMargin, 0, 0, 0)
                                             : r.adjusted(0, headerMargin, 0, 0);
            const QRect sliderR = scrollBarSliderRect(slider, grooveR);
            QRect result;
            switch (subControl) {
            case SC_ScrollBarAddLine:
            case SC_ScrollBarSubLine:
                return {};
            case SC_ScrollBarGroove:
                result = grooveR;
                break;
            case SC_ScrollBarSlider:
                result = sliderR;
                break;
            case SC_ScrollBarSubPage:
                result = horizontal
                             ? QRect(grooveR.topLeft(), QPoint(sliderR.left() - 1, grooveR.bottom()))
                             : QRect(grooveR.topLeft(), QPoint(grooveR.right(), sliderR.top() - 1));
                break;
            case SC_ScrollBarAddPage:
                result = horizontal
                             ? QRect(QPoint(sliderR.right() + 1, grooveR.top()), grooveR.bottomRight())
                             : QRect(QPoint(grooveR.left(), sliderR.bottom() + 1),
                                     grooveR.bottomRight());
                break;
            default:
                return QProxyStyle::subControlRect(control, option, subControl, widget);
            }
            return visualRect(slider->direction, r, result);
        }
        break;
    case CC_Slider:
        if (const auto slider = qstyleoption_cast<const QStyleOptionSlider *>(option)) {
            switch (subControl) {
            case SC_SliderGroove:
                return r;
            case SC_SliderHandle:
                return sliderHandleRect(slider);
            default:
                break;
            }
        }
        break;
    default:
        break;
    }
    return QProxyStyle::subControlRect(control, option, subControl, widget);
}

QStyle::SubControl QtDesignStyle::hitTestComplexControl(ComplexControl control,
                                                        const QStyleOptionComplex *option,
                                                        const QPoint &position,
                                                        const QWidget *widget) const
{
    if (handledByBase(widget))
        return QProxyStyle::hitTestComplexControl(control, option, position, widget);

    const auto firstHit = [&](std::initializer_list<SubControl> subControls) {
        for (const SubControl subControl : subControls) {
            if (subControlRect(control, option, subControl, widget).contains(position))
                return subControl;
        }
        return SC_None;
    };

    switch (control) {
    case CC_ScrollBar:
        return firstHit({SC_ScrollBarSlider, SC_ScrollBarSubPage, SC_ScrollBarAddPage,
                         SC_ScrollBarGroove});
    case CC_Slider:
        return firstHit({SC_SliderHandle, SC_SliderGroove});
    default:
        break;
    }
    return QProxyStyle::hitTestComplexControl(control, option, position, widget);
}

int QtDesignStyle::pixelMetric(PixelMetric metric, const QStyleOption *option,
                               const QWidget *widget) const
{
    if (handledByBase(widget))
        return QProxyStyle::pixelMetric(metric, option, widget);

    switch (metric) {
    case PM_IndicatorWidth:
    case PM_ExclusiveIndicatorWidth:
        return indicatorSize.width();
    case PM_IndicatorHeight:
    case PM_ExclusiveIndicatorHeight:
        return indicatorSize.height();
    case PM_CheckBoxLabelSpacing:
    case PM_RadioButtonLabelSpacing:
        return GapHM;
    case PM_ButtonShiftHorizontal:
    case PM_ButtonShiftVertical:
    case PM_TabBarTabShiftHorizontal:
    case PM_TabBarTabShiftVertical:
        return 0;
    case PM_TabBarTabHSpace:
        return PaddingHL + PaddingHL;
    case PM_TabCloseIndicatorWidth:
    case PM_TabCloseIndicatorHeight:
        if (widget && widget->property(StyleHelper::C_TABBAR_PINNED_DOCUMENT).toBool())
            break;
        return glyphSize;
    case PM_TabBarTabVSpace:
        return PaddingVM + PaddingVM;
    case PM_DefaultFrameWidth:
        // Keeps the square corners of a viewport inside the rounded frame.
        if (qobject_cast<const QFrame *>(widget))
            return roundedFrameWidth;
        break;
    case PM_ScrollBarExtent:
        return scrollBarExtent;
    case PM_ScrollView_ScrollBarOverlap:
        // Transient scroll bars float over the content.
        return proxy()->styleHint(SH_ScrollBar_Transient, option, widget) ? scrollBarExtent : 0;
    case PM_ScrollBarSliderMin:
        return scrollBarSliderMin;
    case PM_SliderThickness:
        return sliderThickness;
    case PM_SliderLength:
    case PM_SliderControlThickness:
        return sliderHandleSize;
    case PM_SliderSpaceAvailable:
        if (const auto slider = qstyleoption_cast<const QStyleOptionSlider *>(option)) {
            const int length = slider->orientation == Qt::Horizontal ? slider->rect.width()
                                                                     : slider->rect.height();
            return length - sliderHandleSize;
        }
        break;
    case PM_MenuPanelWidth:
        return 1;
    case PM_MenuHMargin:
        return PaddingHM - 1;
    case PM_MenuVMargin:
        // The popup of a combo box gets no horizontal margin, its items reach the frame.
        if (qobject_cast<const QComboBox *>(widget))
            return 0;
        return PaddingVM - 1;
    case PM_MenuDesktopFrameWidth:
        return 0;
    case PM_SubMenuOverlap:
        return -PaddingHXs;
    case PM_ToolTipLabelFrameWidth:
        return PaddingVM - 1;
    case PM_TreeViewIndentation:
        return treeViewIndentation;
    case PM_LayoutLeftMargin:
    case PM_LayoutRightMargin:
        return widget && widget->isWindow() ? PaddingHXl : PaddingHL;
    case PM_LayoutTopMargin:
    case PM_LayoutBottomMargin:
        return widget && widget->isWindow() ? PaddingVXl : PaddingVL;
    case PM_LayoutHorizontalSpacing:
        return GapHM;
    case PM_LayoutVerticalSpacing:
        return GapVM;
    default:
        break;
    }
    return QProxyStyle::pixelMetric(metric, option, widget);
}

int QtDesignStyle::styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                             QStyleHintReturn *returnData) const
{
    if (handledByBase(widget))
        return QProxyStyle::styleHint(hint, option, widget, returnData);

    switch (hint) {
    case SH_ItemView_ShowDecorationSelected:
        return 1;
    case SH_Slider_AbsoluteSetButtons:
        return Qt::LeftButton;
    case SH_ScrollBar_ContextMenu:
        return 1;
    case SH_ScrollBar_Transient:
        if (!isFloatingScrollBar(widget))
            return 0;
        if (m_transientScrollBars)
            return *m_transientScrollBars;
        break;
    case SH_Menu_AllowActiveAndDisabled:
        return 0;
    case SH_ToolTip_Mask:
    case SH_Menu_Mask:
        return 0;
    default:
        break;
    }
    return QProxyStyle::styleHint(hint, option, widget, returnData);
}

QIcon QtDesignStyle::standardIcon(StandardPixmap standardIcon, const QStyleOption *option,
                                  const QWidget *widget) const
{
    if (!handledByBase(widget) && standardIcon == SP_TabCloseButton) {
        static const QIcon tabClose = Icons::CLOSE_FOREGROUND.icon();
        return tabClose;
    }
    return QProxyStyle::standardIcon(standardIcon, option, widget);
}

static bool isToolTip(const QWidget *widget)
{
    // Utils::Internal::TipLabel only fakes this class name through metaObject().
    return qstrcmp(widget->metaObject()->className(), "QTipLabel") == 0;
}

static bool hasPopupPanel(const QComboBox *combo)
{
    QStyleOptionComboBox option;
    option.initFrom(combo);
    option.editable = combo->isEditable();
    return combo->style()->styleHint(QStyle::SH_ComboBox_Popup, &option, combo);
}

static bool hasRoundedPopupPanel(const QWidget *widget)
{
    return qobject_cast<const QMenu *>(widget) || isToolTip(widget);
}

// Lets the rounded corners of a popup panel show what is below the popup.
static void setTranslucentPopup(QWidget *popup, bool translucent)
{
    // On Windows, only frameless windows can be translucent. Changing the
    // flags would hide a visible window.
    if (translucent && !popup->isVisible())
        popup->setWindowFlag(Qt::FramelessWindowHint);
    popup->setAttribute(Qt::WA_TranslucentBackground, translucent);
}

void QtDesignStyle::polish(QWidget *widget)
{
    QProxyStyle::polish(widget);

    // The popup draws a rounded panel. Its window gets created before it is
    // polished, which is too late to make it translucent.
    if (auto combo = qobject_cast<QComboBox *>(widget))
        setTranslucentPopup(combo->view()->window(), hasPopupPanel(combo));

    if (handledByBase(widget))
        return;

    if (qobject_cast<QAbstractButton *>(widget) || qobject_cast<QLineEdit *>(widget)
        || qobject_cast<QComboBox *>(widget) || qobject_cast<QAbstractSpinBox *>(widget)
        || qobject_cast<QAbstractSlider *>(widget) || qobject_cast<QTabBar *>(widget)) {
        widget->setAttribute(Qt::WA_Hover);
    }

    // The fields draw their own focus rect.
    if (qobject_cast<QLineEdit *>(widget) || qobject_cast<QComboBox *>(widget)
        || qobject_cast<QAbstractSpinBox *>(widget)) {
        widget->setAttribute(Qt::WA_MacShowFocusRect, false);
    }

    if (auto view = qobject_cast<QAbstractItemView *>(widget))
        view->viewport()->setAttribute(Qt::WA_Hover);

    // A floating scroll bar paints no track, so what is behind it must be
    // painted first.
    if (qobject_cast<QScrollBar *>(widget) && isFloatingScrollBar(widget))
        widget->setAttribute(Qt::WA_OpaquePaintEvent, false);

    // A header has no background of its own, like a tab bar.
    if (auto header = qobject_cast<QHeaderView *>(widget))
        header->viewport()->setAutoFillBackground(false);

    if (hasRoundedPopupPanel(widget))
        setTranslucentPopup(widget, true);

    if (isToolTip(widget)) {
        QPalette palette = widget->palette();
        palette.setColor(QPalette::ToolTipText, creatorColor(Theme::Token_Text_Default));
        palette.setColor(QPalette::ToolTipBase, creatorColor(Theme::Token_Background_Muted));
        widget->setPalette(palette);
    }

    // QMenu reserves the shortcut column with its own font.
    if (auto menu = qobject_cast<QMenu *>(widget))
        menu->setFont(menuItemTf.font());

    if (auto tabBar = qobject_cast<QTabBar *>(widget)) {
        tabBar->setFont(tabBarTf.font());
        for (int i = 0, count = tabBar->count(); i < count; ++i) {
            for (const QTabBar::ButtonPosition position : {QTabBar::LeftSide, QTabBar::RightSide}) {
                if (QWidget *tabButton = tabBar->tabButton(i, position)) {
                    tabButton->setStyle(this);
                    tabButton->resize(tabButton->sizeHint());
                }
            }
        }
    }
}

void QtDesignStyle::unpolish(QWidget *widget)
{
    if (hasRoundedPopupPanel(widget))
        setTranslucentPopup(widget, false);
    if (auto combo = qobject_cast<QComboBox *>(widget))
        setTranslucentPopup(combo->view()->window(), false);
    if (auto header = qobject_cast<QHeaderView *>(widget))
        header->viewport()->setAutoFillBackground(true);
    if (qobject_cast<QScrollBar *>(widget) && isFloatingScrollBar(widget)
        && !handledByBase(widget)) {
        widget->setAttribute(Qt::WA_OpaquePaintEvent, true);
    }
    QProxyStyle::unpolish(widget);
}

} // namespace Utils
