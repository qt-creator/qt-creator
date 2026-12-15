// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <utils/infobar.h>

#include <QLabel>
#include <QToolButton>
#include <QTest>
#include <QVBoxLayout>
#include <QWidget>

#include <memory>

using namespace Utils;

class tst_InfoBar : public QObject
{
    Q_OBJECT

private slots:
    void testRemovedEntryReleasesCallbacks();
    void testCloseButtonRemovesEntry();
    void testHideButtonRemovesEntry();
};

// Removing an entry must release the callbacks the displayed widgets hold without
// relying on the deferred deletion of those widgets, which does not happen during
// shutdown. No events are processed here, so pending deleteLater() calls do not run.
void tst_InfoBar::testRemovedEntryReleasesCallbacks()
{
    QWidget container;
    auto layout = new QVBoxLayout(&container);

    InfoBar infoBar;
    InfoBarDisplay display;
    display.setTarget(layout, 0);
    display.setInfoBar(&infoBar);

    const Id id("Test.Entry");
    std::weak_ptr<int> buttonToken;
    std::weak_ptr<int> cancelToken;
    std::weak_ptr<int> comboToken;
    std::weak_ptr<int> detailsToken;
    {
        auto button = std::make_shared<int>(0);
        auto cancel = std::make_shared<int>(0);
        auto combo = std::make_shared<int>(0);
        auto details = std::make_shared<int>(0);
        buttonToken = button;
        cancelToken = cancel;
        comboToken = combo;
        detailsToken = details;

        InfoBarEntry entry(id, "Text");
        entry.addCustomButton("Button", [button] {});
        entry.setCancelButtonInfo([cancel] {});
        entry.setComboInfo(QStringList{"a", "b"}, [combo](const InfoBarEntry::ComboInfo &) {});
        entry.setDetailsWidgetCreator([details] { return new QLabel("Details"); });
        infoBar.addInfo(entry);
    }
    QVERIFY(!buttonToken.expired());
    QVERIFY(!cancelToken.expired());
    QVERIFY(!comboToken.expired());
    QVERIFY(!detailsToken.expired());

    infoBar.removeInfo(id);

    QVERIFY(buttonToken.expired());
    QVERIFY(cancelToken.expired());
    QVERIFY(comboToken.expired());
    QVERIFY(detailsToken.expired());
}

void tst_InfoBar::testCloseButtonRemovesEntry()
{
    QWidget container;
    auto layout = new QVBoxLayout(&container);

    InfoBar infoBar;
    InfoBarDisplay display;
    display.setTarget(layout, 0);
    display.setInfoBar(&infoBar);

    const Id id("Test.Entry");
    bool cancelled = false;
    InfoBarEntry entry(id, "Text");
    entry.setCancelButtonInfo([&cancelled, &infoBar, id] {
        QVERIFY(infoBar.containsInfo(id));
        cancelled = true;
    });
    infoBar.addInfo(entry);

    auto close = container.findChild<QToolButton *>("infoBarCloseButton." + id.toString());
    QVERIFY(close);
    close->click();
    QVERIFY(cancelled);
    QVERIFY(!infoBar.containsInfo(id));
}

void tst_InfoBar::testHideButtonRemovesEntry()
{
    QWidget container;
    auto layout = new QVBoxLayout(&container);

    InfoBar infoBar;
    InfoBarDisplay display;
    display.setTarget(layout, 0);
    display.setInfoBar(&infoBar);

    const Id id("Test.Entry");
    bool clicked = false;
    InfoBarEntry entry(id, "Text");
    entry.addCustomButton("Button", [&clicked] { clicked = true; }, {},
                          InfoBarEntry::ButtonAction::Hide);
    infoBar.addInfo(entry);

    auto button = container.findChild<QToolButton *>("infoBarButton." + id.toString() + ".0");
    QVERIFY(button);
    button->click();
    QVERIFY(clicked);
    QVERIFY(!infoBar.containsInfo(id));
}

QTEST_MAIN(tst_InfoBar)

#include "tst_infobar.moc"
