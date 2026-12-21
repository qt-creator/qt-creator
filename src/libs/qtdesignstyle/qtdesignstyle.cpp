// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtdesignstyle.h"

#include "qtdesignicons.h"
#include "qtdesignpainter.h"
#include "qtdesigntokens.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QCursor>
#include <QEvent>
#include <QFrame>
#include <QHeaderView>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMetaEnum>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QProxyStyle>
#include <QScrollBar>
#include <QSlider>
#include <QStyleOption>
#include <QTabBar>
#include <QTimer>
#include <QVariantAnimation>
#include <QWizard>

#include <algorithm>
#include <functional>

using namespace QtDesign;
using namespace QtDesign::SpacingTokens;
using namespace QtDesign::SizeTokens;

/*!
    \class QtDesignStyle

    \brief The QtDesignStyle class draws standard Qt widgets the way the Qt
    Design System components look.

    It is based on QCommonStyle, which draws the elements that it does not
    draw itself.

    The colors follow the color scheme of the platform, unless
    setColorScheme() picks one.

    Controls that the Qt Design System defines in a small size, such as push
    buttons, combo boxes, line edits, spin boxes, tab bars, progress bars and
    scroll bars, use it when they or one of their parents have the
    "qtDesignSize" property set to "small". A child goes back to the regular
    size with "regular".

    The colors, spacings, corner radii and fonts are design tokens. They can be
    loaded with loadTokens() from a file in the format of the Design Tokens
    Community Group, or from the file that the QT_DESIGN_STYLE_TOKENS
    environment variable names when the first instance of the style is
    created.

    A QTabBar with the "qtDesignTabBarAutoHideCloseButtons" property set to
    \c true shows the close button only on the current tab and on the tab
    that the pointer is over.

    The Qt Design System has underlined and filled tabs. A QTabBar draws
    underlined ones, unless its "qtDesignTabBarType" property is set to
    "filled". Filled tabs look like a row of list buttons, of which the
    current one is filled, and the tab bar draws no base. The gap after a
    filled tab belongs to that tab, so the tab also reacts to the pointer
    and to clicks in the gap.
*/

constexpr char sizeProperty[] = "qtDesignSize";
constexpr char autoHideCloseButtonsProperty[] = "qtDesignTabBarAutoHideCloseButtons";
constexpr char tabBarTypeProperty[] = "qtDesignTabBarType";

constexpr TextFormat tabBarTf {Token::Text_Muted, UiElementH5};
constexpr TextFormat smallTabBarTf {Token::Text_Muted, UiElementLabelMediumDefault};
constexpr TextFormat filledTabTf {Token::Text_Default, UiElementIconStandard};
constexpr TextFormat pushButtonTf {Token::Text_Default, UiElementButtonMedium};
constexpr TextFormat smallPushButtonTf {Token::Text_Default, UiElementButtonSmall};
constexpr TextFormat fieldTf {Token::Text_Default, UiElementBody2};
constexpr TextFormat comboBoxTf {Token::Text_Default, UiElementLabelMediumDefault};
constexpr TextFormat menuItemTf {Token::Text_Default, UiElementLabelMediumDefault};
constexpr TextFormat headerTf {Token::Text_Muted, UiElementLabelMedium};
constexpr TextFormat captionTf {Token::Text_Muted, UiElementCaption};

static const int &glyphSize = IconSize;
static const int &roundedFrameWidth = PrimitiveXxs;
static const int &frameRadius = RadiusS;
static const int &scrollBarExtent = PrimitiveM;
static const int &smallScrollBarExtent = PrimitiveXs;
static const int &scrollBarPadding = ScrollBarInset;
static const int &scrollBarSliderMin = PrimitiveXxl;
static const int &sliderGrooveThickness = PrimitiveXs;
static const int &sliderHandleSize = PrimitiveL;
static const int &sliderThickness = PrimitiveXl;
static const int &progressTrackHeight = PrimitiveS;
static const int &smallProgressTrackHeight = PrimitiveXs;
static const int &menuItemHeight = PrimitiveXxl;
static int menuSeparatorHeight() { return PaddingVXs + StrokeWidth + PaddingVXs; }
static int headerHeight() { return PaddingVXs + glyphSize + PaddingVXs; }
static int itemViewRowHeight() { return PaddingVXs + glyphSize + PaddingVXs; }
static int treeViewIndentation() { return glyphSize + GapHXs; }
static const int &tabMinWidth = TabMinWidth;
static const int &smallTabMinWidth = SmallTabMinWidth;
static int smallFieldHeight() { return PaddingVXs + glyphSize + PaddingVXs; }
// The label of a button has a padding of its own inside the padding of the button.
static int pushButtonPadding() { return PaddingHL + PaddingHXs; }
static const int &smallPushButtonPadding = PaddingHM;

static int mnemonicFlag(const QStyle *style, const QStyleOption *option, const QWidget *widget)
{
    return style->styleHint(QStyle::SH_UnderlineShortcut, option, widget)
               ? Qt::TextShowMnemonic : Qt::TextHideMnemonic;
}

static QColor textColor(const TextFormat &tf, QStyle::State state)
{
    return state & QStyle::State_Enabled ? tf.color() : tokenColor(Token::Text_Subtle);
}

// The size comes from the closest widget that has the property, starting
// with the widget itself.
static bool isSmall(const QWidget *widget)
{
    for (const QWidget *w = widget; w; w = w->parentWidget()) {
        const QVariant size = w->property(sizeProperty);
        if (size.isValid())
            return size.toString().compare(QLatin1String("small"), Qt::CaseInsensitive) == 0;
    }
    return false;
}

static bool isSmall(const QStyleOption *, const QWidget *widget)
{
    return isSmall(widget);
}

// The small fields have a fixed height, the others grow with their content.
static int fieldHeight(int contentsHeight, bool small)
{
    if (small)
        return smallFieldHeight();
    return qMax(contentsHeight, PaddingVS + fieldTf.lineHeight() + PaddingVS);
}

