// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <utils/detachablewidget.h>
#include <utils/qtdesignwidgets.h>
#include <utils/theme/theme.h>

#include <QPointer>
#include <QTest>
#include <QToolButton>
#include <QVBoxLayout>

using namespace Utils;

class tst_DetachableWidget : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void init();
    void cleanup();

    void detachMovesContentIntoWindow();
    void closingWindowBringsContentBack();
    void showHereBringsContentBack();
    void windowOutlivesWidget();

private:
    QPointer<DetachableWidget> m_widget;
    QPointer<QWidget> m_content;
    QPointer<QToolButton> m_button;
};

void tst_DetachableWidget::initTestCase()
{
    setCreatorTheme(new Theme("default"));
}

void tst_DetachableWidget::cleanupTestCase()
{
    setCreatorTheme(nullptr);
}

void tst_DetachableWidget::init()
{
    m_content = new QWidget;
    m_content->setWindowTitle("Device");
    m_button = new QToolButton(m_content);
    (new QVBoxLayout(m_content))->addWidget(m_button);
    m_widget = new DetachableWidget(m_content, m_button, "Shown elsewhere.");
    m_widget->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_widget));
}

void tst_DetachableWidget::cleanup()
{
    if (m_content)
        delete m_content->window();
    delete m_widget;
}

void tst_DetachableWidget::detachMovesContentIntoWindow()
{
    QVERIFY(m_button->isCheckable());
    m_button->click();

    QVERIFY(m_widget->isDetached());
    QWidget *window = m_content->window();
    QVERIFY(window != m_widget->window());
    QVERIFY(window->isWindow());
    QVERIFY(!window->testAttribute(Qt::WA_QuitOnClose));
    QCOMPARE(window->windowTitle(), QString("Device"));
    QVERIFY(m_content->isVisible());
    QVERIFY(m_button->isChecked());
}

void tst_DetachableWidget::closingWindowBringsContentBack()
{
    m_button->click();
    const QPointer<QWidget> window = m_content->window();
    window->close();

    QVERIFY(!m_widget->isDetached());
    QCOMPARE(m_content->parentWidget(), m_widget.data());
    QVERIFY(m_content->isVisible());
    QVERIFY(!m_button->isChecked());
    QTRY_VERIFY(window.isNull());
}

void tst_DetachableWidget::showHereBringsContentBack()
{
    m_button->click();
    const QList<QtcButton *> buttons = m_widget->findChildren<QtcButton *>();
    QCOMPARE(buttons.size(), 1);
    QVERIFY(buttons.first()->isVisible());
    buttons.first()->click();

    QVERIFY(!m_widget->isDetached());
    QCOMPARE(m_content->parentWidget(), m_widget.data());
    QVERIFY(!m_button->isChecked());
}

// A side bar deletes its view when the user picks another view in its place.
void tst_DetachableWidget::windowOutlivesWidget()
{
    m_button->click();
    const QPointer<QWidget> window = m_content->window();
    delete m_widget;

    QVERIFY(m_content);
    QVERIFY(window);
    QVERIFY(window->isVisible());

    m_button->click();
    QTRY_VERIFY(window.isNull());
    QVERIFY(m_content.isNull());
}

QTEST_MAIN(tst_DetachableWidget)

#include "tst_detachablewidget.moc"
