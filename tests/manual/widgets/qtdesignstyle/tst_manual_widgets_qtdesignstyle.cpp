// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "../common/themeselector.h"

#include <utils/theme/theme.h>
#include <utils/utilsicons.h>

#include <qtdesignstyle/qtdesignstyle.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QGroupBox>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMetaEnum>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>
#include <QTreeWidget>

static QMenu *createMenu(QWidget *parent)
{
    auto menu = new QMenu("&File", parent);
    menu->addAction(Utils::Icons::NEWFILE.icon(), "&New File...")->setShortcut(QKeySequence::New);
    menu->addAction(Utils::Icons::OPENFILE.icon(), "&Open File...")->setShortcut(QKeySequence::Open);
    QMenu *recentFiles = menu->addMenu("Recent &Files");
    recentFiles->addActions({new QAction("File One", recentFiles),
                             new QAction("File Two", recentFiles)});
    menu->addSection("View");
    QAction *checkable = menu->addAction("Show &Sidebar");
    checkable->setCheckable(true);
    checkable->setChecked(true);
    QAction *checkableWithIcon = menu->addAction(Utils::Icons::SETTINGS.icon(), "Show Se&ttings");
    checkableWithIcon->setCheckable(true);
    checkableWithIcon->setChecked(true);
    menu->addAction(Utils::Icons::SAVEFILE.icon(), "&Save File")->setDisabled(true);
    return menu;
}

static QWidget *buttons()
{
    auto widget = new QWidget;
    auto layout = new QVBoxLayout(widget);

    auto row = new QHBoxLayout;
    auto defaultButton = new QPushButton("Default");
    defaultButton->setDefault(true);
    defaultButton->setToolTip("A default QPushButton looks like a primary button.");
    row->addWidget(defaultButton);
    auto pushButton = new QPushButton("Push Button");
    pushButton->setToolTip("A QPushButton looks like a tertiary button.");
    row->addWidget(pushButton);
    auto flatButton = new QPushButton("Flat");
    flatButton->setFlat(true);
    row->addWidget(flatButton);
    auto menuButton = new QPushButton("Menu");
    menuButton->setMenu(createMenu(menuButton));
    row->addWidget(menuButton);
    auto toolButton = new QToolButton;
    toolButton->setIcon(Utils::Icons::SETTINGS.icon());
    toolButton->setCheckable(true);
    toolButton->setAutoRaise(true);
    row->addWidget(toolButton);
    layout->addLayout(row);

    auto checkableRow = new QHBoxLayout;
    auto checkableButton = new QPushButton("Checkable");
    checkableButton->setCheckable(true);
    checkableButton->setChecked(true);
    checkableRow->addWidget(checkableButton);
    auto checkableFlatButton = new QPushButton("Checkable Flat");
    checkableFlatButton->setCheckable(true);
    checkableFlatButton->setChecked(true);
    checkableFlatButton->setFlat(true);
    checkableRow->addWidget(checkableFlatButton);
    auto checkableToolButton = new QToolButton;
    checkableToolButton->setText("Tool");
    checkableToolButton->setCheckable(true);
    checkableToolButton->setChecked(true);
    checkableRow->addWidget(checkableToolButton);
    checkableRow->addStretch();
    layout->addLayout(checkableRow);

    layout->addWidget(new QCheckBox("CheckBox"));
    auto checkedCheckBox = new QCheckBox("CheckBox (checked)");
    checkedCheckBox->setChecked(true);
    layout->addWidget(checkedCheckBox);
    auto partiallyCheckBox = new QCheckBox("CheckBox (partially)");
    partiallyCheckBox->setTristate(true);
    partiallyCheckBox->setCheckState(Qt::PartiallyChecked);
    layout->addWidget(partiallyCheckBox);
    layout->addWidget(new QRadioButton("RadioButton"));
    auto checkedRadioButton = new QRadioButton("RadioButton (checked)");
    checkedRadioButton->setChecked(true);
    layout->addWidget(checkedRadioButton);
    layout->addStretch();
    return widget;
}

static QWidget *inputs()
{
    auto widget = new QWidget;
    auto layout = new QVBoxLayout(widget);

    auto lineEdit = new QLineEdit;
    lineEdit->setPlaceholderText("Placeholder");
    layout->addWidget(lineEdit);

    auto comboBox = new QComboBox;
    comboBox->addItems({"ComboBox", "Foo", "Bar"});
    layout->addWidget(comboBox);
    auto editableComboBox = new QComboBox;
    editableComboBox->addItems({"Editable ComboBox", "Foo", "Bar"});
    editableComboBox->setEditable(true);
    layout->addWidget(editableComboBox);

    layout->addWidget(new QSpinBox);

    auto slider = new QSlider(Qt::Horizontal);
    slider->setValue(50);
    layout->addWidget(slider);

    for (int value : {5, 50, 100}) {
        auto progressBar = new QProgressBar;
        progressBar->setValue(value);
        layout->addWidget(progressBar);
    }
    auto invertedBar = new QProgressBar;
    invertedBar->setValue(30);
    invertedBar->setInvertedAppearance(true);
    layout->addWidget(invertedBar);
    auto busyBar = new QProgressBar;
    busyBar->setRange(0, 0);
    layout->addWidget(busyBar);
    layout->addStretch();
    return widget;
}