static const TextFormat &pushButtonFormat(bool small)
{
    return small ? smallPushButtonTf : pushButtonTf;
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

static int comboBoxPadding(bool small)
{
    return small ? PaddingHXs : PaddingHM;
}

static int comboBoxArrowAreaWidth(bool small)
{
    return (small ? GapHXs : GapHM) + arrowSize().width() + comboBoxPadding(small);
}

static void drawCenteredPixmap(QPainter *painter, const QRect &rect, const QPixmap &pixmap)
{
    const QSize size = pixmap.deviceIndependentSize().toSize();
    painter->drawPixmap(rect.x() + (rect.width() - size.width()) / 2,
                        rect.y() + (rect.height() - size.height()) / 2, pixmap);
}

static bool autoHidesCloseButtons(const QWidget *tabButton)
{
    const QWidget *tabBar = tabButton ? tabButton->parentWidget() : nullptr;
    return tabBar && tabBar->property(autoHideCloseButtonsProperty).toBool();
}

static bool isCurrentOrHoveredTab(const QWidget *tabButton)
{
    const auto tabBar = tabButton ? qobject_cast<const QTabBar *>(tabButton->parentWidget())
                                  : nullptr;
    if (!tabBar)
        return true;
    const QPoint position = tabBar->mapFromGlobal(QCursor::pos());
    for (int i = 0, count = tabBar->count(); i < count; ++i) {
        if (tabBar->tabButton(i, QTabBar::RightSide) == tabButton
            || tabBar->tabButton(i, QTabBar::LeftSide) == tabButton) {
            return i == tabBar->currentIndex()
                   || (tabBar->underMouse() && tabBar->tabRect(i).contains(position));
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
    drawCardBg(painter, rect, Qt::NoBrush, QPen(tokenColor(Token::Stroke_Subtle), StrokeWidth),
               frameRadius);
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

static bool hasFilledTabs(const QWidget *widget)
{
    return qobject_cast<const QTabBar *>(widget)
           && widget->property(tabBarTypeProperty).toString()
                      .compare(QLatin1String("filled"), Qt::CaseInsensitive) == 0;
}

static const TextFormat &tabTextFormat(const QWidget *widget)
{
    if (hasFilledTabs(widget))
        return filledTabTf;
    return isSmall(widget) ? smallTabBarTf : tabBarTf;
}

// The text of the current tab has the default color.
static QColor tabTextColor(const TextFormat &tf, QStyle::State state)
{
    if ((state & QStyle::State_Enabled) && (state & QStyle::State_Selected))
        return tokenColor(Token::Text_Default);
    return textColor(tf, state);
}

// Filled tabs are a gap apart. Every tab includes the gap after it, the last one too, so that
// the size of a tab does not depend on its position: QTabBar::moveTab() does not lay out the
// tabs again.
static QMargins filledTabGap(const QStyleOptionTab *tab)
{
    return tabMargins(tab, 0, isVerticalTab(tab->shape) ? GapVM : GapHM);
}

static QStyleOptionTab withoutFilledTabGap(const QStyleOptionTab *tab)
{
    QStyleOptionTab result = *tab;
    result.rect -= filledTabGap(tab);
    return result;
}

// Tertiary and ghost buttons have no checked look of their own.
static QStyle::State checkedAsSunken(QStyle::State state)
{
    return state & QStyle::State_On ? state | QStyle::State_Sunken : state;
}

static bool designedProgressBar(const QStyleOption *option)
{
    const auto bar = qstyleoption_cast<const QStyleOptionProgressBar *>(option);
    return bar && (bar->state & QStyle::State_Horizontal);
}

static bool isBusy(const QStyleOptionProgressBar *bar)
{
    return bar->minimum == 0 && bar->maximum == 0;
}

// Repaints a busy progress bar while it is visible. Painting the bar starts the
// animation again after it stopped.
class BusyProgressAnimator : public QObject
{
public:
    explicit BusyProgressAnimator(QProgressBar *progressBar)
        : QObject(progressBar)
        , m_progressBar(progressBar)
    {
        setObjectName(name());
        m_animation.setStartValue(0.0);
        m_animation.setEndValue(1.0);
        m_animation.setDuration(1500);
        m_animation.setLoopCount(-1);
        connect(&m_animation, &QVariantAnimation::valueChanged, m_progressBar, [this] {
            const bool busy = m_progressBar->minimum() == 0 && m_progressBar->maximum() == 0;
            if (busy && m_progressBar->isVisible() && m_progressBar->isEnabled())
                m_progressBar->update();
            else
                m_animation.stop();
        });
    }

    static QString name() { return QStringLiteral("QtDesignStyleBusyProgressAnimator"); }

    qreal phase()
    {
        if (m_animation.state() != QAbstractAnimation::Running)
            m_animation.start();
        return m_animation.currentValue().toReal();
    }

private:
    QProgressBar *m_progressBar;
    QVariantAnimation m_animation;
};

static qreal busyPhase(const QWidget *widget)
{
    auto progressBar = const_cast<QProgressBar *>(qobject_cast<const QProgressBar *>(widget));
    if (!progressBar)
        return 0.;
    auto animator = static_cast<BusyProgressAnimator *>(progressBar->findChild<QObject *>(
        BusyProgressAnimator::name(), Qt::FindDirectChildrenOnly));
    return (animator ? animator : new BusyProgressAnimator(progressBar))->phase();
}

static qreal progressFraction(const QStyleOptionProgressBar *bar)
{
    const qint64 span = qint64(bar->maximum) - bar->minimum;
    if (span <= 0)
        return 0.;
    return qBound(0., qreal(qint64(bar->progress) - bar->minimum) / span, 1.);
}

static Token itemViewBackground(QStyle::State state)
{
    return state & QStyle::State_Selected ? Token::Foreground_Muted
                                          : Token::Foreground_Subtle;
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
        painter->fillRect(r, tokenColor(Token::Foreground_Muted));
    else if (enabled && (header->state & QStyle::State_MouseOver))
        painter->fillRect(r, tokenColor(Token::Foreground_Subtle));

    const QColor line = tokenColor(Token::Stroke_Subtle);
    const bool last = header->position == QStyleOptionHeader::End
                      || header->position == QStyleOptionHeader::OnlyOneSection;
    if (header->orientation == Qt::Horizontal) {
        painter->fillRect(QRect(r.left(), r.bottom() + 1 - StrokeWidth, r.width(), StrokeWidth),
                          line);
        if (!last) {
            const int x = header->direction == Qt::RightToLeft ? r.left() : r.right();
            painter->fillRect(QRect(x, r.top() + PaddingVXs, 1, r.height() - 2 * PaddingVXs),
                              line);
        }
    } else {
        painter->fillRect(QRect(r.right(), r.top(), 1, r.height()), line);
        if (!last) {
            painter->fillRect(QRect(r.left() + PaddingHXs, r.bottom(),
                                    r.width() - 2 * PaddingHXs, StrokeWidth), line);
        }
    }
}

static bool hasItemViewHighlight(QStyle::State state)
{
    return (state & QStyle::State_Enabled)
           && (state & (QStyle::State_Selected | QStyle::State_MouseOver));
}

/*!
    Creates the style.
*/
QtDesignStyle::QtDesignStyle()
{
    // Watches for changes of the size and tab bar type properties.
    if (qApp)
        qApp->installEventFilter(this);

    static const bool tokensLoaded = [] {
        const QString fileName = qEnvironmentVariable("QT_DESIGN_STYLE_TOKENS");
        if (fileName.isEmpty())
            return false;
        QString errorMessage;
        if (!QtDesign::loadTokens(fileName, &errorMessage)) {
            qWarning("Cannot load the design tokens from %s: %s", qPrintable(fileName),
                     qPrintable(errorMessage));
            return false;
        }
        return true;
    }();
    Q_UNUSED(tokensLoaded)
}

// Also finds the style behind a proxy style that wraps it.
static bool usesDesignStyle(const QWidget *widget)
{
    for (QStyle *style = widget->style(); style;) {
        if (qobject_cast<QtDesignStyle *>(style))
            return true;
        const auto proxy = qobject_cast<QProxyStyle *>(style);
        style = proxy ? proxy->baseStyle() : nullptr;
    }
    return false;
}

// Polishing picks the fonts, and the style change makes the widgets compute
// their size hints again.
static void refreshWidgets(QWidget *widget)
{
    QList<QWidget *> widgets = widget->findChildren<QWidget *>();
    widgets.prepend(widget);
    for (QWidget *w : std::as_const(widgets)) {
        if (!w->testAttribute(Qt::WA_WState_Polished))
            continue;
        if (usesDesignStyle(w)) {
            w->style()->unpolish(w);
            w->style()->polish(w);
        }
        QEvent event(QEvent::StyleChange);
        QCoreApplication::sendEvent(w, &event);
        w->updateGeometry();
        w->update();
    }
}

bool QtDesignStyle::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::DynamicPropertyChange && watched->isWidgetType()) {
        const QByteArray name = static_cast<QDynamicPropertyChangeEvent *>(event)->propertyName();
        if (name == sizeProperty || name == tabBarTypeProperty)
            refreshWidgets(static_cast<QWidget *>(watched));
    }
    return QCommonStyle::eventFilter(watched, event);
}

QtDesignStyle::~QtDesignStyle() = default;

/*!
    Sets the color \a scheme of all instances of the style.

    With Qt::ColorScheme::Unknown, which is the default, the colors follow the
    color scheme of the platform.
*/
void QtDesignStyle::setColorScheme(Qt::ColorScheme scheme)
{
    if (scheme == colorScheme())
        return;
    setColorSchemeOverride(scheme);
    // Resolves the roles of the application palette that were not set
    // explicitly against the standard palette of the new scheme.
    if (qobject_cast<QtDesignStyle *>(QApplication::style()))
        QApplication::setPalette(QApplication::palette());
    for (QWidget *widget : QApplication::allWidgets())
        widget->update();
}

/*!
    Loads the design tokens of all instances of the style from \a fileName,
    and updates the widgets. The file is a token file or a resolver document
    in the format of the Design Tokens Community Group, version 2025.10.

    Tokens that the file does not set get their default values. Unknown or
    invalid tokens are reported with a warning and skipped.

    Returns whether the file could be read. Otherwise, \a errorMessage tells
    why, and the tokens do not change.

    \sa tokensToJson()
*/
bool QtDesignStyle::loadTokens(const QString &fileName, QString *errorMessage)
{
    if (!QtDesign::loadTokens(fileName, errorMessage))
        return false;
    if (qobject_cast<QtDesignStyle *>(QApplication::style()))
        QApplication::setPalette(QApplication::palette());
    for (QWidget *widget : QApplication::topLevelWidgets())
        refreshWidgets(widget);
    return true;
}

/*!
    Returns the current design tokens as a resolver document of the Design
    Tokens Community Group format, which loadTokens() reads. This is a
    template for a file of your own.
*/
QByteArray QtDesignStyle::tokensToJson()
{
    return QtDesign::tokensToJson();
}

/*!
    Returns the color scheme set with setColorScheme().
*/
Qt::ColorScheme QtDesignStyle::colorScheme()
{
    return colorSchemeOverride();
}

QPalette QtDesignStyle::standardPalette() const
{
    return tokenPalette();
}

/*!
    Replaces the colors of \a palette with the ones of the current color scheme,
    unless they were set explicitly.
*/
void QtDesignStyle::polish(QPalette &palette)
{
    const QPalette tokens = tokenPalette();
    for (int role = 0; role < QPalette::NColorRoles; ++role) {
        const auto colorRole = QPalette::ColorRole(role);
        for (const QPalette::ColorGroup group :
             {QPalette::Active, QPalette::Inactive, QPalette::Disabled}) {
            if (!palette.isBrushSet(group, colorRole))
                palette.setBrush(group, colorRole, tokens.brush(group, colorRole));
        }
    }
}

/*!
    Leaves the widgets for which \a usesFallback returns \c true to \a style,
    for example the tool bars of an application that draws them in its own way.

    The style takes ownership of \a style.
*/
void QtDesignStyle::setFallbackStyle(QStyle *style,
                                     const std::function<bool(const QWidget *)> &usesFallback)
{
    if (m_fallbackStyle != style)
        delete m_fallbackStyle;
    m_fallbackStyle = style;
    if (m_fallbackStyle)
        m_fallbackStyle->setParent(this);
    m_usesFallback = usesFallback;
}

/*!
    Returns the style that setFallbackStyle() set, or \c nullptr.
*/
QStyle *QtDesignStyle::fallbackStyle() const
{
    return m_fallbackStyle;
}

bool QtDesignStyle::usesFallback(const QWidget *widget) const
{
    return widget && m_fallbackStyle && m_usesFallback && m_usesFallback(widget);
}

/*!
    Sets whether the scroll bars of scroll areas are \a transient: they float
    over the content and fade out when it is not scrolled.

    By default, QCommonStyle decides.
*/
void QtDesignStyle::setTransientScrollBars(bool transient)
{
    if (m_transientScrollBars == transient)
        return;
    m_transientScrollBars = transient;
    // Scroll bars and scroll areas read the hint again on a style change.
    for (QWidget *widget : QApplication::allWidgets()) {
        if (widget->style() != this && widget->style() != proxy())
            continue;
        if (qobject_cast<QScrollBar *>(widget) || qobject_cast<QAbstractScrollArea *>(widget)) {
            QEvent event(QEvent::StyleChange);
            QCoreApplication::sendEvent(widget, &event);
        }
    }
}

static void drawArrow(QPainter *painter, const QRect &rect, QStyle::PrimitiveElement element,
                      QStyle::State state)
{
    const QPixmap pixmap = arrowPixmap(ArrowDirection::Down, state);
    const QSizeF pixmapSize = pixmap.deviceIndependentSize();
    const qreal extent = std::min({qreal(rect.width()), qreal(rect.height()), pixmapSize.width()});
    qreal angle = 0;
    switch (element) {
    case QStyle::PE_IndicatorArrowUp:
        angle = 180;
        break;
    case QStyle::PE_IndicatorArrowLeft:
        angle = 90;
        break;
    case QStyle::PE_IndicatorArrowRight:
        angle = -90;
        break;
    default:
        break;
    }
    painter->save();
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->translate(QRectF(rect).center());
    painter->rotate(angle);
    painter->drawPixmap(QRectF(-extent / 2, -extent / 2, extent, extent), pixmap,
                        QRectF(QPointF(), pixmap.size()));
    painter->restore();
}

// Draws the grip dots of tool bar handles and size grips.
static void drawGripDots(QPainter *painter, const QPoint &origin, int columns, int rows,
                         const std::function<bool(int, int)> &visible = {})
{
    const QColor color = tokenColor(Token::Stroke_Muted);
    constexpr int dot = 2;
    constexpr int pitch = 3;
    for (int column = 0; column < columns; ++column) {
        for (int row = 0; row < rows; ++row) {
            if (!visible || visible(column, row)) {
                painter->fillRect(origin.x() + column * pitch, origin.y() + row * pitch, dot, dot,
                                  color);
            }
        }
    }
}

static void drawLine(QPainter *painter, const QPoint &from, const QPoint &to)
{
    painter->save();
    painter->setPen(QPen(tokenColor(Token::Stroke_Subtle), StrokeWidth));
    painter->drawLine(from, to);
    painter->restore();
}

void QtDesignStyle::drawPrimitive(PrimitiveElement element, const QStyleOption *option,
                                  QPainter *painter, const QWidget *widget) const
{
    if (usesFallback(widget))
        return m_fallbackStyle->drawPrimitive(element, option, painter, widget);

    switch (element) {
    case PE_FrameFocusRect:
        if (!qobject_cast<const QAbstractItemView *>(widget))
            drawFocusRect(painter, option->rect);
        return;
    case PE_IndicatorCheckBox:
    case PE_IndicatorItemViewItemCheck:
        drawCheckBoxIndicator(painter, centeredRect(option->rect, iconSize()), option->state);
        return;
    case PE_IndicatorRadioButton:
        drawRadioButtonIndicator(painter, centeredRect(option->rect, iconSize()),
                                 option->state);
        return;
    case PE_IndicatorTabClose: {
        const bool autoHide = autoHidesCloseButtons(widget);
        if (autoHide && !isCurrentOrHoveredTab(widget))
            return;
        const bool enabled = option->state & State_Enabled;
        if (enabled) {
            drawButtonBackground(painter, option->rect,
                                 autoHide ? ButtonKind::Tertiary : ButtonKind::Ghost,
                                 option->state);
        }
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
                drawFieldBackground(painter, option->rect, option->state, false);
            } else if (!isFieldEditor(widget)) {
                // Covers the cell behind an item view editor.
                painter->fillRect(option->rect, option->palette.brush(QPalette::Base));
            }
            return;
        }
        break;
    case PE_FrameTabBarBase: {
        if (hasFilledTabs(widget))
            return;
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
    case PE_IndicatorArrowUp:
    case PE_IndicatorArrowDown:
    case PE_IndicatorArrowLeft:
    case PE_IndicatorArrowRight:
        drawArrow(painter, option->rect, element, option->state);
        return;
    case PE_IndicatorButtonDropDown:
        proxy()->drawPrimitive(PE_PanelButtonTool, option, painter, widget);
        return;
    case PE_IndicatorToolBarHandle: {
        const QPoint center = option->rect.center();
        if (option->state & State_Horizontal)
            drawGripDots(painter, center - QPoint(3, 8), 2, 6);
        else
            drawGripDots(painter, center - QPoint(8, 3), 6, 2);
        return;
    }
    case PE_IndicatorToolBarSeparator: {
        const QRect r = option->rect;
        if (option->state & State_Horizontal) {
            const int x = r.center().x();
            drawLine(painter, {x, r.top() + PaddingVXs}, {x, r.bottom() - PaddingVXs});
        } else {
            const int y = r.center().y();
            drawLine(painter, {r.left() + PaddingHXs, y}, {r.right() - PaddingHXs, y});
        }
        return;
    }
    case PE_PanelMenuBar:
    case PE_PanelToolBar:
        return;
    case PE_PanelMenu:
    case PE_PanelTipLabel:
        drawCardBg(painter, option->rect, tokenColor(Token::Background_Muted),
                   tokenColor(Token::Stroke_Subtle), frameRadius);
        return;
    case PE_PanelItemViewItem:
        if (const auto item = qstyleoption_cast<const QStyleOptionViewItem *>(option)) {
            if (item->backgroundBrush.style() != Qt::NoBrush)
                painter->fillRect(option->rect, item->backgroundBrush);
            if (hasItemViewHighlight(option->state))
                painter->fillRect(option->rect, tokenColor(itemViewBackground(option->state)));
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
                painter->fillRect(option->rect, tokenColor(itemViewBackground(option->state)));
            }
#endif
            return;
        }
        break;
    case PE_IndicatorHeaderArrow:
        if (const auto header = qstyleoption_cast<const QStyleOptionHeader *>(option)) {
            const Token color = option->state & State_Enabled ? Token::Text_Default
                                                                     : Token::Text_Subtle;
            // QHeaderView passes SortDown for ascending order.
            drawChevron(painter, option->rect,
                        header->sortIndicator == QStyleOptionHeader::SortDown ? Qt::UpArrow
                                                                              : Qt::DownArrow,
                        tokenColor(color));
            return;
        }
        break;
    case PE_IndicatorBranch: {
        if (!(option->state & State_Children))
            return;
        const Token color = !(option->state & State_Enabled)
                                       ? Token::Text_Subtle
                                       : (option->state & State_Selected)
                                             ? Token::Text_Default
                                             : Token::Text_Muted;
        const bool open = option->state & State_Open;
        const bool rtl = option->direction == Qt::RightToLeft;
        drawChevron(painter, option->rect,
                    open ? Qt::DownArrow : (rtl ? Qt::LeftArrow : Qt::RightArrow),
                    tokenColor(color));
        return;
    }
    default:
        break;
    }
    QCommonStyle::drawPrimitive(element, option, painter, widget);
}

void QtDesignStyle::drawControl(ControlElement element, const QStyleOption *option,
                                QPainter *painter, const QWidget *widget) const
{
    if (usesFallback(widget))
        return m_fallbackStyle->drawControl(element, option, painter, widget);

    switch (element) {
    case CE_PushButtonBevel:
        if (const auto button = qstyleoption_cast<const QStyleOptionButton *>(option)) {
            proxy()->drawPrimitive(PE_PanelButtonCommand, option, painter, widget);
            if (button->features & QStyleOptionButton::HasMenu) {
                const int padding = isSmall(option, widget) ? smallPushButtonPadding
                                                            : pushButtonPadding();
                const QRect arrowR(option->rect.right() + 1 - padding - arrowSize().width(),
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
            const QRect contentsR = option->rect;
            const TextFormat &tf = pushButtonFormat(isSmall(option, widget));
            const QFont font = tf.font();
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
            QColor color = textColor(tf, option->state);
            if (primary && (option->state & State_Enabled))
                color = tokenColor(Token::Text_On_Accent);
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
        if (const auto tab = qstyleoption_cast<const QStyleOptionTab *>(option)) {
            if (hasFilledTabs(widget)) {
                drawFilledTabShape(painter, withoutFilledTabGap(tab).rect, tab->state);
                return;
            }
            if (isNorthTab(tab->shape)) {
                drawTabShape(painter, tab, option->state & State_MouseOver);
                return;
            }
        }
        break;
    case CE_TabBarTabLabel:
        if (const auto tab = qstyleoption_cast<const QStyleOptionTab *>(option)) {
            const bool filled = hasFilledTabs(widget);
            QStyleOptionTab tabOption = *tab;
            if (filled) {
                tabOption = withoutFilledTabGap(tab);
                // QCommonStyle takes the text rect of a moving tab from its rect instead of
                // from subElementRect(), which would take the gap away again.
                tabOption.position = QStyleOptionTab::Moving;
            }
            // Keeps the color of QTabBar::setTabTextColor(), such as the VCS state of a file.
            const QPalette::ColorRole role = widget ? widget->foregroundRole()
                                                    : QPalette::WindowText;
            const bool hasTabTextColor = widget
                                         && tab->palette.color(role)
                                                != widget->palette().color(role);
            if (!hasTabTextColor) {
                const QColor color = tabTextColor(tabTextFormat(widget), option->state);
                tabOption.palette.setColor(QPalette::WindowText, color);
                tabOption.palette.setColor(QPalette::ButtonText, color);
            }
            // drawFilledTabShape() and drawTabShape() draw the focus rect
            if (filled || isNorthTab(tab->shape))
                tabOption.state &= ~State_HasFocus;
            QCommonStyle::drawControl(element, &tabOption, painter, widget);
            return;
        }
        break;
    case CE_ProgressBar:
        if (designedProgressBar(option)) {
            const auto bar = qstyleoption_cast<const QStyleOptionProgressBar *>(option);
            QStyleOptionProgressBar subOption = *bar;
            subOption.rect = proxy()->subElementRect(SE_ProgressBarContents, bar, widget);
            proxy()->drawControl(CE_ProgressBarContents, &subOption, painter, widget);
            if (bar->textVisible && !isBusy(bar)) {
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
            const int trackHeight = isSmall(option, widget) ? smallProgressTrackHeight
                                                            : progressTrackHeight;
            const QRect trackR(contentsR.x(),
                               contentsR.y() + (contentsR.height() - trackHeight) / 2,
                               contentsR.width(), trackHeight);
            const bool reverse = (bar->direction == Qt::RightToLeft) != bar->invertedAppearance;
            const bool enabled = option->state & State_Enabled;
            if (isBusy(bar)) {
                drawBusyProgressTrack(painter, trackR, enabled ? busyPhase(widget) : 0.,
                                      Token::Text_Muted, Token::Foreground_Default, enabled,
                                      reverse);
                return;
            }
            const qreal fraction = progressFraction(bar);
            const Token fill = fraction >= 1. ? Token::Notification_Success_Default
                                                     : Token::Text_Muted;
            drawProgressTrack(painter, trackR, fraction, fill, Token::Foreground_Default, enabled,
                              reverse);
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
                color = tokenColor(Token::Notification_Success_Default);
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
        const QColor line = tokenColor(Token::Stroke_Subtle);
        if (option->state & State_Horizontal)
            painter->fillRect(
                QRect(r.left(), r.bottom() + 1 - StrokeWidth, r.width(), StrokeWidth), line);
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
                color = tokenColor(Token::Text_Default);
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
    case CE_MenuBarEmptyArea: {
        const QRect r = option->rect;
        drawLine(painter, r.bottomLeft(), r.bottomRight());
        return;
    }
    case CE_MenuBarItem:
        if (const auto item = qstyleoption_cast<const QStyleOptionMenuItem *>(option)) {
            const QRect r = option->rect;
            drawLine(painter, r.bottomLeft(), r.bottomRight());
            // Selected is hovered or navigated to with the keyboard, sunken is open.
            QStyle::State state = option->state;
            if (state & State_Selected)
                state |= State_MouseOver;
            if ((state & State_Enabled) && (state & (State_MouseOver | State_Sunken)))
                drawButtonBackground(painter, r.adjusted(0, 1, 0, -2), ButtonKind::List, state);
            QStyleOptionMenuItem textOption = *item;
            textOption.rect = r.adjusted(0, 1, 0, -2);
            textOption.palette.setColor(QPalette::ButtonText,
                                        textColor(menuItemTf, option->state));
            QCommonStyle::drawControl(element, &textOption, painter, widget);
            return;
        }
        break;
    case CE_ToolBar:
        if (const auto toolBar = qstyleoption_cast<const QStyleOptionToolBar *>(option)) {
            // Only the tool bars of a main window are separated from the central widget.
            if (!widget || !qobject_cast<const QMainWindow *>(widget->parentWidget()))
                return;
            const QRect r = option->rect;
            switch (toolBar->toolBarArea) {
            case Qt::TopToolBarArea:
                drawLine(painter, r.bottomLeft(), r.bottomRight());
                break;
            case Qt::BottomToolBarArea:
                drawLine(painter, r.topLeft(), r.topRight());
                break;
            case Qt::LeftToolBarArea:
                drawLine(painter, r.topRight(), r.bottomRight());
                break;
            case Qt::RightToolBarArea:
                drawLine(painter, r.topLeft(), r.bottomLeft());
                break;
            default:
                break;
            }
            return;
        }
        break;
    case CE_SizeGrip: {
        const QPoint center = option->rect.center();
        const bool ltr = option->direction == Qt::LeftToRight;
        // A triangle of dots in the corner that the grip resizes.
        drawGripDots(painter, center - QPoint(6, 6), 6, 6, [ltr](int column, int row) {
            return ltr ? column + row > 5 : row > column;
        });
        return;
    }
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
                painter->fillRect(
                    QRect(r.x() + PaddingHXs, y, r.width() - 2 * PaddingHXs, StrokeWidth),
                                  tokenColor(Token::Stroke_Subtle));
                return;
            }
            case QStyleOptionMenuItem::Scroller:
            case QStyleOptionMenuItem::TearOff:
                QCommonStyle::drawControl(element, option, painter, widget);
                return;
            default:
                break;
            }

            const bool enabled = option->state & State_Enabled;
            const bool selected = enabled && (option->state & State_Selected);
            if (selected) {
                const Token bg = option->state & State_Sunken
                                            ? Token::Foreground_Muted
                                            : Token::Foreground_Subtle;
                drawCardBg(painter, r, tokenColor(bg));
            }

            const bool rtl = option->direction == Qt::RightToLeft;
            const auto slot = [&](int x, int width) {
                const QRect s(x, r.y(), width, r.height());
                return visualRect(option->direction, r, s);
            };
            const QColor markColor = tokenColor(enabled ? Token::Text_Default
                                                          : Token::Text_Subtle);
            const QColor mutedColor = tokenColor(enabled ? Token::Text_Muted
                                                           : Token::Text_Subtle);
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
                        drawCardBg(painter, markR, tokenColor(Token::Foreground_Muted));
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
            QCommonStyle::drawControl(element, &itemOption, painter, widget);
            return;
        }
        break;
    default:
        break;
    }
    QCommonStyle::drawControl(element, option, painter, widget);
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
        painter->fillRect(grooveR, tokenColor(pressed ? Token::Foreground_Muted
                                                        : Token::Foreground_Subtle));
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
    const Token thumb = pressed || hovered ? Token::Stroke_Muted
                                                  : Token::Foreground_Default;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setOpacity(opacity);
    drawCardBg(painter, sliderR, tokenColor(thumb), Qt::NoPen, rounding);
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

    Token groove = Token::Foreground_Default;
    Token fill = Token::Accent_Default;
    Token handle = Token::Accent_Default;
    if (!enabled) {
        groove = Token::Foreground_Subtle;
        fill = Token::Foreground_Default;
        handle = Token::Text_Subtle;
    } else if (pressed) {
        groove = Token::Foreground_Muted;
        fill = handle = Token::Accent_Muted;
    } else if (hovered) {
        groove = Token::Foreground_Muted;
        fill = handle = Token::Accent_Subtle;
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
    drawCardBg(painter, trackR, tokenColor(groove), Qt::NoPen, grooveHalf);
    drawCardBg(painter, fillR, tokenColor(fill), Qt::NoPen, grooveHalf);
    painter->setPen(Qt::NoPen);
    painter->setBrush(tokenColor(handle));
    painter->drawEllipse(handleCenter, half, half);
    painter->restore();
}

void QtDesignStyle::drawComplexControl(ComplexControl control,
                                       const QStyleOptionComplex *option, QPainter *painter,
                                       const QWidget *widget) const
{
    if (usesFallback(widget))
        return m_fallbackStyle->drawComplexControl(control, option, painter, widget);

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
                drawFieldBackground(painter, option->rect, option->state, false);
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
    QCommonStyle::drawComplexControl(control, option, painter, widget);
}

QSize QtDesignStyle::sizeFromContents(ContentsType type, const QStyleOption *option,
                                      const QSize &size, const QWidget *widget) const
{
    if (usesFallback(widget))
        return m_fallbackStyle->sizeFromContents(type, option, size, widget);

    switch (type) {
    case CT_PushButton:
        if (const auto button = qstyleoption_cast<const QStyleOptionButton *>(option)) {
            const bool small = isSmall(option, widget);
            const TextFormat &tf = pushButtonFormat(small);
            const QFontMetrics fm(tf.font());
            int width = fm.size(Qt::TextShowMnemonic, button->text).width();
            if (!button->icon.isNull()) {
                width += button->iconSize.width();
                if (!button->text.isEmpty())
                    width += GapHXs;
            }
            if (button->features & QStyleOptionButton::HasMenu)
                width += GapHXs + arrowSize().width();
            const int height = qMax(tf.lineHeight(), button->iconSize.height());
            const int paddingH = small ? smallPushButtonPadding : pushButtonPadding();
            const int paddingV = small ? PaddingVS : PaddingVM;
            return {paddingH + width + paddingH, paddingV + height + paddingV};
        }
        break;
    case CT_LineEdit:
        return {size.width() + 2 * PaddingHM,
                fieldHeight(size.height(), isSmall(option, widget))};
    case CT_ComboBox: {
        const bool small = isSmall(option, widget);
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
        int comboWidth = comboBoxPadding(small) + width + comboBoxArrowAreaWidth(small);
        // The popup is as wide as the combo box. Its items are menu items with a check
        // column, see CT_MenuItem.
        if (proxy()->styleHint(SH_ComboBox_Popup, option, widget)) {
            comboWidth = qMax(comboWidth, roundedFrameWidth + PaddingHXs + glyphSize + GapHXs
                                              + width + PaddingHXs + roundedFrameWidth);
        }
        const int height = small ? smallFieldHeight()
                                 : qMax(size.height(),
                                        PaddingVM + comboBoxTf.lineHeight() + PaddingVM);
        return {comboWidth, height};
    }
    case CT_SpinBox: {
        const auto spin = qstyleoption_cast<const QStyleOptionSpinBox *>(option);
        const int buttonW = spin && spin->buttonSymbols == QAbstractSpinBox::NoButtons
                                ? 0 : spinBoxButtonWidth();
        return {PaddingHM + size.width() + buttonW,
                fieldHeight(size.height(), isSmall(option, widget))};
    }
    case CT_ProgressBar:
        if (option && (option->state & State_Horizontal)) {
            const auto bar = qstyleoption_cast<const QStyleOptionProgressBar *>(option);
            const int trackHeight = isSmall(option, widget) ? smallProgressTrackHeight
                                                            : progressTrackHeight;
            const int height = bar && bar->textVisible ? captionTf.lineHeight() : trackHeight;
            return {size.width(), qMax(height, trackHeight)};
        }
        break;
    case CT_MenuItem:
        if (const auto item = qstyleoption_cast<const QStyleOptionMenuItem *>(option)) {
            if (item->menuItemType == QStyleOptionMenuItem::Separator) {
                if (item->text.isEmpty())
                    return {size.width(), menuSeparatorHeight()};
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
            return {width, qMax(headerHeight(), PaddingVXs + headerTf.lineHeight() + PaddingVXs)};
        }
        break;
    case CT_TabBarTab:
        if (const auto tab = qstyleoption_cast<const QStyleOptionTab *>(option)) {
            const bool small = isSmall(option, widget);
            const int paddingV = small ? PaddingVXs : PaddingVM;
            const int lineHeight = tabTextFormat(widget).lineHeight();
            if (hasFilledTabs(widget)) {
                // Like a list button, the tab gives its text the line height of the text
                // style, not the height of the font. The icon of a vertical tab turns with
                // the text, its buttons do not.
                const bool vertical = isVerticalTab(tab->shape);
                int contents = lineHeight;
                if (!tab->icon.isNull())
                    contents = qMax(contents, tab->iconSize.height());
                for (const QSize &button : {tab->leftButtonSize, tab->rightButtonSize})
                    contents = qMax(contents, vertical ? button.width() : button.height());
                const int height = paddingV + contents + paddingV;
                const QSize tabSize = vertical ? QSize(height, size.height())
                                               : QSize(size.width(), height);
                return tabSize.grownBy(filledTabGap(tab));
            }
            const int height = paddingV + lineHeight + paddingV;
            const int minWidth = small ? smallTabMinWidth : tabMinWidth;
            if (isVerticalTab(tab->shape))
                return size.expandedTo({height, minWidth});
            return size.expandedTo({minWidth, height});
        }
        break;
    case CT_CheckBox:
    case CT_RadioButton:
        return QCommonStyle::sizeFromContents(type, option, size, widget) + QSize(0, 1);
    case CT_ToolButton:
        return QCommonStyle::sizeFromContents(type, option, size, widget) + QSize(2, 2);
    case CT_MenuBarItem:
        return QCommonStyle::sizeFromContents(type, option, size, widget)
               + QSize(2 * PaddingHXs, PaddingVXs + 1);
    case CT_SizeGrip:
        return QCommonStyle::sizeFromContents(type, option, size, widget) + QSize(4, 4);
    case CT_ItemViewItem: {
        const QSize base = QCommonStyle::sizeFromContents(type, option, size, widget);
        return {base.width(), qMax(base.height(), itemViewRowHeight())};
    }
    default:
        break;
    }
    return QCommonStyle::sizeFromContents(type, option, size, widget);
}

QRect QtDesignStyle::subElementRect(SubElement element, const QStyleOption *option,
                                    const QWidget *widget) const
{
    if (usesFallback(widget))
        return m_fallbackStyle->subElementRect(element, option, widget);

    switch (element) {
    case SE_HeaderLabel:
        if (const auto header = qstyleoption_cast<const QStyleOptionHeader *>(option))
            return headerLabelRect(*header);
        break;
    case SE_HeaderArrow:
        if (const auto header = qstyleoption_cast<const QStyleOptionHeader *>(option))
            return headerArrowRect(*header);
        break;
    case SE_PushButtonContents: {
        const bool small = isSmall(option, widget);
        const int paddingH = small ? smallPushButtonPadding : pushButtonPadding();
        const int paddingV = small ? PaddingVS : PaddingVM;
        QRect contentsR = option->rect.adjusted(paddingH, paddingV, -paddingH, -paddingV);
        if (const auto button = qstyleoption_cast<const QStyleOptionButton *>(option);
            button && (button->features & QStyleOptionButton::HasMenu)) {
            contentsR.setRight(contentsR.right() - GapHXs - arrowSize().width());
            contentsR = visualRect(option->direction, option->rect, contentsR);
        }
        return contentsR;
    }
    case SE_PushButtonFocusRect:
    case SE_CheckBoxFocusRect:
    case SE_RadioButtonFocusRect:
        return option->rect;
    case SE_TabBarTabText:
    case SE_TabBarTabLeftButton:
    case SE_TabBarTabRightButton:
        if (const auto tab = qstyleoption_cast<const QStyleOptionTab *>(option);
            tab && hasFilledTabs(widget)) {
            const QStyleOptionTab shapeOption = withoutFilledTabGap(tab);
            return QCommonStyle::subElementRect(element, &shapeOption, widget);
        }
        break;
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
            // A busy bar has no percentage to show.
            if (!bar->textVisible || isBusy(bar))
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
    return QCommonStyle::subElementRect(element, option, widget);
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
    if (usesFallback(widget))
        return m_fallbackStyle->subControlRect(control, option, subControl, widget);

    const QRect r = option->rect;
    switch (control) {
    case CC_GroupBox:
        // The title is above the frame and starts where the frame starts.
        if (subControl == SC_GroupBoxLabel || subControl == SC_GroupBoxCheckBox) {
            if (const auto groupBox = qstyleoption_cast<const QStyleOptionGroupBox *>(option)) {
                QStyleOptionGroupBox flatOption = *groupBox;
                flatOption.features |= QStyleOptionFrame::Flat;
                return QCommonStyle::subControlRect(control, &flatOption, subControl, widget);
            }
        }
        break;
    case CC_ComboBox: {
        const auto combo = qstyleoption_cast<const QStyleOptionComboBox *>(option);
        const bool small = isSmall(option, widget);
        const int arrowAreaWidth = comboBoxArrowAreaWidth(small);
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
                              r.adjusted(comboBoxPadding(small), frame, -arrowAreaWidth,
                                         -frame));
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
                              frame ? r.adjusted(PaddingHM, StrokeWidth, -buttonW, -StrokeWidth)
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
                return QCommonStyle::subControlRect(control, option, subControl, widget);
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
    return QCommonStyle::subControlRect(control, option, subControl, widget);
}

QStyle::SubControl QtDesignStyle::hitTestComplexControl(ComplexControl control,
                                                        const QStyleOptionComplex *option,
                                                        const QPoint &position,
                                                        const QWidget *widget) const
{
    if (usesFallback(widget))
        return m_fallbackStyle->hitTestComplexControl(control, option, position, widget);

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
    return QCommonStyle::hitTestComplexControl(control, option, position, widget);
}

int QtDesignStyle::pixelMetric(PixelMetric metric, const QStyleOption *option,
                               const QWidget *widget) const
{
    if (usesFallback(widget))
        return m_fallbackStyle->pixelMetric(metric, option, widget);

    switch (metric) {
    case PM_IndicatorWidth:
    case PM_ExclusiveIndicatorWidth:
        return iconSize().width();
    case PM_IndicatorHeight:
    case PM_ExclusiveIndicatorHeight:
        return iconSize().height();
    case PM_CheckBoxLabelSpacing:
    case PM_RadioButtonLabelSpacing:
        return GapHM;
    case PM_ButtonShiftHorizontal:
    case PM_ButtonShiftVertical:
    case PM_TabBarTabShiftHorizontal:
    case PM_TabBarTabShiftVertical:
        return 0;
    case PM_TabBarTabHSpace:
        return isSmall(option, widget) ? PaddingHM + PaddingHM : PaddingHL + PaddingHL;
    case PM_TabCloseIndicatorWidth:
    case PM_TabCloseIndicatorHeight:
        return glyphSize;
    case PM_TabBarTabVSpace:
        return isSmall(option, widget) ? PaddingVXs + PaddingVXs : PaddingVM + PaddingVM;
    case PM_DefaultFrameWidth:
        // Keeps the square corners of a viewport inside the rounded frame.
        if (qobject_cast<const QFrame *>(widget))
            return roundedFrameWidth;
        break;
    case PM_ScrollBarExtent:
        return isSmall(option, widget) ? smallScrollBarExtent : scrollBarExtent;
    case PM_ScrollView_ScrollBarOverlap:
        // Transient scroll bars float over the content.
        if (!proxy()->styleHint(SH_ScrollBar_Transient, option, widget))
            return 0;
        return isSmall(option, widget) ? smallScrollBarExtent : scrollBarExtent;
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
        return frameRadius - 1;
    case PM_MenuVMargin:
        // The popup of a combo box gets no horizontal margin, its items reach the frame.
        if (qobject_cast<const QComboBox *>(widget))
            return 0;
        return frameRadius - 1;
    case PM_MenuDesktopFrameWidth:
        return 0;
    case PM_SubMenuOverlap:
        // QMenu adds this to the right edge of the item, which lies inside the frame.
        return proxy()->pixelMetric(PM_MenuPanelWidth, option, widget)
               + proxy()->pixelMetric(PM_MenuHMargin, option, widget);
    case PM_ToolTipLabelFrameWidth:
        return PaddingVM - 1;
    case PM_TreeViewIndentation:
        return treeViewIndentation();
    case PM_SliderTickmarkOffset:
        return 4;
    case PM_HeaderMargin:
    case PM_DockWidgetTitleBarButtonMargin:
    case PM_ToolBarFrameWidth:
    case PM_ToolBarItemMargin:
        return 2;
    case PM_ButtonDefaultIndicator:
    case PM_MenuBarVMargin:
    case PM_MenuBarHMargin:
    case PM_MenuBarPanelWidth:
    case PM_ScrollView_ScrollBarSpacing:
        return 0;
    case PM_DockWidgetTitleMargin:
    case PM_ToolBarItemSpacing:
    case PM_TabBarTabOverlap:
        return 1;
    case PM_SpinBoxFrameWidth:
        return 3;
    case PM_DockWidgetHandleExtent:
    case PM_SplitterWidth:
        return 4;
    case PM_MenuBarItemSpacing:
    case PM_ButtonMargin:
        return 6;
    case PM_ToolBarHandleExtent:
        return 9;
    case PM_SmallIconSize:
    case PM_ButtonIconSize:
        return glyphSize;
    case PM_TitleBarButtonSize:
        return 19;
    case PM_ListViewIconSize:
    case PM_TitleBarHeight:
        return 24;
    case PM_MessageBoxIconSize:
        return 48;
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
    return QCommonStyle::pixelMetric(metric, option, widget);
}

int QtDesignStyle::styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                             QStyleHintReturn *returnData) const
{
    if (usesFallback(widget))
        return m_fallbackStyle->styleHint(hint, option, widget, returnData);

    switch (hint) {
    case SH_ItemView_ShowDecorationSelected:
    case SH_ItemView_ArrowKeysNavigateIntoChildren:
    case SH_ItemView_ChangeHighlightOnFocus:
    case SH_Slider_SnapToValue:
    case SH_Slider_StopMouseOverSlider:
    case SH_ScrollBar_MiddleClickAbsolutePosition:
    case SH_ComboBox_ListMouseTracking:
    case SH_Menu_MouseTracking:
    case SH_Menu_SupportsSections:
    case SH_MenuBar_MouseTracking:
    case SH_MenuBar_AltKeyNavigation:
    case SH_TitleBar_AutoRaise:
    case SH_TitleBar_NoBorder:
    case SH_PrintDialog_RightAlignButtons:
    case SH_FontDialog_SelectAssociatedText:
        return 1;
    case SH_EtchDisabledText:
    case SH_ToolBox_SelectedPageTitleBold:
    case SH_ScrollView_FrameOnlyAroundContents:
    case SH_MainWindow_SpaceBelowMenuBar:
    case SH_MessageBox_CenterButtons:
    case SH_RubberBand_Mask:
        return 0;
    case SH_ComboBox_Popup:
        // Editable combo boxes show a plain list.
        if (const auto combo = qstyleoption_cast<const QStyleOptionComboBox *>(option))
            return !combo->editable;
        return 0;
    case SH_Table_GridLineColor:
        return int(tokenColor(Token::Stroke_Subtle).rgba());
    case SH_MessageBox_TextInteractionFlags:
        return Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse;
    case SH_WizardStyle:
        return QWizard::ClassicStyle;
    case SH_Menu_SubMenuPopupDelay:
        return 225;
    case SH_GroupBox_TextLabelVerticalAlignment:
        if (const auto groupBox = qstyleoption_cast<const QStyleOptionGroupBox *>(option)) {
            const int alignment = groupBox->textAlignment & Qt::AlignVertical_Mask;
            return alignment ? alignment : int(Qt::AlignTop);
        }
        break;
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
    return QCommonStyle::styleHint(hint, option, widget, returnData);
}

static bool isRightToLeft(const QStyleOption *option)
{
    return option ? option->direction == Qt::RightToLeft : QGuiApplication::isRightToLeft();
}

// The ids of the icons of QtDesignIcons are the names of the standard pixmaps
static QString standardIconId(QStyle::StandardPixmap standardIcon, const QStyleOption *option)
{
    if (isRightToLeft(option)) {
        if (standardIcon == QStyle::SP_ArrowBack || standardIcon == QStyle::SP_FileDialogBack)
            standardIcon = QStyle::SP_ArrowForward;
        else if (standardIcon == QStyle::SP_ArrowForward)
            standardIcon = QStyle::SP_ArrowBack;
    }
    return QString::fromLatin1(
        QMetaEnum::fromType<QStyle::StandardPixmap>().valueToKey(standardIcon));
}

static Qt::Orientations standardIconFlips(QStyle::StandardPixmap standardIcon,
                                          const QStyleOption *option)
{
    if ((standardIcon == QStyle::SP_ToolBarHorizontalExtensionButton
         || standardIcon == QStyle::SP_CommandLink)
        && isRightToLeft(option)) {
        return Qt::Horizontal;
    }
    return {};
}

// Like in QCommonStyle, the folder icons are open in the QIcon::On state. Item views paint the
// icons of expanded items in that state.
static QString standardIconOnId(QStyle::StandardPixmap standardIcon, const QStyleOption *option)
{
    switch (standardIcon) {
    case QStyle::SP_DirIcon:
        return standardIconId(QStyle::SP_DirOpenIcon, option);
    case QStyle::SP_DirLinkIcon:
        return standardIconId(QStyle::SP_DirLinkOpenIcon, option);
    default:
        return {};
    }
}

static Token standardIconColor(QStyle::StandardPixmap standardIcon)
{
    switch (standardIcon) {
    case QStyle::SP_MessageBoxInformation:
    case QStyle::SP_MessageBoxQuestion:
    case QStyle::SP_FileDialogInfoView:
        return Token::Notification_Neutral_Default;
    case QStyle::SP_MessageBoxWarning:
        return Token::Notification_Alert_Default;
    case QStyle::SP_MessageBoxCritical:
        return Token::Notification_Danger_Default;
    default:
        return Token::Text_Default;
    }
}

QIcon QtDesignStyle::standardIcon(StandardPixmap standardIcon, const QStyleOption *option,
                                  const QWidget *widget) const
{
    if (usesFallback(widget))
        return m_fallbackStyle->standardIcon(standardIcon, option, widget);

    if (standardIcon == SP_TabCloseButton)
        return closeIcon();
    const QString id = standardIconId(standardIcon, option);
    if (QtDesignIcons::contains(id))
        return tintedIcon(id, standardIconColor(standardIcon),
                          standardIconFlips(standardIcon, option),
                          standardIconOnId(standardIcon, option));
    return QCommonStyle::standardIcon(standardIcon, option, widget);
}

static bool isToolTip(const QWidget *widget)
{
    // Tool tip labels can fake this class name through metaObject().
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
    if (usesFallback(widget)) {
        m_fallbackStyle->polish(widget);
        return;
    }

    QCommonStyle::polish(widget);

    // The popup draws a rounded panel. Its window gets created before it is
    // polished, which is too late to make it translucent.
    if (auto combo = qobject_cast<QComboBox *>(widget))
        setTranslucentPopup(combo->view()->window(), hasPopupPanel(combo));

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
        palette.setColor(QPalette::ToolTipText, tokenColor(Token::Text_Default));
        palette.setColor(QPalette::ToolTipBase, tokenColor(Token::Background_Muted));
        widget->setPalette(palette);
    }

    // QMenu reserves the shortcut column with its own font.
    if (auto menu = qobject_cast<QMenu *>(widget))
        menu->setFont(menuItemTf.font());

    if (auto tabBar = qobject_cast<QTabBar *>(widget)) {
        tabBar->setFont(tabTextFormat(tabBar).font());
        for (int i = 0, count = tabBar->count(); i < count; ++i) {
            for (const QTabBar::ButtonPosition position : {QTabBar::LeftSide, QTabBar::RightSide}) {
                if (QWidget *tabButton = tabBar->tabButton(i, position)) {
                    tabButton->setStyle(const_cast<QStyle *>(proxy()));
                    tabButton->resize(tabButton->sizeHint());
                }
            }
        }
    }
}

void QtDesignStyle::unpolish(QWidget *widget)
{
    if (usesFallback(widget)) {
        m_fallbackStyle->unpolish(widget);
        return;
    }

    if (hasRoundedPopupPanel(widget))
        setTranslucentPopup(widget, false);
    if (auto combo = qobject_cast<QComboBox *>(widget))
        setTranslucentPopup(combo->view()->window(), false);
    if (auto header = qobject_cast<QHeaderView *>(widget))
        header->viewport()->setAutoFillBackground(true);
    if (qobject_cast<QScrollBar *>(widget) && isFloatingScrollBar(widget))
        widget->setAttribute(Qt::WA_OpaquePaintEvent, true);
    QCommonStyle::unpolish(widget);
}
