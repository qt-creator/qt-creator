// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "../common/themeselector.h"

#include <QApplication>
#include <QLabel>
#include <QPlainTextEdit>
#include <QStackedWidget>
#include <QToolButton>

#include <utils/detachablewidget.h>
#include <utils/layoutbuilder.h>
#include <utils/qtdesignwidgets.h>
#include <utils/utilsicons.h>
#include <utils/widgets.h>

using namespace Utils;

static DetachableWidget *createView()
{
    static int viewNumber = 0;
    const QString title = QString("View %1").arg(++viewNumber);

    auto detachButton = new QToolButton;
    detachButton->setIcon(Icons::POP_OUT_TOOLBAR.icon());

    auto styledBar = new StyledBar;
    auto editor = new QPlainTextEdit(title);

    auto content = new QWidget;
    content->setWindowTitle(title);

    using namespace Layouting;
    Row {
        new QLabel(title),
        st,
        detachButton,
        noMargin, spacing(0),
    }.attachTo(styledBar);

    Column {
        styledBar,
        editor,
        noMargin, spacing(0),
    }.attachTo(content);

    return new DetachableWidget(content, detachButton, "This view is shown in a separate window.");
}

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    auto themeSelector = new ManualTest::ThemeSelector;

    auto views = new QStackedWidget;
    views->addWidget(createView());

    auto replaceButton = new QtcButton("Replace View", QtcButton::MediumSecondary);
    QObject::connect(replaceButton, &QAbstractButton::clicked, views, [views] {
        delete views->currentWidget();
        views->addWidget(createView());
    });

    using namespace Layouting;
    Column {
        themeSelector,
        Row { replaceButton, st },
        views,
    }.show();

    return app.exec();
}
