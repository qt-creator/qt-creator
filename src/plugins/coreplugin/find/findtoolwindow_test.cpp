// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "findtoolwindow_test.h"

#include "findplugin.h"
#include "findtoolwindow.h"
#include "ifindfilter.h"
#include "searchresultwindow.h"
#include "../coreplugintr.h"

#include <utils/fancytextedit.h>

#include <QAbstractItemView>
#include <QCheckBox>
#include <QCompleter>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTest>

namespace Core::Internal {

class RecordingFilter final : public IFindFilter
{
public:
    QString id() const override { return "FindToolWindowTestFilter"; }
    QString displayName() const override { return "Find tool window test"; }
    bool isEnabled() const override { return true; }
    void findAll(const QString &txt, Utils::FindFlags) override { searches << txt; }

    QStringList searches;
};

class ConfigFilter final : public IFindFilter
{
public:
    ConfigFilter(const QString &id, int configHeight)
        : m_id(id)
        , m_configHeight(configHeight)
    {}

    QString id() const override { return m_id; }
    QString displayName() const override { return m_id; }
    bool isEnabled() const override { return true; }
    void findAll(const QString &, Utils::FindFlags) override {}

    QWidget *createConfigWidget() override
    {
        auto widget = new QWidget;
        widget->setFixedHeight(m_configHeight);
        return widget;
    }

private:
    const QString m_id;
    const int m_configHeight;
};

// The page of the Search Results pane that holds the form for a new search, taken out of the
// pane while it exists, so that the test decides its size.
struct NewSearchPage
{
    NewSearchPage()
    {
        pane->removeWidget(area);
        area->setParent(nullptr);
    }

    ~NewSearchPage()
    {
        area->hide();
        form->setFindFilters(filters);
        pane->insertWidget(0, area);
        pane->setCurrentIndex(currentIndex);
    }

    void addFilters(const QList<IFindFilter *> &added) { form->setFindFilters(filters + added); }

