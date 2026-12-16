// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtdesigntokens.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontInfo>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QRegularExpression>
#include <QSet>
#include <QStyleHints>

#include <QtMath>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <optional>

namespace QtDesign {

namespace SpacingTokens {
int PrimitiveXxs = 2;
int PrimitiveXs = 4;
int PrimitiveS = 6;
int PrimitiveM = 8;
int PrimitiveL = 12;
int PrimitiveXl = 16;
int PrimitiveXxl = 24;

int PaddingVXxs = PrimitiveXxs;
int PaddingVXs = PrimitiveXs;
int PaddingVS = PrimitiveS;
int PaddingVM = PrimitiveM;
int PaddingVL = PrimitiveL;
int PaddingVXl = PrimitiveXl;
int PaddingVXxl = PrimitiveXxl;

int PaddingHXxs = PrimitiveXxs;
int PaddingHXs = PrimitiveXs;
int PaddingHS = PrimitiveS;
int PaddingHM = PrimitiveM;
int PaddingHL = PrimitiveL;
int PaddingHXl = PrimitiveXl;
int PaddingHXxl = PrimitiveXxl;

int GapVXxs = PrimitiveXxs;
int GapVXs = PrimitiveXs;
int GapVS = PrimitiveS;
int GapVM = PrimitiveM;
int GapVL = PrimitiveL;
int GapVXl = PrimitiveXl;
int GapVXxl = PrimitiveXxl;

int GapHXxs = PrimitiveXxs;
int GapHXs = PrimitiveXs;
int GapHS = PrimitiveS;
int GapHM = PrimitiveM;
int GapHL = PrimitiveL;
int GapHXl = PrimitiveXl;
int GapHXxl = PrimitiveXxl;

int RadiusS = 4;
int RadiusM = 8;
int RadiusL = 12;
} // namespace SpacingTokens

namespace SizeTokens {
int IconSize = 16;
int StrokeWidth = 1;
int FocusWidth = 1;
int HighlightThickness = 3;
int ScrollBarInset = 1;
int TabMinWidth = 50;
int SmallTabMinWidth = 38;
} // namespace SizeTokens

using namespace SpacingTokens;
using namespace SizeTokens;

// Colors

static Qt::ColorScheme s_colorSchemeOverride = Qt::ColorScheme::Unknown;

struct PaletteColor
{
    const char *name;
    QRgb value;
};

// The global colors of the Qt Design System. The colors of the color schemes
// refer to them.
static constexpr PaletteColor paletteColors[] = {
    {"neutral/000", 0xFFFFFFFF},
    {"neutral/100", 0xFFFCFCFC},
    {"neutral/150", 0xFFF2F2F2},
    {"neutral/200", 0xFFE3E3E3},
    {"neutral/250", 0xFFCDCDCD},
    {"neutral/300", 0xFFBEBEBE},
    {"neutral/350", 0xFFAEAEAE},
    {"neutral/400", 0xFF9D9D9D},
    {"neutral/450", 0xFF909090},
    {"neutral/500", 0xFF737373},
    {"neutral/550", 0xFF595959},
    {"neutral/600", 0xFF4A4A4A},
    {"neutral/650", 0xFF3F3F3F},
    {"neutral/700", 0xFF353535},
    {"neutral/750", 0xFF2D2D2D},
    {"neutral/800", 0xFF262626},
    {"neutral/850", 0xFF1F1F1F},
    {"neutral/900", 0xFF181818},
    {"neutral/950", 0xFF121212},
    {"neutral/1000", 0xFF000000},
    {"neon/100", 0xFFDBFDEC},
    {"neon/200", 0xFFB9F9D9},
    {"neon/300", 0xFF83F2BA},
    {"neon/400", 0xFF2CDE85},
    {"neon/500", 0xFF27BF73},
    {"neon/600", 0xFF1F9B5D},
    {"neon/700", 0xFF12834B},
    {"neon/800", 0xFF14673E},
    {"neon/900", 0xFF13432B},
    {"neon/1000", 0xFF133122},
    {"pine/100", 0xFFE1F4FD},
    {"pine/200", 0xFFBCEAFB},
    {"pine/300", 0xFF80DBF9},
    {"pine/400", 0xFF3CC8F4},
    {"pine/500", 0xFF13B2E4},
    {"pine/600", 0xFF0690C3},
    {"pine/700", 0xFF077497},
    {"pine/800", 0xFF0A6078},
    {"pine/900", 0xFF0E4E5F},
    {"pine/1000", 0xFF00414A},
    {"violet/100", 0xFFF0E8FF},
    {"violet/200", 0xFFE4D4FF},
    {"violet/300", 0xFFCDB0FF},
    {"violet/400", 0xFFB182FE},
    {"violet/500", 0xFF9453F9},
    {"violet/600", 0xFF7D31EC},
    {"violet/700", 0xFF6920D0},
    {"violet/800", 0xFF5A1FAA},
    {"violet/900", 0xFF4B1B88},
    {"violet/1000", 0xFF300665},
    {"midnight/100", 0xFFC5D0FF},
    {"midnight/200", 0xFF9CB0FF},
    {"midnight/300", 0xFF6281FF},
    {"midnight/400", 0xFF4B5DFD},
    {"midnight/500", 0xFF3A2EE6},
    {"midnight/600", 0xFF2A1EAB},
    {"midnight/700", 0xFF27138B},
    {"midnight/800", 0xFF1C1466},
    {"midnight/900", 0xFF151048},
    {"midnight/1000", 0xFF0D023E},
    {"yellow/100", 0xFFFFEBCD},
    {"yellow/200", 0xFFF7D6A5},
    {"yellow/300", 0xFFF3C279},
    {"yellow/400", 0xFFEFAD4C},
    {"yellow/500", 0xFFEB991F},
    {"yellow/600", 0xFFBC7A19},
    {"yellow/700", 0xFF8D5C13},
    {"yellow/800", 0xFF5E3D0C},
    {"yellow/900", 0xFF3F2C11},
    {"yellow/1000", 0xFF31240F},
    {"red/100", 0xFFFACED9},
    {"red/200", 0xFFF0A4B7},
    {"red/300", 0xFFEA718E},
    {"red/400", 0xFFE34269},
    {"red/500", 0xFFDC1343},
    {"red/600", 0xFFB00F36},
    {"red/700", 0xFF840B28},
    {"red/800", 0xFF561020},
    {"red/900", 0xFF411721},
    {"red/1000", 0xFF33161C},
    {"lemon/100", 0xFFF8FBCC},
    {"lemon/200", 0xFFF4F9B2},
    {"lemon/300", 0xFFEDF580},
    {"lemon/400", 0xFFE8F259},
    {"lemon/500", 0xFFDBEB00},
    {"lemon/600", 0xFFCEDD00},
    {"lemon/700", 0xFFB4C100},
    {"lemon/800", 0xFF99A500},
    {"lemon/900", 0xFF6E7600},
    {"lemon/1000", 0xFF424700},
    {"moss/100", 0xFFD7D9D4},
    {"moss/200", 0xFFC3C5BE},
    {"moss/300", 0xFFAFB2A8},
    {"moss/400", 0xFF878C7D},
    {"moss/500", 0xFF737967},
    {"moss/600", 0xFF5F6551},
    {"moss/700", 0xFF4B523C},
    {"moss/800", 0xFF373F26},
    {"moss/900", 0xFF323922},
    {"moss/1000", 0xFF272C1B},
};

constexpr int paletteColorCount = int(std::size(paletteColors));

struct ColorToken
{
    Token token;
    const char *name;
    // Names of palette colors.
    const char *dark;
    const char *light;
};

static constexpr ColorToken colorTokens[] = {
    {Token::Basic_Black, "Basic/black", "neutral/900", "neutral/900"},
    {Token::Basic_White, "Basic/white", "neutral/100", "neutral/100"},
    {Token::Basic_Inverted, "Basic/inverted", "neutral/100", "neutral/900"},
    {Token::Accent_Default, "Accent/default", "neon/600", "neon/500"},
    {Token::Accent_Muted, "Accent/muted", "neon/700", "neon/600"},
    {Token::Accent_Subtle, "Accent/subtle", "neon/800", "neon/700"},
    {Token::Background_Default, "Background/default", "neutral/850", "neutral/100"},
    {Token::Background_Muted, "Background/muted", "neutral/800", "neutral/150"},
    {Token::Background_Subtle, "Background/subtle", "neutral/750", "neutral/200"},
    {Token::Foreground_Default, "Foreground/default", "neutral/600", "neutral/300"},
    {Token::Foreground_Muted, "Foreground/muted", "neutral/650", "neutral/250"},
    {Token::Foreground_Subtle, "Foreground/subtle", "neutral/700", "neutral/200"},
    {Token::Text_Default, "Text/default", "neutral/150", "neutral/750"},
    {Token::Text_Muted, "Text/muted", "neutral/350", "neutral/550"},
    {Token::Text_Subtle, "Text/subtle", "neutral/550", "neutral/350"},
    {Token::Text_Accent, "Text/accent", "neon/500", "neon/600"},
    {Token::Text_On_Accent, "Text/on-accent", "neutral/100", "neutral/100"},
    {Token::Stroke_Strong, "Stroke/strong", "neutral/200", "neutral/550"},
    {Token::Stroke_Muted, "Stroke/muted", "neutral/450", "neutral/400"},
    {Token::Stroke_Subtle, "Stroke/subtle", "neutral/650", "neutral/250"},
    {Token::Notification_Alert_Default, "Notification/alert/default", "yellow/400", "yellow/600"},
    {Token::Notification_Alert_Muted, "Notification/alert/muted", "yellow/600", "yellow/500"},
    {Token::Notification_Alert_Subtle, "Notification/alert/subtle", "yellow/900", "yellow/100"},
    {Token::Notification_Neutral_Default, "Notification/neutral/default",
     "midnight/400", "midnight/600"},
    {Token::Notification_Neutral_Muted, "Notification/neutral/muted",
     "midnight/500", "midnight/500"},
    {Token::Notification_Neutral_Subtle, "Notification/neutral/subtle",
     "midnight/900", "midnight/100"},
    {Token::Notification_Danger_Default, "Notification/danger/default", "red/400", "red/600"},
    {Token::Notification_Danger_Muted, "Notification/danger/muted", "red/600", "red/500"},
    {Token::Notification_Danger_Subtle, "Notification/danger/subtle", "red/1000", "red/100"},
    {Token::Notification_Success_Default, "Notification/success/default", "neon/500", "neon/700"},
    {Token::Notification_Success_Muted, "Notification/success/muted", "neon/700", "neon/600"},
    {Token::Notification_Success_Subtle, "Notification/success/subtle", "neon/1000", "neon/100"},
    {Token::Gradient01_Start, "Gradient01/start", "pine/1000", "neon/500"},
    {Token::Gradient01_End, "Gradient01/end", "neon/600", "pine/800"},
    {Token::Gradient02_Start, "Gradient02/start", "neutral/600", "neutral/400"},
    {Token::Gradient02_End, "Gradient02/end", "neutral/450", "neutral/550"},
};

constexpr int colorTokenCount = int(std::size(colorTokens));

using Palette = std::array<QRgb, paletteColorCount>;

// A color refers to a palette color, or has a value of its own.
struct ColorValue
{
    int paletteIndex = -1;
    QRgb value = 0;
};

struct ColorValues
{
    ColorValue dark[colorTokenCount];
    ColorValue light[colorTokenCount];
};

static Palette defaultPalette()
{
    Palette palette;
    for (int i = 0; i < paletteColorCount; ++i)
        palette[i] = paletteColors[i].value;
    return palette;
}

static int paletteIndex(const char *name)
{
    const auto color = std::find_if(std::begin(paletteColors), std::end(paletteColors),
                                    [name](const PaletteColor &c) {
                                        return qstrcmp(c.name, name) == 0;
                                    });
    return color == std::end(paletteColors) ? -1 : int(color - std::begin(paletteColors));
}

static ColorValues defaultColorValues()
{
    ColorValues values;
    for (const ColorToken &token : colorTokens) {
        values.dark[int(token.token)].paletteIndex = paletteIndex(token.dark);
        values.light[int(token.token)].paletteIndex = paletteIndex(token.light);
    }
    return values;
}

static Palette s_palette = defaultPalette();
static ColorValues s_colors = defaultColorValues();

static QRgb resolvedColor(const ColorValue &color)
{
    return color.paletteIndex >= 0 ? s_palette[color.paletteIndex] : color.value;
}

/*!
    Returns whether the colors of the dark scheme are used.

    This follows the color scheme of the platform, unless
    setColorSchemeOverride() picked one.
*/
bool isDarkScheme()
{
    if (s_colorSchemeOverride != Qt::ColorScheme::Unknown)
        return s_colorSchemeOverride == Qt::ColorScheme::Dark;
    return QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark;
}

void setColorSchemeOverride(Qt::ColorScheme scheme)
{
    s_colorSchemeOverride = scheme;
}

Qt::ColorScheme colorSchemeOverride()
{
    return s_colorSchemeOverride;
}

QColor tokenColor(Token token)
{
    const int index = int(token);
    return QColor::fromRgba(
        resolvedColor(isDarkScheme() ? s_colors.dark[index] : s_colors.light[index]));
}

QPalette tokenPalette()
{
    QPalette palette;
    const auto set = [&palette](QPalette::ColorRole role, Token normal, Token disabled) {
        const QColor color = tokenColor(normal);
        palette.setColor(QPalette::Active, role, color);
        palette.setColor(QPalette::Inactive, role, color);
        palette.setColor(QPalette::Disabled, role, tokenColor(disabled));
    };
    set(QPalette::Accent, Token::Accent_Default, Token::Accent_Subtle);
    set(QPalette::AlternateBase, Token::Background_Muted, Token::Background_Subtle);
    set(QPalette::Base, Token::Background_Default, Token::Background_Subtle);
    set(QPalette::BrightText, Token::Text_Default, Token::Text_Subtle);
    set(QPalette::Button, Token::Background_Default, Token::Background_Default);
    set(QPalette::ButtonText, Token::Text_Default, Token::Text_Subtle);
    set(QPalette::Dark, Token::Background_Muted, Token::Background_Subtle);
    set(QPalette::Highlight, Token::Foreground_Muted, Token::Text_Subtle);
    set(QPalette::HighlightedText, Token::Text_Default, Token::Text_Subtle);
    set(QPalette::Light, Token::Foreground_Default, Token::Foreground_Subtle);
    set(QPalette::Link, Token::Text_Accent, Token::Text_Subtle);
    set(QPalette::LinkVisited, Token::Text_Accent, Token::Text_Subtle);
    set(QPalette::Mid, Token::Stroke_Muted, Token::Stroke_Muted);
    set(QPalette::Midlight, Token::Stroke_Muted, Token::Stroke_Muted);
    set(QPalette::PlaceholderText, Token::Text_Subtle, Token::Text_Subtle);
    set(QPalette::Shadow, Token::Background_Default, Token::Background_Default);
    set(QPalette::Text, Token::Text_Default, Token::Text_Subtle);
    set(QPalette::ToolTipBase, Token::Background_Muted, Token::Background_Subtle);
    set(QPalette::ToolTipText, Token::Text_Default, Token::Text_Subtle);
    set(QPalette::Window, Token::Background_Default, Token::Background_Subtle);
    set(QPalette::WindowText, Token::Text_Default, Token::Text_Subtle);
    return palette;
}

// Integer tokens

struct IntToken
{
    const char *group;
    const char *name;
    int *value;
    int defaultValue;
    // A token that follows another one gets its value, unless a file sets it.
    const int *follows = nullptr;
};

static const IntToken intTokens[] = {
    {"spacing", "XXS", &PrimitiveXxs, 2},
    {"spacing", "XS", &PrimitiveXs, 4},
    {"spacing", "S", &PrimitiveS, 6},
    {"spacing", "M", &PrimitiveM, 8},
    {"spacing", "L", &PrimitiveL, 12},
    {"spacing", "XL", &PrimitiveXl, 16},
    {"spacing", "XXL", &PrimitiveXxl, 24},
    {"padding", "horizontal/XXS", &PaddingHXxs, 0, &PrimitiveXxs},
    {"padding", "horizontal/XS", &PaddingHXs, 0, &PrimitiveXs},
    {"padding", "horizontal/S", &PaddingHS, 0, &PrimitiveS},
    {"padding", "horizontal/M", &PaddingHM, 0, &PrimitiveM},
    {"padding", "horizontal/L", &PaddingHL, 0, &PrimitiveL},
    {"padding", "horizontal/XL", &PaddingHXl, 0, &PrimitiveXl},
    {"padding", "horizontal/XXL", &PaddingHXxl, 0, &PrimitiveXxl},
    {"padding", "vertical/XXS", &PaddingVXxs, 0, &PrimitiveXxs},
    {"padding", "vertical/XS", &PaddingVXs, 0, &PrimitiveXs},
    {"padding", "vertical/S", &PaddingVS, 0, &PrimitiveS},
    {"padding", "vertical/M", &PaddingVM, 0, &PrimitiveM},
    {"padding", "vertical/L", &PaddingVL, 0, &PrimitiveL},
    {"padding", "vertical/XL", &PaddingVXl, 0, &PrimitiveXl},
    {"padding", "vertical/XXL", &PaddingVXxl, 0, &PrimitiveXxl},
    {"gap", "horizontal/XXS", &GapHXxs, 0, &PrimitiveXxs},
    {"gap", "horizontal/XS", &GapHXs, 0, &PrimitiveXs},
    {"gap", "horizontal/S", &GapHS, 0, &PrimitiveS},
    {"gap", "horizontal/M", &GapHM, 0, &PrimitiveM},
    {"gap", "horizontal/L", &GapHL, 0, &PrimitiveL},
    {"gap", "horizontal/XL", &GapHXl, 0, &PrimitiveXl},
    {"gap", "horizontal/XXL", &GapHXxl, 0, &PrimitiveXxl},
    {"gap", "vertical/XXS", &GapVXxs, 0, &PrimitiveXxs},
    {"gap", "vertical/XS", &GapVXs, 0, &PrimitiveXs},
    {"gap", "vertical/S", &GapVS, 0, &PrimitiveS},
    {"gap", "vertical/M", &GapVM, 0, &PrimitiveM},
    {"gap", "vertical/L", &GapVL, 0, &PrimitiveL},
    {"gap", "vertical/XL", &GapVXl, 0, &PrimitiveXl},
    {"gap", "vertical/XXL", &GapVXxl, 0, &PrimitiveXxl},
    {"radius", "S", &RadiusS, 4},
    {"radius", "M", &RadiusM, 8},
    {"radius", "L", &RadiusL, 12},
    {"size", "icon", &IconSize, 16},
    {"size", "stroke", &StrokeWidth, 1},
    {"size", "focus", &FocusWidth, 1},
    {"size", "highlight", &HighlightThickness, 3},
    {"size", "scroll-bar-inset", &ScrollBarInset, 1},
    {"size", "tab-min-width", &TabMinWidth, 50},
    {"size", "tab-min-width-small", &SmallTabMinWidth, 38},
};

struct IntGroup
{
    const char *name;
    const char *description;
};

static const IntGroup intGroups[] = {
    {"spacing", "Spacing primitives in pixels. The paddings and gaps follow them."},
    {"padding", "Paddings in pixels. Unless set, they follow the spacing primitives."},
    {"gap", "Gaps in pixels. Unless set, they follow the spacing primitives."},
    {"radius", "Corner radii in pixels."},
    {"size", "Sizes in pixels: of icons and indicators, of strokes, focus rings and the "
             "highlight of tabs, the inset of scroll bar handles and the minimum width of "
             "tabs."},
};

static void applyFollowers()
{
    for (const IntToken &token : intTokens) {
        if (token.follows)
            *token.value = *token.follows;
    }
}

// Typography

struct TextStyle
{
    // In pixels.
    int pixelSize;
    int lineHeight;
    int weight;
    QFont::Capitalization capitalization = QFont::MixedCase;
    qreal wordSpacing = 0;
    // Empty to use the font families of all styles.
    QStringList families = {};
    qreal letterSpacing = 0;
};

struct TypographyToken
{
    UiElement element;
    const char *name;
};

static const TypographyToken typographyTokens[] = {
    {UiElementH1, "Section-headings/H1"},
    {UiElementH2, "Section-headings/H2"},
    {UiElementH3, "Section-headings/H3"},
    {UiElementH4, "Section-headings/H4"},
    {UiElementH5, "Section-headings/H5"},
    {UiElementH6, "Section-headings/H6"},
    {UiElementH6Capital, "Section-headings/H6-Capital"},
    {UiElementBody1, "Body/Body01"},
    {UiElementBody2, "Body/Body02"},
    {UiElementButtonMedium, "Button/Medium"},
    {UiElementButtonSmall, "Button/Small"},
    {UiElementLabelMedium, "Label/M-Active"},
    {UiElementLabelMediumDefault, "Label/M-Default"},
    {UiElementLabelSmall, "Label/S-Default"},
    {UiElementCaptionStrong, "Body/Caption-Strong"},
    {UiElementCaption, "Body/Caption"},
    {UiElementIconStandard, "Icon/Standard"},
    {UiElementIconActive, "Icon/Active"},
};

constexpr int textStyleCount = int(std::size(typographyTokens));
static_assert(textStyleCount == UiElementCount);

static TextStyle defaultTextStyle(UiElement element)
{
    const QStringList brand{QStringLiteral("Titillium Web")};
    switch (element) {
    case UiElementH1:
        return {36, 54, QFont::DemiBold, QFont::MixedCase, 2, brand};
    case UiElementH2:
        return {28, 44, QFont::DemiBold, QFont::MixedCase, 0, brand};
    case UiElementH3:
        return {18, 24, QFont::DemiBold};
    case UiElementH4:
        return {16, 20, QFont::Bold};
    case UiElementH5:
        return {14, 16, QFont::DemiBold};
    case UiElementH6:
        return {12, 14, QFont::DemiBold};
    case UiElementH6Capital:
        return {12, 14, QFont::DemiBold, QFont::AllUppercase};
    case UiElementBody1:
        return {14, 20, QFont::Light};
    case UiElementBody2:
        return {12, 20, QFont::Light};
    case UiElementButtonMedium:
        return {12, 16, QFont::Bold};
    case UiElementButtonSmall:
        return {10, 12, QFont::Bold};
    case UiElementLabelMedium:
        return {12, 16, QFont::DemiBold};
    case UiElementLabelMediumDefault:
        return {12, 16, QFont::Medium};
    case UiElementLabelSmall:
        return {10, 12, QFont::DemiBold};
    case UiElementCaptionStrong:
        return {10, 12, QFont::DemiBold};
    case UiElementCaption:
        return {10, 12, QFont::Normal};
    case UiElementIconStandard:
        return {12, 16, QFont::Medium};
    case UiElementIconActive:
        return {12, 16, QFont::DemiBold};
    }
    return {12, 16, QFont::Normal};
}

static QStringList defaultFontFamilies()
{
    return {QStringLiteral("Inter"), QStringLiteral("Inter Variable")};
}

struct CapitalizationName
{
    QFont::Capitalization capitalization;
    const char *name;
};

static constexpr CapitalizationName capitalizationNames[] = {
    {QFont::MixedCase, "none"},
    {QFont::AllUppercase, "uppercase"},
    {QFont::AllLowercase, "lowercase"},
    {QFont::SmallCaps, "small-caps"},
    {QFont::Capitalize, "capitalize"},
};

static TextStyle s_textStyles[textStyleCount];
static QStringList s_fontFamilies;
// The first installed one of the families of each style.
static QStringList s_resolvedFamilies[textStyleCount];

static QStringList firstInstalledFamily(const QStringList &families)
{
    for (const QString &family : families) {
        if (QFontDatabase::hasFamily(family))
            return {family};
    }
    return {};
}

static void resolveFontFamilies()
{
    const QStringList common = firstInstalledFamily(s_fontFamilies);
    for (int i = 0; i < textStyleCount; ++i) {
        const QStringList own = firstInstalledFamily(s_textStyles[i].families);
        s_resolvedFamilies[i] = own.isEmpty() ? common : own;
    }
}

static void resetTokens()
{
    s_palette = defaultPalette();
    s_colors = defaultColorValues();
    for (const IntToken &token : intTokens) {
        if (!token.follows)
            *token.value = token.defaultValue;
    }
    applyFollowers();
    for (const TypographyToken &token : typographyTokens)
        s_textStyles[token.element] = defaultTextStyle(token.element);
    s_fontFamilies = defaultFontFamilies();
}

static void ensureTypography()
{
    static const bool initialized = [] {
        for (const TypographyToken &token : typographyTokens)
            s_textStyles[token.element] = defaultTextStyle(token.element);
        s_fontFamilies = defaultFontFamilies();
        resolveFontFamilies();
        return true;
    }();
    Q_UNUSED(initialized)
}

QColor TextFormat::color() const
{
    return tokenColor(token);
}

QFont TextFormat::font() const
{
    return uiFont(uiElement);
}

int TextFormat::lineHeight() const
{
    return uiFontLineHeight(uiElement);
}

QFont uiFont(UiElement element)
{
    ensureTypography();
    const TextStyle &style = s_textStyles[element];
    QFont font;
    if (!s_resolvedFamilies[element].isEmpty())
        font.setFamilies(s_resolvedFamilies[element]);
    font.setCapitalization(style.capitalization);
    if (style.wordSpacing != 0)
        font.setWordSpacing(style.wordSpacing);
    if (style.letterSpacing != 0)
        font.setLetterSpacing(QFont::AbsoluteSpacing, style.letterSpacing);

    // On macOS, 72 dpi are assumed for the conversion between point and pixel size.
    // Elsewhere, it is 96 dpi.
#ifdef Q_OS_MACOS
    constexpr qreal defaultDpi = 72.0;
#else
    constexpr qreal defaultDpi = 96.0;
#endif
    font.setPointSizeF(style.pixelSize * 72.0 / defaultDpi);

    // Intermediate font weights can produce blurry rendering and are harder to
    // read on screens that are not high-DPI. There, only the large headings and
    // the strong caption get their weight.
    static const bool isHighDpi = qGuiApp->devicePixelRatio() >= 2;
    if (isHighDpi || element <= UiElementH4 || element == UiElementCaptionStrong)
        font.setWeight(QFont::Weight(style.weight));

    return font;
}

// The name of the text style in token files, like "Body/Body01".
QString uiElementName(UiElement element)
{
    for (const TypographyToken &token : typographyTokens) {
        if (token.element == element)
            return QLatin1String(token.name);
    }
    return {};
}

int uiFontLineHeight(UiElement element)
{
    ensureTypography();
    const TextStyle &style = s_textStyles[element];
    const qreal lineHeightToPixelSizeRatio = qreal(style.lineHeight) / style.pixelSize;
    const QFontInfo fontInfo(uiFont(element));
    return qCeil(fontInfo.pixelSize() * lineHeightToPixelSizeRatio);
}

/*!
    Returns the size of icons and indicators.
*/
QSize iconSize()
{
    return {IconSize, IconSize};
}

void drawCardBg(QPainter *painter, const QRectF &rect, const QBrush &fill, const QPen &pen,
                qreal rounding)
{
    const qreal strokeWidth = pen.style() == Qt::NoPen ? 0 : pen.widthF();
    const qreal strokeShrink = strokeWidth / 2;
    const QRectF adjusted = rect.adjusted(strokeShrink, strokeShrink, -strokeShrink,
                                          -strokeShrink);
    const qreal roundingAdjusted = rounding - strokeShrink;
    QPainterPath path;
    path.addRoundedRect(adjusted, roundingAdjusted, roundingAdjusted);

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setBrush(fill);
    painter->setPen(pen);
    painter->drawPath(path);
    painter->restore();
}

// Reading

// The design tokens are read in the format of the Design Tokens Community
// Group (DTCG), version 2025.10, from a token file or a resolver document.

static const char formatVersion[] = "2025.10";
static const char resolverSchema[] = "https://www.designtokens.org/schemas/2025.10/resolver.json";
static const char extensionKey[] = "org.qt-project.qtdesignstyle";

static QString str(const char *text)
{
    return QString::fromLatin1(text);
}

static std::optional<QJsonObject> readJsonObject(const QString &fileName, QString *errorMessage)
{
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) {
        *errorMessage = QStringLiteral("%1: %2").arg(fileName, file.errorString());
        return {};
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        *errorMessage = QStringLiteral("%1: %2 at offset %3")
                            .arg(fileName, parseError.errorString())
                            .arg(parseError.offset);
        return {};
    }
    if (!document.isObject()) {
        *errorMessage = QStringLiteral("%1: The file does not contain a JSON object.")
                            .arg(fileName);
        return {};
    }
    return document.object();
}

