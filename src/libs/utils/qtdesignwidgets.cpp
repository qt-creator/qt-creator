// Copyright (C) 2023 Tasuku Suzuki <tasuku.suzuki@signal-slot.co.jp>
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtdesignwidgets.h"

#include "hostosinfo.h"
#include "icon.h"
#include "networkaccessmanager.h"
#include "stylehelper.h"
#include "utilsicons.h"

#include <QtTaskTree/QNetworkReplyWrapper>
#include <QtTaskTree/QTaskTree>

#include <QApplication>
#include <QBoxLayout>
#include <QCache>
#include <QCommonStyle>
#include <QEvent>
#include <QGuiApplication>
#include <QLayout>
#include <QNetworkReply>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmapCache>
#include <QStyle>
#include <QStyleOption>
#include <QVariantAnimation>
#include <QWidget>

#include <optional>

using namespace QtTaskTree;

namespace Utils {

using namespace StyleHelper;
using namespace StyleHelper::SpacingTokens;

const qreal disabledIconOpacity = 0.3;
constexpr TextFormat TabBarTf
    {Theme::Token_Text_Muted, StyleHelper::UiElementH5};
constexpr TextFormat TabBarTfActive
    {Theme::Token_Text_Default, TabBarTf.uiElement};
constexpr TextFormat TabBarTfDisabled
    {Theme::Token_Text_Subtle, TabBarTf.uiElement};

enum WidgetState {
    WidgetStateDefault,
    WidgetStateChecked,
    WidgetStateHovered,
    WidgetStateDisabled,
};

static int mnemonicTextFlag(const QWidget *widget)
{
    return QApplication::style()->styleHint(QStyle::SH_UnderlineShortcut, nullptr, widget)
               ? Qt::TextShowMnemonic : Qt::TextHideMnemonic;
}

static int textFlags(const TextFormat &tf, const QWidget *widget)
{
    constexpr int mnemonicFlags = Qt::TextShowMnemonic | Qt::TextHideMnemonic;
    return (tf.drawTextFlags & ~mnemonicFlags) | mnemonicTextFlag(widget);
}

namespace {
class QtDesignSystemStyle : public QCommonStyle
{
public:
    void drawControl(ControlElement element, const QStyleOption *opt, QPainter *painter,
                     const QWidget *widget = nullptr) const override;
    void drawComplexControl(ComplexControl control, const QStyleOptionComplex *opt,
                            QPainter *painter, const QWidget *widget = nullptr) const override;
    void drawPrimitive(PrimitiveElement element, const QStyleOption *opt, QPainter *painter,
                       const QWidget *widget = nullptr) const override;
    QRect subControlRect(ComplexControl control, const QStyleOptionComplex *opt,
                         SubControl subControl, const QWidget *widget = nullptr) const override;
    int pixelMetric(PixelMetric metric, const QStyleOption *opt = nullptr,
                    const QWidget *widget = nullptr) const override;
    QIcon standardIcon(StandardPixmap sp, const QStyleOption *opt,
                       const QWidget *widget) const override;
    void polish(QWidget *widget) override;