    QStackedWidget *const pane = qobject_cast<QStackedWidget *>(
        SearchResultWindow::instance()->outputWidget(nullptr));
    const int currentIndex = pane->currentIndex();
    QScrollArea *const area = qobject_cast<QScrollArea *>(pane->widget(0));
    FindToolWindow *const form = qobject_cast<FindToolWindow *>(area->widget());
    const QList<IFindFilter *> filters = form->findFilters();
};

class FindToolWindowTest final : public QObject
{
    Q_OBJECT

private slots:
    void testReturnStartsOneSearch();
    void testReturnWhileTheHistoryIsShownStartsOneSearch();
    void testReturnPickingACompletionDoesNotSearch();
    void testNewSearchFormFillsTheWidthOfThePane();
    void testNewSearchFormStopsAtItsMaximumWidth();
    void testNewSearchFormScrollsInASmallPane();
    void testNewSearchFormGrowsWhenItsOptionsWrap_data();
    void testNewSearchFormGrowsWhenItsOptionsWrap();
    void testNewSearchFormFollowsTheScope();
};

static void waitForQueuedEvents(QObject *context)
{
    bool reached = false;
    QMetaObject::invokeMethod(context, [&reached] { reached = true; }, Qt::QueuedConnection);
    QTRY_VERIFY(reached);
}

static QPlainTextEdit *inputOf(Utils::FancyTextEdit *edit)
{
    return edit->findChild<QPlainTextEdit *>();
}

void FindToolWindowTest::testReturnStartsOneSearch()
{
    RecordingFilter filter;
    FindToolWindow window;
    window.setFindFilters({&filter});
    auto term = window.findChild<Utils::FancyTextEdit *>();
    QVERIFY(term);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    inputOf(term)->setFocus();
    QTest::keyClicks(inputOf(term), "find-tool-window-test-no-history");

    QTest::keyClick(inputOf(term), Qt::Key_Return);

    waitForQueuedEvents(&window);
    QCOMPARE(filter.searches, QStringList{"find-tool-window-test-no-history"});
}

void FindToolWindowTest::testReturnWhileTheHistoryIsShownStartsOneSearch()
{
    // The search adds its term to the history of the search term, as every search does
    Find::updateFindCompletion("find-tool-window-test-history", Find::findFlags());
    RecordingFilter filter;
    FindToolWindow window;
    window.setFindFilters({&filter});
    auto term = window.findChild<Utils::FancyTextEdit *>();
    auto completer = window.findChild<QCompleter *>();
    QVERIFY(term);
    QVERIFY(completer);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    inputOf(term)->setFocus();
    QTest::keyClicks(inputOf(term), "find-tool-window-test-hi");
    QTRY_VERIFY(completer->popup()->isVisible());

    QTest::keyClick(inputOf(term), Qt::Key_Return); // No entry is picked

    waitForQueuedEvents(&window);
    QCOMPARE(filter.searches, QStringList{"find-tool-window-test-hi"});
}

void FindToolWindowTest::testReturnPickingACompletionDoesNotSearch()
{
    // The search adds its term to the history of the search term, as every search does
    Find::updateFindCompletion("find-tool-window-test-history", Find::findFlags());
    RecordingFilter filter;
    FindToolWindow window;
    window.setFindFilters({&filter});
    auto term = window.findChild<Utils::FancyTextEdit *>();
    auto completer = window.findChild<QCompleter *>();
    QVERIFY(term);
    QVERIFY(completer);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    inputOf(term)->setFocus();
    QTest::keyClicks(inputOf(term), "find-tool-window-test-hi");
    QTRY_VERIFY(completer->popup()->isVisible());
    QTest::keyClick(completer->popup(), Qt::Key_Down);

    QTest::keyClick(completer->popup(), Qt::Key_Return);

    waitForQueuedEvents(&window);
    QCOMPARE(term->text(), "find-tool-window-test-history");
    QCOMPARE(filter.searches.size(), 0); // Picking a completion does not start the search
}

static int ownHeight(QWidget *form)
{
    return form->hasHeightForWidth() ? form->heightForWidth(form->width())
                                     : form->sizeHint().height();
}

void FindToolWindowTest::testNewSearchFormFillsTheWidthOfThePane()
{
    NewSearchPage page;
    page.area->resize(700, 600);
    page.area->show();
    QVERIFY(QTest::qWaitForWindowExposed(page.area));

    QTRY_COMPARE(page.form->width(), page.area->viewport()->width());
    QCOMPARE(page.area->horizontalScrollBar()->maximum(), 0);
    QCOMPARE(page.form->y(), 0);
    // The form keeps its own height instead of spreading its rows over the pane
    QCOMPARE(page.form->height(), ownHeight(page.form));
    // The pane does not ask for the width it was given
    QCOMPARE(page.area->sizeHint(), page.form->sizeHint());
}

void FindToolWindowTest::testNewSearchFormStopsAtItsMaximumWidth()
{
    NewSearchPage page;
    page.area->resize(1400, 600);
    page.area->show();
    QVERIFY(QTest::qWaitForWindowExposed(page.area));

    // The form keeps the width it had before it followed the pane
    QTRY_COMPARE(page.form->width(), page.form->maximumWidth());
    QVERIFY2(page.form->width() < page.area->viewport()->width() - 400,
             "The form spreads over a wide pane");
    QCOMPARE(page.form->pos(), QPoint(0, 0));
    QCOMPARE(page.form->height(), ownHeight(page.form));
    QCOMPARE(page.area->horizontalScrollBar()->maximum(), 0);
}

void FindToolWindowTest::testNewSearchFormScrollsInASmallPane()
{
    NewSearchPage page;
    page.area->resize(200, 50);
    page.area->show();
    QVERIFY(QTest::qWaitForWindowExposed(page.area));

    QTRY_VERIFY(page.area->horizontalScrollBar()->maximum() > 0);
    QVERIFY(page.area->verticalScrollBar()->maximum() > 0);
    QVERIFY(page.form->width() >= page.form->minimumSizeHint().width());
    QVERIFY(page.form->height() >= page.form->minimumSizeHint().height());
}

static QCheckBox *checkBox(QWidget *form, const QString &text)
{
    const QList<QCheckBox *> checkBoxes = form->findChildren<QCheckBox *>();
    for (QCheckBox *checkBox : checkBoxes) {
        if (checkBox->text() == text)
            return checkBox;
    }
    return nullptr;
}

static QRect geometryIn(QWidget *form, QWidget *child)
{
    return QRect(child->mapTo(form, QPoint(0, 0)), child->size());
}

void FindToolWindowTest::testNewSearchFormGrowsWhenItsOptionsWrap_data()
{
    QTest::addColumn<int>("paneHeight");
    QTest::newRow("tall pane") << 1000;
    QTest::newRow("short pane") << 100;
}

void FindToolWindowTest::testNewSearchFormGrowsWhenItsOptionsWrap()
{
    QFETCH(int, paneHeight);
    ConfigFilter scope("FindToolWindowTestScope", 10);
    NewSearchPage page;
    page.addFilters({&scope});
    page.form->setCurrentFilter(&scope);
    QCheckBox *const matchCase = checkBox(page.form, Tr::tr("&Case sensitive"));
    QCheckBox *const regExp = checkBox(page.form, Tr::tr("Use re&gular expressions"));
    QCheckBox *const ignoreBinaryFiles = checkBox(page.form, Tr::tr("Ignore binary files"));
    QVERIFY(matchCase && regExp && ignoreBinaryFiles);
    page.area->resize(page.form->minimumWidth() + 40, paneHeight);
    page.area->show();
    QVERIFY(QTest::qWaitForWindowExposed(page.area));
    QTRY_COMPARE(page.form->width(), page.area->viewport()->width());
    QVERIFY2(regExp->y() > matchCase->y(), "The options do not wrap at this width");

    QTRY_COMPARE(page.form->height(), ownHeight(page.form));
    QVERIFY2(geometryIn(page.form, ignoreBinaryFiles).top()
                 > geometryIn(page.form, regExp).bottom(),
             "The wrapped options overlap the ones below them");
}

void FindToolWindowTest::testNewSearchFormFollowsTheScope()
{
    ConfigFilter small("FindToolWindowTestSmallScope", 10);
    ConfigFilter tall("FindToolWindowTestTallScope", 300);
    NewSearchPage page;
    page.addFilters({&small, &tall});
    page.form->setCurrentFilter(&small);
    page.area->resize(700, 1000);
    page.area->show();
    QVERIFY(QTest::qWaitForWindowExposed(page.area));
    QTRY_COMPARE(page.form->height(), ownHeight(page.form));
    const int smallHeight = page.form->height();

    page.form->setCurrentFilter(&tall);

    QTRY_COMPARE(page.form->height(), smallHeight + 290);

    page.form->setCurrentFilter(&small);

    QTRY_COMPARE(page.form->height(), smallHeight);
    QCOMPARE(page.form->width(), page.area->viewport()->width());
}

QObject *createFindToolWindowTest()
{
    return new FindToolWindowTest;
}

} // namespace Core::Internal

#include "findtoolwindow_test.moc"