static bool isToken(const QJsonObject &object)
{
    return object.contains(QLatin1String("$value"));
}

// Merges overlay into base. Groups are merged, tokens and all other values
// are replaced.
static QJsonObject deepMerge(QJsonObject base, const QJsonObject &overlay)
{
    for (auto it = overlay.begin(); it != overlay.end(); ++it) {
        const QJsonValue existing = base.value(it.key());
        if (existing.isObject() && it.value().isObject() && !isToken(existing.toObject())
            && !isToken(it.value().toObject())) {
            base.insert(it.key(), deepMerge(existing.toObject(), it.value().toObject()));
        } else {
            base.insert(it.key(), it.value());
        }
    }
    return base;
}

// Splits a JSON pointer like "#/sets/base" into its unescaped segments.
static QStringList pointerSegments(const QString &pointer)
{
    QString path = pointer;
    if (path.startsWith(u'#'))
        path.remove(0, 1);
    if (path.isEmpty())
        return {};
    if (!path.startsWith(u'/'))
        path.prepend(u'/');
    QStringList segments = path.mid(1).split(u'/');
    for (QString &segment : segments)
        segment.replace(QLatin1String("~1"), QLatin1String("/")).replace(QLatin1String("~0"),
                                                                       QLatin1String("~"));
    return segments;
}

