// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <utils/detailswidget.h>
#include <utils/qtdesignwidgets.h>
#include <utils/theme/theme.h>
#include <utils/tooltip/tooltip.h>
#include <utils/widgets.h>

#include <qtdesignstyle/qtdesignstyle.h>
#include <qtdesignstyle/qtdesigntokens.h>

#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QApplication>
#include <QBoxLayout>
#include <QComboBox>
#include <QCommonStyle>
#include <QFile>
#include <QIcon>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMetaEnum>
#include <QPainter>
#include <QPixmap>
#include <QProxyStyle>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <memory>

using namespace Utils;

class SpinBox : public QSpinBox
{
public:
    using QSpinBox::initStyleOption;
};

class DesignSpinBox : public QtcSpinBox
{
public:
    using QtcSpinBox::initStyleOption;
    using QtcSpinBox::lineEdit;
};

class ComboBox : public QComboBox
{
public:
    using QComboBox::initStyleOption;
};

class Menu : public QMenu
{
public:
    using QMenu::initStyleOption;
};

class ScrollBar : public QScrollBar
{
public:
    using QScrollBar::QScrollBar;
    using QScrollBar::initStyleOption;
};

class Slider : public QSlider
{
public:
    using QSlider::QSlider;
    using QSlider::initStyleOption;
};

class TextColorRecorder : public QtDesignStyle
{
public:
    void drawItemText(QPainter *painter, const QRect &rect, int flags, const QPalette &palette,
                      bool enabled, const QString &text,
                      QPalette::ColorRole textRole) const override
    {
        textColors.append(palette.color(textRole));
        QtDesignStyle::drawItemText(painter, rect, flags, palette, enabled, text, textRole);
    }

    mutable QList<QColor> textColors;
};

class TextRectRecorder : public QtDesignStyle
{
public:
    struct Text
    {
        QString text;
        QRect rect;
        // The rect in the coordinates of the widget, after the painter's transform
        QRect widgetRect;
    };

    void drawItemText(QPainter *painter, const QRect &rect, int flags, const QPalette &palette,
                      bool enabled, const QString &text,
                      QPalette::ColorRole textRole) const override
    {
        texts.append({text, rect, painter->transform().mapRect(rect)});
        QtDesignStyle::drawItemText(painter, rect, flags, palette, enabled, text, textRole);
    }

    mutable QList<Text> texts;
};

class TabBar : public QTabBar
{
public:
    using QTabBar::QTabBar;
    using QTabBar::initStyleOption;
    using QTabBar::tabSizeHint;
};

static QImage mirroredLeftToRight(const QImage &image)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    return image.flipped(Qt::Horizontal);
#else
    return image.mirrored(true, false);
#endif
}

// The largest difference of a color channel between the pixels of two images of the same size
static int maxChannelDifference(const QImage &a, const QImage &b)
{
    int result = 0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            const QRgb pa = a.pixel(x, y);
            const QRgb pb = b.pixel(x, y);
            result = std::max({result, qAbs(qRed(pa) - qRed(pb)), qAbs(qGreen(pa) - qGreen(pb)),
                               qAbs(qBlue(pa) - qBlue(pb)), qAbs(qAlpha(pa) - qAlpha(pb))});
        }
    }
    return result;
}

class tst_QtDesignWidgets : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void separatorIsCenteredInTheGap_data();
    void separatorIsCenteredInTheGap();

    void spinBoxSubControls_data();
    void spinBoxSubControls();
    void qtcSpinBoxFitsItsText();
    void comboBoxSubControls_data();
    void comboBoxSubControls();
    void comboBoxPopupIsTranslucent();
    void comboBoxPopupFitsItems();
    void menuIsTranslucent();
    void menuReservesShortcutWidth();
    void creatorToolTipIsTranslucent();
    void widgetToolTipIsOpaque();
    void tabSizeFollowsDesign();
    void tabShapesKeepTheirGaps_data();
    void tabShapesKeepTheirGaps();
    void tabKeepsItsTextColor_data();
    void tabKeepsItsTextColor();
    void tabFitsItsIconAndButtons_data();
    void tabFitsItsIconAndButtons();
    void tabsKeepTheirSizesWhenMoved_data();
    void tabsKeepTheirSizesWhenMoved();
    void filledTabSizeFollowsDesign_data();
    void filledTabSizeFollowsDesign();
    void filledTabButtonsKeepTheirPadding_data();
    void filledTabButtonsKeepTheirPadding();
    void filledTabTextFitsItsShape_data();
    void filledTabTextFitsItsShape();
    void detailsWidgetIsRounded();
    void scrollBarSubControls_data();
    void scrollBarSubControls();
    void sliderHandleFollowsValue_data();
    void sliderHandleFollowsValue();
    void transientScrollBarsFollowSetting();
    void floatingScrollBarIsNotOpaque();
    void transientScrollBarShowsWhileScrolling();
    void loadedTokensAreShared();
    void resolverPicksThemeContexts();
    void tokenReferencesResolve();
    void textStylesAreRead();
    void writtenTokensReadBack();
    void invalidResolverKeepsTokens();
    void invalidTokensAreReported();
    void optionPushButtonOpensMenuOnIndicator_data();
    void optionPushButtonOpensMenuOnIndicator();
    void tabButtonsGetTheOuterStyle();
    void fallbackStyleTakesItsWidgets();
    void itemViewHighlightFollowsSelection();
    void transientScrollBarsReachProxiedWidgets();
    void onlyUnderlinedTabBarsDrawABase_data();
    void onlyUnderlinedTabBarsDrawABase();
    void radioButtonMarkIsHalfTheIndicator();
    void standardIconFollowsLayoutDirection_data();
    void standardIconFollowsLayoutDirection();
    void standardIconColor_data();
    void standardIconColor();
    void standardIconFollowsColorScheme();
    void standardIconPixmapsAreCached();
    void folderIconOpensInOnState_data();
    void folderIconOpensInOnState();

private:
    void resetTokens();

    QTemporaryDir m_dir;
    std::unique_ptr<QtDesignStyle> m_style;
    std::unique_ptr<QStyle> m_reference;
};

// A theme whose every color is red, leaving out the palette colors so that
// the widgets keep the background they are given.
void tst_QtDesignWidgets::initTestCase()
{
    QVERIFY(m_dir.isValid());

    const QString path = m_dir.filePath("red.creatortheme");
    {
        QSettings settings(path, QSettings::IniFormat);
        settings.beginGroup("Colors");
        const QMetaEnum colors = QMetaEnum::fromType<Theme::Color>();
        for (int i = 0; i < colors.keyCount(); ++i) {
            if (i < Theme::PaletteWindow || i > Theme::PaletteAccentDisabled)
                settings.setValue(QLatin1String(colors.key(i)), "ff0000");
        }
        settings.endGroup();
    }

    QSettings settings(path, QSettings::IniFormat);
    auto theme = new Theme("red");
    theme->readSettings(settings);
    setCreatorTheme(theme);

    m_style = std::make_unique<QtDesignStyle>();
    m_reference.reset(QStyleFactory::create("fusion"));
    QVERIFY(m_reference);
}

void tst_QtDesignWidgets::cleanupTestCase()
{
    m_style.reset();
    m_reference.reset();
    setCreatorTheme(nullptr);
}

void tst_QtDesignWidgets::separatorIsCenteredInTheGap_data()
{
    QTest::addColumn<QBoxLayout::Direction>("direction");
    QTest::addColumn<int>("spacing");

    for (const int spacing : {QtcSeparatedItemsWidget::separatorLineWidth(), 3}) {
        QTest::addRow("vertical, spacing %d", spacing) << QBoxLayout::TopToBottom << spacing;
        QTest::addRow("horizontal, spacing %d", spacing) << QBoxLayout::LeftToRight << spacing;
        QTest::addRow("mirrored, spacing %d", spacing) << QBoxLayout::RightToLeft << spacing;
    }
}

void tst_QtDesignWidgets::separatorIsCenteredInTheGap()
{
    QFETCH(QBoxLayout::Direction, direction);
    QFETCH(int, spacing);

    const int itemExtent = 10;

    QtcSeparatedItemsWidget widget;
    widget.setAttribute(Qt::WA_DontShowOnScreen);
    widget.setSeparatorInset(0);
    widget.setAutoFillBackground(true);
    QPalette palette = widget.palette();
    palette.setColor(QPalette::Window, Qt::white);
    widget.setPalette(palette);

    auto layout = new QBoxLayout(direction, &widget);
    layout->setContentsMargins({});
    layout->setSpacing(spacing);
    palette.setColor(QPalette::Window, Qt::blue);
    for (int i = 0; i < 2; ++i) {
        auto item = new QWidget;
        item->setFixedSize(itemExtent, itemExtent);
        item->setAutoFillBackground(true);
        item->setPalette(palette);
        layout->addWidget(item);
    }
    widget.show();

    QImage image(widget.size(), QImage::Format_RGB32);
    widget.render(&image);

    const int gapCenter = itemExtent + spacing / 2;
    const QPoint point = direction == QBoxLayout::TopToBottom
                             ? QPoint(itemExtent / 2, gapCenter)
                             : QPoint(gapCenter, itemExtent / 2);
    QCOMPARE(image.pixelColor(point).rgb(), QColor(Qt::red).rgb());
}

static bool isBefore(const QRect &rect, const QRect &other, Qt::Orientation orientation)
{
    return orientation == Qt::Horizontal ? rect.center().x() < other.center().x()
                                         : rect.center().y() < other.center().y();
}

