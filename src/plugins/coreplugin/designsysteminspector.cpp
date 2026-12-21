// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "designsysteminspector.h"

#include "icore.h"

#include <utils/algorithm.h>
#include <utils/icon.h>
#include <utils/layoutbuilder.h>
#include <utils/qtcassert.h>
#include <utils/qtdesignwidgets.h>
#include <utils/stringutils.h>
#include <utils/stylehelper.h>
#include <utils/theme/theme.h>
#include <utils/theme/theme_p.h>
#include <utils/utilsicons.h>
#include <utils/widgets.h>

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QEnterEvent>
#include <QFontDatabase>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMetaEnum>
#include <QPainter>
#include <QPointer>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>

#include <array>
#include <functional>
#include <memory>

using namespace Utils;
using namespace Utils::StyleHelper::SpacingTokens;

namespace Core::Internal {

using TextFormat = StyleHelper::TextFormat;

constexpr TextFormat kHeadingTf{Theme::Token_Text_Default, StyleHelper::UiElementH5};
constexpr TextFormat kNameTf{Theme::Token_Text_Default, StyleHelper::UiElementLabelMedium};
constexpr TextFormat kDetailTf{Theme::Token_Text_Muted, StyleHelper::UiElementCaption};
constexpr TextFormat kPlainTf{Theme::Token_Text_Muted, StyleHelper::UiElementBody2};
constexpr TextFormat kEmphasizedTf = kNameTf;
constexpr TextFormat kEmphasizedAccentTf{Theme::Token_Text_Accent, kEmphasizedTf.uiElement};

constexpr char kTokenPrefix[] = "Token_";
constexpr QSize kSwatchSize(96, 48);
constexpr QSize kColorPreviewSize(40, 20);
constexpr int kSampleTextMaxWidth = 400;
constexpr int kSpacingContentExtent = PrimitiveXxl;
constexpr char kTabKey[] = "Core/DesignSystemInspectorTab";
constexpr char kComponentKey[] = "Core/DesignSystemInspectorComponent";
constexpr char kBackgroundKey[] = "Core/DesignSystemInspectorBackground";
// Copying a table item gives this text instead of the item's own.
constexpr int kCopyTextRole = Qt::UserRole;

static QLabel *textLabel(const QString &text, const TextFormat &tf)
{
    auto label = new QLabel(text);
    StyleHelper::applyTf(label, tf);
    return label;
}

static QTableWidgetItem *tableItem(const QString &text, const TextFormat &tf)
{
    auto item = new QTableWidgetItem(text);
    item->setFont(tf.font());
    item->setForeground(tf.color());
    return item;
}

static QString copyText(const QTableWidgetItem *item)
{
    if (!item)
        return {};
    const QVariant text = item->data(kCopyTextRole);
    return text.isValid() ? text.toString() : item->text();
}

// Shows the key and copies it with the scope of the enum, such as
// Utils::Theme::Token_Text_Default.
static QTableWidgetItem *enumKeyItem(const QMetaEnum &metaEnum, const QString &key,
                                     const TextFormat &tf)
{
    QTableWidgetItem *item = tableItem(key, tf);
    item->setData(kCopyTextRole, QString("%1::%2").arg(QString::fromLatin1(metaEnum.scope()), key));
    return item;
}

// The grid in the top left corner of a scroll area.
static QWidget *gridPage(Layouting::Grid grid, int horizontalSpacing, int verticalSpacing)
{
    using namespace Layouting;
    grid.setContentsMargins(PaddingHXl, PaddingVXl, PaddingHXl, PaddingVXl);
    grid.setAlignment(Qt::AlignLeft | Qt::AlignTop);
    Tools::modify(&grid, [horizontalSpacing, verticalSpacing](QGridLayout *layout) {
        layout->setHorizontalSpacing(horizontalSpacing);
        layout->setVerticalSpacing(verticalSpacing);
    });
    return ScrollArea {
        frameShape(QFrame::NoFrame),
        grid,
    }.emerge();
}

// All rows of the table that the filter leaves. A table draws only what is in view, so for the
// time it draws itself, it grows to show all of it.
static QImage tableImage(QTableWidget *table)
{
    const QSize size = table->size();
    const Qt::ScrollBarPolicy horizontalPolicy = table->horizontalScrollBarPolicy();
    const Qt::ScrollBarPolicy verticalPolicy = table->verticalScrollBarPolicy();
    const int horizontalValue = table->horizontalScrollBar()->value();
    const int verticalValue = table->verticalScrollBar()->value();

    table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    table->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // The frame and the header.
    const QSize border = table->size() - table->viewport()->size();
    table->resize(border + QSize(table->horizontalHeader()->length(),
                                 table->verticalHeader()->length()));

    const QImage image = table->grab().toImage();

    table->resize(size);
    table->setHorizontalScrollBarPolicy(horizontalPolicy);
    table->setVerticalScrollBarPolicy(verticalPolicy);
    table->horizontalScrollBar()->setValue(horizontalValue);
    table->verticalScrollBar()->setValue(verticalValue);
    return image;
}

// All of what a page shows, also where it is scrolled out of view, on the background of the
// window.
static QImage pageImage(const QWidget *page)
{
    if (const auto area = Utils::findOrDefault(page->findChildren<QScrollArea *>(),
                                               &QWidget::isVisible)) {
        QWidget *content = area->widget();
        // The pages keep their content in the top left corner.
        return content->grab(QRect({}, content->sizeHint().boundedTo(content->size()))).toImage();
    }
    if (const auto table = Utils::findOrDefault(page->findChildren<QTableWidget *>(),
                                                &QWidget::isVisible)) {
        return tableImage(table);
    }
    QTC_CHECK(false);
    return {};
}

static QString colorKey(Theme::Color role)
{
    return QString::fromLatin1(QMetaEnum::fromType<Theme::Color>().valueToKey(role));
}

// The background color of the pages, below their tool bars. Each tool bar has a combo box that
// sets it, and all of them show the one that is set.
class BackgroundChoice final : public QObject
{
public:
    explicit BackgroundChoice(QObject *parent)
        : QObject(parent)
    {
        m_backgrounds.append(Background{"QPalette::Window", {}});
        for (const Theme::Color token : {Theme::Token_Background_Default,
                                         Theme::Token_Background_Muted,
                                         Theme::Token_Background_Subtle}) {
            m_backgrounds.append(Background{colorKey(token), Utils::creatorColor(token)});
        }
        const QString name = ICore::settings()->value(kBackgroundKey).toString();
        m_index = qMax(0, Utils::indexOf(m_backgrounds, [&name](const Background &background) {
            return background.name == name;
        }));
    }