static std::optional<QJsonValue> followPointer(QJsonValue value, const QStringList &segments)
{
    for (const QString &segment : segments) {
        if (value.isObject() && value.toObject().contains(segment)) {
            value = value.toObject().value(segment);
            continue;
        }
        bool isIndex = false;
        const int index = segment.toInt(&isIndex);
        if (value.isArray() && isIndex && index >= 0 && index < value.toArray().size()) {
            value = value.toArray().at(index);
            continue;
        }
        return {};
    }
    return value;
}

// Resolves the sets and modifiers of a resolver document to token structures.
class Resolver
{
public:
    Resolver(const QJsonObject &root, const QString &fileName)
        : m_root(root)
        , m_dir(QFileInfo(fileName).absolutePath())
    {}

    // Resolves the document with the context scheme of the "theme" modifier,
    // or with its default context if scheme is empty or not a context.
    std::optional<QJsonObject> resolve(const QString &scheme, QString *errorMessage);

private:
    std::optional<QJsonObject> source(const QJsonValue &source, QStringList &stack);
    std::optional<QJsonObject> sources(const QJsonValue &sources, QStringList &stack);
    std::optional<QJsonObject> modifier(const QString &name, const QJsonObject &modifier,
                                        const QString &scheme);
    std::optional<QJsonObject> fail(const QString &message)
    {
        m_error = message;
        return {};
    }