static bool isAtTrailingEdge(const QRect &rect, const QRect &bounds, Qt::LayoutDirection direction)
{
    return direction == Qt::LeftToRight ? rect.right() == bounds.right()
                                        : rect.left() == bounds.left();
}

void tst_QtDesignWidgets::spinBoxSubControls_data()
{
    QTest::addColumn<Qt::LayoutDirection>("direction");
    QTest::addColumn<bool>("frame");
    QTest::addColumn<bool>("buttons");

    for (const Qt::LayoutDirection direction : {Qt::LeftToRight, Qt::RightToLeft}) {
        const char *dir = direction == Qt::LeftToRight ? "ltr" : "rtl";
        for (const bool frame : {true, false}) {
            for (const bool buttons : {true, false}) {
                QTest::addRow("%s, %s, %s", dir, frame ? "frame" : "no frame",
                              buttons ? "buttons" : "no buttons")
                    << direction << frame << buttons;
            }
        }
    }
}

void tst_QtDesignWidgets::spinBoxSubControls()
{
    QFETCH(Qt::LayoutDirection, direction);
    QFETCH(bool, frame);
    QFETCH(bool, buttons);

    SpinBox spin;
    spin.setStyle(m_style.get());
    spin.setLayoutDirection(direction);
    spin.setFrame(frame);
    spin.setButtonSymbols(buttons ? QAbstractSpinBox::UpDownArrows
                                  : QAbstractSpinBox::NoButtons);
    spin.setRange(0, 99999);
    spin.resize(spin.sizeHint());

    QStyleOptionSpinBox option;
    spin.initStyleOption(&option);
    const auto rect = [&](QStyle::SubControl subControl) {
        return m_style->subControlRect(QStyle::CC_SpinBox, &option, subControl, &spin);
    };
    const auto hit = [&](const QPoint &position) {
        return m_style->hitTestComplexControl(QStyle::CC_SpinBox, &option, position, &spin);
    };

    const QRect edit = rect(QStyle::SC_SpinBoxEditField);
    QVERIFY(option.rect.contains(edit));
    QCOMPARE(hit(edit.center()), QStyle::SC_SpinBoxFrame);
    QVERIFY(edit.width() >= spin.fontMetrics().horizontalAdvance("99999"));

    if (!buttons) {
        QVERIFY(isAtTrailingEdge(edit, option.rect, direction));
        return;
    }

    const QRect up = rect(QStyle::SC_SpinBoxUp);
    const QRect down = rect(QStyle::SC_SpinBoxDown);
    QVERIFY(option.rect.contains(up));
    QVERIFY(option.rect.contains(down));
    QVERIFY(!edit.intersects(up));
    QVERIFY(!edit.intersects(down));
    QCOMPARE(up.bottom() + 1, down.top());
    QVERIFY(isAtTrailingEdge(up, option.rect, direction));
    QVERIFY(isAtTrailingEdge(down, option.rect, direction));
    QCOMPARE(hit(up.center()), QStyle::SC_SpinBoxUp);
    QCOMPARE(hit(down.center()), QStyle::SC_SpinBoxDown);
}

void tst_QtDesignWidgets::qtcSpinBoxFitsItsText()
{
    DesignSpinBox spin;
    spin.setRange(0, 99999);
    spin.resize(spin.sizeHint());

    QStyleOptionSpinBox option;
    spin.initStyleOption(&option);
    const QRect edit = spin.style()->subControlRect(QStyle::CC_SpinBox, &option,
                                                    QStyle::SC_SpinBoxEditField, &spin);
    const QMargins margins = spin.lineEdit()->textMargins();
    QVERIFY(edit.width() - margins.left() - margins.right()
            >= spin.fontMetrics().horizontalAdvance("99999"));
}

void tst_QtDesignWidgets::comboBoxSubControls_data()
{
    QTest::addColumn<Qt::LayoutDirection>("direction");
    QTest::addColumn<bool>("editable");

    for (const Qt::LayoutDirection direction : {Qt::LeftToRight, Qt::RightToLeft}) {
        const char *dir = direction == Qt::LeftToRight ? "ltr" : "rtl";
        QTest::addRow("%s, read-only", dir) << direction << false;
        QTest::addRow("%s, editable", dir) << direction << true;
    }
}

void tst_QtDesignWidgets::comboBoxSubControls()
{
    QFETCH(Qt::LayoutDirection, direction);
    QFETCH(bool, editable);

    const QString longest = "A considerably longer entry";
    ComboBox combo;
    // Narrower than the design font, like the default font on some platforms.
    QFont narrow = combo.font();
    narrow.setPixelSize(6);
    combo.setFont(narrow);
    combo.setStyle(m_style.get());
    combo.setLayoutDirection(direction);
    combo.setEditable(editable);
    combo.setSizeAdjustPolicy(QComboBox::AdjustToContents);
    combo.addItems({"Short", longest});
    combo.resize(combo.sizeHint());

    QStyleOptionComboBox option;
    combo.initStyleOption(&option);
    const auto rect = [&](QStyle::SubControl subControl) {
        return m_style->subControlRect(QStyle::CC_ComboBox, &option, subControl, &combo);
    };

    const QRect edit = rect(QStyle::SC_ComboBoxEditField);
    const QRect arrow = rect(QStyle::SC_ComboBoxArrow);
    QVERIFY(option.rect.contains(edit));
    QVERIFY(option.rect.contains(arrow));
    QVERIFY(!edit.intersects(arrow));
    QCOMPARE(arrow.height(), option.rect.height());
    QVERIFY(isAtTrailingEdge(arrow, option.rect, direction));
    const QFont font = QtDesign::uiFont(QtDesign::UiElementLabelMediumDefault);
    QVERIFY(edit.width() >= QFontMetrics(font).horizontalAdvance(longest));
    QCOMPARE(m_style->hitTestComplexControl(QStyle::CC_ComboBox, &option, arrow.center(),
                                            &combo),
             QStyle::SC_ComboBoxArrow);
}

void tst_QtDesignWidgets::comboBoxPopupIsTranslucent()
{
    QComboBox combo;
    combo.setStyle(m_style.get());
    combo.addItems({"One", "Two"});
    combo.ensurePolished();

    // Translucency only takes effect when set before the window is created.
    const QWidget *popup = combo.view()->window();
    QVERIFY(popup != &combo);
    QVERIFY(!popup->testAttribute(Qt::WA_WState_Created));
    QVERIFY(popup->testAttribute(Qt::WA_TranslucentBackground));
    QVERIFY(popup->windowFlags().testFlag(Qt::FramelessWindowHint));
    QCOMPARE(popup->windowType(), Qt::Popup);
}

void tst_QtDesignWidgets::comboBoxPopupFitsItems()
{
    ComboBox combo;
    combo.setStyle(m_style.get());
    combo.addItems({"Debug", "Release", "A considerably longer entry"});
    // Child widgets do not inherit a widget style.
    combo.view()->window()->setStyle(m_style.get());
    combo.view()->setStyle(m_style.get());
    combo.resize(combo.sizeHint());
    combo.show();
    QVERIFY(QTest::qWaitForWindowExposed(&combo));
    combo.showPopup();
    QAbstractItemView *view = combo.view();
    QTRY_VERIFY(view->isVisible());
    const int needed = view->sizeHintForColumn(0);
    const int available = view->viewport()->width();
    combo.hidePopup();
    QVERIFY2(available >= needed, qPrintable(QString("%1 < %2").arg(available).arg(needed)));
}

void tst_QtDesignWidgets::menuIsTranslucent()
{
    QMenu menu;
    menu.setStyle(m_style.get());
    menu.addAction("Action");
    menu.ensurePolished();

    QVERIFY(!menu.testAttribute(Qt::WA_WState_Created));
    QVERIFY(menu.testAttribute(Qt::WA_TranslucentBackground));
    QVERIFY(menu.windowFlags().testFlag(Qt::FramelessWindowHint));
    QCOMPARE(menu.windowType(), Qt::Popup);
}

void tst_QtDesignWidgets::menuReservesShortcutWidth()
{
    Menu menu;
    // Narrower than the design font, like the default font on some platforms.
    QFont narrow = menu.font();
    narrow.setPixelSize(6);
    menu.setFont(narrow);
    menu.setStyle(m_style.get());
    QAction *action = menu.addAction("&New File...");
    action->setShortcut(QKeySequence("Ctrl+Shift+Alt+N"));
    menu.ensurePolished();
    QVERIFY(menu.actionGeometry(action).isValid());

    QStyleOptionMenuItem option;
    menu.initStyleOption(&option, action);
    const int tabIndex = option.text.indexOf('\t');
    QVERIFY(tabIndex >= 0);
    const QFont font = QtDesign::uiFont(QtDesign::UiElementLabelMediumDefault);
    QVERIFY(option.reservedShortcutWidth
            >= QFontMetrics(font).horizontalAdvance(option.text.mid(tabIndex + 1)));
}

void tst_QtDesignWidgets::creatorToolTipIsTranslucent()
{
    Utils::ToolTip::show(QPoint(), QString("Tip"));
    QWidget *tip = nullptr;
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        // Skips the QRollEffect that animates the tip on some platforms.
        if (qstrcmp(widget->metaObject()->className(), "QTipLabel") == 0)
            tip = widget;
    }
    QVERIFY(tip);
    tip->setStyle(m_style.get());
    const bool translucent = tip->testAttribute(Qt::WA_TranslucentBackground);
    Utils::ToolTip::hideImmediately();
    QVERIFY(translucent);
}