    static QStyle *instance();
};
} // anonymous namespace

static const TextFormat &buttonTF(QtcButton::Role role, WidgetState state)
{
    static const TextFormat largePrimaryTF {
        .themeColor = Theme::Token_Text_On_Accent,
        .uiElement = StyleHelper::UiElement::UiElementH5,
        .drawTextFlags = Qt::AlignCenter | Qt::TextDontClip | Qt::TextShowMnemonic,
    };
    static const TextFormat largeSecondaryTF {
        .themeColor = Theme::Token_Text_Default,
        .uiElement = largePrimaryTF.uiElement,
        .drawTextFlags = largePrimaryTF.drawTextFlags,
    };
    static const TextFormat mediumPrimaryTF {
        .themeColor = largePrimaryTF.themeColor,
        .uiElement = StyleHelper::UiElement::UiElementButtonMedium,
        .drawTextFlags = largePrimaryTF.drawTextFlags,
    };
    static const TextFormat mediumSecondaryTF {
        .themeColor = largeSecondaryTF.themeColor,
        .uiElement = mediumPrimaryTF.uiElement,
        .drawTextFlags = mediumPrimaryTF.drawTextFlags,
    };
    static const TextFormat smallPrimaryTF {
        .themeColor = largePrimaryTF.themeColor,
        .uiElement = StyleHelper::UiElement::UiElementButtonSmall,
        .drawTextFlags = largePrimaryTF.drawTextFlags,
    };
    static const TextFormat smallSecondaryTF {
        .themeColor = largeSecondaryTF.themeColor,
        .uiElement = smallPrimaryTF.uiElement,
        .drawTextFlags = smallPrimaryTF.drawTextFlags,
    };
    static const TextFormat smallListDefaultTF {
        .themeColor = Theme::Token_Text_Default,
        .uiElement = StyleHelper::UiElement::UiElementIconStandard,
        .drawTextFlags = Qt::AlignLeft | Qt::AlignVCenter | Qt::TextDontClip | Qt::TextShowMnemonic,
    };
    static const TextFormat smallListCheckedTF = smallListDefaultTF;
    static const TextFormat smallLinkDefaultTF {
        .themeColor = Theme::Token_Text_Default,
        .uiElement = StyleHelper::UiElement::UiElementIconStandard,
        .drawTextFlags = smallListDefaultTF.drawTextFlags,
    };
    static const TextFormat smallLinkHoveredTF {
        .themeColor = Theme::Token_Text_Accent,
        .uiElement = smallLinkDefaultTF.uiElement,
        .drawTextFlags = smallLinkDefaultTF.drawTextFlags,
    };
    static const TextFormat tagDefaultTF {
        .themeColor = Theme::Token_Text_Muted,
        .uiElement = StyleHelper::UiElement::UiElementLabelMedium,
    };
    static const TextFormat tagHoverTF {
        .themeColor = Theme::Token_Text_Default,
        .uiElement = tagDefaultTF.uiElement,
    };

    switch (role) {
    case QtcButton::LargePrimary:
        return largePrimaryTF;
    case QtcButton::LargeSecondary:
    case QtcButton::LargeTertiary:
    case QtcButton::LargeGhost:
        return largeSecondaryTF;

    case QtcButton::MediumPrimary:
        return mediumPrimaryTF;
    case QtcButton::MediumSecondary:
    case QtcButton::MediumTertiary:
    case QtcButton::MediumGhost:
        return mediumSecondaryTF;

    case QtcButton::SmallPrimary:
        return smallPrimaryTF;
    case QtcButton::SmallSecondary:
    case QtcButton::SmallTertiary:
    case QtcButton::SmallGhost:
        return smallSecondaryTF;

    case QtcButton::SmallList: return (state == WidgetStateDefault) ? smallListDefaultTF
                                             : smallListCheckedTF;
    case QtcButton::SmallLink: return (state == WidgetStateDefault) ? smallLinkDefaultTF
                                             : smallLinkHoveredTF;
    case QtcButton::Tag: return (state == WidgetStateDefault) ? tagDefaultTF
                                             : tagHoverTF;
    }
    return mediumPrimaryTF;
}

QtcButton::QtcButton(const QString &text, Role role, QWidget *parent)
    : QAbstractButton(parent)
    , m_role(role)
{
    setText(text);
    setAttribute(Qt::WA_Hover);
    setAttribute(Qt::WA_LayoutUsesWidgetRect);

    updateMargins();
    if (m_role == SmallList)
        setCheckable(true);
    else if (m_role == SmallLink)
        setCursor(Qt::PointingHandCursor);
}

QSize QtcButton::minimumSizeHint() const
{
    int maxTextWidth = 0;
    for (WidgetState state : {WidgetStateDefault, WidgetStateChecked, WidgetStateHovered} ) {
        const TextFormat &tf = buttonTF(m_role, state);
        const QFontMetrics fm(tf.font());
        const QSize textS = fm.size(Qt::TextShowMnemonic, text());
        maxTextWidth = qMax(maxTextWidth, textS.width());
    }
    const TextFormat &tf = buttonTF(m_role, WidgetStateDefault);
    const QMargins margins = contentsMargins();
    return {margins.left() + maxTextWidth + margins.right(),
            margins.top() + tf.lineHeight() + margins.bottom()};
}

static int iconLabelGap(QtcButton::Role role)
{
    switch (role) {
    case QtcButton::LargePrimary:
    case QtcButton::LargeSecondary:
    case QtcButton::LargeTertiary:
    case QtcButton::LargeGhost:
        return GapHM;
    case QtcButton::MediumPrimary:
    case QtcButton::MediumSecondary:
    case QtcButton::MediumTertiary:
    case QtcButton::MediumGhost:
    case QtcButton::SmallList:
    case QtcButton::SmallLink:
        return GapHXs;
    case QtcButton::SmallPrimary:
    case QtcButton::SmallSecondary:
    case QtcButton::SmallTertiary:
    case QtcButton::SmallGhost:
    case QtcButton::Tag:
        return GapHXs;
    }
    Q_UNREACHABLE_RETURN(-1);
}

static constexpr int focusRectWidth = 1;
static constexpr int secondaryButtonFocusRectWidth = 2;

static bool isPrimaryRole(QtcButton::Role role)
{
    return role == QtcButton::LargePrimary
           || role == QtcButton::MediumPrimary
           || role == QtcButton::SmallPrimary;
}

static bool isSecondaryRole(QtcButton::Role role)
{
    return role == QtcButton::LargeSecondary
           || role == QtcButton::MediumSecondary
           || role == QtcButton::SmallSecondary;
}

enum FocusStyleFlag {
    FocusDefault = 0,   // Thin, accent color on macOS
    FocusStrong = 1,    // Thick
    FocusThemeColor = 2 // Theme color on macOS too
};
Q_DECLARE_FLAGS(FocusStyle, FocusStyleFlag)
Q_DECLARE_OPERATORS_FOR_FLAGS(FocusStyle)

static void drawFocusRect(QPainter *p, const QRect &rect, FocusStyle style = FocusDefault)
{
    const bool useAccent = Utils::HostOsInfo::isMacHost() && !(style & FocusThemeColor);
    const QBrush color = useAccent ? creatorTheme()->palette().accent()
                                   : QBrush(creatorColor(Theme::Token_Stroke_Strong));
    const int width = style & FocusStrong ? secondaryButtonFocusRectWidth : focusRectWidth;
    QPen pen(color, width);
    StyleHelper::drawCardBg(p, rect, Qt::NoBrush, pen);
}

static void drawFocusRect(QPainter *p, const QWidget *w, FocusStyle style = FocusDefault)
{
    if (w->hasFocus())
        drawFocusRect(p, w->rect(), style);
}

static void paintCommonBackground(QPainter *p, const QRectF &rect, const QWidget *w)
{
    const bool enabled = w->isEnabled();
    const bool hover = w->underMouse();
    const QBrush fill(creatorColor(hover && enabled ? Theme::Token_Foreground_Subtle
                                                    : Theme::Token_Background_Muted));
    const Theme::Color c =
        enabled ? (hover ? Theme::Token_Stroke_Muted : Theme::Token_Stroke_Subtle)
                : Theme::Token_Foreground_Subtle;
    const QPen pen(creatorColor(c));
    StyleHelper::drawCardBg(p, rect, fill, pen);
    drawFocusRect(p, w);
}

void QtcButton::paintEvent(QPaintEvent *event)
{
    // Without pixmap
    // +------------------------+-----------+------------------------+
    // |                        |(PaddingVM)|                        |
    // |                        +-----------+                        |
    // |([PaddingHXL|PaddingHM])|  <label>  |([PaddingHXL|PaddingHM])|
    // |                        +-----------+                        |
    // |                        |(PaddingVM)|                        |
    // +------------------------+-----------+------------------------+
    //
    // With pixmap
    // +-----------+--------+----------------+-----------+------------------------+
    // |           |        |                |(PaddingVM)|                        |
    // |           |        |                +-----------+                        |
    // |(PaddingHM)|<pixmap>|([GapHS|GapHXs])|  <label>  |([PaddingHXL|PaddingHM])|
    // |           |        |                +-----------+                        |
    // |           |        |                |(PaddingVM)|                        |
    // +-----------+--------+----------------+-----------+------------------------+
    //
    // SmallLink with pixmap
    // +--------+-------+-----------+------------------------+
    // |        |       |(PaddingVM)|                        |
    // |        |       +-----------+                        |
    // |<pixmap>|(GapHS)|  <label>  |([PaddingHXl|PaddingHM])|
    // |        |       +-----------+                        |
    // |        |       |(PaddingVM)|                        |
    // +--------+-------+-----------+------------------------+

    Q_UNUSED(event)
    const bool hovered = underMouse();
    const bool focused = hasFocus();
    const WidgetState state = isChecked() ? WidgetStateChecked : hovered ? WidgetStateHovered
                                                                         : WidgetStateDefault;
    const TextFormat &tf = buttonTF(m_role, state);
    const QMargins margins = contentsMargins();
    const QRect bgR = rect();

    QPainter p(this);

    switch (m_role) {
    case LargePrimary:
    case MediumPrimary:
    case SmallPrimary: {
        const Theme::Color color = isEnabled() ? (isDown()
                                                  ? Theme::Token_Accent_Subtle
                                                  : (hovered ? Theme::Token_Accent_Muted
                                                             : Theme::Token_Accent_Default))
                                               : Theme::Token_Foreground_Subtle;
        const QBrush fill(creatorColor(color));
        StyleHelper::drawCardBg(&p, bgR, fill);
        break;
    }
    case LargeSecondary:
    case MediumSecondary:
    case SmallSecondary: {
        const Theme::Color outlineColor = isEnabled() ? Theme::Token_Stroke_Strong
                                                      : Theme::Token_Stroke_Subtle;
        const qreal width = hovered ? 2.0 : 1.0;
        const QPen outline(creatorColor(outlineColor), width);
        const QBrush fillColor = isDown() ? creatorColor(Theme::Token_Foreground_Subtle)
                                          : QBrush(Qt::NoBrush);
        StyleHelper::drawCardBg(&p, bgR, fillColor, outline);
        break;
    }
    case LargeGhost:
    case MediumGhost:
    case SmallGhost:
        if (!hovered && !isDown())
            break;
        [[fallthrough]];
    case LargeTertiary:
    case MediumTertiary:
    case SmallTertiary: {
        const Theme::Color bg = isEnabled() ? (isDown() ? Theme::Token_Foreground_Default
                                                        : (hovered ? Theme::Token_Foreground_Muted
                                                                   : Theme::Token_Foreground_Subtle))
                                            : Theme::Token_Foreground_Subtle;
        StyleHelper::drawCardBg(&p, bgR, creatorColor(bg));
        break;
    }
    case SmallList: {
        const bool filled = hovered || isDown() || isChecked();
        if (filled) {
            const QBrush fill(creatorColor(isChecked() ? Theme::Token_Foreground_Muted
                                                       : Theme::Token_Foreground_Subtle));
            StyleHelper::drawCardBg(&p, bgR, fill);
        }
        break;
    }
    case SmallLink:
        break;
    case Tag: {
        const bool filled = hovered || isDown() || isChecked();
        const QBrush fill(filled ? creatorColor(Theme::Token_Foreground_Subtle)
                                 : QBrush(Qt::NoBrush));
        const QPen outline(hovered ? QPen(Qt::NoPen) : creatorColor(Theme::Token_Stroke_Subtle));
        StyleHelper::drawCardBg(&p, bgR, fill, outline);
        break;
    }
    }

    if (!m_pixmap.isNull()) {
        const QSizeF pixmapS = m_pixmap.deviceIndependentSize();
        const int pixmapX = text().isEmpty()
                                ? (bgR.width() - pixmapS.width()) / 2
                                : margins.left() - iconLabelGap(m_role) - pixmapS.width();
        const int pixmapY = (bgR.height() - pixmapS.height()) / 2;
        p.drawPixmap(pixmapX, pixmapY, m_pixmap);
    }

    const int availableLabelWidth = bgR.width() - margins.left() - margins.right();
    const QFont font = tf.font();
    const QFontMetrics fm(font);
    const QString elidedLabelText = fm.elidedText(text(), Qt::ElideRight, availableLabelWidth,
                                                  Qt::TextShowMnemonic);
    const QRect labelR(margins.left(), margins.top(), availableLabelWidth, tf.lineHeight());
    p.setFont(font);
    const QColor textColor = isEnabled() ? tf.color() : creatorColor(Theme::Token_Text_Subtle);
    p.setPen(textColor);
    p.drawText(labelR, textFlags(tf, this), elidedLabelText);

    if (focused) {
        FocusStyle style = isSecondaryRole(m_role) ? FocusStrong : FocusDefault;
        if (isPrimaryRole(m_role))
            style |= FocusThemeColor;
        drawFocusRect(&p, bgR, style);
    }
}

void QtcButton::setPixmap(const QPixmap &pixmap)
{
    // Whatever the caller hands in here wins over a themed pixmap set earlier,
    // which would otherwise replace it again on the next theme change.
    ThemeManager::onChanged(this, themedPixmapKey, {});
    setPixmapNow(pixmap);
}

void QtcButton::setThemedPixmap(const Icon &icon)
{
    const auto setIconPixmap = [this, icon] { setPixmapNow(icon.pixmap()); };
    setIconPixmap();
    ThemeManager::onChanged(this, themedPixmapKey, setIconPixmap);
}

void QtcButton::setPixmapNow(const QPixmap &pixmap)
{
    m_pixmap = pixmap;
    updateMargins();
    update();
}

void QtcButton::setRole(Role role)
{
    m_role = role;
    updateMargins();
}

void QtcButton::updateMargins()
{
    int hPaddingR = -1;
    int vPadding = -1;

    switch (m_role) {
    case MediumPrimary:
    case MediumSecondary:
    case MediumTertiary:
    case MediumGhost:
    case SmallList:
    case SmallLink:
        hPaddingR = PaddingHL;
        vPadding = PaddingVM;
        break;
    case LargePrimary:
    case LargeSecondary:
    case LargeTertiary:
    case LargeGhost:
        hPaddingR = PaddingHXl;
        vPadding = PaddingVL;
        break;
    case SmallPrimary:
    case SmallSecondary:
    case SmallTertiary:
    case SmallGhost:
        hPaddingR = PaddingHM;
        vPadding = PaddingVS;
        break;
    case Tag:
        hPaddingR = PaddingHM;
        vPadding = PaddingVXs;
        break;
    }

    const int hPaddingL = m_pixmap.isNull() ? hPaddingR
                                            : hPaddingR
                                                  + int(m_pixmap.deviceIndependentSize().width())
                                                  + iconLabelGap(m_role);

    setContentsMargins(hPaddingL, vPadding, hPaddingR, vPadding);
}

QtcLabel::QtcLabel(const QString &text, Role role, QWidget *parent)
    : QLabel(text, parent)
{
    setRole(role);
}

void QtcLabel::setRole(Role role)
{
    static const TextFormat primaryTF{Theme::Token_Text_Muted, StyleHelper::UiElement::UiElementH3};
    static const TextFormat
        secondaryTF{primaryTF.themeColor, StyleHelper::UiElement::UiElementH6Capital};

    const TextFormat &tF = role == Primary ? primaryTF : secondaryTF;
    const int vPadding = role == Primary ? PaddingVS : PaddingVM;

    setFixedHeight(vPadding + tF.lineHeight() + vPadding);
    setFont(tF.font());
    QPalette pal = palette();
    pal.setColor(QPalette::Active, QPalette::WindowText, tF.color());
    pal.setColor(QPalette::Disabled, QPalette::WindowText, creatorColor(Theme::Token_Text_Subtle));
    setPalette(pal);

    update();
}

constexpr TextFormat lineEditTextTF
    {Theme::Token_Text_Default, StyleHelper::UiElement::UiElementBody2};
constexpr TextFormat lineEditPlaceholderTF
    {Theme::Token_Text_Muted, lineEditTextTF.uiElement};

QtcLineEdit::QtcLineEdit(QWidget *parent)
    : FancyLineEdit(parent)
{
    setAttribute(Qt::WA_MacShowFocusRect, false);
    setAutoFillBackground(false);
    setFont(lineEditTextTF.font());
    setFrame(false);
    setMouseTracking(true);

    QPalette pal = palette();
    pal.setColor(QPalette::Base, Qt::transparent);
    pal.setColor(QPalette::Active, QPalette::PlaceholderText, lineEditPlaceholderTF.color());
    pal.setColor(QPalette::Disabled, QPalette::PlaceholderText,
                 creatorColor(Theme::Token_Text_Subtle));
    pal.setColor(QPalette::Text, lineEditTextTF.color());
    pal.setColor(QPalette::Disabled, QPalette::Text,
                 creatorColor(Theme::Token_Text_Subtle));
    setPalette(pal);

    setContentsMargins({PaddingHM, PaddingVS, 0, PaddingVS});
    setFixedHeight(PaddingVS + lineEditTextTF.lineHeight() + PaddingVS);
}

QSize QtcLineEdit::minimumSizeHint() const
{
    const QFontMetrics fm(lineEditTextTF.font());
    const QSize textS = fm.size(Qt::TextSingleLine, text());
    const QMargins margins = contentsMargins();
    return {margins.left() + textS.width() + margins.right(),
            margins.top() + lineEditTextTF.lineHeight() + margins.bottom()};
}

void QtcLineEdit::enterEvent(QEnterEvent *event)
{
    QLineEdit::enterEvent(event);
    update();
}

void QtcLineEdit::leaveEvent(QEvent *event)
{
    QLineEdit::leaveEvent(event);
    update();
}

void QtcLineEdit::paintEvent(QPaintEvent *event)
{
    // +-----------+-----------+-----------+
    // |           |(PaddingVS)|           |
    // |           +-----------+           |
    // |(PaddingHM)| <lineEdit>|(PaddingHM)|
    // |           +-----------+           |
    // |           |(PaddingVS)|           |
    // +-----------+-----------+-----------+

    QPainter p(this);
    paintCommonBackground(&p, rect(), this);
    QLineEdit::paintEvent(event);
}

static const QPixmap &searchBoxIcon()
{
    static const QPixmap icon = Icon({{FilePath::fromString(":/core/images/search.png"),
                                       Theme::Token_Text_Muted}}, Icon::Tint).pixmap();
    return icon;
}

QtcSearchBox::QtcSearchBox(QWidget *parent)
    : QtcLineEdit(parent)
{
    setFiltering(true);
}

void QtcSearchBox::paintEvent(QPaintEvent *event)
{
    QtcLineEdit::paintEvent(event);

    if (text().isEmpty()) {
        QPainter p(this);
        const QPixmap icon = searchBoxIcon();
        const QSize iconS = icon.deviceIndependentSize().toSize();
        const QPoint iconPos(width() - PaddingHM - iconS.width(), (height() - iconS.height()) / 2);
        if (!isEnabled())
            p.setOpacity(disabledIconOpacity);
        p.drawPixmap(iconPos, icon);
    }
}

// The step buttons for the up and the down direction, in the states default,
// hovered/pressed, and disabled.
static const QPixmap &spinBoxArrow(bool up, WidgetState state)
{
    static const auto makePixmap = [](bool up, Theme::Color color) {
        const QPixmap down = Icon({{FilePath::fromString(":/core/images/expandarrow.png"),
                                    color}}, Icon::Tint).pixmap();
        return up ? down.transformed(QTransform::fromScale(1, -1)) : down;
    };
    static const QPixmap pixmaps[2][3] = {
        {makePixmap(false, Theme::Token_Text_Muted),
         makePixmap(false, Theme::Token_Text_Default),
         makePixmap(false, Theme::Token_Text_Subtle)},
        {makePixmap(true, Theme::Token_Text_Muted),
         makePixmap(true, Theme::Token_Text_Default),
         makePixmap(true, Theme::Token_Text_Subtle)},
    };
    const int stateIndex = state == WidgetStateDisabled ? 2
                           : state == WidgetStateDefault ? 0 : 1;
    return pixmaps[up ? 1 : 0][stateIndex];
}

static int spinBoxButtonWidth()
{
    const QSize iconS = spinBoxArrow(false, WidgetStateDefault).deviceIndependentSize().toSize();
    return GapHXs + iconS.width() + PaddingHM;
}

static void setupSpinBox(QAbstractSpinBox *spinBox)
{
    spinBox->setStyle(QtDesignSystemStyle::instance());
    spinBox->setAttribute(Qt::WA_Hover);
    spinBox->setAttribute(Qt::WA_MacShowFocusRect, false);
    spinBox->setAutoFillBackground(false);
    spinBox->setFont(lineEditTextTF.font());
    spinBox->setFrame(false);
    spinBox->setMouseTracking(true);

    QPalette pal = spinBox->palette();
    pal.setColor(QPalette::Base, Qt::transparent);
    pal.setColor(QPalette::Text, lineEditTextTF.color());
    pal.setColor(QPalette::Disabled, QPalette::Text, creatorColor(Theme::Token_Text_Subtle));
    spinBox->setPalette(pal);

    spinBox->setFixedHeight(PaddingVS + lineEditTextTF.lineHeight() + PaddingVS);
}

static QSize spinBoxSizeHint(const QSize &parentHint)
{
    return {PaddingHM + parentHint.width() + spinBoxButtonWidth(),
            PaddingVS + lineEditTextTF.lineHeight() + PaddingVS};
}

QtcSpinBox::QtcSpinBox(QWidget *parent)
    : QSpinBox(parent)
{
    setupSpinBox(this);
    lineEdit()->setTextMargins({PaddingHM, 0, 0, 0});
}

QSize QtcSpinBox::sizeHint() const
{
    return spinBoxSizeHint(QSpinBox::sizeHint());
}

QSize QtcSpinBox::minimumSizeHint() const
{
    return spinBoxSizeHint(QSpinBox::minimumSizeHint());
}

void QtcSpinBox::paintEvent(QPaintEvent *event)
{
    QPainter p(this);
    paintCommonBackground(&p, rect(), this);
    QSpinBox::paintEvent(event);
}

void QtcSpinBox::enterEvent(QEnterEvent *event)
{
    QSpinBox::enterEvent(event);
    update();
}

void QtcSpinBox::leaveEvent(QEvent *event)
{
    QSpinBox::leaveEvent(event);
    update();
}

QtcDoubleSpinBox::QtcDoubleSpinBox(QWidget *parent)
    : QDoubleSpinBox(parent)
{
    setupSpinBox(this);
    lineEdit()->setTextMargins({PaddingHM, 0, 0, 0});
}

QSize QtcDoubleSpinBox::sizeHint() const
{
    return spinBoxSizeHint(QDoubleSpinBox::sizeHint());
}

QSize QtcDoubleSpinBox::minimumSizeHint() const
{
    return spinBoxSizeHint(QDoubleSpinBox::minimumSizeHint());
}

void QtcDoubleSpinBox::paintEvent(QPaintEvent *event)
{
    QPainter p(this);
    paintCommonBackground(&p, rect(), this);
    QDoubleSpinBox::paintEvent(event);
}

void QtcDoubleSpinBox::enterEvent(QEnterEvent *event)
{
    QDoubleSpinBox::enterEvent(event);
    update();
}

void QtcDoubleSpinBox::leaveEvent(QEvent *event)
{
    QDoubleSpinBox::leaveEvent(event);
    update();
}

constexpr TextFormat comboBoxTf {
    .themeColor = Theme::Token_Text_Default, // All states except disabled
    .uiElement = StyleHelper::UiElementLabelMedium,
    .drawTextFlags = Qt::AlignLeft | Qt::AlignVCenter | Qt::TextDontClip
};

static const QPixmap &comboBoxIcon(WidgetState state)
{
    const FilePath mask = FilePath::fromString(":/core/images/expandarrow.png");
    switch (state) {
    case WidgetStateDefault: {
        static const QPixmap icon = Icon({{mask, Theme::Token_Text_Muted}}, Icon::Tint).pixmap();
        return icon;
    }
    case WidgetStateChecked:
    case WidgetStateHovered: {
        static const QPixmap icon = Icon({{mask, Theme::Token_Text_Default}}, Icon::Tint).pixmap();
        return icon;
    }
    case WidgetStateDisabled:
    default: {
        static const QPixmap icon = Icon({{mask, Theme::Token_Text_Subtle}}, Icon::Tint).pixmap();
        return icon;
    }
    }
}

QtcComboBox::QtcComboBox(Role role, QWidget *parent)
    : QComboBox(parent)
{
    setAttribute(Qt::WA_LayoutUsesWidgetRect);
    setFont(comboBoxTf.font());
    setMouseTracking(true);
    setRole(role);
}

QtcComboBox::QtcComboBox(QWidget *parent)
    : QtcComboBox(LargePrimary, parent)
{}

void QtcComboBox::setRole(Role role)
{
    m_role = role;
    setFont(comboBoxTf.font());
    const QSize iconSize = comboBoxIcon(WidgetStateDefault).deviceIndependentSize().toSize();
    const int hPadding = m_role == SmallPrimary ? PaddingHXs : PaddingHM;
    const int vPadding = m_role == SmallPrimary ? PaddingVXs : PaddingVM;
    const int hGap = m_role == SmallPrimary ? GapHXs : GapHM;
    setContentsMargins({hPadding, vPadding, hGap + iconSize.width() + hPadding, vPadding});
    update();
}

QSize QtcComboBox::sizeHint() const
{
    const QSize parentS = QComboBox::sizeHint();
    const QMargins margins = contentsMargins();
    return {margins.left() + parentS.width() + margins.right(),
            margins.top() + comboBoxTf.lineHeight() + margins.bottom()};
}

QSize QtcComboBox::minimumSizeHint() const
{
    const QSize parentS = QComboBox::minimumSizeHint();
    return {parentS.width(), sizeHint().height()};
}

void QtcComboBox::enterEvent(QEnterEvent *event)
{
    QComboBox::enterEvent(event);
    update();
}

void QtcComboBox::leaveEvent(QEvent *event)
{
    QComboBox::leaveEvent(event);
    update();
}

void QtcComboBox::paintEvent(QPaintEvent *)
{
    // Small|Default:
    // +----------------------+----------------------+--------------+-------+----------------------+
    // |                      |(PaddingVXs|PaddingVM)|              |       |                      |
    // |                      +----------------------+              |       |                      |
    // |(PaddingHXs|PaddingHM)|    <currentItem>     |(GapHXs|GapHM)|<arrow>|(PaddingHXs|PaddingHM)|
    // |                      +----------------------+              |       |                      |
    // |                      |(PaddingVXs|PaddingVM)|              |       |                      |
    // +----------------------+----------------------+--------------+-------+----------------------+

    QPainter p(this);
    paintCommonBackground(&p, rect(), this);

    const QMargins margins = contentsMargins();
    const QRect textR(margins.left(), margins.top(),
                      width() - margins.right(), comboBoxTf.lineHeight());
    p.setFont(comboBoxTf.font());
    const QColor color = isEnabled() ? comboBoxTf.color() : creatorColor(Theme::Token_Text_Subtle);
    p.setPen(color);
    p.drawText(textR, comboBoxTf.drawTextFlags, currentText());

    const WidgetState state = hasFocus() ? WidgetStateChecked
                                         : (underMouse() ? WidgetStateHovered
                                                         : (isEnabled() ? WidgetStateDefault
                                                                        : WidgetStateDisabled));

    const QPixmap icon = comboBoxIcon(state);
    const QSize iconS = icon.deviceIndependentSize().toSize();
    const QPoint iconPos(width() - contentsMargins().left() - iconS.width(),
                         (height() - iconS.height()) / 2);
    p.drawPixmap(iconPos, icon);
}

constexpr TextFormat SwitchLabelTf
    {Theme::Token_Text_Default, StyleHelper::UiElementLabelMedium};

// How far the widget's font is from the application's. A widget that was given
// a font of its own - the chat scales the fonts of the widgets in it - labels
// itself and draws its glyph that much larger, and one that was not is left
// exactly as the design system sizes it.
static qreal fontRatio(const QWidget *widget)
{
    const qreal own = widget->font().pointSizeF();
    const qreal application = QApplication::font().pointSizeF();
    if (own <= 0 || application <= 0)
        return 1.;
    return own / application;
}

static QFont scaledLabelFont(const QWidget *widget)
{
    QFont font = SwitchLabelTf.font();
    font.setPointSizeF(font.pointSizeF() * fontRatio(widget));
    return font;
}

static QSize scaledGlyph(const QSize &glyph, const QWidget *widget)
{
    const qreal ratio = fontRatio(widget);
    return QSize(qMax(1, qRound(glyph.width() * ratio)),
                 qMax(1, qRound(glyph.height() * ratio)));
}
constexpr QSize switchTrackS(32, 16);

QtcSwitch::QtcSwitch(const QString &text, QWidget *parent)
    : QAbstractButton(parent)
{
    setText(text);
    setCheckable(true);
    setAttribute(Qt::WA_Hover);
    setAttribute(Qt::WA_LayoutUsesWidgetRect);
    setLayoutDirection(Qt::RightToLeft); // Switch right, label left
}

QSize QtcSwitch::sizeHint() const
{
    const QFontMetrics fm(SwitchLabelTf.font());
    const int textWidth = fm.size(Qt::TextShowMnemonic, text()).width();
    const int width = switchTrackS.width() + GapHM + textWidth;
    return {width, PaddingVS + SwitchLabelTf.lineHeight() + PaddingVS};
}

QSize QtcSwitch::minimumSizeHint() const
{
    return switchTrackS;
}

void QtcSwitch::paintEvent([[maybe_unused]] QPaintEvent *event)
{
    const bool ltr = layoutDirection() == Qt::LeftToRight;
    const int trackX = ltr ? 0 : width() - switchTrackS.width();
    const int trackY = (height() - switchTrackS.height()) / 2;
    const QRect trackR(QPoint(trackX, trackY), switchTrackS);
    const int trackRounding = trackR.height() / 2;
    const bool checkedEnabled = isChecked() && isEnabled();
    QPainter p(this);


    drawFocusRect(&p, this); // Drawn first to not overdraw the element
    { // track
        const bool hovered = underMouse();
        const QBrush fill = creatorColor(checkedEnabled ? (hovered ? Theme::Token_Accent_Subtle
                                                                   : Theme::Token_Accent_Default)
                                                        : Theme::Token_Foreground_Subtle);
        const QPen outline = checkedEnabled ? QPen(Qt::NoPen)
                                            : creatorColor(hovered ? Theme::Token_Stroke_Muted
                                                                   : Theme::Token_Stroke_Subtle);
        StyleHelper::drawCardBg(&p, trackR, fill, outline, trackRounding);
    }
    { // track label
        const QColor color = creatorColor(isEnabled() ? (isChecked() ? Theme::Token_Text_On_Accent
                                                                     : Theme::Token_Text_Muted)
                                                      : Theme::Token_Text_Subtle);
        const int labelS = 6;
        const int labelY = (height() - labelS) / 2;
        if (isChecked()) {
            const QRect onLabelR(trackX + 8, labelY, 1, labelS);
            p.fillRect(onLabelR, color);
        } else {
            const QRect offLabelR(trackX + switchTrackS.width() - trackRounding - labelS / 2 - 1,
                                  labelY, labelS, labelS);
            StyleHelper::drawCardBg(&p, offLabelR, Qt::NoBrush, color, labelS / 2);
        }
    }
    { // knob
        const int thumbPadding = checkedEnabled ? 3 : 2;
        const int thumbH = switchTrackS.height() - thumbPadding - thumbPadding;
        const int thumbW = isDown() ? (checkedEnabled ? 17 : 19)
                                    : thumbH;
        const int thumbRounding = thumbH / 2;
        const int thumbX = trackX + (isChecked() ? switchTrackS.width() - thumbW - thumbPadding
                                                 : thumbPadding);
        const QRect thumbR(thumbX, trackY + thumbPadding, thumbW, thumbH);
        const QBrush fill = creatorColor(isEnabled() ? Theme::Token_Basic_White
                                                     : Theme::Token_Foreground_Default);
        const QPen outline = checkedEnabled ? QPen(Qt::NoPen)
                                            : creatorColor(Theme::Token_Stroke_Subtle);
        StyleHelper::drawCardBg(&p, thumbR, fill, outline, thumbRounding);
    }
    { // switch text label
        const int switchAndGapWidth = switchTrackS.width() + GapHM;
        const QRect textR(ltr ? switchAndGapWidth : 0, 0, width() - switchAndGapWidth,
                          trackY + switchTrackS.height());
        p.setFont(SwitchLabelTf.font());
        p.setPen(isEnabled() ? SwitchLabelTf.color() : creatorColor(Theme::Token_Text_Subtle));
        const QString elidedLabel =
            p.fontMetrics().elidedText(text(), Qt::ElideRight, textR.width(), Qt::TextShowMnemonic);
        p.drawText(textR, textFlags(SwitchLabelTf, this), elidedLabel);
    }
}

constexpr QSize checkBoxBoxS(16, 16);

QtcCheckBox::QtcCheckBox(const QString &text, QWidget *parent)
    : QAbstractButton(parent)
{
    setText(text);
    setCheckable(true);
    setAttribute(Qt::WA_Hover);
    setAttribute(Qt::WA_LayoutUsesWidgetRect);
}

QSize QtcCheckBox::sizeHint() const
{
    const QFontMetrics fm(scaledLabelFont(this));
    const QSize box = scaledGlyph(checkBoxBoxS, this);
    const int textWidth = fm.size(Qt::TextShowMnemonic, text()).width();
    const int width = box.width() + GapHM + textWidth;
    const int lineHeight = qRound(SwitchLabelTf.lineHeight() * fontRatio(this));
    return {width, PaddingVS + qMax(lineHeight, box.height()) + PaddingVS};
}

QSize QtcCheckBox::minimumSizeHint() const
{
    return scaledGlyph(checkBoxBoxS, this);
}

void QtcCheckBox::paintEvent([[maybe_unused]] QPaintEvent *event)
{
    const QSize boxS = scaledGlyph(checkBoxBoxS, this);
    const int boxY = (height() - boxS.height()) / 2;
    const QRect boxR(QPoint(0, boxY), boxS);
    const bool checkedEnabled = isChecked() && isEnabled();
    const bool hovered = underMouse();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    drawFocusRect(&p, this); // Drawn first to not overdraw the element
    { // box
        const QBrush fill = creatorColor(
            checkedEnabled ? (isDown()  ? Theme::Token_Accent_Subtle
                              : hovered ? Theme::Token_Accent_Muted
                                        : Theme::Token_Accent_Default)
                           : isEnabled() && isDown() ? Theme::Token_Foreground_Muted
                                                     : Theme::Token_Foreground_Subtle);
        const QPen outline = checkedEnabled ? QPen(Qt::NoPen)
                                            : creatorColor(hovered && isEnabled()
                                                               ? Theme::Token_Stroke_Muted
                                                               : Theme::Token_Stroke_Subtle);
        StyleHelper::drawCardBg(&p, boxR, fill, outline, RadiusS);
    }
    if (isChecked()) { // check mark
        const QColor color = creatorColor(isEnabled() ? Theme::Token_Text_On_Accent
                                                      : Theme::Token_Text_Subtle);
        const qreal glyphScale = qreal(boxS.height()) / checkBoxBoxS.height();
        QPen pen(color, 2 * glyphScale);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        const QPointF check[] = {boxR.topLeft() + QPointF(4, 8.5) * glyphScale,
                                 boxR.topLeft() + QPointF(6.75, 11.25) * glyphScale,
                                 boxR.topLeft() + QPointF(12, 5) * glyphScale};
        p.drawPolyline(check, 3);
    }
    { // text label
        const int boxAndGapWidth = boxS.width() + GapHM;
        const QRect textR(boxAndGapWidth, 0, width() - boxAndGapWidth,
                          boxY + boxS.height());
        p.setFont(scaledLabelFont(this));
        p.setPen(isEnabled() ? SwitchLabelTf.color() : creatorColor(Theme::Token_Text_Subtle));
        const QString elidedLabel =
            p.fontMetrics().elidedText(text(), Qt::ElideRight, textR.width(), Qt::TextShowMnemonic);
        p.drawText(textR, textFlags(SwitchLabelTf, this), elidedLabel);
    }
}

constexpr QSize radioButtonCircleS(16, 16);

QtcRadioButton::QtcRadioButton(const QString &text, QWidget *parent)
    : QAbstractButton(parent)
{
    setText(text);
    setCheckable(true);
    // As with QRadioButton, buttons sharing a parent or a button group answer
    // the same question, so checking one unchecks the others.
    setAutoExclusive(true);
    setAttribute(Qt::WA_Hover);
    setAttribute(Qt::WA_LayoutUsesWidgetRect);
}

QSize QtcRadioButton::sizeHint() const
{
    const QFontMetrics fm(scaledLabelFont(this));
    const QSize circle = scaledGlyph(radioButtonCircleS, this);
    const int textWidth = fm.size(Qt::TextShowMnemonic, text()).width();
    const int width = circle.width() + GapHM + textWidth;
    const int lineHeight = qRound(SwitchLabelTf.lineHeight() * fontRatio(this));
    return {width, PaddingVS + qMax(lineHeight, circle.height()) + PaddingVS};
}

QSize QtcRadioButton::minimumSizeHint() const
{
    return scaledGlyph(radioButtonCircleS, this);
}

void QtcRadioButton::paintEvent([[maybe_unused]] QPaintEvent *event)
{
    const QSize circleS = scaledGlyph(radioButtonCircleS, this);
    const int circleY = (height() - circleS.height()) / 2;
    const QRectF circleR(QPointF(0, circleY), QSizeF(circleS));
    const bool checkedEnabled = isChecked() && isEnabled();
    const bool hovered = underMouse();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    drawFocusRect(&p, this); // Drawn first to not overdraw the element
    { // circle
        const QBrush fill = creatorColor(
            checkedEnabled ? (isDown()  ? Theme::Token_Accent_Subtle
                              : hovered ? Theme::Token_Accent_Muted
                                        : Theme::Token_Accent_Default)
                           : isEnabled() && isDown() ? Theme::Token_Foreground_Muted
                                                     : Theme::Token_Foreground_Subtle);
        const QPen outline = checkedEnabled ? QPen(Qt::NoPen)
                                            : creatorColor(hovered && isEnabled()
                                                               ? Theme::Token_Stroke_Muted
                                                               : Theme::Token_Stroke_Subtle);
        p.setPen(outline);
        p.setBrush(fill);
        // A pen strokes centered on the path, so the outline needs half of its
        // width to stay inside the widget.
        const qreal inset = outline.style() == Qt::NoPen ? 0. : outline.widthF() / 2.;
        p.drawEllipse(circleR.adjusted(inset, inset, -inset, -inset));
    }
    if (isChecked()) { // dot
        p.setPen(Qt::NoPen);
        p.setBrush(creatorColor(isEnabled() ? Theme::Token_Text_On_Accent
                                            : Theme::Token_Text_Subtle));
        const qreal radius = circleS.width() / 4.;
        p.drawEllipse(circleR.center(), radius, radius);
    }
    { // text label
        const int circleAndGapWidth = circleS.width() + GapHM;
        const QRect textR(circleAndGapWidth, 0, width() - circleAndGapWidth,
                          circleY + circleS.height());
        p.setFont(scaledLabelFont(this));
        p.setPen(isEnabled() ? SwitchLabelTf.color() : creatorColor(Theme::Token_Text_Subtle));
        const QString elidedLabel =
            p.fontMetrics().elidedText(text(), Qt::ElideRight, textR.width(), Qt::TextShowMnemonic);
        p.drawText(textR, textFlags(SwitchLabelTf, this), elidedLabel);
    }
}

constexpr int progressBarTrackHeight = PrimitiveM;
constexpr int progressBarMinimumWidth = 64;

QtcProgressBar::QtcProgressBar(QWidget *parent)
    : QProgressBar(parent)
{
    setAttribute(Qt::WA_LayoutUsesWidgetRect);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setTextVisible(false);
}

QSize QtcProgressBar::sizeHint() const
{
    return {progressBarMinimumWidth, progressBarTrackHeight};
}

QSize QtcProgressBar::minimumSizeHint() const
{
    return {progressBarTrackHeight, progressBarTrackHeight};
}

Theme::Color QtcProgressBar::fillColor() const
{
    return m_fillColor;
}

void QtcProgressBar::setFillColor(Theme::Color color)
{
    if (m_fillColor == color)
        return;
    m_fillColor = color;
    update();
}

Theme::Color QtcProgressBar::backgroundColor() const
{
    return m_backgroundColor;
}

void QtcProgressBar::setBackgroundColor(Theme::Color color)
{
    if (m_backgroundColor == color)
        return;
    m_backgroundColor = color;
    update();
}

void QtcProgressBar::paintEvent([[maybe_unused]] QPaintEvent *event)
{
    const int trackY = (height() - progressBarTrackHeight) / 2;
    const QRect trackR(0, trackY, width(), progressBarTrackHeight);
    const int rounding = progressBarTrackHeight / 2;

    QPainter p(this);

    const QBrush trackFill = creatorColor(m_backgroundColor);
    StyleHelper::drawCardBg(&p, trackR, trackFill, QPen(Qt::NoPen), rounding);

    const int span = maximum() - minimum();
    if (span > 0 && value() > minimum()) {
        const int fillWidth = qMax(qRound(qreal(value() - minimum()) / span * trackR.width()),
                                   trackR.height());
        if (fillWidth > 0) {
            const QRect fillR(trackR.x(), trackR.y(), fillWidth, trackR.height());
            const QBrush fill = creatorColor(isEnabled() ? m_fillColor
                                                         : Theme::Token_Foreground_Default);
            StyleHelper::drawCardBg(&p, fillR, fill, QPen(Qt::NoPen), rounding);
        }
    }
}

QtcIconButton::QtcIconButton(QWidget *parent)
    : QAbstractButton(parent)
{
    setAttribute(Qt::WA_Hover);
    setAttribute(Qt::WA_LayoutUsesWidgetRect);
}

void QtcIconButton::paintEvent(QPaintEvent *e)
{
    Q_UNUSED(e)

    QPainter p(this);
    QRect r(QPoint(), size());

    if (isChecked()) {
        StyleHelper::drawPanelBgRect(&p, r, creatorColor(Theme::Token_Foreground_Muted));
    } else if (underMouse() && isEnabled()) {
        QColor c = creatorColor(Theme::TextColorDisabled);
        c.setAlphaF(c.alphaF() * .5);
        StyleHelper::drawPanelBgRect(&p, r, c);
    }

    const QIcon::Mode mode = isEnabled() ? QIcon::Mode::Normal : QIcon::Mode::Disabled;
    icon().paint(&p, r, Qt::AlignCenter, mode);

    drawFocusRect(&p, this);
}

QSize QtcIconButton::sizeHint() const
{
    QSize s = icon().actualSize(QSize(32, 16)) + QSize(8, 8);

    if (StyleHelper::toolbarStyle() == StyleHelper::ToolbarStyle::Relaxed)
        s += QSize(5, 5);

    return s;
}

QtcRectangleWidget::QtcRectangleWidget(QWidget *parent)
    : QWidget(parent)
{
    setContentsMargins(m_radius, m_radius, m_radius, m_radius);
}

void QtcRectangleWidget::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    Utils::StyleHelper::drawCardBg(&painter, rect(), m_fillBrush, m_strokePen, m_radius);
}