    const QJsonObject m_root;
    const QString m_dir;
    QHash<QString, QJsonObject> m_files;
    QString m_error;
};

std::optional<QJsonObject> Resolver::sources(const QJsonValue &sources, QStringList &stack)
{
    if (!sources.isArray())
        return fail(QStringLiteral("The sources must be an array."));
    QJsonObject result;
    for (const QJsonValue &entry : sources.toArray()) {
        const std::optional<QJsonObject> tokens = source(entry, stack);
        if (!tokens)
            return {};
        result = deepMerge(result, *tokens);
    }
    return result;
}

std::optional<QJsonObject> Resolver::source(const QJsonValue &value, QStringList &stack)
{
    if (!value.isObject())
        return fail(QStringLiteral("A source must be an object."));
    const QJsonObject object = value.toObject();
    const QJsonValue refValue = object.value(QLatin1String("$ref"));
    if (refValue.isUndefined())
        return object;
    if (!refValue.isString())
        return fail(QStringLiteral("A reference must be a string."));

    const QString ref = refValue.toString();
    if (stack.contains(ref))
        return fail(QStringLiteral("Circular reference \"%1\".").arg(ref));
    QJsonObject result;
    if (ref.startsWith(u'#')) {
        const QStringList segments = pointerSegments(ref);
        const QString first = segments.value(0);
        if (first == QLatin1String("modifiers") || first == QLatin1String("resolutionOrder"))
            return fail(QStringLiteral("A source must not reference \"%1\".").arg(ref));
        const std::optional<QJsonValue> target = followPointer(m_root, segments);
        if (!target || !target->isObject())
            return fail(QStringLiteral("Invalid reference \"%1\".").arg(ref));
        stack.append(ref);
        std::optional<QJsonObject> tokens = first == QLatin1String("sets") && segments.size() == 2
                                                ? sources(target->toObject().value(
                                                              QLatin1String("sources")),
                                                          stack)
                                                : std::optional(target->toObject());
        stack.removeLast();
        if (!tokens)
            return {};
        result = *tokens;
    } else {
        if (ref.contains(QLatin1String("://")))
            return fail(QStringLiteral("Remote reference \"%1\" is not supported.").arg(ref));
        const qsizetype hash = ref.indexOf(u'#');
        const QString fileName = QDir(m_dir).absoluteFilePath(ref.left(hash));
        if (!m_files.contains(fileName)) {
            const std::optional<QJsonObject> file = readJsonObject(fileName, &m_error);
            if (!file)
                return {};
            m_files.insert(fileName, *file);
        }
        QJsonValue target = m_files.value(fileName);
        if (hash >= 0) {
            const std::optional<QJsonValue> fragment
                = followPointer(target, pointerSegments(ref.mid(hash + 1)));
            if (!fragment || !fragment->isObject())
                return fail(QStringLiteral("Invalid reference \"%1\".").arg(ref));
            target = *fragment;
        }
        result = target.toObject();
    }

    // Keys next to "$ref" override the referenced ones, without merging.
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (it.key() != QLatin1String("$ref"))
            result.insert(it.key(), it.value());
    }
    return result;
}