// A widget tip draws no tip panel, so it keeps the background of its window.
void tst_QtDesignWidgets::widgetToolTipIsOpaque()
{
    auto content = new QLabel("x");
    Utils::ToolTip::show(QPoint(), content);
    QWidget *tip = content->window();
    QCOMPARE(tip->windowType(), Qt::ToolTip);
    tip->setStyle(m_style.get());
    const bool translucent = tip->testAttribute(Qt::WA_TranslucentBackground);
    Utils::ToolTip::hideImmediately();
    QVERIFY(!translucent);
}

void tst_QtDesignWidgets::tabSizeFollowsDesign()
{
    using namespace QtDesign::SpacingTokens;
    TabBar tabBar;
    const int shortTab = tabBar.addTab("A");
    const int longTab = tabBar.addTab("A long tab title");
    // Child widgets do not inherit a widget style. Polishing the tab bar
    // passes it on to the close buttons that exist by then.
    tabBar.setTabsClosable(true);
    tabBar.setStyle(m_style.get());
    tabBar.ensurePolished();
    const int textHeight = qMax(QtDesign::uiFontLineHeight(QtDesign::UiElementH5),
                                tabBar.fontMetrics().height());
    const int tabHeight = PaddingVM + textHeight + PaddingVM;

    const int longTextWidth = tabBar.fontMetrics().size(0, tabBar.tabText(longTab)).width();
    const QWidget *closeButton = tabBar.tabButton(longTab, QTabBar::RightSide);
    if (!closeButton)
        closeButton = tabBar.tabButton(longTab, QTabBar::LeftSide);
    QVERIFY(closeButton);
    QCOMPARE(closeButton->size(), QSize(16, 16));
    QCOMPARE(tabBar.tabSizeHint(longTab),
             QSize(PaddingHL + longTextWidth + GapHXs + 16 + PaddingHL,
                   PaddingVM + qMax(textHeight, 16) + PaddingVM));

    tabBar.setTabsClosable(false);
    QCOMPARE(tabBar.tabSizeHint(shortTab), QSize(QtDesign::SizeTokens::TabMinWidth, tabHeight));
    QCOMPARE(tabBar.tabSizeHint(longTab), QSize(PaddingHL + longTextWidth + PaddingHL, tabHeight));
}

void tst_QtDesignWidgets::tabShapesKeepTheirGaps_data()
{
    QTest::addColumn<bool>("filled");
    QTest::addColumn<Qt::LayoutDirection>("direction");
    QTest::addColumn<int>("count");
    QTest::addColumn<int>("index");

    for (const bool filled : {false, true}) {
        const char *type = filled ? "filled" : "underlined";
        for (const Qt::LayoutDirection direction : {Qt::LeftToRight, Qt::RightToLeft}) {
            const char *dir = direction == Qt::LeftToRight ? "ltr" : "rtl";
            QTest::addRow("%s, %s, first", type, dir) << filled << direction << 3 << 0;
            QTest::addRow("%s, %s, middle", type, dir) << filled << direction << 3 << 1;
            QTest::addRow("%s, %s, last", type, dir) << filled << direction << 3 << 2;
            QTest::addRow("%s, %s, lone", type, dir) << filled << direction << 1 << 0;
        }
    }
}

// The underline of a tab reaches the ends of the tab bar and keeps a gap to the underlines of
// the tabs next to it. The filled shape of a tab leaves the gap after the tab.
void tst_QtDesignWidgets::tabShapesKeepTheirGaps()
{
    using namespace QtDesign::SpacingTokens;
    QFETCH(bool, filled);
    QFETCH(Qt::LayoutDirection, direction);
    QFETCH(int, count);
    QFETCH(int, index);

    TabBar tabBar;
    tabBar.setLayoutDirection(direction);
    if (filled)
        tabBar.setProperty("qtDesignTabBarType", "filled");
    tabBar.setExpanding(false);
    for (int i = 1; i <= count; ++i)
        tabBar.addTab(QString("Tab %1").arg(i));
    tabBar.setStyle(m_style.get());
    tabBar.ensurePolished();
    tabBar.resize(tabBar.sizeHint());

    QRect tabs;
    for (int i = 0; i < count; ++i)
        tabs |= tabBar.tabRect(i);
    QStyleOptionTab option;
    tabBar.initStyleOption(&option, index);
    option.state |= QStyle::State_Selected;
    option.state &= ~QStyle::State_HasFocus;
    QImage image(tabBar.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        m_style->drawControl(QStyle::CE_TabBarTabShape, &option, &painter, &tabBar);
    }

    // A selected tab draws only its shape: the underline, or the filled background.
    int left = image.width();
    int right = -1;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y).alpha() > 0) {
                left = qMin(left, x);
                right = qMax(right, x);
            }
        }
    }
    const QRect r = option.rect;
    int leftGap = r.left() == tabs.left() ? 0 : PaddingHXxs;
    int rightGap = r.right() == tabs.right() ? 0 : PaddingHXxs;
    if (filled) {
        leftGap = direction == Qt::RightToLeft ? GapHM : 0;
        rightGap = direction == Qt::RightToLeft ? 0 : GapHM;
    }
    QCOMPARE(left, r.left() + leftGap);
    QCOMPARE(right, r.right() - rightGap);
}