int QtcRectangleWidget::radius() const
{
    return m_radius;
}

void QtcRectangleWidget::setRadius(int radius)
{
    if (m_radius != radius) {
        m_radius = radius;
        setContentsMargins(m_radius, m_radius, m_radius, m_radius);
        update();
    }
}

void QtcRectangleWidget::setStrokePen(QPen pen)
{
    m_strokePen = pen;
    update();
}

QPen QtcRectangleWidget::strokePen() const
{
    return m_strokePen;
}

void QtcRectangleWidget::setFillBrush(const QBrush &brush)
{
    m_fillBrush = brush;
    update();
}

QBrush QtcRectangleWidget::fillBrush() const
{
    return m_fillBrush;
}

QtcSeparatedItemsWidget::QtcSeparatedItemsWidget(QWidget *parent)
    : QWidget(parent)
    , m_separatorColor(Theme::Token_Stroke_Subtle)
    , m_separatorInset(PaddingHM)
{
}

Theme::Color QtcSeparatedItemsWidget::separatorColor() const
{
    return m_separatorColor;
}

void QtcSeparatedItemsWidget::setSeparatorColor(Theme::Color color)
{
    if (m_separatorColor == color)
        return;
    m_separatorColor = color;
    update();
}

int QtcSeparatedItemsWidget::separatorInset() const
{
    return m_separatorInset;
}

