// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtdesigntokens.h"

#include <QFile>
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
#include <QStyleHints>

#include <QtMath>

#include <algorithm>
#include <array>
#include <iterator>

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

static bool sameName(const QString &name, const char *tokenName)
{
    return name.compare(QLatin1String(tokenName), Qt::CaseInsensitive) == 0;
}

static bool isTokenObject(const QJsonValue &value)
{
    return value.isObject() && value.toObject().contains(QLatin1String("$value"));
}

// Collects the tokens of a group by their names, joined with "/". A token is
// a plain value or, like in the W3C design tokens format, an object with a
// "$value".
static void collectTokens(const QJsonObject &group, const QString &prefix,
                          QHash<QString, QJsonValue> &tokens)
{
    for (auto it = group.begin(); it != group.end(); ++it) {
        if (it.key().startsWith(u'$'))
            continue;
        const QString name = prefix.isEmpty() ? it.key() : prefix + u'/' + it.key();
        if (isTokenObject(it.value()))
            tokens.insert(name, it.value().toObject().value(QLatin1String("$value")));
        else if (it.value().isObject())
            collectTokens(it.value().toObject(), name, tokens);
        else
            tokens.insert(name, it.value());
    }
}

static QHash<QString, QJsonValue> collectTokens(const QJsonValue &group)
{
    QHash<QString, QJsonValue> tokens;
    collectTokens(group.toObject(), {}, tokens);
    return tokens;
}

// Like in the W3C design tokens format, "{neon.600}" refers to the palette
// color "neon/600".
static QString paletteReference(int index)
{
    return u'{' + QString::fromLatin1(paletteColors[index].name).replace(u'/', u'.')
           + u'}';
}