static QWidget *views()
{
    auto widget = new QWidget;
    auto layout = new QVBoxLayout(widget);

    auto tree = new QTreeWidget;
    tree->setHeaderHidden(true);
    for (int i = 1; i <= 3; ++i) {
        auto item = new QTreeWidgetItem(tree, {QString("Item %1").arg(i)});
        for (int j = 1; j <= 3; ++j) {
            auto child = new QTreeWidgetItem(item, {QString("Child %1.%2").arg(i).arg(j)});
            child->setFlags(child->flags() | Qt::ItemIsEditable);
        }
    }
    tree->expandItem(tree->topLevelItem(0));
    layout->addWidget(tree);

    auto table = new QTreeWidget;
    table->setRootIsDecorated(false);
    table->setHeaderLabels({"Name", "Description", "Shortcut"});
    table->headerItem()->setIcon(0, Utils::Icons::SETTINGS.icon());
    for (int i = 1; i <= 3; ++i)
        new QTreeWidgetItem(table, {QString("Action %1").arg(i), "Does something", "Ctrl+A"});
    table->setSortingEnabled(true);
    table->sortByColumn(0, Qt::AscendingOrder);
    layout->addWidget(table);

    auto list = new QListWidget;
    list->addItems({"List Item 1", "List Item 2", "List Item 3"});
    auto checkItem = new QListWidgetItem("Checkable List Item", list);
    checkItem->setCheckState(Qt::Checked);
    layout->addWidget(list);

    auto scrollBarRow = new QHBoxLayout;
    auto hScrollBar = new QScrollBar(Qt::Horizontal);
    hScrollBar->setRange(0, 100);
    hScrollBar->setPageStep(30);
    scrollBarRow->addWidget(hScrollBar);
    auto vScrollBar = new QScrollBar(Qt::Vertical);
    vScrollBar->setRange(0, 100);
    vScrollBar->setPageStep(30);
    scrollBarRow->addWidget(vScrollBar);
    auto vSlider = new QSlider(Qt::Vertical);
    vSlider->setValue(20);
    scrollBarRow->addWidget(vSlider);
    layout->addLayout(scrollBarRow);

    auto westTabs = new QTabWidget;
    westTabs->setTabPosition(QTabWidget::West);
    westTabs->addTab(new QWidget, "West 1");
    westTabs->addTab(new QWidget, "West 2");
    layout->addWidget(westTabs);

    for (const bool small : {false, true}) {
        auto filledTabBar = new QTabBar;
        filledTabBar->setProperty("qtDesignTabBarType", "filled");
        if (small)
            filledTabBar->setProperty("qtDesignSize", "small");
        filledTabBar->setExpanding(false);
        for (const QString &page : QStringList{"Page 1", "Page 2", "Page 3"})
            filledTabBar->addTab(page);
        layout->addWidget(filledTabBar);
    }
    return widget;
}

class NativeSizeIconDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        option->decorationSize = option->icon.availableSizes().value(0, option->decorationSize);
    }
};

static QWidget *icons()
{
    auto widget = new QWidget;
    auto layout = new QVBoxLayout(widget);

    auto list = new QListWidget;
    list->setFlow(QListView::TopToBottom);
    list->setWrapping(true);
    list->setResizeMode(QListView::Adjust);
    list->setItemDelegate(new NativeSizeIconDelegate(list));
    const QMetaEnum standardPixmaps = QMetaEnum::fromType<QStyle::StandardPixmap>();
    for (int i = 0; i < standardPixmaps.keyCount(); ++i) {
        const int value = standardPixmaps.value(i);
        if (value == int(QStyle::SP_CustomBase))
            continue;
        const QIcon icon = list->style()->standardIcon(QStyle::StandardPixmap(value), nullptr, list);
        new QListWidgetItem(icon, standardPixmaps.key(i), list);
    }
    layout->addWidget(list);
    return widget;
}

static QWidget *centralWidget()
{
    auto widget = new QWidget;
    auto rootLayout = new QVBoxLayout(widget);
    rootLayout->addWidget(new ManualTest::ThemeSelector);
    auto enabledDisabledLayout = new QHBoxLayout;
    rootLayout->addLayout(enabledDisabledLayout);
    for (bool enabled : {true, false}) {
        auto groupBox = new QGroupBox(enabled ? "Enabled" : "Disabled");
        auto tabWidget = new QTabWidget;
        tabWidget->addTab(buttons(), "Buttons");
        tabWidget->addTab(inputs(), "Inputs");
        tabWidget->addTab(views(), "Views");
        tabWidget->addTab(icons(), "Icons");
        tabWidget->setTabsClosable(true);
        tabWidget->tabBar()->setProperty("qtDesignTabBarAutoHideCloseButtons", true);
        auto groupBoxLayout = new QVBoxLayout(groupBox);
        groupBoxLayout->addWidget(tabWidget);
        groupBox->setEnabled(enabled);
        enabledDisabledLayout->addWidget(groupBox);
    }
    return widget;
}

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    ManualTest::ThemeSelector::setStyleCreator([](const QString &) -> QStyle * {
        QtDesignStyle::setColorScheme(Utils::creatorTheme()->colorScheme());
        return new QtDesignStyle;
    });

    QMainWindow window;
    window.setCentralWidget(centralWidget());
    window.menuBar()->addMenu(createMenu(&window));

    window.resize(QSize());
    window.show();

    return app.exec();
}