void QtcSeparatedItemsWidget::setSeparatorInset(int inset)
{
    if (m_separatorInset == inset)
        return;
    m_separatorInset = inset;
    update();
}

int QtcSeparatedItemsWidget::separatorLineWidth()
{
    return 1;
}

void QtcSeparatedItemsWidget::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    const QLayout *itemLayout = layout();
    QTC_ASSERT(itemLayout, return);

    const auto boxLayout = qobject_cast<const QBoxLayout *>(itemLayout);
    const QBoxLayout::Direction direction = boxLayout ? boxLayout->direction()
                                                      : QBoxLayout::TopToBottom;
    const bool verticalSeparators = direction == QBoxLayout::LeftToRight
                                    || direction == QBoxLayout::RightToLeft;

    using Span = QPair<int, int>; // Leading and trailing edge of an item or of a gap

    QPainter p(this);
    const QColor color = creatorColor(m_separatorColor);
    std::optional<Span> previous;
    for (int i = 0, count = itemLayout->count(); i < count; ++i) {
        const QWidget *item = itemLayout->itemAt(i)->widget();
        if (!item || !item->isVisible())
            continue;
        const QRect geometry = item->geometry();
        const Span span = verticalSeparators ? Span(geometry.left(), geometry.right())
                                             : Span(geometry.top(), geometry.bottom());
        if (previous) {
            // A mirrored layout places the items in the opposite order
            const Span gap(qMin(previous->second, span.second), qMax(previous->first, span.first));
            // Centered in the gap, which is the leading edge itself for adjacent items.
            // The leading edge is the leading item's last pixel row or column, hence the + 1
            const int position = (gap.first + 1 - separatorLineWidth() + gap.second) / 2;
            const QRect separatorR =
                verticalSeparators ? QRect(position, m_separatorInset, separatorLineWidth(),
                                           height() - 2 * m_separatorInset)
                                   : QRect(m_separatorInset, position,
                                           width() - 2 * m_separatorInset, separatorLineWidth());
            p.fillRect(separatorR, color);
        }
        previous = span;
    }
}