static int referencedPaletteColor(const QString &text)
{
    for (int i = 0; i < paletteColorCount; ++i) {
        if (text.compare(paletteReference(i), Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

static void readPalette(const QJsonValue &group, QStringList &problems)
{
    const QHash<QString, QJsonValue> tokens = collectTokens(group);
    for (auto it = tokens.begin(); it != tokens.end(); ++it) {
        const auto color = std::find_if(std::begin(paletteColors), std::end(paletteColors),
                                        [&it](const PaletteColor &c) {
                                            return sameName(it.key(), c.name);
                                        });
        if (color == std::end(paletteColors)) {
            problems.append(QStringLiteral("Unknown palette color \"%1\"").arg(it.key()));
            continue;
        }
        const QColor value = QColor::fromString(it.value().toString());
        if (!it.value().isString() || !value.isValid()) {
            problems.append(QStringLiteral("Invalid palette color \"%1\"").arg(it.key()));
            continue;
        }
        s_palette[color - std::begin(paletteColors)] = value.rgba();
    }
}

static void readColors(const QJsonValue &group, const QString &scheme, ColorValue *values,
                       QStringList &problems)
{
    const QHash<QString, QJsonValue> tokens = collectTokens(group);
    for (auto it = tokens.begin(); it != tokens.end(); ++it) {
        const auto token = std::find_if(std::begin(colorTokens), std::end(colorTokens),
                                        [&it](const ColorToken &t) {
                                            return sameName(it.key(), t.name);
                                        });
        if (token == std::end(colorTokens)) {
            problems.append(
                QStringLiteral("Unknown color token \"%1/%2\"").arg(scheme, it.key()));
            continue;
        }
        const QString value = it.value().toString();
        if (const int index = referencedPaletteColor(value); index >= 0) {
            values[int(token->token)] = {index, 0};
            continue;
        }
        const QColor color = QColor::fromString(value);
        if (!it.value().isString() || value.startsWith(u'{') || !color.isValid()) {
            problems.append(
                QStringLiteral("Invalid color \"%1/%2\"").arg(scheme, it.key()));
            continue;
        }
        values[int(token->token)] = {-1, color.rgba()};
    }
}

static QString spacingReference(const IntToken &token)
{
    return QStringLiteral("{spacing.%1}").arg(QLatin1String(token.name));
}

// Like in the W3C design tokens format, a token can refer to a spacing
// primitive, as in "{spacing.XS}".
static const IntToken *referencedSpacing(const QJsonValue &value)
{
    const QString text = value.toString();
    const auto token = std::find_if(std::begin(intTokens), std::end(intTokens),
                                    [&text](const IntToken &t) {
                                        return qstrcmp(t.group, "spacing") == 0
                                               && text.compare(spacingReference(t),
                                                               Qt::CaseInsensitive) == 0;
                                    });
    return token == std::end(intTokens) ? nullptr : token;
}

static void readIntGroup(const QJsonObject &root, const char *group, QStringList &problems)
{
    const bool isSpacing = qstrcmp(group, "spacing") == 0;
    const QHash<QString, QJsonValue> tokens = collectTokens(root.value(QLatin1String(group)));
    for (auto it = tokens.begin(); it != tokens.end(); ++it) {
        const auto token = std::find_if(std::begin(intTokens), std::end(intTokens),
                                        [&](const IntToken &t) {
                                            return qstrcmp(t.group, group) == 0
                                                   && sameName(it.key(), t.name);
                                        });
        if (token == std::end(intTokens)) {
            problems.append(
                QStringLiteral("Unknown %1 token \"%2\"").arg(QLatin1String(group), it.key()));
            continue;
        }
        if (!isSpacing && it.value().isString()) {
            if (const IntToken *spacing = referencedSpacing(it.value())) {
                *token->value = *spacing->value;
                continue;
            }
        }
        if (!it.value().isDouble() || it.value().toDouble() < 0) {
            problems.append(
                QStringLiteral("Invalid %1 token \"%2\"").arg(QLatin1String(group), it.key()));
            continue;
        }
        *token->value = qRound(it.value().toDouble());
    }
}

static QStringList toStringList(const QJsonValue &value)
{
    QStringList list;
    const QJsonArray array = value.toArray();
    for (const QJsonValue &item : array)
        list.append(item.toString());
    return list;
}

static void readTextStyle(const QString &name, const QJsonObject &fields, TextStyle &style,
                          QStringList &problems)
{
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        const QString field = it.key();
        const QJsonValue value = it.value();
        const auto invalid = [&] {
            problems.append(QStringLiteral("Invalid %1 of text style \"%2\"").arg(field, name));
        };
        const auto readInt = [&](int *target) {
            if (value.isDouble() && value.toDouble() >= 1 && value.toDouble() <= 1000)
                *target = qRound(value.toDouble());
            else
                invalid();
        };
        if (field == QLatin1String("size")) {
            readInt(&style.pixelSize);
        } else if (field == QLatin1String("lineHeight")) {
            readInt(&style.lineHeight);
        } else if (field == QLatin1String("weight")) {
            readInt(&style.weight);
        } else if (field == QLatin1String("wordSpacing")) {
            if (value.isDouble())
                style.wordSpacing = value.toDouble();
            else
                invalid();
        } else if (field == QLatin1String("families")) {
            if (value.isArray())
                style.families = toStringList(value);
            else
                invalid();
        } else if (field == QLatin1String("capitalization")) {
            const auto entry = std::find_if(std::begin(capitalizationNames),
                                            std::end(capitalizationNames),
                                            [&value](const CapitalizationName &c) {
                                                return sameName(value.toString(), c.name);
                                            });
            if (entry != std::end(capitalizationNames))
                style.capitalization = entry->capitalization;
            else
                invalid();
        } else if (!field.startsWith(u'$')) {
            problems.append(
                QStringLiteral("Unknown field %1 of text style \"%2\"").arg(field, name));
        }
    }
}

// A text style is an object of fields. Its name is a path, like "Body/Caption",
// or it is nested in groups, like "Body": {"Caption": {...}}.
static void collectTextStyles(const QJsonObject &group, const QString &prefix,
                              QHash<QString, QJsonObject> &styles)
{
    for (auto it = group.begin(); it != group.end(); ++it) {
        if (it.key().startsWith(u'$') || !it.value().isObject())
            continue;
        const QString name = prefix.isEmpty() ? it.key() : prefix + u'/' + it.key();
        QJsonObject fields = it.value().toObject();
        if (isTokenObject(fields)) {
            styles.insert(name, fields.value(QLatin1String("$value")).toObject());
            continue;
        }
        const bool isStyle = std::any_of(fields.begin(), fields.end(),
                                         [](const QJsonValue &v) { return !v.isObject(); });
        if (isStyle)
            styles.insert(name, fields);
        else
            collectTextStyles(fields, name, styles);
    }
}

static void readTypography(const QJsonObject &typography, QStringList &problems)
{
    for (auto it = typography.begin(); it != typography.end(); ++it) {
        if (it.key() != QLatin1String("families") && it.key() != QLatin1String("styles")
            && !it.key().startsWith(u'$')) {
            problems.append(QStringLiteral("Unknown typography group \"%1\"").arg(it.key()));
        }
    }
    const QJsonValue families = typography.value(QLatin1String("families"));
    if (families.isArray())
        s_fontFamilies = toStringList(families);
    else if (!families.isUndefined())
        problems.append(QStringLiteral("Invalid typography families"));

    QHash<QString, QJsonObject> styles;
    collectTextStyles(typography.value(QLatin1String("styles")).toObject(), {}, styles);
    for (auto it = styles.begin(); it != styles.end(); ++it) {
        const auto token = std::find_if(std::begin(typographyTokens),
                                        std::end(typographyTokens),
                                        [&it](const TypographyToken &t) {
                                            return sameName(it.key(), t.name);
                                        });
        if (token == std::end(typographyTokens)) {
            problems.append(QStringLiteral("Unknown text style \"%1\"").arg(it.key()));
            continue;
        }
        readTextStyle(it.key(), it.value(), s_textStyles[token->element], problems);
    }
}

/*!
    Loads the design tokens from the JSON file \a fileName. Tokens that the
    file does not set get their default values. The paddings and gaps follow
    the spacing primitives of the file, unless the file sets them, too.

    Unknown or invalid tokens are reported as warnings and skipped. Returns
    \c false and sets \a errorMessage if the file cannot be read or parsed;
    the tokens are not changed then.
*/
bool loadTokens(const QString &fileName, QString *errorMessage)
{
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorMessage)
            *errorMessage = file.errorString();
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("%1 at offset %2")
                                .arg(parseError.errorString())
                                .arg(parseError.offset);
        }
        return false;
    }
    if (!document.isObject()) {
        if (errorMessage)
            *errorMessage = QStringLiteral("The file does not contain a JSON object.");
        return false;
    }

    ensureTypography();
    resetTokens();
    QStringList problems;
    const QJsonObject root = document.object();
    for (auto it = root.begin(); it != root.end(); ++it) {
        const QString &key = it.key();
        const bool isIntGroup = std::any_of(std::begin(intGroups), std::end(intGroups),
                                            [&key](const IntGroup &group) {
                                                return key == QLatin1String(group.name);
                                            });
        if (!isIntGroup && !key.startsWith(u'$') && key != QLatin1String("palette")
            && key != QLatin1String("color")
            && key != QLatin1String("typography")) {
            problems.append(QStringLiteral("Unknown group \"%1\"").arg(key));
        }
    }

    readPalette(root.value(QLatin1String("palette")), problems);
    const QJsonObject colors = root.value(QLatin1String("color")).toObject();
    for (auto it = colors.begin(); it != colors.end(); ++it) {
        if (it.key() == QLatin1String("dark"))
            readColors(it.value(), it.key(), s_colors.dark, problems);
        else if (it.key() == QLatin1String("light"))
            readColors(it.value(), it.key(), s_colors.light, problems);
        else if (!it.key().startsWith(u'$'))
            problems.append(QStringLiteral("Unknown color scheme \"%1\"").arg(it.key()));
    }

    readIntGroup(root, "spacing", problems);
    applyFollowers();
    for (const IntGroup &group : intGroups) {
        if (qstrcmp(group.name, "spacing") != 0)
            readIntGroup(root, group.name, problems);
    }

    readTypography(root.value(QLatin1String("typography")).toObject(), problems);
    resolveFontFamilies();

    for (const QString &problem : std::as_const(problems))
        qWarning("%s: %s", qPrintable(fileName), qPrintable(problem));
    return true;
}