void tst_QtDesignWidgets::detailsWidgetIsRounded()
{
    DetailsWidget details;
    details.setStyle(m_style.get());
    details.setSummaryText("Summary");
    details.resize(200, 60);

    QImage image(details.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    details.render(&image, {}, {}, QWidget::DrawChildren);
    QCOMPARE(image.pixelColor(0, 0).alpha(), 0);
    QCOMPARE(image.pixelColor(image.width() / 2, image.height() / 2).alpha(), 255);
}

void tst_QtDesignWidgets::tabKeepsItsTextColor_data()
{
    QTest::addColumn<bool>("filled");

    QTest::newRow("underlined") << false;
    QTest::newRow("filled") << true;
}

void tst_QtDesignWidgets::tabKeepsItsTextColor()
{
    QFETCH(bool, filled);

    TextColorRecorder style;
    TabBar tabBar;
    if (filled)
        tabBar.setProperty("qtDesignTabBarType", "filled");
    tabBar.setStyle(&style);
    tabBar.addTab("Plain");
    tabBar.addTab("Modified");
    tabBar.setTabTextColor(1, Qt::green);
    tabBar.resize(tabBar.sizeHint());
    tabBar.grab();

    QCOMPARE(style.textColors.size(), 2);
    QVERIFY(style.textColors.contains(QColor(Qt::green)));
    QVERIFY(style.textColors.contains(QtDesign::tokenColor(QtDesign::Token::Text_Default)));
}

void tst_QtDesignWidgets::tabFitsItsIconAndButtons_data()
{
    QTest::addColumn<bool>("filled");
    QTest::addColumn<QTabBar::Shape>("shape");
    QTest::addColumn<bool>("withButton");
    QTest::addColumn<int>("contents");

    for (const bool filled : {false, true}) {
        const char *type = filled ? "filled" : "underlined";
        QTest::addRow("%s, north, icon", type) << filled << QTabBar::RoundedNorth << false << 32;
        QTest::addRow("%s, north, button", type) << filled << QTabBar::RoundedNorth << true << 32;
        QTest::addRow("%s, west, icon", type) << filled << QTabBar::RoundedWest << false << 32;
        QTest::addRow("%s, west, button", type) << filled << QTabBar::RoundedWest << true << 40;
    }
}

// A tab grows across to fit an icon or a button that is taller than its text. The icon of a
// vertical tab turns with the text, its buttons do not.
void tst_QtDesignWidgets::tabFitsItsIconAndButtons()
{
    using namespace QtDesign::SpacingTokens;
    QFETCH(bool, filled);
    QFETCH(QTabBar::Shape, shape);
    QFETCH(bool, withButton);
    QFETCH(int, contents);

    const QSize contentSize(40, 32);
    TabBar tabBar;
    tabBar.setShape(shape);
    if (filled)
        tabBar.setProperty("qtDesignTabBarType", "filled");
    tabBar.setProperty("qtDesignSize", "small");
    const int index = tabBar.addTab("Tab");
    if (withButton) {
        auto button = new QWidget;
        button->setFixedSize(contentSize);
        tabBar.setTabButton(index, QTabBar::RightSide, button);
    } else {
        QPixmap pixmap(contentSize);
        pixmap.fill(Qt::black);
        tabBar.setIconSize(contentSize);
        tabBar.setTabIcon(index, QIcon(pixmap));
    }
    tabBar.setStyle(m_style.get());
    tabBar.ensurePolished();

    const QSize size = tabBar.tabSizeHint(index);
    const int across = shape == QTabBar::RoundedWest ? size.width() : size.height();
    QCOMPARE(across, PaddingVXs + contents + PaddingVXs);
}

void tst_QtDesignWidgets::tabsKeepTheirSizesWhenMoved_data()
{
    QTest::addColumn<bool>("filled");
    QTest::addColumn<QTabBar::Shape>("shape");
    QTest::addColumn<Qt::LayoutDirection>("direction");

    for (const bool filled : {false, true}) {
        const char *type = filled ? "filled" : "underlined";
        QTest::addRow("%s, north, ltr", type) << filled << QTabBar::RoundedNorth << Qt::LeftToRight;
        QTest::addRow("%s, north, rtl", type) << filled << QTabBar::RoundedNorth << Qt::RightToLeft;
        QTest::addRow("%s, west", type) << filled << QTabBar::RoundedWest << Qt::LeftToRight;
    }
}

// QTabBar::moveTab() moves the rects of the tabs without laying them out again, and QTabBar
// draws a dragged tab with the position Moving. Neither changes the size of a tab or the room
// for its text.
void tst_QtDesignWidgets::tabsKeepTheirSizesWhenMoved()
{
    QFETCH(bool, filled);
    QFETCH(QTabBar::Shape, shape);
    QFETCH(Qt::LayoutDirection, direction);

    TabBar tabBar;
    tabBar.setShape(shape);
    tabBar.setLayoutDirection(direction);
    if (filled)
        tabBar.setProperty("qtDesignTabBarType", "filled");
    tabBar.setElideMode(Qt::ElideRight);
    tabBar.setExpanding(false);
    for (const QString &text : QStringList{"First", "Second", "Third"})
        tabBar.addTab(text);
    tabBar.setTabsClosable(true);
    tabBar.setStyle(m_style.get());
    tabBar.ensurePolished();
    tabBar.resize(tabBar.sizeHint());
    tabBar.moveTab(2, 0);

    for (int i = 0; i < tabBar.count(); ++i) {
        QCOMPARE(tabBar.tabRect(i).size(), tabBar.tabSizeHint(i));
        QStyleOptionTab option;
        tabBar.initStyleOption(&option, i);
        QCOMPARE(option.text, tabBar.tabText(i));
        const QRect textRect = m_style->subElementRect(QStyle::SE_TabBarTabText, &option, &tabBar);
        option.position = QStyleOptionTab::Moving;
        QCOMPARE(m_style->subElementRect(QStyle::SE_TabBarTabText, &option, &tabBar), textRect);
    }
}

void tst_QtDesignWidgets::filledTabSizeFollowsDesign_data()
{
    QTest::addColumn<bool>("small");

    QTest::newRow("regular") << false;
    QTest::newRow("small") << true;
}

// Filled tabs have the paddings of underlined tabs of the same size. Every tab includes the gap
// after it.
void tst_QtDesignWidgets::filledTabSizeFollowsDesign()
{
    using namespace QtDesign::SpacingTokens;
    QFETCH(bool, small);

    TabBar tabBar;
    tabBar.setProperty("qtDesignTabBarType", "filled");
    if (small)
        tabBar.setProperty("qtDesignSize", "small");
    const int first = tabBar.addTab("First");
    const int last = tabBar.addTab("Last");
    tabBar.setStyle(m_style.get());
    tabBar.ensurePolished();

    const int paddingH = small ? PaddingHM : PaddingHL;
    const int paddingV = small ? PaddingVXs : PaddingVM;
    const int height = paddingV + QtDesign::uiFontLineHeight(QtDesign::UiElementIconStandard)
                       + paddingV;
    const auto textWidth = [&](int index) {
        return tabBar.fontMetrics().size(0, tabBar.tabText(index)).width();
    };
    QCOMPARE(tabBar.tabSizeHint(first),
             QSize(paddingH + textWidth(first) + paddingH + GapHM, height));
    QCOMPARE(tabBar.tabSizeHint(last),
             QSize(paddingH + textWidth(last) + paddingH + GapHM, height));
}

void tst_QtDesignWidgets::filledTabButtonsKeepTheirPadding_data()
{
    QTest::addColumn<Qt::LayoutDirection>("direction");

    QTest::newRow("ltr") << Qt::LeftToRight;
    QTest::newRow("rtl") << Qt::RightToLeft;
}

// The rect of a filled tab includes the gap after it, the filled shape
// does not. The close button keeps the same distance to the edge of the shape
// on every tab.
void tst_QtDesignWidgets::filledTabButtonsKeepTheirPadding()
{
    QFETCH(Qt::LayoutDirection, direction);

    TabBar tabBar;
    tabBar.setLayoutDirection(direction);
    tabBar.setProperty("qtDesignTabBarType", "filled");
    tabBar.addTab("A");
    tabBar.addTab("B");
    tabBar.setTabsClosable(true);
    tabBar.setStyle(m_style.get());
    tabBar.ensurePolished();

    const int last = tabBar.count() - 1;
    QList<int> paddings;
    for (int i = 0; i <= last; ++i) {
        const QWidget *closeButton = tabBar.tabButton(i, QTabBar::RightSide);
        if (!closeButton)
            closeButton = tabBar.tabButton(i, QTabBar::LeftSide);
        QVERIFY(closeButton);
        QRect shape = tabBar.tabRect(i);
        const int gap = QtDesign::SpacingTokens::GapHM;
        if (direction == Qt::LeftToRight)
            shape.setRight(shape.right() - gap);
        else
            shape.setLeft(shape.left() + gap);
        const QRect button = closeButton->geometry();
        paddings.append(direction == Qt::LeftToRight ? shape.right() - button.right()
                                                     : button.left() - shape.left());
    }
    QCOMPARE(paddings.first(), paddings.last());
}

void tst_QtDesignWidgets::filledTabTextFitsItsShape_data()
{
    QTest::addColumn<QTabBar::Shape>("shape");
    QTest::addColumn<Qt::LayoutDirection>("direction");
    QTest::addColumn<bool>("closable");
    QTest::addColumn<bool>("small");

    for (const bool small : {false, true}) {
        for (const bool closable : {false, true}) {
            const QByteArray tabs = QByteArray(closable ? ", closable" : "")
                                    + (small ? ", small" : "");
            const char *t = tabs.constData();
            QTest::addRow("north, ltr%s", t)
                << QTabBar::RoundedNorth << Qt::LeftToRight << closable << small;
            QTest::addRow("north, rtl%s", t)
                << QTabBar::RoundedNorth << Qt::RightToLeft << closable << small;
            QTest::addRow("west%s", t)
                << QTabBar::RoundedWest << Qt::LeftToRight << closable << small;
            QTest::addRow("east%s", t)
                << QTabBar::RoundedEast << Qt::LeftToRight << closable << small;
        }
    }
}

// QTabBar elides the text of a tab to the width of SE_TabBarTabText. The label draws
// the text in a rect of that width in the filled shape, not in the gap: centered, or
// next to the close button.
void tst_QtDesignWidgets::filledTabTextFitsItsShape()
{
    QFETCH(QTabBar::Shape, shape);
    QFETCH(Qt::LayoutDirection, direction);
    QFETCH(bool, closable);
    QFETCH(bool, small);

    TextRectRecorder style;
    TabBar tabBar;
    tabBar.setShape(shape);
    tabBar.setLayoutDirection(direction);
    tabBar.setProperty("qtDesignTabBarType", "filled");
    if (small)
        tabBar.setProperty("qtDesignSize", "small");
    tabBar.addTab("First");
    tabBar.addTab("Second");
    tabBar.setTabsClosable(closable);
    tabBar.setStyle(&style);
    tabBar.ensurePolished();
    tabBar.resize(tabBar.sizeHint());
    tabBar.grab();

    const TextRectRecorder::Text *first = nullptr;
    for (const TextRectRecorder::Text &text : std::as_const(style.texts)) {
        if (text.text == "First")
            first = &text;
    }
    QVERIFY(first);

    QStyleOptionTab option;
    tabBar.initStyleOption(&option, 0);
    const QRect elideRect = style.subElementRect(QStyle::SE_TabBarTabText, &option, &tabBar);
    QCOMPARE(first->rect.width(), elideRect.width());

    const bool vertical = shape == QTabBar::RoundedWest || shape == QTabBar::RoundedEast;
    QRect shapeRect = tabBar.tabRect(0);
    if (vertical)
        shapeRect.setBottom(shapeRect.bottom() - QtDesign::SpacingTokens::GapVM);
    else if (direction == Qt::LeftToRight)
        shapeRect.setRight(shapeRect.right() - QtDesign::SpacingTokens::GapHM);
    else
        shapeRect.setLeft(shapeRect.left() + QtDesign::SpacingTokens::GapHM);
    const auto distanceFromEnd = [&](const QRect &rect) {
        return vertical ? qMin(rect.top() - shapeRect.top(), shapeRect.bottom() - rect.bottom())
                        : qMin(rect.left() - shapeRect.left(), shapeRect.right() - rect.right());
    };
    // The text is in the shape along the tab bar. Across it, QCommonStyle before Qt 6.10.2
    // grows the text rect by PM_TabBarTabVSpace instead of shrinking it.
    QCOMPARE_GE(distanceFromEnd(first->widgetRect), 0);
    if (closable) {
        const QWidget *closeButton = tabBar.tabButton(0, QTabBar::RightSide);
        if (!closeButton)
            closeButton = tabBar.tabButton(0, QTabBar::LeftSide);
        QVERIFY(closeButton);
        const QRect buttonRect = closeButton->geometry();
        QVERIFY(shapeRect.contains(buttonRect));
        QVERIFY(!first->widgetRect.intersects(buttonRect));
        // The text is as far from the one end of the shape as the close button from the other.
        QCOMPARE_LE(qAbs(distanceFromEnd(first->widgetRect) - distanceFromEnd(buttonRect)), 1);
    } else {
        const int textCenter = vertical ? first->widgetRect.center().y()
                                        : first->widgetRect.center().x();
        const int shapeCenter = vertical ? shapeRect.center().y() : shapeRect.center().x();
        QCOMPARE_LE(qAbs(textCenter - shapeCenter), 1);
    }
}

void tst_QtDesignWidgets::scrollBarSubControls_data()
{
    QTest::addColumn<Qt::Orientation>("orientation");
    QTest::addColumn<Qt::LayoutDirection>("direction");
    QTest::addColumn<bool>("inverted");

    for (const Qt::Orientation orientation : {Qt::Horizontal, Qt::Vertical}) {
        const char *o = orientation == Qt::Horizontal ? "horizontal" : "vertical";
        for (const Qt::LayoutDirection direction : {Qt::LeftToRight, Qt::RightToLeft}) {
            const char *dir = direction == Qt::LeftToRight ? "ltr" : "rtl";
            QTest::addRow("%s, %s", o, dir) << orientation << direction << false;
            QTest::addRow("%s, %s, inverted", o, dir) << orientation << direction << true;
        }
    }
}

void tst_QtDesignWidgets::scrollBarSubControls()
{
    QFETCH(Qt::Orientation, orientation);
    QFETCH(Qt::LayoutDirection, direction);
    QFETCH(bool, inverted);

    ScrollBar bar(orientation);
    bar.setStyle(m_style.get());
    bar.setLayoutDirection(direction);
    bar.setInvertedAppearance(inverted);
    bar.setRange(0, 100);
    bar.setPageStep(30);
    bar.setValue(50);
    const int extent = m_style->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, &bar);
    bar.resize(orientation == Qt::Horizontal ? QSize(200, extent) : QSize(extent, 200));

    QStyleOptionSlider option;
    bar.initStyleOption(&option);
    const auto rect = [&](const QStyle *style, QStyle::SubControl subControl) {
        return style->subControlRect(QStyle::CC_ScrollBar, &option, subControl, &bar);
    };
    const auto hit = [&](const QPoint &position) {
        return m_style->hitTestComplexControl(QStyle::CC_ScrollBar, &option, position, &bar);
    };

    const QRect groove = rect(m_style.get(), QStyle::SC_ScrollBarGroove);
    const QRect slider = rect(m_style.get(), QStyle::SC_ScrollBarSlider);
    const QRect subPage = rect(m_style.get(), QStyle::SC_ScrollBarSubPage);
    const QRect addPage = rect(m_style.get(), QStyle::SC_ScrollBarAddPage);
    QVERIFY(groove.contains(slider));
    QVERIFY(groove.contains(subPage));
    QVERIFY(groove.contains(addPage));
    QVERIFY(!slider.intersects(subPage));
    QVERIFY(!slider.intersects(addPage));
    QCOMPARE(hit(slider.center()), QStyle::SC_ScrollBarSlider);
    QCOMPARE(hit(subPage.center()), QStyle::SC_ScrollBarSubPage);
    QCOMPARE(hit(addPage.center()), QStyle::SC_ScrollBarAddPage);

    const QRect referenceSlider = rect(m_reference.get(), QStyle::SC_ScrollBarSlider);
    const QRect referenceSubPage = rect(m_reference.get(), QStyle::SC_ScrollBarSubPage);
    QCOMPARE(isBefore(subPage, slider, orientation),
             isBefore(referenceSubPage, referenceSlider, orientation));
}