    // Gives the content the background, and returns the combo box for the tool bar above it.
    QComboBox *addPage(QWidget *content)
    {
        content->setAutoFillBackground(true);
        apply(content);
        auto comboBox = new QComboBox;
        comboBox->setToolTip("Background color of the page");
        for (const Background &background : std::as_const(m_backgrounds))
            comboBox->addItem(background.name);
        comboBox->setCurrentIndex(m_index);
        connect(comboBox, &QComboBox::currentIndexChanged, this, &BackgroundChoice::setIndex);
        m_pages.append({content, comboBox});
        return comboBox;
    }

private:
    struct Background
    {
        QString name;
        QColor color; // Invalid for QPalette::Window.
    };

    struct Page
    {
        QWidget *content;
        QComboBox *comboBox;
    };

    void setIndex(int index)
    {
        if (index == m_index)
            return;
        m_index = index;
        for (const Page &page : std::as_const(m_pages)) {
            page.comboBox->setCurrentIndex(index);
            apply(page.content);
        }
        ICore::settings()->setValue(kBackgroundKey, m_backgrounds.at(index).name);
    }

    void apply(QWidget *content) const
    {
        QPalette palette;
        const QColor color = m_backgrounds.at(m_index).color;
        if (color.isValid())
            palette.setColor(QPalette::Window, color);
        content->setPalette(palette);
    }

    QList<Background> m_backgrounds;
    QList<Page> m_pages;
    int m_index = 0;
};

// The content, under a tool bar that ends with a button that copies a screenshot of the page and
// a combo box for the background of the content.
static QWidget *toolBarPage(const QList<QWidget *> &tools, QWidget *content,
                            BackgroundChoice *background)
{
    using namespace Layouting;
    auto page = new QWidget;

    auto copyAction = new QAction(Icons::SNAPSHOT_TOOLBAR.icon(), "Copy Screenshot to Clipboard",
                                  page);
    QObject::connect(copyAction, &QAction::triggered, page, [page] {
        QApplication::clipboard()->setImage(pageImage(page));
    });
    auto copyButton = new QToolButton;
    copyButton->setDefaultAction(copyAction);

    auto toolBar = new StyledBar;
    Row {
        noMargin,
        spacing(0),
        tools,
        copyButton,
        background->addPage(content),
        // Takes the free space, unless a tool has a stretch factor.
        Stretch(0),
    }.attachTo(toolBar);

    Column {
        noMargin,
        spacing(0),
        toolBar,
        content,
    }.attachTo(page);
    return page;
}

// Theme colors

class ThemeColorDefinitions final : public Theme
{
public:
    ThemeColorDefinitions()
        : Theme(Utils::creatorTheme())
    {}