class CachedImage : public QObject
{
    Q_OBJECT
public:
    CachedImage(const QUrl &url)
    {
        // We have to make our own key here, cause other places might change the image before storing
        // it in the cache.
        const auto pixmapCacheKey = url.toString() + "CachedImage";
        if (url.isLocalFile()) {
            const QString filePath = url.toLocalFile();
            if (QPixmapCache::find(pixmapCacheKey, &px))
                return;
            if (px.load(filePath)) {
                QPixmapCache::insert(pixmapCacheKey, px);
            }
        } else {
            const auto onSetup = [url](QNetworkReplyWrapper &task) {
                task.setNetworkAccessManager(Utils::NetworkAccessManager::instance());
                task.setRequest(QNetworkRequest(url));
            };

            const auto onDone = [this, pixmapCacheKey](const QNetworkReplyWrapper &task,
                                                       DoneWith result) {
                if (result == DoneWith::Success) {
                    const QByteArray data = task.reply()->readAll();
                    if (px.loadFromData(data)) {
                        QPixmapCache::insert(pixmapCacheKey, px);
                        emit imageReady();
                        return;
                    }
                }
                emit imageError();
            };

            taskTree.setRecipe({ QNetworkReplyWrapperTask(onSetup, onDone) });
            taskTree.start();
        }
    }
    QPixmap pixmap() const { return px; }

signals:
    void imageReady();
    void imageError();

private:
    QPixmap px;
    QTaskTree taskTree;
};