void tst_QtDesignWidgets::sliderHandleFollowsValue_data()
{
    QTest::addColumn<Qt::Orientation>("orientation");
    QTest::addColumn<Qt::LayoutDirection>("direction");
    QTest::addColumn<bool>("inverted");

    for (const Qt::Orientation orientation : {Qt::Horizontal, Qt::Vertical}) {
        const char *o = orientation == Qt::Horizontal ? "horizontal" : "vertical";
        for (const Qt::LayoutDirection direction : {Qt::LeftToRight, Qt::RightToLeft}) {
            const char *dir = direction == Qt::LeftToRight ? "ltr" : "rtl";
            QTest::addRow("%s, %s", o, dir) << orientation << direction << false;
            QTest::addRow("%s, %s, inverted", o, dir) << orientation << direction << true;
        }
    }
}

void tst_QtDesignWidgets::sliderHandleFollowsValue()
{
    QFETCH(Qt::Orientation, orientation);
    QFETCH(Qt::LayoutDirection, direction);
    QFETCH(bool, inverted);

    Slider slider(orientation);
    slider.setStyle(m_style.get());
    slider.setLayoutDirection(direction);
    slider.setInvertedAppearance(inverted);
    slider.setRange(0, 10);
    slider.resize(orientation == Qt::Horizontal ? QSize(200, slider.sizeHint().height())
                                                : QSize(slider.sizeHint().width(), 200));

    const bool horizontal = orientation == Qt::Horizontal;
    QRect minimumHandle;
    QRect referenceMinimumHandle;
    for (const int value : {0, 3, 10}) {
        slider.setValue(value);
        QStyleOptionSlider option;
        slider.initStyleOption(&option);
        const QRect groove = m_style->subControlRect(QStyle::CC_Slider, &option,
                                                     QStyle::SC_SliderGroove, &slider);
        const QRect handle = m_style->subControlRect(QStyle::CC_Slider, &option,
                                                     QStyle::SC_SliderHandle, &slider);
        QVERIFY(groove.contains(handle));
        QCOMPARE(m_style->hitTestComplexControl(QStyle::CC_Slider, &option, handle.center(),
                                                &slider),
                 QStyle::SC_SliderHandle);

        const int span = m_style->pixelMetric(QStyle::PM_SliderSpaceAvailable, &option, &slider);
        QCOMPARE(span, horizontal ? groove.width() - handle.width()
                                  : groove.height() - handle.height());
        const int position = horizontal ? handle.left() - groove.left()
                                        : handle.top() - groove.top();
        QCOMPARE(QStyle::sliderValueFromPosition(option.minimum, option.maximum, position, span,
                                                 option.upsideDown),
                 value);

        const QRect reference = m_reference->subControlRect(QStyle::CC_Slider, &option,
                                                            QStyle::SC_SliderHandle, &slider);
        if (value == 0) {
            minimumHandle = handle;
            referenceMinimumHandle = reference;
        } else if (value == 10) {
            QCOMPARE(isBefore(minimumHandle, handle, orientation),
                     isBefore(referenceMinimumHandle, reference, orientation));
        }
    }
}

void tst_QtDesignWidgets::transientScrollBarsFollowSetting()
{
    QtDesignStyle style;
    QAbstractScrollArea area;
    QScrollBar *inArea = area.verticalScrollBar();
    QScrollBar standalone;
    const auto isTransient = [&style](const QScrollBar *bar) {
        return style.styleHint(QStyle::SH_ScrollBar_Transient, nullptr, bar) != 0;
    };
    const int extent = style.pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, inArea);

    QVERIFY(!isTransient(inArea));
    QVERIFY(!isTransient(&standalone));
    QCOMPARE(style.pixelMetric(QStyle::PM_ScrollView_ScrollBarOverlap, nullptr, inArea), 0);

    style.setTransientScrollBars(true);
    QVERIFY(isTransient(inArea));
    QVERIFY(!isTransient(&standalone));
    QCOMPARE(style.pixelMetric(QStyle::PM_ScrollView_ScrollBarOverlap, nullptr, inArea), extent);

    style.setTransientScrollBars(false);
    QVERIFY(!isTransient(inArea));
    QCOMPARE(style.pixelMetric(QStyle::PM_ScrollView_ScrollBarOverlap, nullptr, inArea), 0);
}

void tst_QtDesignWidgets::floatingScrollBarIsNotOpaque()
{
    QtDesignStyle style;
    QCommonStyle plain;
    QAbstractScrollArea area;
    QScrollBar *inArea = area.verticalScrollBar();
    QScrollBar standalone;
    // The application style has polished the scroll bar of the area already
    // and has cleared what QScrollBar sets.
    inArea->setAttribute(Qt::WA_OpaquePaintEvent);
    inArea->setStyle(&style);
    standalone.setStyle(&style);
    inArea->ensurePolished();
    standalone.ensurePolished();

    QVERIFY(!inArea->testAttribute(Qt::WA_OpaquePaintEvent));
    QVERIFY(standalone.testAttribute(Qt::WA_OpaquePaintEvent));

    inArea->setStyle(&plain);
    QVERIFY(inArea->testAttribute(Qt::WA_OpaquePaintEvent));
}

void tst_QtDesignWidgets::transientScrollBarShowsWhileScrolling()
{
    QtDesignStyle style;
    style.setTransientScrollBars(true);
    QAbstractScrollArea area;
    QScrollBar *bar = area.verticalScrollBar();
    bar->setStyle(&style);
    bar->setRange(0, 100);
    bar->resize(style.pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, bar), 150);

    const auto isBlank = [bar] {
        QImage image(bar->size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        bar->render(&image, {}, {}, QWidget::DrawChildren);
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                if (image.pixelColor(x, y).alpha() != 0)
                    return false;
            }
        }
        return true;
    };

    QVERIFY(isBlank());
    // Scrolling the area flashes the scroll bar, which can end before the
    // scroll bar gets painted.
    bar->setValue(50);
    QCoreApplication::processEvents();
    QVERIFY(!isBlank());
    QTRY_VERIFY(isBlank());
}