// Writing

static QString colorName(QRgb rgba)
{
    return QColor::fromRgba(rgba).name(qAlpha(rgba) == 255 ? QColor::HexRgb : QColor::HexArgb);
}

/*!
    Returns the current design tokens in the format that loadTokens() reads.
*/
QByteArray tokensToJson()
{
    ensureTypography();
    QJsonObject dark;
    QJsonObject light;
    const auto colorValue = [](const ColorValue &color) {
        return color.paletteIndex >= 0 ? paletteReference(color.paletteIndex)
                                       : colorName(color.value);
    };
    for (const ColorToken &token : colorTokens) {
        dark.insert(QLatin1String(token.name), colorValue(s_colors.dark[int(token.token)]));
        light.insert(QLatin1String(token.name), colorValue(s_colors.light[int(token.token)]));
    }
    QJsonObject palette;
    for (int i = 0; i < paletteColorCount; ++i)
        palette.insert(QLatin1String(paletteColors[i].name), colorName(s_palette[i]));
    QJsonObject root;
    root.insert(QStringLiteral("palette"), palette);
    root.insert(QStringLiteral("color"), QJsonObject{{QStringLiteral("dark"), dark},
                                                     {QStringLiteral("light"), light}});

    for (const IntGroup &group : intGroups) {
        QJsonObject values;
        for (const IntToken &token : intTokens) {
            if (qstrcmp(token.group, group.name) != 0)
                continue;
            const auto followed = std::find_if(std::begin(intTokens), std::end(intTokens),
                                               [&token](const IntToken &t) {
                                                   return t.value == token.follows;
                                               });
            if (token.follows && *token.value == *token.follows
                && followed != std::end(intTokens)) {
                values.insert(QLatin1String(token.name), spacingReference(*followed));
            } else {
                values.insert(QLatin1String(token.name), *token.value);
            }
        }
        root.insert(QLatin1String(group.name), values);
    }

    QJsonObject styles;
    for (const TypographyToken &token : typographyTokens) {
        const TextStyle &style = s_textStyles[token.element];
        QJsonObject fields{{QStringLiteral("size"), style.pixelSize},
                           {QStringLiteral("lineHeight"), style.lineHeight},
                           {QStringLiteral("weight"), style.weight}};
        for (const CapitalizationName &entry : capitalizationNames) {
            if (entry.capitalization == style.capitalization
                && style.capitalization != QFont::MixedCase) {
                fields.insert(QStringLiteral("capitalization"), QLatin1String(entry.name));
            }
        }
        if (style.wordSpacing != 0)
            fields.insert(QStringLiteral("wordSpacing"), style.wordSpacing);
        if (!style.families.isEmpty())
            fields.insert(QStringLiteral("families"), QJsonArray::fromStringList(style.families));
        styles.insert(QLatin1String(token.name), fields);
    }
    root.insert(QStringLiteral("typography"),
                QJsonObject{{QStringLiteral("families"),
                             QJsonArray::fromStringList(s_fontFamilies)},
                            {QStringLiteral("styles"), styles}});
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

// Schema

static QJsonObject ref(const char *name)
{
    return {{QStringLiteral("$ref"),
             QString(QStringLiteral("#/definitions/") + QLatin1String(name))}};
}

static QJsonObject typeSchema(const char *type)
{
    return {{QStringLiteral("type"), QLatin1String(type)}};
}

static QJsonObject stringListSchema(const QString &description)
{
    return {{QStringLiteral("description"), description},
            {QStringLiteral("type"), QStringLiteral("array")},
            {QStringLiteral("items"), typeSchema("string")}};
}

static QJsonObject numberSchema(int minimum, int maximum)
{
    return {{QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("minimum"), minimum},
            {QStringLiteral("maximum"), maximum}};
}

// A token is a plain value or, like in the W3C design tokens format, an
// object with a "$value".
static QJsonObject tokenSchema(const QJsonObject &valueSchema, const char *type)
{
    const QJsonObject wrapped{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"),
         QJsonObject{{QStringLiteral("$value"), valueSchema},
                     {QStringLiteral("$type"),
                      QJsonObject{{QStringLiteral("const"), QLatin1String(type)}}},
                     {QStringLiteral("$description"), typeSchema("string")}}},
        {QStringLiteral("required"), QJsonArray{QStringLiteral("$value")}},
        {QStringLiteral("additionalProperties"), false},
    };
    return {{QStringLiteral("oneOf"), QJsonArray{valueSchema, wrapped}}};
}

