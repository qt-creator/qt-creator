// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <utils/detailswidget.h>
#include <utils/qtdesignstyle.h>
#include <utils/qtdesignwidgets.h>
#include <utils/stylehelper.h>
#include <utils/theme/theme.h>
#include <utils/tooltip/tooltip.h>

#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QApplication>
#include <QBoxLayout>
#include <QComboBox>
#include <QCommonStyle>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMetaEnum>
#include <QProxyStyle>
#include <QScrollBar>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>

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

class TabLabelRecorder : public QProxyStyle
{
public:
    TabLabelRecorder() : QProxyStyle(QStyleFactory::create("fusion")) {}

    void drawControl(ControlElement element, const QStyleOption *option, QPainter *painter,
                     const QWidget *widget) const override
    {
        if (element == CE_TabBarTabLabel)
            labelColors.append(option->palette.color(QPalette::WindowText));
        QProxyStyle::drawControl(element, option, painter, widget);
    }

    mutable QList<QColor> labelColors;
};

class TabBar : public QTabBar
{
public:
    using QTabBar::QTabBar;
    using QTabBar::tabSizeHint;
};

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
    void tabKeepsItsTextColor();
    void detailsWidgetIsRounded();
    void scrollBarSubControls_data();
    void scrollBarSubControls();
    void sliderHandleFollowsValue_data();
    void sliderHandleFollowsValue();
    void transientScrollBarsFollowSetting();
    void floatingScrollBarIsNotOpaque();
    void transientScrollBarShowsWhileScrolling();

private:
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

    m_style = std::make_unique<QtDesignStyle>(QStyleFactory::create("fusion"));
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
    const QFont font = StyleHelper::TextFormat{Theme::Token_Text_Default,
                                               StyleHelper::UiElementLabelMedium}.font();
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
    const QFont font = StyleHelper::TextFormat{Theme::Token_Text_Default,
                                               StyleHelper::UiElementLabelMedium}.font();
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
    using namespace Utils::StyleHelper::SpacingTokens;
    TabBar tabBar;
    const int shortTab = tabBar.addTab("A");
    const int longTab = tabBar.addTab("A long tab title");
    // Child widgets do not inherit a widget style. Polishing the tab bar
    // passes it on to the close buttons that exist by then.
    tabBar.setTabsClosable(true);
    tabBar.setStyle(m_style.get());
    tabBar.ensurePolished();
    const int textHeight = qMax(Utils::StyleHelper::uiFontLineHeight(Utils::StyleHelper::UiElementH5),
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
    QCOMPARE(tabBar.tabSizeHint(shortTab), QSize(50, tabHeight));
    QCOMPARE(tabBar.tabSizeHint(longTab), QSize(PaddingHL + longTextWidth + PaddingHL, tabHeight));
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

void tst_QtDesignWidgets::tabKeepsItsTextColor()
{
    const auto recorder = new TabLabelRecorder;
    QtDesignStyle style(recorder);
    TabBar tabBar;
    tabBar.setStyle(&style);
    tabBar.addTab("Plain");
    tabBar.addTab("Modified");
    tabBar.setTabTextColor(1, Qt::green);
    tabBar.resize(tabBar.sizeHint());
    tabBar.grab();

    QCOMPARE(recorder->labelColors.size(), 2);
    QVERIFY(recorder->labelColors.contains(QColor(Qt::green)));
    QVERIFY(recorder->labelColors.contains(creatorColor(Theme::Token_Text_Default)));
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

class TransientBaseStyle : public QProxyStyle
{
public:
    TransientBaseStyle() : QProxyStyle(QStyleFactory::create("fusion")) {}

    int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                  QStyleHintReturn *returnData) const override
    {
        if (hint == SH_ScrollBar_Transient)
            return 1;
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }
};

void tst_QtDesignWidgets::transientScrollBarsFollowSetting()
{
    QtDesignStyle style(new TransientBaseStyle);
    QAbstractScrollArea area;
    QScrollBar *inArea = area.verticalScrollBar();
    QScrollBar standalone;
    const auto isTransient = [&style](const QScrollBar *bar) {
        return style.styleHint(QStyle::SH_ScrollBar_Transient, nullptr, bar) != 0;
    };
    const int extent = style.pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, inArea);

    // By default, the base style decides.
    QVERIFY(isTransient(inArea));
    QVERIFY(!isTransient(&standalone));
    QCOMPARE(style.pixelMetric(QStyle::PM_ScrollView_ScrollBarOverlap, nullptr, inArea), extent);

    style.setTransientScrollBars(false);
    QVERIFY(!isTransient(inArea));
    QCOMPARE(style.pixelMetric(QStyle::PM_ScrollView_ScrollBarOverlap, nullptr, inArea), 0);

    style.setTransientScrollBars(true);
    QVERIFY(isTransient(inArea));
    QVERIFY(!isTransient(&standalone));
}

void tst_QtDesignWidgets::floatingScrollBarIsNotOpaque()
{
    // Unlike Fusion, QCommonStyle keeps scroll bars opaque.
    QtDesignStyle style(new QCommonStyle);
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
    QtDesignStyle style(QStyleFactory::create("fusion"));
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

QTEST_MAIN(tst_QtDesignWidgets)

#include "tst_qtdesignwidgets.moc"