static bool writeFile(const QString &path, const QByteArray &contents)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

static QColor schemeColor(QtDesign::Token token, Qt::ColorScheme scheme)
{
    const Qt::ColorScheme previous = QtDesign::colorSchemeOverride();
    QtDesign::setColorSchemeOverride(scheme);
    const QColor color = QtDesign::tokenColor(token);
    QtDesign::setColorSchemeOverride(previous);
    return color;
}

void tst_QtDesignWidgets::resetTokens()
{
    const QString path = m_dir.filePath("empty.tokens.json");
    QVERIFY(writeFile(path, "{}"));
    QString errorMessage;
    QVERIFY2(QtDesignStyle::loadTokens(path, &errorMessage), qPrintable(errorMessage));
}

void tst_QtDesignWidgets::loadedTokensAreShared()
{
    const QString path = m_dir.filePath("shared.tokens.json");
    QVERIFY(writeFile(path, R"json({
        "spacing": { "$type": "dimension", "M": { "$value": { "value": 20, "unit": "px" } } },
        "size": { "$type": "dimension", "icon": { "$value": { "value": 1.25, "unit": "rem" } } }
    })json"));

    QString errorMessage;
    QVERIFY2(QtDesignStyle::loadTokens(path, &errorMessage), qPrintable(errorMessage));
    const int primitiveM = QtDesign::SpacingTokens::PrimitiveM;
    const int paddingVM = QtDesign::SpacingTokens::PaddingVM;
    const int iconSize = QtDesign::SizeTokens::IconSize;
    resetTokens();

    QCOMPARE(primitiveM, 20);
    QCOMPARE(paddingVM, 20);
    QCOMPARE(iconSize, 20);
    QCOMPARE(QtDesign::SpacingTokens::PrimitiveM, 8);
    QCOMPARE(QtDesign::SizeTokens::IconSize, 16);
}

void tst_QtDesignWidgets::resolverPicksThemeContexts()
{
    QVERIFY(writeFile(m_dir.filePath("dark.tokens.json"), R"json({
        "color": {
            "$type": "color",
            "Text": { "default": { "$value": "{palette.neon.200}" } }
        }
    })json"));
    const QString path = m_dir.filePath("themes.resolver.json");
    QVERIFY(writeFile(path, R"json({
        "$schema": "https://www.designtokens.org/schemas/2025.10/resolver.json",
        "version": "2025.10",
        "sets": {
            "palette": {
                "sources": [ { "palette": { "$type": "color", "neon": {
                    "100": { "$value": { "colorSpace": "srgb", "components": [1, 0, 0] } },
                    "200": { "$value": { "colorSpace": "srgb", "components": [0, 0, 1] } }
                } } } ]
            }
        },
        "modifiers": {
            "theme": {
                "contexts": {
                    "light": [ { "color": { "$type": "color", "Text": {
                        "default": { "$value": "{palette.neon.100}" } } } } ],
                    "dark": [ { "$ref": "dark.tokens.json" } ]
                },
                "default": "light"
            }
        },
        "resolutionOrder": [
            { "$ref": "#/sets/palette" },
            { "$ref": "#/modifiers/theme" },
            { "type": "set", "name": "spacing", "sources": [ { "spacing": {
                "$type": "dimension", "L": { "$value": { "value": 30, "unit": "px" } } } } ] }
        ]
    })json"));

    QString errorMessage;
    QVERIFY2(QtDesignStyle::loadTokens(path, &errorMessage), qPrintable(errorMessage));
    const QColor light = schemeColor(QtDesign::Token::Text_Default, Qt::ColorScheme::Light);
    const QColor dark = schemeColor(QtDesign::Token::Text_Default, Qt::ColorScheme::Dark);
    const int primitiveL = QtDesign::SpacingTokens::PrimitiveL;
    resetTokens();

    QCOMPARE(light, QColor(Qt::red));
    QCOMPARE(dark, QColor(Qt::blue));
    QCOMPARE(primitiveL, 30);
}

void tst_QtDesignWidgets::tokenReferencesResolve()
{
    const QString path = m_dir.filePath("references.tokens.json");
    QVERIFY(writeFile(path, R"json({
        "spacing": { "$type": "dimension",
            "L": { "$value": { "value": 14, "unit": "px" } } },
        "padding": { "$type": "dimension", "horizontal": {
            "M": { "$value": { "value": { "$ref": "#/spacing/L/$value/value" },
                               "unit": "px" } } } },
        "gap": { "$extends": "{padding}" },
        "radius": { "$type": "dimension", "M": { "$ref": "#/spacing/L" } },
        "size": { "$type": "dimension", "icon": { "$value": "{radius.M}" } }
    })json"));

    QString errorMessage;
    QVERIFY2(QtDesignStyle::loadTokens(path, &errorMessage), qPrintable(errorMessage));
    const int paddingHM = QtDesign::SpacingTokens::PaddingHM;
    const int gapHM = QtDesign::SpacingTokens::GapHM;
    const int radiusM = QtDesign::SpacingTokens::RadiusM;
    const int iconSize = QtDesign::SizeTokens::IconSize;
    resetTokens();

    QCOMPARE(paddingHM, 14);
    QCOMPARE(gapHM, 14);
    QCOMPARE(radiusM, 14);
    QCOMPARE(iconSize, 14);
}

void tst_QtDesignWidgets::textStylesAreRead()
{
    const QString path = m_dir.filePath("typography.tokens.json");
    QVERIFY(writeFile(path, R"json({
        "typography": { "$type": "typography", "Section-headings": { "H1": {
            "$value": {
                "fontFamily": "Arial",
                "fontSize": { "value": 20, "unit": "px" },
                "fontWeight": "extra-bold",
                "letterSpacing": { "value": 1, "unit": "px" },
                "lineHeight": 1.25
            },
            "$extensions": { "org.qt-project.qtdesignstyle": { "capitalization": "uppercase" } }
        } } }
    })json"));

    QString errorMessage;
    QVERIFY2(QtDesignStyle::loadTokens(path, &errorMessage), qPrintable(errorMessage));
    const QFont font = QtDesign::uiFont(QtDesign::UiElementH1);
    const QByteArray json = QtDesign::tokensToJson();
    resetTokens();

    QCOMPARE(font.weight(), QFont::ExtraBold);
    QCOMPARE(font.letterSpacing(), 1.0);
    QCOMPARE(font.capitalization(), QFont::AllUppercase);
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    const QJsonObject h1 = root["sets"]["base"]["sources"][0]["typography"]["Section-headings"]
                               ["H1"]["$value"]
                                   .toObject();
    QCOMPARE(h1["fontFamily"].toArray(), QJsonArray{"Arial"});
    QCOMPARE(h1["lineHeight"].toDouble(), 1.25);
    QCOMPARE(h1["fontSize"]["value"].toDouble(), 20.0);
}

void tst_QtDesignWidgets::writtenTokensReadBack()
{
    const QString changed = m_dir.filePath("changed.tokens.json");
    QVERIFY(writeFile(changed, R"json({
        "palette": { "$type": "color", "neon": { "600": {
            "$value": { "colorSpace": "srgb", "components": [0.2, 0.4, 0.6], "alpha": 0.5 } } } },
        "color": { "$type": "color", "Text": { "muted": {
            "$value": { "colorSpace": "hsl", "components": [120, 100, 25] } } } },
        "spacing": { "$type": "dimension", "S": { "$value": { "value": 5, "unit": "px" } } },
        "gap": { "$type": "dimension", "vertical": {
            "XL": { "$value": { "value": 17, "unit": "px" } } } }
    })json"));
    QString errorMessage;
    QVERIFY2(QtDesignStyle::loadTokens(changed, &errorMessage), qPrintable(errorMessage));
    const QByteArray written = QtDesign::tokensToJson();
    const QColor accent = schemeColor(QtDesign::Token::Accent_Default, Qt::ColorScheme::Dark);

    const QString path = m_dir.filePath("written.resolver.json");
    QVERIFY(writeFile(path, written));
    resetTokens();
    QVERIFY(QtDesign::tokensToJson() != written);
    QVERIFY2(QtDesignStyle::loadTokens(path, &errorMessage), qPrintable(errorMessage));
    const QByteArray reread = QtDesign::tokensToJson();
    resetTokens();

    QCOMPARE(reread, written);
    QCOMPARE(accent.rgba(), QColor::fromRgbF(0.2f, 0.4f, 0.6f, 0.5f).rgba());
    QVERIFY(written.contains("\"{palette.neon.600}\""));
    QVERIFY(written.contains("\"{spacing.S}\""));
}

void tst_QtDesignWidgets::invalidResolverKeepsTokens()
{
    const QString path = m_dir.filePath("invalid.resolver.json");
    QVERIFY(writeFile(path, R"json({
        "version": "2025.10",
        "sets": { "base": { "sources": [ { "spacing": { "$type": "dimension",
            "M": { "$value": { "value": 30, "unit": "px" } } } } ] } },
        "modifiers": { "theme": { "contexts": { "light": [], "dark": [] } } },
        "resolutionOrder": [ { "$ref": "#/sets/base" }, { "$ref": "#/modifiers/theme" } ]
    })json"));

    QString errorMessage;
    QVERIFY(!QtDesignStyle::loadTokens(path, &errorMessage));
    QVERIFY(errorMessage.contains("default"));
    QCOMPARE(QtDesign::SpacingTokens::PrimitiveM, 8);
}