    // The token or palette entry that the theme assigns, empty for a literal value.
    QString definition(Color role) const { return d->colors.at(role).second; }
};

static QString colorValue(const QColor &color)
{
    if (!color.isValid())
        return QString("Not set");
    return color.name(color.alpha() == 255 ? QColor::HexRgb : QColor::HexArgb);
}

static void drawSwatch(QPainter *painter, const QRect &rect, const QColor &color)
{
    if (!color.isValid())
        return;
    StyleHelper::drawCardBg(painter, rect, color, Qt::NoPen, RadiusM);
    // In a light theme the outline can only darken, so that it shows on light swatches and
    // leaves dark ones as they are. In a dark theme it can only lighten.
    painter->setCompositionMode(Utils::creatorTheme()->colorScheme() == Qt::ColorScheme::Dark
                                    ? QPainter::CompositionMode_Lighten
                                    : QPainter::CompositionMode_Darken);
    StyleHelper::drawCardBg(painter, rect, Qt::NoBrush,
                            Utils::creatorColor(Theme::Token_Stroke_Subtle), RadiusM);
}

static QPixmap colorPreview(const QColor &color, qreal devicePixelRatio)
{
    QPixmap pixmap(kColorPreviewSize * devicePixelRatio);
    pixmap.setDevicePixelRatio(devicePixelRatio);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    drawSwatch(&p, QRect({}, kColorPreviewSize), color);
    p.end();
    return pixmap;
}

class ColorSwatch final : public QWidget
{
public:
    explicit ColorSwatch(Theme::Color role)
        : m_role(role)
    {
        setFixedSize(kSwatchSize);
        setToolTip(colorKey(role));
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        drawSwatch(&p, rect(), Utils::creatorColor(m_role));
    }

private:
    const Theme::Color m_role;
};

// The Token_* colors, one row per family, such as Text or Notification Alert.
static QWidget *colorTokensPage()
{
    using namespace Layouting;
    Grid grid;

    const ThemeColorDefinitions definitions;
    const QMetaEnum colorEnum = QMetaEnum::fromType<Theme::Color>();
    QString currentFamily;
    for (int i = 0; i < colorEnum.keyCount(); ++i) {
        const QString key = QString::fromLatin1(colorEnum.key(i));
        if (!key.startsWith(kTokenPrefix))
            continue;
        const QStringList parts = key.sliced(qstrlen(kTokenPrefix)).split('_');
        const int familyParts = parts.first() == u"Notification" ? 2 : 1;
        const QString family = parts.first(familyParts).join(' ');
        if (family != currentFamily) {
            currentFamily = family;
            grid.flush();
            grid.addItem(Align(Qt::AlignLeft | Qt::AlignTop, textLabel(family, kNameTf)));
        }

        const auto role = Theme::Color(colorEnum.value(i));
        grid.addItem(Align(Qt::AlignTop, Column {
            spacing(GapVXs),
            new ColorSwatch(role),
            textLabel(parts.sliced(familyParts).join('_'), kNameTf),
            textLabel(colorValue(Utils::creatorColor(role)), kDetailTf),
            textLabel(definitions.definition(role), kDetailTf),
        }));
    }
    return gridPage(grid, GapHXl, GapVXl);
}

static QTableWidget *colorTable(int rowCount, const QStringList &headerLabels)
{
    auto table = new QTableWidget(rowCount, headerLabels.size());
    table->setHorizontalHeaderLabels(headerLabels);
    table->verticalHeader()->hide();
    // colorTablePage() fits the columns.
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(QAbstractItemView::SingleSelection);

    auto copyAction = new QAction(table);
    copyAction->setShortcut(QKeySequence::Copy);
    copyAction->setShortcutContext(Qt::WidgetShortcut);
    QObject::connect(copyAction, &QAction::triggered, table, [table] {
        const QString text = copyText(table->currentItem());
        if (!text.isEmpty())
            Utils::setClipboardAndSelection(text);
    });
    table->addAction(copyAction);
    table->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(table, &QWidget::customContextMenuRequested, table,
                     [table, copyAction](const QPoint &pos) {
        QTableWidgetItem *item = table->itemAt(pos);
        const QString text = copyText(item);
        if (text.isEmpty())
            return;
        table->setCurrentItem(item);
        copyAction->setText(QString("Copy \"%1\"").arg(text));
        QMenu::exec({copyAction}, table->viewport()->mapToGlobal(pos), nullptr, table);
    });
    return table;
}

// The filled table of colors under a filter and an optional summary. The filter keeps the rows
// that contain its text in one of the filtered columns.
static QWidget *colorTablePage(QTableWidget *table, const QList<int> &filteredColumns,
                               const QString &filterPlaceholder, const QString &summary = {})
{
    table->resizeColumnsToContents();

    auto filter = new QtcSearchBox;
    filter->setPlaceholderText(filterPlaceholder);
    QObject::connect(filter, &QLineEdit::textChanged, table,
                     [table, filteredColumns](const QString &text) {
        for (int row = 0; row < table->rowCount(); ++row) {
            const bool matches = Utils::anyOf(filteredColumns, [table, row, &text](int column) {
                return table->item(row, column)->text().contains(text, Qt::CaseInsensitive);
            });
            table->setRowHidden(row, !matches);
        }
        // The columns fit the rows that are left.
        table->resizeColumnsToContents();
    });

    using namespace Layouting;
    Column column {
        customMargins(PaddingHXl, PaddingVXl, PaddingHXl, PaddingVXl),
        spacing(GapVM),
        filter,
    };
    if (!summary.isEmpty())
        column.addItem(textLabel(summary, kDetailTf));
    column.addItem(table);
    return column.emerge();
}

static QTableWidgetItem *colorValueItem(const QColor &color)
{
    QTableWidgetItem *item = tableItem(colorValue(color), kPlainTf);
    QFont font = kPlainTf.font();
    font.setFamilies(QFontDatabase::systemFont(QFontDatabase::FixedFont).families());
    item->setFont(font);
    if (!color.isValid())
        item->setData(kCopyTextRole, QString());
    return item;
}

static QTableWidgetItem *definitionItem(const QString &definition)
{
    const TextFormat &tf = definition.startsWith(kTokenPrefix) ? kEmphasizedAccentTf : kPlainTf;
    const QMetaEnum colorEnum = QMetaEnum::fromType<Theme::Color>();
    bool isColorKey = false;
    colorEnum.keyToValue(definition.toLatin1().constData(), &isColorKey);
    return isColorKey ? enumKeyItem(colorEnum, definition, tf) : tableItem(definition, tf);
}

// All theme colors. Tokens, and colors that the theme defines by a token, stand out.
static QWidget *themeColorsPage()
{
    enum TableColumn { NameColumn, ValueColumn, DefinitionColumn };
    const QMetaEnum colorEnum = QMetaEnum::fromType<Theme::Color>();
    QTableWidget *table = colorTable(colorEnum.keyCount(), {"Name", "Value", "Defined as"});

    const ThemeColorDefinitions definitions;
    int tokenBasedCount = 0;
    for (int row = 0; row < table->rowCount(); ++row) {
        const auto role = Theme::Color(colorEnum.value(row));
        const QString name = QString::fromLatin1(colorEnum.key(row));
        const QColor color = Utils::creatorColor(role);
        const QString definition = definitions.definition(role);
        const bool isToken = name.startsWith(kTokenPrefix);
        const bool isDefinedByToken = definition.startsWith(kTokenPrefix);
        if (isToken || isDefinedByToken)
            ++tokenBasedCount;

        QTableWidgetItem *nameItem = enumKeyItem(colorEnum, name,
                                                 isToken ? kEmphasizedTf : kPlainTf);
        nameItem->setData(Qt::DecorationRole, colorPreview(color, table->devicePixelRatio()));
        table->setItem(row, NameColumn, nameItem);
        table->setItem(row, ValueColumn, colorValueItem(color));
        table->setItem(row, DefinitionColumn, definitionItem(definition));
    }
    const QString summary = QString("%1 of %2 colors are tokens or defined by a token.")
                                .arg(tokenBasedCount)
                                .arg(table->rowCount());
    return colorTablePage(table, {NameColumn, DefinitionColumn},
                          "Filter by name or definition, for example Token_Text", summary);
}

// What the theme assigns to the theme color from which the application palette has its color of
// a role in a group, such as PaletteWindowText or PaletteWindowTextDisabled. Empty if the color
// is not the theme's.
static QString paletteColorDefinition(const ThemeColorDefinitions &definitions,
                                      const QPalette &palette,
                                      QPalette::ColorGroup group,
                                      QPalette::ColorRole role)
{
    QByteArray key = "Palette";
    key += QMetaEnum::fromType<QPalette::ColorRole>().valueToKey(role);
    // Theme::palette() sets the color of a role in all groups, and then in the disabled group.
    QList<QByteArray> themeKeys{key};
    if (group == QPalette::Disabled)
        themeKeys.prepend(key + "Disabled");
    const QMetaEnum colorEnum = QMetaEnum::fromType<Theme::Color>();
    for (const QByteArray &themeKey : std::as_const(themeKeys)) {
        bool ok = false;
        const auto themeColor = Theme::Color(colorEnum.keyToValue(themeKey.constData(), &ok));
        if (!ok)
            continue;
        const QColor color = Utils::creatorColor(themeColor);
        if (color.isValid()) {
            return color == palette.color(group, role) ? definitions.definition(themeColor)
                                                       : QString();
        }
    }
    return {};
}

// The application palette, which Qt Creator sets to Theme::palette(). One row per color role,
// with its color in each group and what the theme assigns to them.
static QWidget *palettePage()
{
    enum TableColumn {
        RoleColumn,
        ActiveColumn,
        InactiveColumn,
        DefinitionColumn,
        DisabledColumn,
        DisabledDefinitionColumn,
    };
    QTableWidget *table = colorTable(
        0, {"Role", "Active", "Inactive", "Defined as", "Disabled", "Defined as"});

    const QMetaEnum roleEnum = QMetaEnum::fromType<QPalette::ColorRole>();
    const QPalette palette = QApplication::palette();
    const ThemeColorDefinitions definitions;
    for (int roleIndex = 0; roleIndex < QPalette::NColorRoles; ++roleIndex) {
        const auto role = QPalette::ColorRole(roleIndex);
        if (role == QPalette::NoRole)
            continue;
        const int row = table->rowCount();
        table->insertRow(row);
        table->setItem(row, RoleColumn,
                       enumKeyItem(roleEnum, QString::fromLatin1(roleEnum.valueToKey(role)),
                                   kPlainTf));
        const auto setColorItem = [table, row, role, &palette](int column,
                                                              QPalette::ColorGroup group) {
            const QColor color = palette.color(group, role);
            QTableWidgetItem *item = colorValueItem(color);
            item->setData(Qt::DecorationRole, colorPreview(color, table->devicePixelRatio()));
            table->setItem(row, column, item);
        };
        setColorItem(ActiveColumn, QPalette::Active);
        setColorItem(InactiveColumn, QPalette::Inactive);
        setColorItem(DisabledColumn, QPalette::Disabled);
        // The theme gives the active and the inactive group the same color.
        table->setItem(row, DefinitionColumn,
                       definitionItem(paletteColorDefinition(definitions, palette,
                                                             QPalette::Active, role)));
        table->setItem(row, DisabledDefinitionColumn,
                       definitionItem(paletteColorDefinition(definitions, palette,
                                                             QPalette::Disabled, role)));
    }
    return colorTablePage(table, {RoleColumn, DefinitionColumn, DisabledDefinitionColumn},
                          "Filter by role or definition, for example Token_Text");
}

static QWidget *colorsPage(BackgroundChoice *background)
{
    auto pages = new QStackedWidget;
    auto pageButtons = new QButtonGroup(pages);
    QList<QWidget *> tools;
    const auto addPage = [pages, pageButtons, &tools](const QString &name, QWidget *page) {
        auto button = new QToolButton;
        button->setText(name);
        button->setCheckable(true);
        button->setChecked(pages->count() == 0);
        pageButtons->addButton(button, pages->addWidget(page));
        tools.append(button);
    };

    addPage("Color Tokens", colorTokensPage());
    addPage(QString("%1 Theme").arg(Utils::creatorTheme()->displayName()), themeColorsPage());
    addPage("Application Palette", palettePage());

    QObject::connect(pageButtons, &QButtonGroup::idClicked,
                     pages, &QStackedWidget::setCurrentIndex);
    return toolBarPage(tools, pages, background);
}

// Text tokens

// The text on top of its line box.
static QLabel *textTokenSample(StyleHelper::UiElement element, const QString &text)
{
    QLabel *label = textLabel(text, {Theme::Token_Text_On_Accent, element});
    StyleHelper::setBackgroundColor(label, Theme::Token_Accent_Subtle);
    return label;
}

static QString fontDescription(StyleHelper::UiElement element)
{
    const QFont font = StyleHelper::uiFont(element);
    const QFontInfo fontInfo(font);
    QStringList parts{
        QString("%1 px").arg(fontInfo.pixelSize()),
        QString("line height %1 px").arg(StyleHelper::uiFontLineHeight(element)),
        QString::fromLatin1(QMetaEnum::fromType<QFont::Weight>().valueToKey(font.weight())),
        fontInfo.family(),
    };
    if (font.capitalization() == QFont::AllUppercase)
        parts.append("all uppercase");
    return parts.join(", ");
}

static QWidget *textTokensPage(BackgroundChoice *background)
{
    static const struct
    {
        StyleHelper::UiElement element;
        const char *name;
    } elements[] = {
        {StyleHelper::UiElementH1, "H1"},
        {StyleHelper::UiElementH2, "H2"},
        {StyleHelper::UiElementH3, "H3"},
        {StyleHelper::UiElementH4, "H4"},
        {StyleHelper::UiElementH5, "H5"},
        {StyleHelper::UiElementH6, "H6"},
        {StyleHelper::UiElementH6Capital, "H6 Capital"},
        {StyleHelper::UiElementBody1, "Body 1"},
        {StyleHelper::UiElementBody2, "Body 2"},
        {StyleHelper::UiElementButtonMedium, "Button Medium"},
        {StyleHelper::UiElementButtonSmall, "Button Small"},
        {StyleHelper::UiElementLabelMedium, "Label Medium"},
        {StyleHelper::UiElementLabelSmall, "Label Small"},
        {StyleHelper::UiElementCaptionStrong, "Caption Strong"},
        {StyleHelper::UiElementCaption, "Caption"},
        {StyleHelper::UiElementIconStandard, "Icon Standard"},
        {StyleHelper::UiElementIconActive, "Icon Active"},
    };

    auto sampleTextLabel = new QLabel("Sample text");
    sampleTextLabel->setContentsMargins(PaddingHM, 0, GapHS, 0);
    auto sampleText = new QLineEdit;
    sampleText->setText("AaBbCcXxYyZz 0123");
    sampleText->setMaximumWidth(kSampleTextMaxWidth);
    QSizePolicy sampleTextSizePolicy = sampleText->sizePolicy();
    sampleTextSizePolicy.setHorizontalStretch(1);
    sampleText->setSizePolicy(sampleTextSizePolicy);

    using namespace Layouting;
    Grid grid;
    for (const auto &element : elements) {
        QLabel *sample = textTokenSample(element.element, sampleText->text());
        QObject::connect(sampleText, &QLineEdit::textChanged, sample, &QLabel::setText);
        grid.addRow({
            Align(Qt::AlignVCenter, textLabel(QString::fromLatin1(element.name), kNameTf)),
            Align(Qt::AlignLeft | Qt::AlignVCenter, sample),
            Align(Qt::AlignVCenter, textLabel(fontDescription(element.element), kDetailTf)),
        });
    }
    return toolBarPage({sampleTextLabel, sampleText}, gridPage(grid, GapHXl, GapVL), background);
}

// Spacing tokens

enum class SpacingKind { Primitive, PaddingV, PaddingH, GapV, GapH, Radius };

// The token's extent in accent color, next to content.
class SpacingSample final : public QWidget
{
public:
    SpacingSample(SpacingKind kind, int value)
        : m_kind(kind)
        , m_value(value)
    {
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }

    QSize sizeHint() const override
    {
        const int v = m_value;
        const int c = kSpacingContentExtent;
        switch (m_kind) {
        case SpacingKind::Primitive:
            return {v, c};
        case SpacingKind::PaddingV:
            return {c, v + c + v};
        case SpacingKind::PaddingH:
            return {v + c + v, c};
        case SpacingKind::GapV:
            return {c, c + v + c};
        case SpacingKind::GapH:
            return {c + v + c, c};
        case SpacingKind::Radius:
            return {3 * c, 2 * c};
        }
        return {};
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const int v = m_value;
        const int c = kSpacingContentExtent;
        const QColor space = Utils::creatorColor(Theme::Token_Text_Accent);
        const QColor content = Utils::creatorColor(Theme::Token_Foreground_Muted);

        QPainter p(this);
        switch (m_kind) {
        case SpacingKind::Primitive:
            p.fillRect(rect(), space);
            break;
        case SpacingKind::PaddingV:
            p.fillRect(rect(), space);
            p.fillRect(rect().adjusted(0, v, 0, -v), content);
            break;
        case SpacingKind::PaddingH:
            p.fillRect(rect(), space);
            p.fillRect(rect().adjusted(v, 0, -v, 0), content);
            break;
        case SpacingKind::GapV:
            p.fillRect(rect(), content);
            p.fillRect(rect().adjusted(0, c, 0, -c), space);
            break;
        case SpacingKind::GapH:
            p.fillRect(rect(), content);
            p.fillRect(rect().adjusted(c, 0, -c, 0), space);
            break;
        case SpacingKind::Radius:
            StyleHelper::drawCardBg(&p, rect(), content, space, v);
            break;
        }
    }

private:
    const SpacingKind m_kind;
    const int m_value;
};

static QWidget *spacingTokensPage(BackgroundChoice *background)
{
    struct SpacingToken
    {
        const char *name;
        int value;
    };
#define SPACING_TOKEN(token) SpacingToken{#token, token}
    const struct
    {
        const char *title;
        SpacingKind kind;
        QList<SpacingToken> tokens;
    } sections[] = {
        {"Primitives", SpacingKind::Primitive, {
            SPACING_TOKEN(PrimitiveXxs), SPACING_TOKEN(PrimitiveXs), SPACING_TOKEN(PrimitiveS),
            SPACING_TOKEN(PrimitiveM), SPACING_TOKEN(PrimitiveL), SPACING_TOKEN(PrimitiveXl),
            SPACING_TOKEN(PrimitiveXxl)}},
        {"Padding, vertical", SpacingKind::PaddingV, {
            SPACING_TOKEN(PaddingVXxs), SPACING_TOKEN(PaddingVXs), SPACING_TOKEN(PaddingVS),
            SPACING_TOKEN(PaddingVM), SPACING_TOKEN(PaddingVL), SPACING_TOKEN(PaddingVXl),
            SPACING_TOKEN(PaddingVXxl)}},
        {"Padding, horizontal", SpacingKind::PaddingH, {
            SPACING_TOKEN(PaddingHXxs), SPACING_TOKEN(PaddingHXs), SPACING_TOKEN(PaddingHS),
            SPACING_TOKEN(PaddingHM), SPACING_TOKEN(PaddingHL), SPACING_TOKEN(PaddingHXl),
            SPACING_TOKEN(PaddingHXxl)}},
        {"Gap, vertical", SpacingKind::GapV, {
            SPACING_TOKEN(GapVXxs), SPACING_TOKEN(GapVXs), SPACING_TOKEN(GapVS),
            SPACING_TOKEN(GapVM), SPACING_TOKEN(GapVL), SPACING_TOKEN(GapVXl),
            SPACING_TOKEN(GapVXxl)}},
        {"Gap, horizontal", SpacingKind::GapH, {
            SPACING_TOKEN(GapHXxs), SPACING_TOKEN(GapHXs), SPACING_TOKEN(GapHS),
            SPACING_TOKEN(GapHM), SPACING_TOKEN(GapHL), SPACING_TOKEN(GapHXl),
            SPACING_TOKEN(GapHXxl)}},
        {"Radius", SpacingKind::Radius, {
            SPACING_TOKEN(RadiusS), SPACING_TOKEN(RadiusM), SPACING_TOKEN(RadiusL)}},
    };
#undef SPACING_TOKEN

    using namespace Layouting;
    Grid grid;
    for (const auto &section : sections) {
        grid.addRow({Span(3, textLabel(QString::fromLatin1(section.title), kHeadingTf))});
        for (const SpacingToken &token : section.tokens) {
            grid.addRow({
                Align(Qt::AlignVCenter, textLabel(QString::fromLatin1(token.name), kNameTf)),
                Align(Qt::AlignVCenter, textLabel(QString("%1 px").arg(token.value), kDetailTf)),
                Align(Qt::AlignLeft | Qt::AlignVCenter,
                      new SpacingSample(section.kind, token.value)),
            });
        }
    }
    return toolBarPage({}, gridPage(grid, GapHXl, GapVL), background);
}

// Components

/*!
    \class Core::Internal::WidgetStatesTable
    \internal

    Shows screenshots of widgets in the states Normal, Hover, Focus and Disabled, one row
    per specimen. Each screenshot comes from a fresh widget that the specimen creates, which
    works for any QWidget.

    Hover is set up the way QApplication does it when the mouse enters a widget, except that
    QCursor::pos() stays where it is. Focus needs the window to be active, so that column
    is filled in once it is.
*/

class WidgetStatesTable final : public QWidget
{
public:
    struct Specimen
    {
        QString name;
        std::function<QWidget *()> create;
    };