class ImageCache
{
public:
    static ImageCache *instance()
    {
        static ImageCache instance;
        return &instance;
    }

    CachedImage *get(const QUrl &url)
    {
        CachedImage *cachedImage = m_cache.object(url);
        if (!cachedImage) {
            cachedImage = new CachedImage(url);
            bool ok = m_cache.insert(url, cachedImage);
            QTC_ASSERT(ok, return nullptr);
        }
        return cachedImage;
    }

private:
    QCache<QUrl, CachedImage> m_cache;
};

QtcImage::QtcImage(QWidget *parent)
    : QWidget(parent)
{
    QSizePolicy sizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    sizePolicy.setHeightForWidth(true);
    setSizePolicy(sizePolicy);
}

void QtcImage::setUrl(const QString &url)
{
    update();
    updateGeometry();

    m_pixmap = QPixmap();
    if (m_cachedImage)
        m_cachedImage->disconnect(this);

    m_cachedImage = ImageCache::instance()->get(QUrl(url));
    QTC_ASSERT(m_cachedImage, return);

    if (m_cachedImage->pixmap().isNull()) {
        connect(m_cachedImage, &CachedImage::imageReady, this, [this]() {
            setPixmap(m_cachedImage->pixmap());
            update();
            updateGeometry();
        });
        connect(m_cachedImage, &CachedImage::imageError, this, [this]() {
            update();
            updateGeometry();
        });
        return;
    }

    setPixmap(m_cachedImage->pixmap());
    m_cachedImage = nullptr;
}

void QtcImage::setRadius(int radius)
{
    if (m_radius == radius)
        return;
    m_radius = radius;
    update();
}

int QtcImage::radius() const
{
    return m_radius;
}

void QtcImage::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);

    if (m_pixmap.isNull())
        return;

    const QRect rect = contentsRect();

    if (m_radius > 0) {
        const qreal radius = m_radius;
        QPainterPath path;
        path.addRoundedRect(rect, radius, radius);
        p.setClipPath(path);
    }

    p.drawPixmap(rect, m_pixmap);
}

QSize QtcImage::sizeForWidth(int width) const
{
    if (m_pixmap.size().width() == 0)
        return QSize(width, width);

    const QSize orgImageSize = m_pixmap.deviceIndependentSize().toSize();

    if (orgImageSize.width() == 0)
        return QSize(width, width);

    const auto margins = this->contentsMargins();
    const QSize contentsMargin(margins.left() + margins.right(), margins.top() + margins.bottom());

    const QSize contentsSize(width, orgImageSize.height() * width / orgImageSize.width());
    QSize hint
        = QSize(contentsSize + contentsMargin).expandedTo(minimumSize()).boundedTo(maximumSize());
    hint.setHeight(m_pixmap.size().height() * hint.width() / m_pixmap.size().width());
    return hint;
}

QSize QtcImage::sizeHint() const
{
    return sizeForWidth(m_pixmap.deviceIndependentSize().width());
}

int QtcImage::heightForWidth(int width) const
{
    if (this->layout())
        return QWidget::heightForWidth(width);

    if (m_pixmap.isNull())
        return 0;
    return sizeForWidth(width).height();
}

void QtcImage::setPixmap(const QPixmap &px)
{
    m_pixmap = px;
    update();
}

QtcTabBar::QtcTabBar(QWidget *parent)
    : QTabBar(parent)
{
    setStyle(QtDesignSystemStyle::instance());
    setMouseTracking(true);
}

bool QtcTabBar::event(QEvent *event)
{
    if (event->type() == QEvent::MouseMove || event->type() == QEvent::Leave)
        repaint();
    return QTabBar::event(event);
}

const int pageIndicatorDotSize = PrimitiveM;
const int pageIndicatorDotGap = PrimitiveS; // Gap between two dots

QtcPageIndicator::QtcPageIndicator(QWidget *parent)
    : QWidget(parent)
{
    m_animation = new QVariantAnimation(this);
    m_animation->setDuration(400);
    m_animation->setStartValue(0);
    m_animation->setEndValue(100);
    m_animation->setEasingCurve(QEasingCurve::OutQuad);
}

QSize QtcPageIndicator::minimumSizeHint() const
{
    const int dotsWidth = m_pagesCount * pageIndicatorDotSize
                          + (m_pagesCount - 1) * pageIndicatorDotGap;
    return {dotsWidth, pageIndicatorDotSize};
}

void QtcPageIndicator::setPagesCount(int count)
{
    m_pagesCount = count;
    setCurrentPage(m_currentPage);
}

int QtcPageIndicator::pagesCount() const
{
    return m_pagesCount;
}

void QtcPageIndicator::setCurrentPage(int current)
{
    if (m_pagesCount <= 0)
        return;
    m_previousPage = qBound(0, m_currentPage, m_pagesCount - 1);
    m_currentPage = qBound(0, current, m_pagesCount - 1);
    m_animation->stop();
    m_animation->start();
    update();
}

int QtcPageIndicator::currentPage() const
{
    return m_currentPage;
}

void QtcPageIndicator::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    const QColor activeDot = creatorColor(isEnabled() ? Theme::Token_Accent_Default
                                                      : Theme::Token_Foreground_Default);
    const QColor inactiveDot = creatorColor(isEnabled() ? Theme::Token_Foreground_Default
                                                        : Theme::Token_Foreground_Subtle);
    const QColor previousDot = StyleHelper::mergedColors(inactiveDot, activeDot,
                                                         m_animation->currentValue().toInt());
    QPainter p(this);
    p.setPen(Qt::NoPen);
    p.setRenderHint(QPainter::Antialiasing);
    for (int i = 0; i < m_pagesCount; ++i) {
        const int x = i * (pageIndicatorDotSize + pageIndicatorDotGap);
        const QRectF dotRect(x, 0, pageIndicatorDotSize, pageIndicatorDotSize);
        const QBrush fill = i == m_currentPage ? activeDot
                                               : (i == m_previousPage ? previousDot : inactiveDot);
        p.setBrush(fill);
        p.drawEllipse(dotRect);
    }
    if (m_animation->state() == QAbstractAnimation::Running)
        update();
}


class IconDisplayPrivate
{
public:
    QIcon m_icon;
};

QtcIconDisplay::QtcIconDisplay(QWidget *parent)
    : QWidget(parent)
    , d(std::make_unique<IconDisplayPrivate>())
{
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QtcIconDisplay::~QtcIconDisplay() = default;

void QtcIconDisplay::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);

    qreal dpr = devicePixelRatio();
    QSize actualSize = size();
    auto px = d->m_icon.pixmap(actualSize, dpr, isEnabled() ? QIcon::Normal : QIcon::Disabled);
    px.setDevicePixelRatio(dpr);

    QRect r(QPoint(0, 0), actualSize);
    r.moveCenter(rect().center());

    painter.drawPixmap(r, px);
}

QSize QtcIconDisplay::sizeHint() const
{
    if (d->m_icon.isNull())
        return {};

    if (auto sizes = d->m_icon.availableSizes(); !sizes.isEmpty())
        return sizes.first();

    return {};
}

void QtcIconDisplay::setIcon(const Icon &icon)
{
    d->m_icon = icon.icon();
    update();
}

constexpr StyleHelper::TextFormat badgeTfPrimary {
    .themeColor = Theme::Token_Basic_White,
    .uiElement = StyleHelper::UiElementLabelSmall,
    .drawTextFlags = Qt::AlignCenter,
};

constexpr StyleHelper::TextFormat badgeTfSecondary {
    .themeColor = Theme::Token_Text_Default,
    .uiElement = badgeTfPrimary.uiElement,
    .drawTextFlags = badgeTfPrimary.drawTextFlags,
};

static Theme::Color colorForInfoType(InfoLabelType infoType)
{
    switch (infoType) {
    case Utils::InfoLabelType::Information:
        return Theme::Token_Notification_Neutral_Muted;
    case Utils::InfoLabelType::Warning:
        return Theme::Token_Notification_Alert_Muted;
    case Utils::InfoLabelType::Error:
    case Utils::InfoLabelType::NotOk:
        return Theme::Token_Notification_Danger_Muted;
    case Utils::InfoLabelType::Ok:
    case Utils::InfoLabelType::None:
    default:
        return Theme::Token_Notification_Success_Muted;
    }
}

QtcBadge::QtcBadge(QWidget *parent)
    : QWidget(parent)
{
}