void tst_QtDesignWidgets::invalidTokensAreReported()
{
    const QString path = m_dir.filePath("problems.tokens.json");
    QVERIFY(writeFile(path, R"json({
        "spacing": { "$type": "dimension",
            "Huge": { "$value": { "value": 40, "unit": "px" } },
            "M": { "$value": { "value": 12, "unit": "em" } } },
        "radius": { "S": { "$value": { "value": 2, "unit": "px" } } },
        "palette": { "$type": "color", "neon": { "100": {
            "$value": { "colorSpace": "srgb", "components": [0, 0, 0] } } } },
        "size": { "$type": "dimension", "icon": { "$value": "{palette.neon.100}" } },
        "padding": { "x": { "$extends": "{gap}" } },
        "gap": { "$extends": "{padding}" },
        "base": {},
        "frame": { "$extends": "{base}", "inner": { "$extends": "{base}" } }
    })json"));

    QTest::ignoreMessage(QtWarningMsg,
                         QRegularExpression("Unknown token \"spacing\\.Huge\"$"));
    QTest::ignoreMessage(QtWarningMsg,
                         QRegularExpression("Invalid dimension \"spacing\\.M\"$"));
    QTest::ignoreMessage(QtWarningMsg,
                         QRegularExpression("Token \"radius\\.S\" has no type$"));
    QTest::ignoreMessage(QtWarningMsg,
                         QRegularExpression("Token \"size\\.icon\" of type dimension refers to "
                                            "\"palette\\.neon\\.100\" of type color$"));
    QTest::ignoreMessage(QtWarningMsg,
                         QRegularExpression("Group \"gap\\.x\" extends itself$"));
    QTest::ignoreMessage(QtWarningMsg,
                         QRegularExpression("Group \"padding\\.x\\.x\" extends itself$"));
    QTest::failOnWarning(QRegularExpression("\"frame"));
    QString errorMessage;
    QVERIFY2(QtDesignStyle::loadTokens(path, &errorMessage), qPrintable(errorMessage));
    const int primitiveM = QtDesign::SpacingTokens::PrimitiveM;
    resetTokens();

    QCOMPARE(primitiveM, 8);
}

void tst_QtDesignWidgets::optionPushButtonOpensMenuOnIndicator_data()
{
    QTest::addColumn<Qt::LayoutDirection>("direction");

    QTest::newRow("ltr") << Qt::LeftToRight;
    QTest::newRow("rtl") << Qt::RightToLeft;
}

void tst_QtDesignWidgets::optionPushButtonOpensMenuOnIndicator()
{
    QFETCH(Qt::LayoutDirection, direction);

    OptionPushButton button("Run");
    button.setStyle(m_style.get());
    button.setLayoutDirection(direction);
    QMenu menu;
    menu.addAction("Option");
    button.setOptionalMenu(&menu);
    button.resize(button.sizeHint());

    int menuShown = 0;
    connect(&menu, &QMenu::aboutToShow, &menu, [&menu, &menuShown] {
        ++menuShown;
        QMetaObject::invokeMethod(&menu, &QMenu::close, Qt::QueuedConnection);
    });
    QSignalSpy clicked(&button, &QAbstractButton::clicked);

    using namespace QtDesign::SpacingTokens;
    const int arrowWidth = QtDesign::iconSize().width();
    const int arrowRight = button.width() - (PaddingHL + PaddingHXs);
    const int arrowLeft = arrowRight - arrowWidth;
    const auto mirrored = [&](int x) {
        return direction == Qt::LeftToRight ? x : button.width() - 1 - x;
    };
    const int y = button.height() / 2;

    for (const int x : {arrowLeft, arrowLeft + arrowWidth / 2, arrowRight - 1}) {
        const int shownBefore = menuShown;
        QTest::mouseClick(&button, Qt::LeftButton, {}, QPoint(mirrored(x), y));
        QVERIFY2(menuShown == shownBefore + 1, qPrintable(QString("x = %1").arg(x)));
    }
    QCOMPARE(clicked.count(), 0);

    QTest::mouseClick(&button, Qt::LeftButton, {}, QPoint(mirrored(arrowLeft / 2), y));
    QCOMPARE(clicked.count(), 1);
    QCOMPARE(menuShown, 3);
}

// A proxy style around the style, like the Manhattan style of Qt Creator, keeps
// control over the tab buttons.
void tst_QtDesignWidgets::tabButtonsGetTheOuterStyle()
{
    QProxyStyle outer(new QtDesignStyle);
    TabBar tabBar;
    tabBar.addTab("A");
    tabBar.addTab("B");
    tabBar.setTabsClosable(true);
    tabBar.setStyle(&outer);
    tabBar.ensurePolished();

    int buttons = 0;
    for (int i = 0; i < tabBar.count(); ++i) {
        for (const QTabBar::ButtonPosition position : {QTabBar::LeftSide, QTabBar::RightSide}) {
            if (const QWidget *button = tabBar.tabButton(i, position)) {
                ++buttons;
                QCOMPARE(button->style(), &outer);
            }
        }
    }
    QCOMPARE(buttons, 2);
}

void tst_QtDesignWidgets::fallbackStyleTakesItsWidgets()
{
    QtDesignStyle style;
    style.setFallbackStyle(QStyleFactory::create("fusion"), [](const QWidget *widget) {
        return widget->property("panel").toBool();
    });

    ComboBox designCombo;
    ComboBox panelCombo;
    panelCombo.setProperty("panel", true);
    for (ComboBox *combo : {&designCombo, &panelCombo}) {
        combo->addItems({"One", "Two"});
        combo->setStyle(&style);
        combo->ensurePolished();
        combo->resize(150, 30);
    }

    const auto editField = [](const QStyle *style, ComboBox *combo) {
        QStyleOptionComboBox option;
        combo->initStyleOption(&option);
        return style->subControlRect(QStyle::CC_ComboBox, &option,
                                     QStyle::SC_ComboBoxEditField, combo);
    };

    QCOMPARE(editField(&style, &panelCombo), editField(m_reference.get(), &panelCombo));
    QVERIFY(!panelCombo.view()->window()->testAttribute(Qt::WA_TranslucentBackground));

    QVERIFY(editField(&style, &designCombo) != editField(m_reference.get(), &designCombo));
    QVERIFY(designCombo.view()->window()->testAttribute(Qt::WA_TranslucentBackground));
}