std::optional<QJsonObject> Resolver::modifier(const QString &name, const QJsonObject &modifier,
                                              const QString &scheme)
{
    const QJsonObject contexts = modifier.value(QLatin1String("contexts")).toObject();
    if (contexts.isEmpty())
        return fail(QStringLiteral("The modifier \"%1\" has no contexts.").arg(name));
    QString context = modifier.value(QLatin1String("default")).toString();
    if (name == QLatin1String("theme") && contexts.contains(scheme))
        context = scheme;
    if (context.isEmpty())
        return fail(QStringLiteral("The modifier \"%1\" has no default context.").arg(name));
    if (!contexts.contains(context)) {
        return fail(
            QStringLiteral("The modifier \"%1\" has no context \"%2\".").arg(name, context));
    }
    QStringList stack;
    return sources(contexts.value(context), stack);
}

std::optional<QJsonObject> Resolver::resolve(const QString &scheme, QString *errorMessage)
{
    const QJsonValue version = m_root.value(QLatin1String("version"));
    if (version.toString() != QLatin1String(formatVersion)) {
        *errorMessage = QStringLiteral("The resolver version must be \"%1\".")
                            .arg(QLatin1String(formatVersion));
        return {};
    }
    const QJsonValue order = m_root.value(QLatin1String("resolutionOrder"));
    if (!order.isArray()) {
        *errorMessage = QStringLiteral("The resolution order must be an array.");
        return {};
    }

    QJsonObject result;
    QSet<QString> names;
    for (const QJsonValue &entry : order.toArray()) {
        const QJsonObject item = entry.toObject();
        QString type;
        QString name;
        QJsonObject definition;
        if (item.contains(QLatin1String("$ref"))) {
            const QStringList segments = pointerSegments(
                item.value(QLatin1String("$ref")).toString());
            const QJsonValue target = followPointer(m_root, segments).value_or(QJsonValue());
            if (segments.size() != 2 || !target.isObject()
                || (segments.first() != QLatin1String("sets")
                    && segments.first() != QLatin1String("modifiers"))) {
                *errorMessage = QStringLiteral("Invalid reference \"%1\" in the resolution order.")
                                    .arg(item.value(QLatin1String("$ref")).toString());
                return {};
            }
            type = segments.first() == QLatin1String("sets") ? str("set") : str("modifier");
            name = segments.last();
            definition = target.toObject();
        } else {
            type = item.value(QLatin1String("type")).toString();
            name = item.value(QLatin1String("name")).toString();
            definition = item;
            if (name.isEmpty()
                || (type != QLatin1String("set") && type != QLatin1String("modifier"))) {
                *errorMessage = QStringLiteral(
                    "An inline set or modifier needs a name and a type.");
                return {};
            }
        }
        const QString key = type + u'/' + name;
        if (names.contains(key)) {
            *errorMessage = QStringLiteral("The %1 \"%2\" is resolved twice.").arg(type, name);
            return {};
        }
        names.insert(key);

        QStringList stack;
        const std::optional<QJsonObject> tokens
            = type == QLatin1String("set")
                  ? sources(definition.value(QLatin1String("sources")), stack)
                  : modifier(name, definition, scheme);
        if (!tokens) {
            *errorMessage = m_error;
            return {};
        }
        result = deepMerge(result, *tokens);
    }
    return result;
}

static bool isResolverDocument(const QJsonObject &root)
{
    return root.contains(QLatin1String("resolutionOrder"))
           || root.value(QLatin1String("$schema")).toString() == QLatin1String(resolverSchema);
}

// The tokens of a token structure, by their paths like "color.Text.default".
class TokenTree
{
public:
    TokenTree(const QJsonObject &root, QStringList *problems)
        : m_problems(problems)
    {
        QStringList extending;
        QList<QJsonObject> groups;
        collect(root, root, {}, {}, extending, groups);
    }

    QStringList paths() const { return m_tokens.keys(); }
    QString type(const QString &path) const;
    QJsonObject extensions(const QString &path) const
    {
        return m_tokens.value(path).extensions;
    }
    // The value with all references resolved.
    std::optional<QJsonValue> value(const QString &path);
    // The token that a value refers to as a whole, if any.
    QString referencedToken(const QJsonValue &value) const;
    QJsonValue rawValue(const QString &path) const { return m_tokens.value(path).value; }

    void problem(const QString &text) { m_problems->append(text); }

private:
    struct Entry
    {
        QJsonValue value;
        QString type;
        QJsonObject extensions;
    };

    QJsonObject expanded(const QJsonObject &root, QJsonObject group, const QString &path,
                         QStringList &extending);
    void collect(const QJsonObject &root, const QJsonObject &unexpanded, const QString &prefix,
                 const QString &inheritedType, QStringList &extending,
                 QList<QJsonObject> &groups);
    std::optional<QJsonValue> resolve(const QJsonValue &value, QStringList &stack);
    std::optional<QJsonValue> resolveToken(const QString &path, QStringList &stack);
    std::optional<QJsonValue> resolvePointer(const QString &pointer, QStringList &stack);

    QHash<QString, Entry> m_tokens;
    QHash<QString, QJsonValue> m_resolved;
    QStringList *m_problems;
};

static bool isValidName(const QString &name)
{
    return !name.isEmpty() && !name.startsWith(u'$') && !name.contains(u'.')
           && !name.contains(u'{') && !name.contains(u'}');
}

static QString pathOfPointer(const QStringList &segments)
{
    return segments.join(u'.');
}

// Returns the group with the tokens of the group that it extends, as with
// "$extends": "{button}" or "$ref": "#/button".
QJsonObject TokenTree::expanded(const QJsonObject &root, QJsonObject group, const QString &path,
                                QStringList &extending)
{
    const QJsonValue extends = group.value(QLatin1String("$extends"));
    const QJsonValue ref = group.value(QLatin1String("$ref"));
    group.remove(QLatin1String("$extends"));
    group.remove(QLatin1String("$ref"));
    QStringList segments;
    if (extends.isString()) {
        const QString target = referencedToken(extends);
        if (target.isEmpty()) {
            problem(QStringLiteral("Invalid $extends of group \"%1\"").arg(path));
            return group;
        }
        segments = target.split(u'.');
    } else if (ref.isString()) {
        segments = pointerSegments(ref.toString());
    } else {
        return group;
    }

    const QString target = pathOfPointer(segments);
    if (extending.contains(target) || path == target || path.startsWith(target + u'.')) {
        problem(QStringLiteral("Group \"%1\" extends itself").arg(path));
        return group;
    }
    const std::optional<QJsonValue> base = followPointer(root, segments);
    if (!base || !base->isObject() || isToken(base->toObject())) {
        problem(QStringLiteral("Group \"%1\" extends a missing group").arg(path));
        return group;
    }
    extending.append(target);
    const QJsonObject inherited = expanded(root, base->toObject(), target, extending);
    extending.removeLast();
    return deepMerge(inherited, group);
}

void TokenTree::collect(const QJsonObject &root, const QJsonObject &unexpanded,
                        const QString &prefix, const QString &inheritedType,
                        QStringList &extending, QList<QJsonObject> &groups)
{
    // The tokens below a group depend only on the group as written, so a group
    // that comes back below itself through an extension would never end.
    if (groups.contains(unexpanded)) {
        problem(QStringLiteral("Group \"%1\" extends itself").arg(prefix));
        return;
    }
    groups.append(unexpanded);
    const QJsonObject group = expanded(root, unexpanded, prefix, extending);
    const QJsonValue ownType = group.value(QLatin1String("$type"));
    const QString type = ownType.isString() ? ownType.toString() : inheritedType;
    for (auto it = group.begin(); it != group.end(); ++it) {
        const QString &name = it.key();
        if (name.startsWith(u'$') && name != QLatin1String("$root"))
            continue;
        const QString path = prefix.isEmpty() ? name : prefix + u'.' + name;
        if (name != QLatin1String("$root") && !isValidName(name)) {
            problem(QStringLiteral("Invalid token name \"%1\"").arg(path));
            continue;
        }
        if (!it.value().isObject()) {
            problem(QStringLiteral("Invalid token \"%1\"").arg(path));
            continue;
        }
        const QJsonObject object = it.value().toObject();
        const QJsonValue tokenType = object.value(QLatin1String("$type"));
        const QString effectiveType = tokenType.isString() ? tokenType.toString() : type;
        if (isToken(object)) {
            m_tokens.insert(path, {object.value(QLatin1String("$value")), effectiveType,
                                   object.value(QLatin1String("$extensions")).toObject()});
            continue;
        }
        // A token can be a reference to another token as a whole, as with
        // "$ref": "#/colors/blue".
        if (object.value(QLatin1String("$ref")).isString()) {
            const std::optional<QJsonValue> target
                = followPointer(root, pointerSegments(object.value(QLatin1String("$ref"))
                                                           .toString()));
            if (target && target->isObject() && isToken(target->toObject())) {
                m_tokens.insert(path, {QJsonObject{{str("$ref"),
                                                    object.value(QLatin1String("$ref"))}},
                                       effectiveType,
                                       object.value(QLatin1String("$extensions")).toObject()});
                continue;
            }
        }
        collect(root, object, path, type, extending, groups);
    }
    groups.removeLast();
}