QSize QtcBadge::minimumSizeHint() const
{
    const int height = StyleHelper::SpacingTokens::PaddingVXxs
                       + badgeTfPrimary.lineHeight()
                       + StyleHelper::SpacingTokens::PaddingVXxs;
    const QFontMetrics fm(badgeTfPrimary.font());
    const int textWidth = QFontMetrics(badgeTfPrimary.font()).boundingRect(text()).width();
    const int width = StyleHelper::SpacingTokens::PaddingHXs
                      + textWidth
                      + StyleHelper::SpacingTokens::PaddingHXs;
    return {width, height};
}

QString QtcBadge::text() const
{
    return m_text;
}

void QtcBadge::setText(const QString &text)
{
    m_text = text;
    updateGeometry();
    update();
}

InfoLabelType QtcBadge::infoType() const
{
    return m_infoType;
}

void QtcBadge::setInfoType(InfoLabelType newInfoType)
{
    m_infoType = newInfoType;
    update();
}

QtcBadge::Role QtcBadge::role() const
{
    return m_role;
}

void QtcBadge::setRole(Role role)
{
    m_role = role;
    update();
}

void QtcBadge::paintEvent(QPaintEvent *event)
{
    QWidget::paintEvent(event);

    const QColor color = creatorColor(isEnabled() ? colorForInfoType(m_infoType)
                                                  : Theme::Token_Foreground_Subtle);
    const bool filled = m_role == NumberPrimary;
    const QBrush fill = filled ? QBrush(color) : Qt::NoBrush;
    const QPen pen = filled ? Qt::NoPen : QPen(color);
    const qreal rounding = qMin(height(), width()) / 2.0;
    QPainter p(this);
    StyleHelper::drawCardBg(&p, rect(), fill,  pen, rounding);
    const TextFormat &tf = filled ? badgeTfPrimary : badgeTfSecondary;
    const QColor fontColor = isEnabled() ? tf.color() : creatorColor(Theme::Token_Text_Subtle);
    p.setPen(fontColor);
    p.setFont(tf.font());
    p.drawText(rect(), tf.drawTextFlags, m_text);
}

namespace QtDesignWidgets {

Button::Button()
{
    creator = [] { return new Implementation({}, QtcButton::MediumPrimary, nullptr); };
}

Button::Button(std::initializer_list<I> ps)
    : Utils::QtDesignWidgets::Button()
{
    Layouting::Tools::apply(this, ps);
}

void Button::setText(const QString &text)
{
    Layouting::Tools::modify(this, [text](Implementation *w) { w->setText(text); });
}

void Button::setIcon(const Icon &icon)
{
    Layouting::Tools::modify(this, [icon](Implementation *w) { w->setThemedPixmap(icon); });
}

void Button::setRole(QtcButton::Role role)
{
    Layouting::Tools::modify(this, [role](Implementation *w) { w->setRole(role); });
}

void Button::onClicked(QObject *guard, const std::function<void()> &func)
{
    Layouting::Tools::modify(this, [guard, func](Implementation *w) {
        QObject::connect(w, &QtcButton::clicked, guard, func);
    });
}

IconButton::IconButton()
{
    creator = [] { return new Implementation(nullptr); };
}

IconButton::IconButton(std::initializer_list<I> ps)
    : IconButton()
{
    Layouting::Tools::apply(this, ps);
}

void IconButton::setIcon(const Icon &icon)
{
    Layouting::Tools::modify(this, [icon](Implementation *w) { w->setIcon(icon.icon()); });
}

void IconButton::onClicked(QObject *guard, const std::function<void()> &func)
{
    Layouting::Tools::modify(this, [guard, func](Implementation *w) {
        QObject::connect(w, &QtcIconButton::clicked, guard, func);
    });
}

Switch::Switch()
{
    creator = [] { return new Implementation({}); };
}

Switch::Switch(std::initializer_list<I> ps)
    : Switch()
{
    Layouting::Tools::apply(this, ps);
}

void Switch::setText(const QString &text)
{
    Layouting::Tools::modify(this, [text](Implementation *w) { w->setText(text); });
}

void Switch::setChecked(bool checked)
{
    Layouting::Tools::modify(this, [checked](Implementation *w) { w->setChecked(checked); });
}

void Switch::onClicked(QObject *guard, const std::function<void()> &func)
{
    Layouting::Tools::modify(this, [guard, func](Implementation *w) {
        QObject::connect(w, &QtcSwitch::clicked, guard, func);
    });
}

CheckBox::CheckBox()
{
    creator = [] { return new Implementation({}); };
}

CheckBox::CheckBox(std::initializer_list<I> ps)
    : CheckBox()
{
    Layouting::Tools::apply(this, ps);
}

void CheckBox::setText(const QString &text)
{
    Layouting::Tools::modify(this, [text](Implementation *w) { w->setText(text); });
}

void CheckBox::setChecked(bool checked)
{
    Layouting::Tools::modify(this, [checked](Implementation *w) { w->setChecked(checked); });
}

void CheckBox::onClicked(QObject *guard, const std::function<void()> &func)
{
    Layouting::Tools::modify(this, [guard, func](Implementation *w) {
        QObject::connect(w, &QtcCheckBox::clicked, guard, func);
    });
}

SpinBox::SpinBox()
{
    creator = [] { return new Implementation(); };
}

SpinBox::SpinBox(std::initializer_list<I> ps)
    : SpinBox()
{
    Layouting::Tools::apply(this, ps);
}

void SpinBox::setMinimum(int minimum)
{
    Layouting::Tools::modify(this, [minimum](Implementation *w) { w->setMinimum(minimum); });
}

void SpinBox::setMaximum(int maximum)
{
    Layouting::Tools::modify(this, [maximum](Implementation *w) { w->setMaximum(maximum); });
}

void SpinBox::setRange(int minimum, int maximum)
{
    Layouting::Tools::modify(this, [minimum, maximum](Implementation *w) {
        w->setRange(minimum, maximum);
    });
}

void SpinBox::setValue(int value)
{
    Layouting::Tools::modify(this, [value](Implementation *w) { w->setValue(value); });
}

void SpinBox::onValueChanged(QObject *guard, const std::function<void(int)> &func)
{
    Layouting::Tools::modify(this, [guard, func](Implementation *w) {
        QObject::connect(w, &QtcSpinBox::valueChanged, guard, func);
    });
}

ProgressBar::ProgressBar()
{
    creator = [] { return new Implementation(); };
}

ProgressBar::ProgressBar(std::initializer_list<I> ps)
    : ProgressBar()
{
    Layouting::Tools::apply(this, ps);
}

void ProgressBar::setMinimum(int minimum)
{
    Layouting::Tools::modify(this, [minimum](Implementation *w) { w->setMinimum(minimum); });
}

void ProgressBar::setMaximum(int maximum)
{
    Layouting::Tools::modify(this, [maximum](Implementation *w) { w->setMaximum(maximum); });
}

void ProgressBar::setRange(int minimum, int maximum)
{
    Layouting::Tools::modify(this, [minimum, maximum](Implementation *w) {
        w->setRange(minimum, maximum);
    });
}

void ProgressBar::setValue(int value)
{
    Layouting::Tools::modify(this, [value](Implementation *w) { w->setValue(value); });
}

void ProgressBar::setFillColor(Theme::Color color)
{
    Layouting::Tools::modify(this, [color](Implementation *w) { w->setFillColor(color); });
}

void ProgressBar::setBackgroundColor(Theme::Color color)
{
    Layouting::Tools::modify(this, [color](Implementation *w) { w->setBackgroundColor(color); });
}

void ProgressBar::onValueChanged(QObject *guard, const std::function<void(int)> &func)
{
    Layouting::Tools::modify(this, [guard, func](Implementation *w) {
        QObject::connect(w, &QtcProgressBar::valueChanged, guard, func);
    });
}

Label::Label()
{
    creator = [] { return new Implementation("", QtcLabel::Primary, nullptr); };
}

Label::Label(std::initializer_list<I> ps)
    : Label()
{
    Layouting::Tools::apply(this, ps);
}

void Label::setText(const QString &text)
{
    Layouting::Tools::modify(this, [text](Implementation *w) { w->setText(text); });
}

void Label::setRole(QtcLabel::Role role)
{
    Layouting::Tools::modify(this, [role](Implementation *w) { w->setRole(role); });
}

LineEdit::LineEdit()
{
    creator = [] { return new Implementation(); };
}

LineEdit::LineEdit(std::initializer_list<I> ps)
    : LineEdit()
{
    Layouting::Tools::apply(this, ps);
}

void LineEdit::setPlaceholderText(const QString &text)
{
    Layouting::Tools::modify(this, [text](Implementation *w) { w->setPlaceholderText(text); });
}

void LineEdit::setText(const QString &text)
{
    Layouting::Tools::modify(this, [text](Implementation *w) { w->setText(text); });
}

void LineEdit::onTextChanged(QObject *guard, const std::function<void(QString)> &func)
{
    Layouting::Tools::modify(this, [guard, func](Implementation *w) {
        QObject::connect(w, &QtcLineEdit::textChanged, guard, func);
    });
}

SearchBox::SearchBox()
{
    creator = [] { return new Implementation(); };
}

SearchBox::SearchBox(std::initializer_list<I> ps)
    : SearchBox()
{
    Layouting::Tools::apply(this, ps);
}

void SearchBox::setPlaceholderText(const QString &text)
{
    Layouting::Tools::modify(this, [text](Implementation *w) { w->setPlaceholderText(text); });
}

void SearchBox::setText(const QString &text)
{
    Layouting::Tools::modify(this, [text](Implementation *w) { w->setText(text); });
}

void SearchBox::onTextChanged(QObject *guard, const std::function<void(QString)> &func)
{
    Layouting::Tools::modify(this, [guard, func](Implementation *w) {
        QObject::connect(w, &QtcSearchBox::textChanged, guard, func);
    });
}

Rectangle::Rectangle(std::initializer_list<I> ps)
{
    creator = [] { return new Implementation; };
    Layouting::Tools::apply(this, ps);
}

void Rectangle::setFillBrush(const QBrush &brush)
{
    Layouting::Tools::modify(this, [brush](Implementation *w) { w->setFillBrush(brush); });
}

void Rectangle::setStrokePen(const QPen &pen)
{
    Layouting::Tools::modify(this, [pen](Implementation *w) { w->setStrokePen(pen); });
}

void Rectangle::setRadius(int radius)
{
    Layouting::Tools::modify(this, [radius](Implementation *w) { w->setRadius(radius); });
}

SeparatedItems::SeparatedItems(std::initializer_list<I> ps)
{
    creator = [] { return new Implementation; };
    Layouting::Tools::apply(this, ps);
}

void SeparatedItems::setSeparatorColor(Theme::Color color)
{
    Layouting::Tools::modify(this, [color](Implementation *w) { w->setSeparatorColor(color); });
}

void SeparatedItems::setSeparatorInset(int inset)
{
    Layouting::Tools::modify(this, [inset](Implementation *w) { w->setSeparatorInset(inset); });
}

Image::Image(std::initializer_list<I> ps)
{
    creator = [] { return new Implementation; };
    Layouting::Tools::apply(this, ps);
}

void Image::setUrl(const QString &url)
{
    Layouting::Tools::modify(this, [url](Implementation *w) { w->setUrl(url); });
}

void Image::setRadius(int radius)
{
    Layouting::Tools::modify(this, [radius](Implementation *w) { w->setRadius(radius); });
}

IconDisplay::IconDisplay(std::initializer_list<I> ps)
{
    creator = [] { return new Implementation; };
    Layouting::Tools::apply(this, ps);
}

void IconDisplay::setIcon(const Utils::Icon &icon)
{
    Layouting::Tools::modify(this, [icon](Implementation *w) { w->setIcon(icon); });
}

Badge::Badge()
{
    creator = [] { return new Implementation(); };
}

Badge::Badge(std::initializer_list<I> ps)
    : Badge()
{
    Layouting::Tools::apply(this, ps);
}

void Badge::setText(const QString &text)
{
    Layouting::Tools::modify(this, [text](Implementation *w) { w->setText(text); });
}

void Badge::setInfoType(InfoLabelType infoType)
{
    Layouting::Tools::modify(this, [infoType](Implementation *w) { w->setInfoType(infoType); });
}

void Badge::setRole(QtcBadge::Role role)
{
    Layouting::Tools::modify(this, [role](Implementation *w) { w->setRole(role); });
}

} // namespace QtDesignWidgets