    explicit WidgetStatesTable(const QList<Specimen> &specimens);

protected:
    bool event(QEvent *event) override;

private:
    enum State { Normal, Hover, Focus, Disabled, StateCount };

    struct Cell
    {
        QLabel *screenshot = nullptr;
        QLabel *note = nullptr;
    };

    void scheduleCapture();
    void capture();
    QPixmap grabSpecimen(const Specimen &specimen, State state) const;

    const QList<Specimen> m_specimens;
    QList<std::array<Cell, StateCount>> m_cells;
    QWidget *m_stage = nullptr;
    bool m_upToDate = false;
    bool m_capturePending = false;
};

WidgetStatesTable::WidgetStatesTable(const QList<Specimen> &specimens)
    : m_specimens(specimens)
{
    using namespace Layouting;

    Grid grid;
    grid.addItem(empty);
    const std::array<QString, StateCount> stateNames{"Normal", "Hover", "Focus", "Disabled"};
    for (const QString &stateName : stateNames) {
        auto header = new QLabel(stateName);
        header->setFont(StyleHelper::uiFont(StyleHelper::UiElementH6));
        grid.addItem(header);
    }
    grid.flush();

    const Qt::Alignment cellAlignment = Qt::AlignLeft | Qt::AlignVCenter;
    for (const Specimen &specimen : m_specimens) {
        auto name = new QLabel(specimen.name);
        name->setFont(StyleHelper::uiFont(StyleHelper::UiElementLabelMedium));
        grid.addItem(Align(cellAlignment, name));

        std::array<Cell, StateCount> cells;
        for (Cell &cell : cells) {
            cell.screenshot = new QLabel;
            cell.note = textLabel({}, kDetailTf);
            grid.addItem(
                Align(cellAlignment, Column{spacing(GapVXs), cell.screenshot, cell.note}));
        }
        m_cells.append(cells);
        grid.flush();
    }

    Column {
        noMargin,
        gridPage(grid, GapHXxl, GapVXl),
    }.attachTo(this);

    // The specimens are visible widgets of the window in here, which focus needs, and the
    // zero size keeps them off the screen.
    m_stage = new QWidget(this);
    m_stage->setGeometry({});
}

bool WidgetStatesTable::event(QEvent *event)
{
    if (event->type() == QEvent::Show || event->type() == QEvent::WindowActivate) {
        if (!m_upToDate)
            scheduleCapture();
    }
    return QWidget::event(event);
}

void WidgetStatesTable::scheduleCapture()
{
    if (m_capturePending)
        return;
    m_capturePending = true;
    // Lets a tab switch finish first, with the focus moves that belong to it.
    QMetaObject::invokeMethod(this, [this] {
        m_capturePending = false;
        if (isVisible())
            capture();
    }, Qt::QueuedConnection);
}

void WidgetStatesTable::capture()
{
    QWidget *window = this->window();
    const bool windowActive = window->isActiveWindow();
    m_upToDate = windowActive;
    const QPointer<QWidget> previousFocus = QApplication::focusWidget();
    const bool keyboardFocusChange = window->testAttribute(Qt::WA_KeyboardFocusChange);

    for (int row = 0; row < m_specimens.size(); ++row) {
        QImage normalImage;
        for (int state = Normal; state < StateCount; ++state) {
            QPixmap pixmap;
            QString note;
            if (state == Focus && !windowActive) {
                note = "Shown when the window is active";
            } else {
                pixmap = grabSpecimen(m_specimens.at(row), State(state));
                const QImage image = pixmap.toImage();
                if (state == Normal) {
                    normalImage = image;
                } else if (pixmap.isNull()) {
                    note = "Not focusable";
                } else if (state == Hover && image == normalImage) {
                    pixmap = {};
                    note = "No hover";
                }
            }
            const Cell &cell = m_cells.at(row).at(state);
            cell.screenshot->setPixmap(pixmap);
            cell.screenshot->setVisible(!pixmap.isNull());
            cell.note->setText(note);
            cell.note->setVisible(!note.isEmpty());
        }
    }

    if (previousFocus)
        previousFocus->setFocus(Qt::OtherFocusReason);
    window->setAttribute(Qt::WA_KeyboardFocusChange, keyboardFocusChange);
}

// Returns a null pixmap for the Focus state of a widget that takes no focus.
QPixmap WidgetStatesTable::grabSpecimen(const Specimen &specimen, State state) const
{
    const std::unique_ptr<QWidget> widget(specimen.create());
    QTC_ASSERT(widget, return {});
    if (state == Focus && widget->focusPolicy() == Qt::NoFocus)
        return {};

    widget->setParent(m_stage);
    if (!widget->testAttribute(Qt::WA_Resized))
        widget->resize(widget->sizeHint().expandedTo(widget->minimumSizeHint()));
    widget->show();

    switch (state) {
    case Hover: {
        widget->setAttribute(Qt::WA_UnderMouse);
        const QPointF localPos = QRectF(widget->rect()).center();
        const QPointF globalPos = widget->mapToGlobal(localPos);
        QEnterEvent enterEvent(localPos, localPos, globalPos);
        QCoreApplication::sendEvent(widget.get(), &enterEvent);
        if (widget->testAttribute(Qt::WA_Hover)) {
            QHoverEvent hoverEvent(QEvent::HoverEnter, localPos, globalPos, QPointF(-1, -1));
            QCoreApplication::sendEvent(widget.get(), &hoverEvent);
        }
        break;
    }
    case Focus:
        widget->setFocus(Qt::TabFocusReason);
        // Styles draw the focus frame of some widgets only for focus from the keyboard.
        window()->setAttribute(Qt::WA_KeyboardFocusChange);
        break;
    case Disabled:
        widget->setEnabled(false);
        break;
    case Normal:
    case StateCount:
        break;
    }

    // Unlike grab(), this leaves out the Window color of the palette, which would fill the
    // corners of a rounded widget, in gray for the disabled one.
    const qreal dpr = widget->devicePixelRatio();
    QPixmap pixmap(widget->size() * dpr);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    widget->render(&pixmap, {}, {}, QWidget::DrawChildren);
    return pixmap;
}

using Specimen = WidgetStatesTable::Specimen;

template<typename Role, typename Create>
static QList<Specimen> perRole(const Create &create)
{
    QList<Specimen> specimens;
    const QMetaEnum roles = QMetaEnum::fromType<Role>();
    for (int i = 0; i < roles.keyCount(); ++i) {
        const auto role = Role(roles.value(i));
        const QString name = QString::fromLatin1(roles.key(i));
        specimens.append({name, [create, role, name] { return create(role, name); }});
    }
    return specimens;
}

constexpr const char *kButtonKinds[] = {"Primary", "Secondary", "Tertiary", "Ghost"};

// The end of the role's name that is one of kButtonKinds, such as Primary in LargePrimary,
// or an empty string for a role such as Tag.
static QString buttonKind(const QString &roleName)
{
    for (const char *kind : kButtonKinds) {
        if (roleName.endsWith(QLatin1StringView(kind)))
            return QString::fromLatin1(kind);
    }
    return {};
}

// The QtcButton roles of the kind. The Primary ones also come with an icon.
static QList<Specimen> buttonSpecimens(const QString &kind)
{
    QList<Specimen> specimens;
    for (const Specimen &roleSpecimen : perRole<QtcButton::Role>(
             [](QtcButton::Role role, const QString &name) {
                 return new QtcButton(name, role);
             })) {
        if (buttonKind(roleSpecimen.name) != kind)
            continue;
        specimens.append(roleSpecimen);
        if (kind == u"Primary") {
            specimens.append({roleSpecimen.name + " with icon", [roleSpecimen] {
                auto button = static_cast<QtcButton *>(roleSpecimen.create());
                button->setThemedPixmap(
                    Icon({{":/utils/images/zoom.png", Theme::Token_Text_On_Accent}}, Icon::Tint));
                return button;
            }});
        }
    }
    return specimens;
}

template<typename Button>
static QList<Specimen> checkableSpecimens()
{
    return {
        {"Unchecked", [] { return new Button("Label"); }},
        {"Checked", [] {
            auto button = new Button("Label");
            button->setChecked(true);
            return button;
        }},
    };
}

static QList<Specimen> badgeSpecimens()
{
    static const struct
    {
        InfoLabelType type;
        const char *name;
    } infoTypes[] = {
        {InfoLabelType::Ok, "Ok"},
        {InfoLabelType::Warning, "Warning"},
        {InfoLabelType::Error, "Error"},
    };
    QList<Specimen> specimens;
    for (const Specimen &roleSpecimen : perRole<QtcBadge::Role>(
             [](QtcBadge::Role role, const QString &) {
                 auto badge = new QtcBadge;
                 badge->setRole(role);
                 badge->setText("12");
                 return badge;
             })) {
        for (const auto &infoType : infoTypes) {
            const QString name = roleSpecimen.name + ", " + QString::fromLatin1(infoType.name);
            specimens.append({name, [roleSpecimen, infoType] {
                auto badge = static_cast<QtcBadge *>(roleSpecimen.create());
                badge->setInfoType(infoType.type);
                return badge;
            }});
        }
    }
    return specimens;
}

template<typename LineEdit>
static QList<Specimen> lineEditSpecimens(const QString &placeholder)
{
    return {
        {"Placeholder", [placeholder] {
            auto lineEdit = new LineEdit;
            lineEdit->setPlaceholderText(placeholder);
            return lineEdit;
        }},
        {"Text", [] {
            auto lineEdit = new LineEdit;
            lineEdit->setText("Text");
            return lineEdit;
        }},
    };
}

static QtcIconButton *iconButton(bool checked)
{
    auto iconButton = new QtcIconButton;
    iconButton->setIcon(Icons::SETTINGS_TOOLBAR.icon());
    iconButton->setCheckable(checked);
    iconButton->setChecked(checked);
    return iconButton;
}

struct TabBarOptions
{
    bool filled = false;
    bool small = false;
    bool closable = false;
};

static QtcTabBar *tabBar(const TabBarOptions &options)
{
    auto tabBar = new QtcTabBar;
    if (options.filled)
        tabBar->setProperty("qtDesignTabBarType", "filled");
    if (options.small)
        tabBar->setProperty("qtDesignSize", "small");
    tabBar->setExpanding(false);
    tabBar->setTabsClosable(options.closable);
    for (const QString &tab : QStringList{"Tab 1", "Tab 2", "Tab 3"})
        tabBar->addTab(tab);
    return tabBar;
}

static QList<Specimen> tabBarSpecimens()
{
    QList<Specimen> specimens;
    for (const bool filled : {false, true}) {
        for (const bool small : {false, true}) {
            for (const bool closable : {false, true}) {
                QString name = filled ? QString("Filled") : QString("Underlined");
                if (small)
                    name += ", small";
                if (closable)
                    name += ", closable";
                specimens.append({name, [filled, small, closable] {
                    return tabBar({.filled = filled, .small = small, .closable = closable});
                }});
            }
        }
    }
    return specimens;
}

static QtcProgressBar *progressBar(int value)
{
    auto progressBar = new QtcProgressBar;
    progressBar->setRange(0, 100);
    progressBar->setValue(value);
    return progressBar;
}

static QWidget *componentsPage(BackgroundChoice *background)
{
    auto componentComboBox = new QComboBox;
    auto tables = new QStackedWidget;
    const auto addPage = [componentComboBox, tables](const QString &name,
                                                     const QList<Specimen> &specimens) {
        componentComboBox->addItem(name);
        tables->addWidget(new WidgetStatesTable(specimens));
    };

    for (const char *kind : kButtonKinds) {
        const QString kindName = QString::fromLatin1(kind);
        addPage("QtcButton, " + kindName, buttonSpecimens(kindName));
    }
    addPage("QtcButton, Other", buttonSpecimens({}));
    addPage("QtcLabel", perRole<QtcLabel::Role>([](QtcLabel::Role role, const QString &name) {
        return new QtcLabel(name, role);
    }));
    addPage("QtcLineEdit", lineEditSpecimens<QtcLineEdit>("Placeholder"));
    addPage("QtcSearchBox", lineEditSpecimens<QtcSearchBox>("Search"));
    addPage("QtcSpinBox", {
        {"Value", [] {
            auto spinBox = new QtcSpinBox;
            spinBox->setRange(-10, 10);
            spinBox->setValue(5);
            return spinBox;
        }},
    });
    addPage("QtcDoubleSpinBox", {
        {"Value", [] {
            auto spinBox = new QtcDoubleSpinBox;
            spinBox->setRange(-1, 1);
            spinBox->setSingleStep(0.1);
            spinBox->setValue(0.5);
            return spinBox;
        }},
    });
    addPage("QtcComboBox", perRole<QtcComboBox::Role>(
        [](QtcComboBox::Role role, const QString &name) {
            auto comboBox = new QtcComboBox(role);
            comboBox->addItem(name);
            return comboBox;
        }));
    QList<Specimen> switchSpecimens = checkableSpecimens<QtcSwitch>();
    switchSpecimens.append({"Left to right", [] {
        auto qtcSwitch = new QtcSwitch("Label");
        qtcSwitch->setLayoutDirection(Qt::LeftToRight);
        return qtcSwitch;
    }});
    addPage("QtcSwitch", switchSpecimens);
    addPage("QtcCheckBox", checkableSpecimens<QtcCheckBox>());
    addPage("QtcRadioButton", checkableSpecimens<QtcRadioButton>());
    addPage("QtcProgressBar", {
        {"0 %", [] { return progressBar(0); }},
        {"40 %", [] { return progressBar(40); }},
        {"100 %", [] { return progressBar(100); }},
    });
    addPage("QtcIconButton", {
        {"Unchecked", [] { return iconButton(false); }},
        {"Checked", [] { return iconButton(true); }},
    });
    QList<Specimen> tabBars = tabBarSpecimens();
    tabBars.append({"Auto-hide close buttons", [] {
        QtcTabBar *closableTabBar = tabBar({.closable = true});
        closableTabBar->setProperty("qtDesignTabBarAutoHideCloseButtons", true);
        return closableTabBar;
    }});
    addPage("QtcTabBar", tabBars);
    addPage("QtcPageIndicator", {
        {"Five pages", [] { return new QtcPageIndicator; }},
    });
    addPage("QtcBadge", badgeSpecimens());
    addPage("QtcIconDisplay", {
        {"Icon", [] {
            auto iconDisplay = new QtcIconDisplay;
            iconDisplay->setIcon(Icons::INFO);
            return iconDisplay;
        }},
    });

    QObject::connect(componentComboBox, &QComboBox::currentIndexChanged,
                     tables, &QStackedWidget::setCurrentIndex);
    componentComboBox->setCurrentText(ICore::settings()->value(kComponentKey).toString());
    QObject::connect(componentComboBox, &QComboBox::currentTextChanged, componentComboBox,
                     [](const QString &text) { ICore::settings()->setValue(kComponentKey, text); });
    return toolBarPage({componentComboBox}, tables, background);
}

class InspectorTabWidget final : public QTabWidget
{
public:
    InspectorTabWidget()
    {
        setTabBar(new QtcTabBar); // Before any other setter.
        setDocumentMode(true);
    }
};

class DesignSystemInspector final : public QDialog
{
public:
    DesignSystemInspector()
        : QDialog(ICore::mainWindow(), Qt::Window)
    {
        setWindowTitle("Design System Inspector");
        setAttribute(Qt::WA_DeleteOnClose);
        connect(ICore::instance(), &ICore::coreAboutToClose, this, &QWidget::close);

        auto background = new BackgroundChoice(this);
        auto tabs = new InspectorTabWidget;
        tabs->addTab(colorsPage(background), "Colors");
        tabs->addTab(textTokensPage(background), "Text Tokens");
        tabs->addTab(spacingTokensPage(background), "Spacing Tokens");
        tabs->addTab(componentsPage(background), "Components");
        const QString tab = ICore::settings()->value(kTabKey).toString();
        for (int index = 0; index < tabs->count(); ++index) {
            if (tabs->tabText(index) == tab)
                tabs->setCurrentIndex(index);
        }
        connect(tabs, &QTabWidget::currentChanged, this, [tabs](int index) {
            ICore::settings()->setValue(kTabKey, tabs->tabText(index));
        });

        using namespace Layouting;
        Column {
            customMargins(0, PaddingVS, 0, 0),
            tabs,
        }.attachTo(this);
        resize(screen()->availableSize() * 2 / 3);
    }
};

void showDesignSystemInspector()
{
    static QPointer<DesignSystemInspector> inspector;
    if (inspector) {
        ICore::raiseWindow(inspector);
        return;
    }
    inspector = new DesignSystemInspector;
    ICore::registerWindow(inspector, Context("Core.DesignSystemInspector"));
    inspector->show();
}

} // namespace Core::Internal