QString TokenTree::referencedToken(const QJsonValue &value) const
{
    if (value.isString()) {
        const QString text = value.toString();
        if (text.size() > 2 && text.startsWith(u'{') && text.endsWith(u'}')
            && text.indexOf(u'{', 1) < 0) {
            return text.mid(1, text.size() - 2);
        }
        return {};
    }
    const QJsonObject object = value.toObject();
    if (object.size() != 1 || !object.value(QLatin1String("$ref")).isString())
        return {};
    QStringList segments = pointerSegments(object.value(QLatin1String("$ref")).toString());
    if (!segments.isEmpty() && segments.last() == QLatin1String("$value"))
        segments.removeLast();
    const QString path = pathOfPointer(segments);
    return m_tokens.contains(path) ? path : QString();
}

QString TokenTree::type(const QString &path) const
{
    QString current = path;
    for (int depth = 0; depth < 32 && m_tokens.contains(current); ++depth) {
        const Entry &entry = m_tokens[current];
        if (!entry.type.isEmpty())
            return entry.type;
        current = referencedToken(entry.value);
    }
    return {};
}

std::optional<QJsonValue> TokenTree::value(const QString &path)
{
    QStringList stack;
    return resolveToken(path, stack);
}

std::optional<QJsonValue> TokenTree::resolveToken(const QString &path, QStringList &stack)
{
    if (const auto it = m_resolved.constFind(path); it != m_resolved.constEnd())
        return *it;
    if (!m_tokens.contains(path)) {
        problem(QStringLiteral("Reference to unknown token \"%1\"").arg(path));
        return {};
    }
    if (stack.contains(path)) {
        problem(QStringLiteral("Circular reference to \"%1\"").arg(path));
        return {};
    }
    const Entry entry = m_tokens.value(path);
    const QString target = referencedToken(entry.value);
    if (!target.isEmpty() && !entry.type.isEmpty() && m_tokens.contains(target)) {
        const QString targetType = type(target);
        if (!targetType.isEmpty() && targetType != entry.type) {
            problem(QStringLiteral("Token \"%1\" of type %2 refers to \"%3\" of type %4")
                        .arg(path, entry.type, target, targetType));
            return {};
        }
    }
    stack.append(path);
    const std::optional<QJsonValue> result = resolve(entry.value, stack);
    stack.removeLast();
    if (result)
        m_resolved.insert(path, *result);
    return result;
}

std::optional<QJsonValue> TokenTree::resolvePointer(const QString &pointer, QStringList &stack)
{
    if (!pointer.startsWith(QLatin1String("#/"))) {
        problem(QStringLiteral("Unsupported reference \"%1\"").arg(pointer));
        return {};
    }
    const QStringList segments = pointerSegments(pointer);
    for (int i = 1; i <= segments.size(); ++i) {
        const QString path = pathOfPointer(segments.mid(0, i));
        if (!m_tokens.contains(path))
            continue;
        const QStringList rest = segments.mid(i);
        if (!rest.isEmpty() && rest.first() != QLatin1String("$value"))
            break;
        const std::optional<QJsonValue> tokenValue = resolveToken(path, stack);
        if (!tokenValue)
            return {};
        if (const std::optional<QJsonValue> part = followPointer(*tokenValue, rest.mid(1)))
            return part;
        break;
    }
    problem(QStringLiteral("Invalid reference \"%1\"").arg(pointer));
    return {};
}

std::optional<QJsonValue> TokenTree::resolve(const QJsonValue &value, QStringList &stack)
{
    if (value.isString()) {
        const QString target = referencedToken(value);
        return target.isEmpty() ? std::optional(value) : resolveToken(target, stack);
    }
    if (value.isArray()) {
        QJsonArray array;
        for (const QJsonValue &item : value.toArray()) {
            const std::optional<QJsonValue> resolved = resolve(item, stack);
            if (!resolved)
                return {};
            array.append(*resolved);
        }
        return array;
    }
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        if (object.value(QLatin1String("$ref")).isString())
            return resolvePointer(object.value(QLatin1String("$ref")).toString(), stack);
        QJsonObject result;
        for (auto it = object.begin(); it != object.end(); ++it) {
            const std::optional<QJsonValue> resolved = resolve(it.value(), stack);
            if (!resolved)
                return {};
            result.insert(it.key(), *resolved);
        }
        return result;
    }
    return value;
}

// Values

static std::optional<QRgb> readColor(const QJsonValue &value)
{
    const QJsonObject color = value.toObject();
    const QString space = color.value(QLatin1String("colorSpace")).toString();
    const QJsonArray components = color.value(QLatin1String("components")).toArray();
    const QJsonValue alphaValue = color.value(QLatin1String("alpha"));
    if (!alphaValue.isUndefined()
        && (!alphaValue.isDouble() || alphaValue.toDouble() < 0 || alphaValue.toDouble() > 1)) {
        return {};
    }
    const auto component = [&components](int index) -> std::optional<double> {
        const QJsonValue item = components.at(index);
        if (item.toString() == QLatin1String("none"))
            return 0.0;
        if (item.isDouble())
            return item.toDouble();
        return {};
    };

    QColor result;
    if (components.size() == 3) {
        const std::optional<double> c0 = component(0);
        const std::optional<double> c1 = component(1);
        const std::optional<double> c2 = component(2);
        const auto within = [](std::optional<double> c, double maximum) {
            return c && *c >= 0 && *c <= maximum;
        };
        if (space == QLatin1String("srgb") && within(c0, 1) && within(c1, 1) && within(c2, 1)) {
            result = QColor::fromRgbF(*c0, *c1, *c2);
        } else if (space == QLatin1String("hsl") && within(c0, 360) && within(c1, 100)
                   && within(c2, 100)) {
            result = QColor::fromHslF(std::fmod(*c0, 360) / 360, *c1 / 100, *c2 / 100);
        }
    }
    // Colors in other color spaces can give a fallback.
    if (!result.isValid()) {
        static const QRegularExpression hexPattern(QStringLiteral("^#[0-9a-fA-F]{6}$"));
        const QString hex = color.value(QLatin1String("hex")).toString();
        if (!hexPattern.match(hex).hasMatch())
            return {};
        result = QColor::fromString(hex);
    }
    result.setAlphaF(alphaValue.toDouble(1));
    return result.rgba();
}

// Dimensions in pixels. A rem is 16 pixels.
static std::optional<double> readPixels(const QJsonValue &value)
{
    const QJsonObject dimension = value.toObject();
    const QJsonValue number = dimension.value(QLatin1String("value"));
    const QString unit = dimension.value(QLatin1String("unit")).toString();
    if (!number.isDouble())
        return {};
    if (unit == QLatin1String("px"))
        return number.toDouble();
    if (unit == QLatin1String("rem"))
        return number.toDouble() * 16;
    return {};
}

static std::optional<QStringList> readFontFamily(const QJsonValue &value)
{
    if (value.isString())
        return QStringList{value.toString()};
    if (!value.isArray() || value.toArray().isEmpty())
        return {};
    QStringList families;
    for (const QJsonValue &item : value.toArray()) {
        if (!item.isString())
            return {};
        families.append(item.toString());
    }
    return families;
}

struct WeightName
{
    int weight;
    const char *name;
};

static constexpr WeightName weightNames[] = {
    {100, "thin"},        {100, "hairline"},    {200, "extra-light"}, {200, "ultra-light"},
    {300, "light"},       {400, "normal"},      {400, "regular"},     {400, "book"},
    {500, "medium"},      {600, "semi-bold"},   {600, "demi-bold"},   {700, "bold"},
    {800, "extra-bold"},  {800, "ultra-bold"},  {900, "black"},       {900, "heavy"},
    {950, "extra-black"}, {950, "ultra-black"},
};

static std::optional<int> readFontWeight(const QJsonValue &value)
{
    if (value.isDouble() && value.toDouble() >= 1 && value.toDouble() <= 1000)
        return qRound(value.toDouble());
    const auto entry = std::find_if(std::begin(weightNames), std::end(weightNames),
                                    [&value](const WeightName &w) {
                                        return value.toString() == QLatin1String(w.name);
                                    });
    if (entry == std::end(weightNames))
        return {};
    return entry->weight;
}