void QtDesignSystemStyle::drawControl(ControlElement element, const QStyleOption *opt,
                                      QPainter *painter, const QWidget *widget) const
{
    switch (element) {
    case CE_TabBarTabLabel: {
        auto tabOpt = qstyleoption_cast<const QStyleOptionTab*>(opt);
        QStyleOptionTab myTabOpt = *tabOpt;
        const QColor c = ((myTabOpt.state & QStyle::State_Enabled) ?
                              (myTabOpt.state & QStyle::State_Selected) ? TabBarTfActive
                                                                        : TabBarTf
                                                                   : TabBarTfDisabled).color();
        myTabOpt.palette.setColor(widget->foregroundRole(), c);
        myTabOpt.state = myTabOpt.state & ~QStyle::State_HasFocus; // Avoid extra focus rect
        QCommonStyle::drawControl(element, &myTabOpt, painter, widget);
        break;
    }
    case CE_TabBarTabShape: {
        const bool selected = opt->state & QStyle::State_Selected;
        const bool enabled = opt->state & QStyle::State_Enabled;
        const bool hovered = !selected && opt->rect.contains(widget->mapFromGlobal(QCursor::pos()));
        auto tabOpt = qstyleoption_cast<const QStyleOptionTab*>(opt);
        const int paddingL = tabOpt->position == QStyleOptionTab::Beginning ? 0 : PaddingHXxs;
        const int paddingR = tabOpt->position == QStyleOptionTab::End ? 0 : PaddingHXxs;
        const QRect shapeR = opt->rect.adjusted(paddingL, 0, -paddingR, 0);
        if (opt->state & QStyle::State_HasFocus) // Drawn first to not overdraw the element
            drawFocusRect(painter, shapeR);
        if (selected || (hovered && enabled)) {
            const bool isMoving = tabOpt->position == QStyleOptionTab::Moving;
            if (hovered || isMoving) {
                StyleHelper::drawCardBg(painter, shapeR.adjusted(0, 0, 0, +SpacingTokens::RadiusS),
                                        creatorColor(Theme::Token_Foreground_Subtle));
            }
            QRect highLightRect = shapeR;
            highLightRect.moveTop(highLightRect.height() - StyleHelper::HighlightThickness);
            const QColor color = creatorColor(enabled ? hovered ? Theme::Token_Text_Subtle
                                                                : Theme::Token_Accent_Default
                                                      : Theme::Token_Foreground_Subtle);
            painter->fillRect(highLightRect, color);
        }
        break;
    }
    default:
        QCommonStyle::drawControl(element, opt, painter, widget);
        break;
    }
}

void QtDesignSystemStyle::drawComplexControl(ComplexControl control, const QStyleOptionComplex *opt,
                                             QPainter *painter, const QWidget *widget) const
{
    switch (control) {
    case CC_SpinBox: {
        // The common background including the frame is painted by QtcSpinBox;
        // only the step buttons are drawn here.
        const auto *spinOpt = qstyleoption_cast<const QStyleOptionSpinBox *>(opt);
        if (!spinOpt)
            break;
        const auto drawArrow = [&](SubControl sc, bool up,
                                   QAbstractSpinBox::StepEnabledFlag stepFlag) {
            if (!(spinOpt->subControls & sc))
                return;
            const bool enabled = (spinOpt->state & State_Enabled)
                                 && (spinOpt->stepEnabled & stepFlag);
            const bool active = enabled && (spinOpt->activeSubControls & sc);
            const WidgetState state = !enabled ? WidgetStateDisabled
                                      : active ? WidgetStateHovered : WidgetStateDefault;
            const QPixmap &icon = spinBoxArrow(up, state);
            const QRect r = subControlRect(CC_SpinBox, opt, sc, widget)
                                .translated(0, up ? PaddingVXxs : -PaddingVXxs);
            const QSize iconS = icon.deviceIndependentSize().toSize();
            const QPoint pos(r.x() + (r.width() - iconS.width()) / 2,
                             r.y() + (r.height() - iconS.height()) / 2);
            painter->drawPixmap(pos, icon);
        };
        drawArrow(SC_SpinBoxUp, true, QAbstractSpinBox::StepUpEnabled);
        drawArrow(SC_SpinBoxDown, false, QAbstractSpinBox::StepDownEnabled);
        break;
    }
    default:
        QCommonStyle::drawComplexControl(control, opt, painter, widget);
        break;
    }
}

QRect QtDesignSystemStyle::subControlRect(ComplexControl control, const QStyleOptionComplex *opt,
                                          SubControl subControl, const QWidget *widget) const
{
    if (control == CC_SpinBox) {
        const QRect r = opt->rect;
        const int buttonW = spinBoxButtonWidth();
        switch (subControl) {
        case SC_SpinBoxFrame:
            return r;
        case SC_SpinBoxEditField:
            return r.adjusted(0, 0, -buttonW, 0);
        case SC_SpinBoxUp:
            return {r.x() + r.width() - buttonW, r.y(), buttonW, r.height() / 2};
        case SC_SpinBoxDown:
            return {r.x() + r.width() - buttonW, r.y() + r.height() / 2, buttonW,
                    r.height() - r.height() / 2};
        default:
            break;
        }
    }
    return QCommonStyle::subControlRect(control, opt, subControl, widget);
}

void QtDesignSystemStyle::drawPrimitive(PrimitiveElement element, const QStyleOption *opt,
                                        QPainter *painter, const QWidget *widget) const
{
    switch (element) {
    case PE_FrameTabBarBase: {
        QRectF borderR = opt->rect.toRectF();
        const int lineWidth = 1;
        borderR.setTop(borderR.bottom() - lineWidth);
        const bool enabled = opt->state & QStyle::State_Enabled;
        const QColor color = creatorColor(enabled ? Theme::Token_Stroke_Subtle
                                                  : Theme::Token_Foreground_Subtle);
        painter->fillRect(borderR, color);
        break;
    }
    case PE_FrameFocusRect: {
        drawFocusRect(painter, opt->rect);
        break;
    }
    default:
        QCommonStyle::drawPrimitive(element, opt, painter, widget);
        break;
    }
}

int QtDesignSystemStyle::pixelMetric(PixelMetric m, const QStyleOption *opt,
                                     const QWidget *widget) const
{
    switch (m) {
    case PM_TabBarTabShiftVertical:
    case PM_TabBarTabShiftHorizontal:
        return 0;
    case PM_TabBarTabHSpace:
        return PaddingHL + PaddingHL;
    case PM_TabBarTabVSpace: {
        const int textHeight = opt->fontMetrics.height();
        return PaddingVM + TabBarTf.lineHeight() + PaddingVM - textHeight;
    }
    default:
        return QCommonStyle::pixelMetric(m, opt, widget);
    }
}

QIcon QtDesignSystemStyle::standardIcon(StandardPixmap sp, const QStyleOption *opt,
                                        const QWidget *widget) const
{
    QIcon icon;

    switch (sp) {
    case SP_TabCloseButton: {
        static const QIcon tabClose = Icons::CLOSE_FOREGROUND.icon();
        icon = tabClose;
        break;
    }
    default:
        icon = QCommonStyle::standardIcon(sp, opt, widget);
        break;
    }

    return icon;
}
void QtDesignSystemStyle::polish(QWidget *widget)
{
    QCommonStyle::polish(widget);

    if (auto tabBar = qobject_cast<QTabBar*>(widget)) {
        tabBar->setFont(TabBarTf.font());
        for (int count = tabBar->count(), i = 0; i < count; ++i ) {
            for (const QTabBar::ButtonPosition pos : {QTabBar::LeftSide, QTabBar::RightSide}) {
                if (QWidget *tabButton = tabBar->tabButton(i, pos))
                    tabButton->setStyle(this);
            }
        }
    }
}

QStyle *QtDesignSystemStyle::instance()
{
    static QtDesignSystemStyle style;
    return &style;
}

} // namespace Utils

#include "qtdesignwidgets.moc"