void tst_QtDesignWidgets::itemViewHighlightFollowsSelection()
{
    const QColor selectedColor = QtDesign::tokenColor(QtDesign::Token::Foreground_Muted);
    const QColor hoveredColor = QtDesign::tokenColor(QtDesign::Token::Foreground_Subtle);
    QVERIFY(selectedColor != hoveredColor);

    const auto fill = [this](QStyle::State state) {
        QImage image(10, 10, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QStyleOptionViewItem option;
        option.rect = image.rect();
        option.state = QStyle::State_Enabled | state;
        QPainter painter(&image);
        m_style->drawPrimitive(QStyle::PE_PanelItemViewItem, &option, &painter);
        painter.end();
        return image.pixelColor(5, 5);
    };

    QCOMPARE(fill(QStyle::State_Selected), selectedColor);
    QCOMPARE(fill(QStyle::State_Selected | QStyle::State_MouseOver), selectedColor);
    QCOMPARE(fill(QStyle::State_MouseOver), hoveredColor);
}

void tst_QtDesignWidgets::transientScrollBarsReachProxiedWidgets()
{
    auto style = new QtDesignStyle;
    QProxyStyle outer(style);
    QAbstractScrollArea area;
    area.setAttribute(Qt::WA_DontShowOnScreen);
    // Child widgets do not inherit a widget style, and the scroll area takes
    // the hints from its scroll bar.
    area.setStyle(&outer);
    area.verticalScrollBar()->setStyle(&outer);
    area.setFrameShape(QFrame::NoFrame);
    area.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    area.resize(200, 200);
    area.show();
    QVERIFY(area.viewport()->width() < area.width());

    style->setTransientScrollBars(true);
    QCOMPARE(area.viewport()->width(), area.width());

    style->setTransientScrollBars(false);
    QVERIFY(area.viewport()->width() < area.width());
}

void tst_QtDesignWidgets::onlyUnderlinedTabBarsDrawABase_data()
{
    QTest::addColumn<bool>("filled");

    QTest::newRow("underlined") << false;
    QTest::newRow("filled") << true;
}

void tst_QtDesignWidgets::onlyUnderlinedTabBarsDrawABase()
{
    QFETCH(bool, filled);

    QTabBar tabBar;
    if (filled)
        tabBar.setProperty("qtDesignTabBarType", "filled");
    QImage image(20, 10, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QStyleOptionTabBarBase option;
    option.rect = image.rect();
    option.state = QStyle::State_Enabled;
    option.shape = QTabBar::RoundedNorth;
    QPainter painter(&image);
    m_style->drawPrimitive(QStyle::PE_FrameTabBarBase, &option, &painter, &tabBar);
    painter.end();

    const int lastRow = image.height() - 1;
    const QColor base = image.pixelColor(10, lastRow);
    if (filled)
        QCOMPARE(base.alpha(), 0);
    else
        QCOMPARE(base, QtDesign::tokenColor(QtDesign::Token::Stroke_Subtle));
    QCOMPARE(image.pixelColor(10, lastRow - 1).alpha(), 0);
}

// The mark of a checked radio button is 8 of the 16 pixels of the indicator.
void tst_QtDesignWidgets::radioButtonMarkIsHalfTheIndicator()
{
    const int extent = QtDesign::iconSize().width();
    QCOMPARE(extent, 16);
    QImage image(extent, extent, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QStyleOptionButton option;
    option.rect = image.rect();
    option.state = QStyle::State_Enabled | QStyle::State_On;
    QPainter painter(&image);
    m_style->drawPrimitive(QStyle::PE_IndicatorRadioButton, &option, &painter);
    painter.end();

    // The mark has a radius of 4 around (8, 8). The pixels in columns 5 and 10
    // lie inside it. Those in columns 4 and 11 reach beyond it, so their color
    // is mixed with the background.
    const QColor mark = image.pixelColor(8, 8);
    QCOMPARE(image.pixelColor(5, 8), mark);
    QCOMPARE(image.pixelColor(10, 8), mark);
    QVERIFY(image.pixelColor(4, 8) != mark);
    QVERIFY(image.pixelColor(11, 8) != mark);
}

// Like QCommonStyle, the style turns the icons that point to the leading or trailing edge
// around in right-to-left layouts: it either draws another icon, or mirrors the icon.
void tst_QtDesignWidgets::standardIconFollowsLayoutDirection_data()
{
    QTest::addColumn<QStyle::StandardPixmap>("standardIcon");
    // The icon that is drawn in left-to-right layouts like standardIcon in right-to-left ones
    QTest::addColumn<QStyle::StandardPixmap>("leftToRightIcon");
    QTest::addColumn<bool>("mirrored");

    QTest::newRow("back") << QStyle::SP_ArrowBack << QStyle::SP_ArrowForward << false;
    QTest::newRow("forward") << QStyle::SP_ArrowForward << QStyle::SP_ArrowBack << false;
    QTest::newRow("file dialog back")
        << QStyle::SP_FileDialogBack << QStyle::SP_ArrowForward << false;
    QTest::newRow("command link") << QStyle::SP_CommandLink << QStyle::SP_CommandLink << true;
    QTest::newRow("toolbar extension") << QStyle::SP_ToolBarHorizontalExtensionButton
                                       << QStyle::SP_ToolBarHorizontalExtensionButton << true;
}

void tst_QtDesignWidgets::standardIconFollowsLayoutDirection()
{
    QFETCH(QStyle::StandardPixmap, standardIcon);
    QFETCH(QStyle::StandardPixmap, leftToRightIcon);
    QFETCH(bool, mirrored);

    QtDesignStyle style;
    const auto image =
        [&style](QStyle::StandardPixmap standardPixmap, Qt::LayoutDirection direction) {
            QStyleOption option;
            option.direction = direction;
            const QIcon icon = style.standardIcon(standardPixmap, &option);
            return icon.pixmap(icon.availableSizes().value(0), 1.0).toImage();
        };
    const QImage leftToRight = image(standardIcon, Qt::LeftToRight);
    const QImage rightToLeft = image(standardIcon, Qt::RightToLeft);
    const QImage expected = mirrored ? mirroredLeftToRight(image(leftToRightIcon, Qt::LeftToRight))
                                     : image(leftToRightIcon, Qt::LeftToRight);

    QVERIFY(!leftToRight.isNull());
    QCOMPARE(rightToLeft.size(), leftToRight.size());
    QCOMPARE(expected.size(), rightToLeft.size());
    // QPainter rounds the antialiased edges of the mirrored icon slightly differently
    const int tolerance = 1;
    QCOMPARE_GT(maxChannelDifference(rightToLeft, leftToRight), tolerance);
    QCOMPARE_LE(maxChannelDifference(rightToLeft, expected), tolerance);
}

// The color of the most opaque pixel of the image
static QColor mostOpaqueColor(const QImage &image)
{
    QColor result(Qt::transparent);
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor color = image.pixelColor(x, y);
            if (color.alpha() > result.alpha())
                result = color;
        }
    }
    return result;
}

// Large enough for the strokes of the icons to cover whole pixels
static const QSize largeIconSize(64, 64);

void tst_QtDesignWidgets::standardIconColor_data()
{
    using QtDesign::Token;
    using QtDesign::tokenColor;
    QTest::addColumn<QStyle::StandardPixmap>("standardIcon");
    QTest::addColumn<bool>("disabled");
    QTest::addColumn<QColor>("color");

    QTest::newRow("information") << QStyle::SP_MessageBoxInformation << false
                                 << tokenColor(Token::Notification_Neutral_Default);
    QTest::newRow("question") << QStyle::SP_MessageBoxQuestion << false
                              << tokenColor(Token::Notification_Neutral_Default);
    QTest::newRow("file dialog info view") << QStyle::SP_FileDialogInfoView << false
                                           << tokenColor(Token::Notification_Neutral_Default);
    QTest::newRow("warning") << QStyle::SP_MessageBoxWarning << false
                             << tokenColor(Token::Notification_Alert_Default);
    QTest::newRow("critical") << QStyle::SP_MessageBoxCritical << false
                              << tokenColor(Token::Notification_Danger_Default);
    QTest::newRow("file") << QStyle::SP_FileIcon << false << tokenColor(Token::Text_Default);
    QTest::newRow("disabled file") << QStyle::SP_FileIcon << true << tokenColor(Token::Text_Subtle);
    QTest::newRow("disabled warning")
        << QStyle::SP_MessageBoxWarning << true << tokenColor(Token::Text_Subtle);
}

void tst_QtDesignWidgets::standardIconColor()
{
    QFETCH(QStyle::StandardPixmap, standardIcon);
    QFETCH(bool, disabled);
    QFETCH(QColor, color);

    QtDesignStyle style;
    const QIcon icon = style.standardIcon(standardIcon);
    const QImage image
        = icon.pixmap(largeIconSize, 1.0, disabled ? QIcon::Disabled : QIcon::Normal).toImage();
    const QColor actual = mostOpaqueColor(image);
    QCOMPARE(actual.alpha(), 255);
    QCOMPARE(actual.rgb(), color.rgb());
}

// Also an icon that was created before the change
void tst_QtDesignWidgets::standardIconFollowsColorScheme()
{
    const Qt::ColorScheme previousScheme = QtDesign::colorSchemeOverride();
    const auto restoreScheme = qScopeGuard(
        [previousScheme] { QtDesign::setColorSchemeOverride(previousScheme); });
    const auto textColor = [] { return QtDesign::tokenColor(QtDesign::Token::Text_Default); };

    QtDesign::setColorSchemeOverride(Qt::ColorScheme::Light);
    const QColor light = textColor();
    QtDesignStyle style;
    const QIcon icon = style.standardIcon(QStyle::SP_FileIcon);
    QCOMPARE(mostOpaqueColor(icon.pixmap(largeIconSize, 1.0).toImage()).rgb(), light.rgb());

    QtDesign::setColorSchemeOverride(Qt::ColorScheme::Dark);
    const QColor dark = textColor();
    QVERIFY(dark.rgb() != light.rgb());
    QCOMPARE(mostOpaqueColor(icon.pixmap(largeIconSize, 1.0).toImage()).rgb(), dark.rgb());
}

// Item views repaint the same icons on many rows
void tst_QtDesignWidgets::standardIconPixmapsAreCached()
{
    QtDesignStyle style;
    const auto pixmap = [&style](qreal devicePixelRatio) {
        return style.standardIcon(QStyle::SP_FileIcon).pixmap(largeIconSize, devicePixelRatio);
    };
    const QPixmap first = pixmap(1.0);
    QCOMPARE(pixmap(1.0).cacheKey(), first.cacheKey());
    QVERIFY(pixmap(2.0).cacheKey() != first.cacheKey());
}

// Like QCommonStyle, the style gives the folder icons their open icon in the QIcon::On state,
// which item views paint for expanded items.
void tst_QtDesignWidgets::folderIconOpensInOnState_data()
{
    QTest::addColumn<QStyle::StandardPixmap>("standardIcon");
    QTest::addColumn<QStyle::StandardPixmap>("closedIcon");
    QTest::addColumn<QStyle::StandardPixmap>("openIcon");

    QTest::newRow("folder")
        << QStyle::SP_DirIcon << QStyle::SP_DirClosedIcon << QStyle::SP_DirOpenIcon;
    QTest::newRow("folder link")
        << QStyle::SP_DirLinkIcon << QStyle::SP_DirLinkIcon << QStyle::SP_DirLinkOpenIcon;
}

void tst_QtDesignWidgets::folderIconOpensInOnState()
{
    QFETCH(QStyle::StandardPixmap, standardIcon);
    QFETCH(QStyle::StandardPixmap, closedIcon);
    QFETCH(QStyle::StandardPixmap, openIcon);

    QtDesignStyle style;
    const auto image = [&style](QStyle::StandardPixmap standardPixmap, QIcon::State state) {
        return style.standardIcon(standardPixmap)
            .pixmap(largeIconSize, 1.0, QIcon::Normal, state)
            .toImage();
    };
    const QImage closed = image(closedIcon, QIcon::Off);
    const QImage open = image(openIcon, QIcon::Off);
    QVERIFY(!closed.isNull());
    QVERIFY(closed != open);
    QCOMPARE(image(standardIcon, QIcon::Off), closed);
    QCOMPARE(image(standardIcon, QIcon::On), open);
}

QTEST_MAIN(tst_QtDesignWidgets)

#include "tst_qtdesignwidgets.moc"