static QJsonObject groupSchema(const QString &description, const QStringList &names,
                               const QJsonObject &valueSchema)
{
    QJsonObject properties;
    for (const QString &name : names)
        properties.insert(name, valueSchema);
    return {{QStringLiteral("description"), description},
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"), properties},
            {QStringLiteral("additionalProperties"), false}};
}

/*!
    Returns a JSON schema of the files that loadTokens() reads.

    The schema names the tokens with paths, like "Text/default". loadTokens()
    also accepts nested groups and ignores the case of the names.
*/
QByteArray tokensSchema()
{
    QStringList colorNames;
    for (const ColorToken &token : colorTokens)
        colorNames.append(QLatin1String(token.name));
    QStringList paletteNames;
    QJsonArray paletteReferences;
    for (int i = 0; i < paletteColorCount; ++i) {
        paletteNames.append(QLatin1String(paletteColors[i].name));
        paletteReferences.append(paletteReference(i));
    }
    QStringList styleNames;
    for (const TypographyToken &token : typographyTokens)
        styleNames.append(QLatin1String(token.name));
    QJsonArray capitalizations;
    for (const CapitalizationName &entry : capitalizationNames)
        capitalizations.append(QLatin1String(entry.name));

    QJsonObject properties{
        {QStringLiteral("$schema"), typeSchema("string")},
        {QStringLiteral("palette"),
         groupSchema(QStringLiteral("The global colors. The colors of the color schemes refer "
                                    "to them."),
                     paletteNames, ref("color"))},
        {QStringLiteral("color"),
         QJsonObject{{QStringLiteral("description"),
                      QStringLiteral("The colors of the dark and the light color scheme.")},
                     {QStringLiteral("type"), QStringLiteral("object")},
                     {QStringLiteral("properties"),
                      QJsonObject{{QStringLiteral("dark"), ref("colors")},
                                  {QStringLiteral("light"), ref("colors")}}},
                     {QStringLiteral("additionalProperties"), false}}},
    };
    for (const IntGroup &group : intGroups) {
        QStringList names;
        for (const IntToken &token : intTokens) {
            if (qstrcmp(token.group, group.name) == 0)
                names.append(QLatin1String(token.name));
        }
        const bool isSpacing = qstrcmp(group.name, "spacing") == 0;
        properties.insert(QLatin1String(group.name),
                          groupSchema(QLatin1String(group.description), names,
                                      ref(isSpacing ? "size" : "sizeOrReference")));
    }
    QJsonArray spacingReferences;
    for (const IntToken &token : intTokens) {
        if (qstrcmp(token.group, "spacing") == 0)
            spacingReferences.append(spacingReference(token));
    }
    properties.insert(
        QStringLiteral("typography"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{{QStringLiteral("families"),
                          stringListSchema(QStringLiteral(
                              "Font families of all text styles, the first installed one "
                              "is used."))},
                         {QStringLiteral("styles"),
                          groupSchema(QStringLiteral("Text styles, sizes in pixels."),
                                      styleNames, ref("textStyle"))}}},
            {QStringLiteral("additionalProperties"), false}});

    QJsonObject weight = numberSchema(1, 1000);
    weight.insert(QStringLiteral("description"), QStringLiteral("As in CSS, 400 is normal."));
    const QJsonObject textStyle{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"),
         QJsonObject{
             {QStringLiteral("size"), numberSchema(1, 1000)},
             {QStringLiteral("lineHeight"), numberSchema(1, 1000)},
             {QStringLiteral("weight"), weight},
             {QStringLiteral("wordSpacing"), typeSchema("number")},
             {QStringLiteral("capitalization"),
              QJsonObject{{QStringLiteral("enum"), capitalizations}}},
             {QStringLiteral("families"),
              stringListSchema(QStringLiteral(
                  "Font families of this style, the first installed one is used. If none "
                  "is installed, the families of all text styles are used."))}}},
        {QStringLiteral("additionalProperties"), false}};

    const QJsonObject defs{
        {QStringLiteral("colorValue"),
         QJsonObject{{QStringLiteral("description"),
                      QStringLiteral("#rgb, #rrggbb or #aarrggbb.")},
                     {QStringLiteral("type"), QStringLiteral("string")},
                     {QStringLiteral("pattern"),
                      QStringLiteral("^#([0-9a-fA-F]{3}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$")}}},
        {QStringLiteral("color"), tokenSchema(ref("colorValue"), "color")},
        {QStringLiteral("schemeColor"),
         tokenSchema(QJsonObject{{QStringLiteral("oneOf"),
                                  QJsonArray{ref("colorValue"),
                                             QJsonObject{{QStringLiteral("description"),
                                                          QStringLiteral("A palette color.")},
                                                         {QStringLiteral("enum"),
                                                          paletteReferences}}}}},
                     "color")},
        {QStringLiteral("colors"),
         groupSchema(QStringLiteral("The colors of one color scheme."), colorNames,
                     ref("schemeColor"))},
        {QStringLiteral("size"),
         tokenSchema(QJsonObject{{QStringLiteral("description"), QStringLiteral("In pixels.")},
                                 {QStringLiteral("type"), QStringLiteral("number")},
                                 {QStringLiteral("minimum"), 0}},
                     "dimension")},
        {QStringLiteral("sizeOrReference"),
         tokenSchema(QJsonObject{
                         {QStringLiteral("oneOf"),
                          QJsonArray{QJsonObject{{QStringLiteral("description"),
                                                  QStringLiteral("In pixels.")},
                                                 {QStringLiteral("type"),
                                                  QStringLiteral("number")},
                                                 {QStringLiteral("minimum"), 0}},
                                     QJsonObject{{QStringLiteral("description"),
                                                  QStringLiteral("A spacing primitive.")},
                                                 {QStringLiteral("enum"),
                                                  spacingReferences}}}}},
                     "dimension")},
        {QStringLiteral("textStyle"), textStyle},
    };

    const QJsonObject root{
        {QStringLiteral("$schema"),
         QStringLiteral("http://json-schema.org/draft-07/schema#")},
        {QStringLiteral("$id"), QStringLiteral("qtdesign-tokens.schema.json")},
        {QStringLiteral("title"), QStringLiteral("Qt Design Style tokens")},
        {QStringLiteral("description"),
         QStringLiteral("Design tokens of QtDesignStyle. Tokens that a file does not set "
                        "keep their default values.")},
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"), properties},
        {QStringLiteral("additionalProperties"), false},
        {QStringLiteral("definitions"), defs},
    };
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

} // namespace QtDesign