// Applying

// Token paths use the names of the tables with "/" replaced, like
// "palette.neutral.000" or "padding.horizontal.XS".
static QString tokenPath(const char *group, const char *name)
{
    return QLatin1String(group) + u'.' + QString::fromLatin1(name).replace(u'/', u'.');
}

static QString paletteReference(int index)
{
    return u'{' + tokenPath("palette", paletteColors[index].name) + u'}';
}

static int paletteColorIndex(const QString &path)
{
    for (int i = 0; i < paletteColorCount; ++i) {
        if (path == tokenPath("palette", paletteColors[i].name))
            return i;
    }
    return -1;
}

// The value of a token if it has the expected type, otherwise reports it.
static std::optional<QJsonValue> typedValue(TokenTree &tree, const QString &path,
                                            const char *expectedType)
{
    const QString type = tree.type(path);
    if (type != QLatin1String(expectedType)) {
        tree.problem(type.isEmpty() ? QStringLiteral("Token \"%1\" has no type").arg(path)
                                    : QStringLiteral("Token \"%1\" has type %2, not %3")
                                          .arg(path, type, QLatin1String(expectedType)));
        return {};
    }
    return tree.value(path);
}

static void readPalette(TokenTree &tree, const QString &path)
{
    const int index = paletteColorIndex(path);
    if (index < 0) {
        tree.problem(QStringLiteral("Unknown palette color \"%1\"").arg(path));
        return;
    }
    const std::optional<QJsonValue> value = typedValue(tree, path, "color");
    if (!value)
        return;
    if (const std::optional<QRgb> color = readColor(*value))
        s_palette[index] = *color;
    else
        tree.problem(QStringLiteral("Invalid color \"%1\"").arg(path));
}

// A color that refers to a palette color keeps referring to it.
static void readSchemeColor(TokenTree &tree, const QString &path, ColorValue *values)
{
    const auto token = std::find_if(std::begin(colorTokens), std::end(colorTokens),
                                    [&path](const ColorToken &t) {
                                        return path == tokenPath("color", t.name);
                                    });
    if (token == std::end(colorTokens)) {
        tree.problem(QStringLiteral("Unknown color token \"%1\"").arg(path));
        return;
    }
    const std::optional<QJsonValue> value = typedValue(tree, path, "color");
    if (!value)
        return;
    const std::optional<QRgb> color = readColor(*value);
    if (!color) {
        tree.problem(QStringLiteral("Invalid color \"%1\"").arg(path));
        return;
    }
    QString target = tree.referencedToken(tree.rawValue(path));
    for (int depth = 0; depth < 32 && !target.isEmpty() && paletteColorIndex(target) < 0;
         ++depth) {
        target = tree.referencedToken(tree.rawValue(target));
    }
    const int index = paletteColorIndex(target);
    if (index >= 0 && s_palette[index] == *color)
        values[int(token->token)] = {index, 0};
    else
        values[int(token->token)] = {-1, *color};
}

static void readIntToken(TokenTree &tree, const QString &path)
{
    const auto token = std::find_if(std::begin(intTokens), std::end(intTokens),
                                    [&path](const IntToken &t) {
                                        return path == tokenPath(t.group, t.name);
                                    });
    if (token == std::end(intTokens)) {
        tree.problem(QStringLiteral("Unknown token \"%1\"").arg(path));
        return;
    }
    const std::optional<QJsonValue> value = typedValue(tree, path, "dimension");
    if (!value)
        return;
    const std::optional<double> pixels = readPixels(*value);
    if (!pixels || *pixels < 0) {
        tree.problem(QStringLiteral("Invalid dimension \"%1\"").arg(path));
        return;
    }
    *token->value = qRound(*pixels);
}

static void readTextStyle(TokenTree &tree, const QString &path)
{
    const auto token = std::find_if(std::begin(typographyTokens), std::end(typographyTokens),
                                    [&path](const TypographyToken &t) {
                                        return path == tokenPath("typography", t.name);
                                    });
    if (token == std::end(typographyTokens)) {
        tree.problem(QStringLiteral("Unknown text style \"%1\"").arg(path));
        return;
    }
    const std::optional<QJsonValue> value = typedValue(tree, path, "typography");
    if (!value)
        return;
    if (!value->isObject()) {
        tree.problem(QStringLiteral("Invalid text style \"%1\"").arg(path));
        return;
    }
    TextStyle &style = s_textStyles[token->element];
    const QJsonObject fields = value->toObject();
    const auto invalid = [&](const QString &field) {
        tree.problem(QStringLiteral("Invalid %1 of text style \"%2\"").arg(field, path));
    };

    // The line height is a multiple of the font size.
    const qreal lineHeightRatio = qreal(style.lineHeight) / style.pixelSize;
    std::optional<double> lineHeight;
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        const QString &field = it.key();
        if (field == QLatin1String("fontFamily")) {
            // The font families of all styles are used for a style that
            // refers to them.
            const QJsonValue raw = tree.rawValue(path).toObject().value(field);
            if (tree.referencedToken(raw) == QLatin1String("fontFamily.default"))
                style.families.clear();
            else if (const std::optional<QStringList> families = readFontFamily(it.value()))
                style.families = *families;
            else
                invalid(field);
        } else if (field == QLatin1String("fontSize")) {
            const std::optional<double> pixels = readPixels(it.value());
            if (pixels && *pixels >= 1 && *pixels <= 1000)
                style.pixelSize = qRound(*pixels);
            else
                invalid(field);
        } else if (field == QLatin1String("fontWeight")) {
            if (const std::optional<int> weight = readFontWeight(it.value()))
                style.weight = *weight;
            else
                invalid(field);
        } else if (field == QLatin1String("letterSpacing")) {
            if (const std::optional<double> pixels = readPixels(it.value()))
                style.letterSpacing = *pixels;
            else
                invalid(field);
        } else if (field == QLatin1String("lineHeight")) {
            if (it.value().isDouble() && it.value().toDouble() > 0)
                lineHeight = it.value().toDouble();
            else
                invalid(field);
        } else {
            tree.problem(QStringLiteral("Unknown field %1 of text style \"%2\"").arg(field, path));
        }
    }
    style.lineHeight = qRound(lineHeight.value_or(lineHeightRatio) * style.pixelSize);

    const QJsonObject extension
        = tree.extensions(path).value(QLatin1String(extensionKey)).toObject();
    for (auto it = extension.begin(); it != extension.end(); ++it) {
        const QString &field = it.key();
        if (field == QLatin1String("wordSpacing")) {
            if (const std::optional<double> pixels = readPixels(it.value()))
                style.wordSpacing = *pixels;
            else
                invalid(field);
        } else if (field == QLatin1String("capitalization")) {
            const auto entry = std::find_if(std::begin(capitalizationNames),
                                            std::end(capitalizationNames),
                                            [&it](const CapitalizationName &c) {
                                                return it.value().toString()
                                                       == QLatin1String(c.name);
                                            });
            if (entry != std::end(capitalizationNames))
                style.capitalization = entry->capitalization;
            else
                invalid(field);
        } else {
            tree.problem(QStringLiteral("Unknown field %1 of text style \"%2\"").arg(field, path));
        }
    }
}

static QString groupOf(const QString &path)
{
    return path.left(path.indexOf(u'.'));
}

static bool isIntGroup(const QString &group)
{
    return std::any_of(std::begin(intGroups), std::end(intGroups), [&group](const IntGroup &g) {
        return group == QLatin1String(g.name);
    });
}

static void applyTokens(TokenTree &base, TokenTree &light, TokenTree &dark)
{
    QStringList paths = base.paths();
    paths.sort();
    for (const QString &path : std::as_const(paths)) {
        const QString group = groupOf(path);
        if (group == QLatin1String("palette"))
            readPalette(base, path);
        else if (group != QLatin1String("color") && group != QLatin1String("typography")
                 && group != QLatin1String("fontFamily") && !isIntGroup(group))
            base.problem(QStringLiteral("Unknown token \"%1\"").arg(path));
    }

    const auto readColors = [](TokenTree &tree, ColorValue *values) {
        const QStringList paths = tree.paths();
        for (const QString &path : paths) {
            if (groupOf(path) == QLatin1String("color"))
                readSchemeColor(tree, path, values);
        }
    };
    readColors(light, s_colors.light);
    readColors(dark, s_colors.dark);

    for (const QString &path : std::as_const(paths)) {
        if (groupOf(path) == QLatin1String("spacing"))
            readIntToken(base, path);
    }
    applyFollowers();
    for (const QString &path : std::as_const(paths)) {
        const QString group = groupOf(path);
        if (group != QLatin1String("spacing") && isIntGroup(group))
            readIntToken(base, path);
    }

    for (const QString &path : std::as_const(paths)) {
        if (groupOf(path) != QLatin1String("fontFamily"))
            continue;
        if (path != QLatin1String("fontFamily.default")) {
            base.problem(QStringLiteral("Unknown token \"%1\"").arg(path));
            continue;
        }
        const std::optional<QJsonValue> value = typedValue(base, path, "fontFamily");
        if (!value)
            continue;
        if (const std::optional<QStringList> families = readFontFamily(*value))
            s_fontFamilies = *families;
        else
            base.problem(QStringLiteral("Invalid font family \"%1\"").arg(path));
    }
    for (const QString &path : std::as_const(paths)) {
        if (groupOf(path) == QLatin1String("typography"))
            readTextStyle(base, path);
    }
}

/*!
    Loads the design tokens from the file \a fileName. It is a token file or a
    resolver document in the format of the Design Tokens Community Group,
    version 2025.10.

    The light and the dark color scheme use the contexts \c light and \c dark
    of the modifier \c theme of a resolver document. The other tokens use the
    default contexts of the modifiers.

    Tokens that the file does not set get their default values. The paddings
    and gaps follow the spacing primitives of the file, unless the file sets
    them, too.

    Unknown or invalid tokens are reported as warnings and skipped. Returns
    \c false and sets \a errorMessage if the file cannot be read or resolved;
    the tokens are not changed then.
*/
bool loadTokens(const QString &fileName, QString *errorMessage)
{
    QString error;
    const auto failed = [&] {
        if (errorMessage)
            *errorMessage = error;
        return false;
    };
    const std::optional<QJsonObject> root = readJsonObject(fileName, &error);
    if (!root)
        return failed();

    QJsonObject base = *root;
    QJsonObject light = *root;
    QJsonObject dark = *root;
    if (isResolverDocument(*root)) {
        Resolver resolver(*root, fileName);
        const std::optional<QJsonObject> resolvedBase = resolver.resolve({}, &error);
        if (!resolvedBase)
            return failed();
        const std::optional<QJsonObject> resolvedLight = resolver.resolve(str("light"), &error);
        if (!resolvedLight)
            return failed();
        const std::optional<QJsonObject> resolvedDark = resolver.resolve(str("dark"), &error);
        if (!resolvedDark)
            return failed();
        base = *resolvedBase;
        light = *resolvedLight;
        dark = *resolvedDark;
    }

    ensureTypography();
    resetTokens();
    QStringList problems;
    TokenTree baseTree(base, &problems);
    TokenTree lightTree(light, &problems);
    TokenTree darkTree(dark, &problems);
    applyTokens(baseTree, lightTree, darkTree);
    resolveFontFamilies();

    problems.removeDuplicates();
    for (const QString &problem : std::as_const(problems))
        qWarning("%s: %s", qPrintable(fileName), qPrintable(problem));
    return true;
}

// Writing

static QJsonObject colorValue(QRgb rgba)
{
    const auto component = [](int value) { return qRound(value / 255.0 * 10000) / 10000.0; };
    QJsonObject color{{str("colorSpace"), str("srgb")},
                      {str("components"),
                       QJsonArray{component(qRed(rgba)), component(qGreen(rgba)),
                                  component(qBlue(rgba))}}};
    if (qAlpha(rgba) != 255)
        color.insert(str("alpha"), component(qAlpha(rgba)));
    color.insert(str("hex"), QColor::fromRgb(rgba).name(QColor::HexRgb));
    return color;
}

static QJsonObject pixelValue(qreal pixels)
{
    return {{str("value"), pixels}, {str("unit"), str("px")}};
}

// Inserts a token at a path of names like "horizontal/XS" into a group.
static void insertToken(QJsonObject &group, const QStringList &names, const QJsonObject &token)
{
    if (names.size() == 1) {
        group.insert(names.first(), token);
        return;
    }
    QJsonObject child = group.value(names.first()).toObject();
    insertToken(child, names.mid(1), token);
    group.insert(names.first(), child);
}

static void insertToken(QJsonObject &group, const char *name, const QJsonValue &value)
{
    insertToken(group, QString::fromLatin1(name).split(u'/'), {{str("$value"), value}});
}

static QJsonObject typedGroup(const char *type)
{
    return {{str("$type"), QLatin1String(type)}};
}

/*!
    Returns the current design tokens as a resolver document of the Design
    Tokens Community Group format, which loadTokens() reads.
*/
QByteArray tokensToJson()
{
    ensureTypography();
    const auto colors = [](const ColorValue *values) {
        QJsonObject group = typedGroup("color");
        for (const ColorToken &token : colorTokens) {
            const ColorValue &value = values[int(token.token)];
            insertToken(group, token.name,
                        value.paletteIndex >= 0 ? QJsonValue(paletteReference(value.paletteIndex))
                                                : QJsonValue(colorValue(value.value)));
        }
        return QJsonObject{{str("color"), group}};
    };

    QJsonObject tokens;
    QJsonObject palette = typedGroup("color");
    palette.insert(str("$description"),
                   str("The global colors. The colors of the color schemes refer to them."));
    for (int i = 0; i < paletteColorCount; ++i)
        insertToken(palette, paletteColors[i].name, colorValue(s_palette[i]));
    tokens.insert(str("palette"), palette);

    for (const IntGroup &group : intGroups) {
        QJsonObject values = typedGroup("dimension");
        values.insert(str("$description"), QLatin1String(group.description));
        for (const IntToken &token : intTokens) {
            if (qstrcmp(token.group, group.name) != 0)
                continue;
            const auto followed = std::find_if(std::begin(intTokens), std::end(intTokens),
                                               [&token](const IntToken &t) {
                                                   return t.value == token.follows;
                                               });
            if (token.follows && *token.value == *token.follows
                && followed != std::end(intTokens)) {
                insertToken(values, token.name,
                            QString(u'{' + tokenPath(followed->group, followed->name) + u'}'));
            } else {
                insertToken(values, token.name, pixelValue(*token.value));
            }
        }
        tokens.insert(QLatin1String(group.name), values);
    }

    QJsonObject fontFamily = typedGroup("fontFamily");
    insertToken(fontFamily, "default", QJsonArray::fromStringList(s_fontFamilies));
    tokens.insert(str("fontFamily"), fontFamily);

    QJsonObject typography = typedGroup("typography");
    for (const TypographyToken &token : typographyTokens) {
        const TextStyle &style = s_textStyles[token.element];
        const QJsonObject value{
            {str("fontFamily"),
             style.families.isEmpty() ? QJsonValue(str("{fontFamily.default}"))
                                      : QJsonValue(QJsonArray::fromStringList(style.families))},
            {str("fontSize"), pixelValue(style.pixelSize)},
            {str("fontWeight"), style.weight},
            {str("letterSpacing"), pixelValue(style.letterSpacing)},
            {str("lineHeight"), qreal(style.lineHeight) / style.pixelSize},
        };
        QJsonObject extension;
        for (const CapitalizationName &entry : capitalizationNames) {
            if (entry.capitalization == style.capitalization
                && style.capitalization != QFont::MixedCase) {
                extension.insert(str("capitalization"), QLatin1String(entry.name));
            }
        }
        if (style.wordSpacing != 0)
            extension.insert(str("wordSpacing"), pixelValue(style.wordSpacing));
        QJsonObject textStyle{{str("$value"), value}};
        if (!extension.isEmpty())
            textStyle.insert(str("$extensions"), QJsonObject{{str(extensionKey), extension}});
        insertToken(typography, QString::fromLatin1(token.name).split(u'/'), textStyle);
    }
    tokens.insert(str("typography"), typography);

    const QJsonObject root{
        {str("$schema"), str(resolverSchema)},
        {str("version"), str(formatVersion)},
        {str("name"), str("Qt Design Style")},
        {str("sets"),
         QJsonObject{{str("base"), QJsonObject{{str("sources"), QJsonArray{tokens}}}}}},
        {str("modifiers"),
         QJsonObject{
             {str("theme"),
              QJsonObject{{str("description"), str("The color scheme.")},
                          {str("contexts"),
                           QJsonObject{{str("light"), QJsonArray{colors(s_colors.light)}},
                                       {str("dark"), QJsonArray{colors(s_colors.dark)}}}},
                          {str("default"), str("light")}}}}},
        {str("resolutionOrder"),
         QJsonArray{QJsonObject{{str("$ref"), str("#/sets/base")}},
                    QJsonObject{{str("$ref"), str("#/modifiers/theme")}}}},
    };
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

} // namespace QtDesign
