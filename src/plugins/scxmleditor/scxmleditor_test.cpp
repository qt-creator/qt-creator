// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "scxmleditor_test.h"

#include "finalstateitem.h"
#include "scutilsprovider.h"
#include "scxmldocument.h"
#include "scxmltag.h"
#include "stateitem.h"
#include "textitem.h"

#include <QBuffer>
#include <QGraphicsScene>
#include <QTest>
#include <QTextCursor>

using namespace ScxmlEditor::PluginInterface;

namespace ScxmlEditor::Internal {

class ScxmlEditorTest final : public QObject
{
    Q_OBJECT

private slots:
    void testKeepTextContent_data();
    void testKeepTextContent();
    void testImplicitInitial_data();
    void testImplicitInitial();
    void testInitialMarker_data();
    void testInitialMarker();
    void testInitialFinalRename();
    void testClearSelectionOnFocusOut();
    void testKeepSelectionOnWindowSwitch();
};

void ScxmlEditorTest::testKeepTextContent_data()
{
    QTest::addColumn<QByteArray>("element");
    QTest::addColumn<QByteArray>("text");

    QTest::newRow("data") << QByteArray("<datamodel><data id=\"v\">\n    [1,2,3]\n  </data>"
                                        "</datamodel>")
                          << QByteArray("[1,2,3]");
    QTest::newRow("data with comment")
        << QByteArray("<datamodel><data id=\"v\">[1,<!-- two -->2]</data></datamodel>")
        << QByteArray("[1,2]");
    QTest::newRow("content") << QByteArray("<final id=\"f\"><donedata><content>42</content>"
                                           "</donedata></final>")
                             << QByteArray("42");
    QTest::newRow("script") << QByteArray("<script>var x = 1;</script>")
                            << QByteArray("var x = 1;");
}

void ScxmlEditorTest::testKeepTextContent()
{
    QFETCH(QByteArray, element);
    QFETCH(QByteArray, text);

    QByteArray input = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                       "<scxml xmlns=\"http://www.w3.org/2005/07/scxml\" version=\"1.0\">"
                       + element + "</scxml>";
    QBuffer buffer(&input);
    QVERIFY(buffer.open(QIODevice::ReadOnly));

    ScxmlDocument document;
    QVERIFY(document.load(&buffer));

    const QByteArray saved = document.content();
    QVERIFY2(saved.contains(text), saved.constData());
}

void ScxmlEditorTest::testImplicitInitial_data()
{
    QTest::addColumn<QByteArray>("children");
    QTest::addColumn<QString>("initial");

    QTest::newRow("state first") << QByteArray("<state id=\"s\"/><final id=\"f\"/>") << "s";
    QTest::newRow("parallel first") << QByteArray("<parallel id=\"p\"/><state id=\"s\"/>") << "p";
    QTest::newRow("final first") << QByteArray("<final id=\"f\"/><state id=\"s\"/>") << "";
    QTest::newRow("explicit") << QByteArray("<initial><transition target=\"s\"/></initial>"
                                            "<final id=\"f\"/><state id=\"s\"/>")
                              << "";
}

void ScxmlEditorTest::testImplicitInitial()
{
    QFETCH(QByteArray, children);
    QFETCH(QString, initial);

    QByteArray data = "<scxml xmlns=\"http://www.w3.org/2005/07/scxml\" version=\"1.0\">"
                      "<state id=\"outer\">" + children + "</state></scxml>";
    QBuffer buffer(&data);
    QVERIFY(buffer.open(QIODevice::ReadOnly));

    ScxmlDocument document;
    QVERIFY(document.load(&buffer));

    ScxmlTag *outer = document.scxmlRootTag()->child(0);
    QVERIFY(outer);
    QCOMPARE(outer->attribute("id"), QString("outer"));
    QCOMPARE(outer->attribute("initial"), initial);
}

void ScxmlEditorTest::testInitialMarker_data()
{
    QTest::addColumn<QByteArray>("outerAttributes");
    QTest::addColumn<QByteArray>("children");
    QTest::addColumn<bool>("finalIsInitial");

    QTest::newRow("final first")
        << QByteArray() << QByteArray("<final id=\"f\"/><state id=\"s\"/>") << true;
    QTest::newRow("state first")
        << QByteArray() << QByteArray("<state id=\"s\"/><final id=\"f\"/>") << false;
    QTest::newRow("explicit final")
        << QByteArray(" initial=\"f\"") << QByteArray("<state id=\"s\"/><final id=\"f\"/>")
        << true;
}

void ScxmlEditorTest::testInitialMarker()
{
    QFETCH(QByteArray, outerAttributes);
    QFETCH(QByteArray, children);
    QFETCH(bool, finalIsInitial);

    QByteArray data = "<scxml xmlns=\"http://www.w3.org/2005/07/scxml\" version=\"1.0\">"
                      "<state id=\"outer\"" + outerAttributes + ">" + children
                      + "</state></scxml>";
    QBuffer buffer(&data);
    QVERIFY(buffer.open(QIODevice::ReadOnly));

    ScxmlDocument document;
    QVERIFY(document.load(&buffer));

    ScxmlTag *outer = document.scxmlRootTag()->child(0);
    QVERIFY(outer);
    FinalStateItem finalItem;
    StateItem stateItem;
    finalItem.setTag(outer->child("final"));
    stateItem.setTag(outer->child("state"));
    QVERIFY(finalItem.tag());
    QVERIFY(stateItem.tag());

    SCUtilsProvider provider;
    provider.checkInitialState({&finalItem, &stateItem}, outer);

    QCOMPARE(finalItem.isInitial(), finalIsInitial);
    QCOMPARE(stateItem.isInitial(), !finalIsInitial);
}

void ScxmlEditorTest::testInitialFinalRename()
{
    QByteArray data = "<scxml xmlns=\"http://www.w3.org/2005/07/scxml\" version=\"1.0\">"
                      "<state id=\"outer\" initial=\"f\"><state id=\"s\"/><final id=\"f\"/>"
                      "</state></scxml>";
    QBuffer buffer(&data);
    QVERIFY(buffer.open(QIODevice::ReadOnly));

    ScxmlDocument document;
    QVERIFY(document.load(&buffer));

    ScxmlTag *outer = document.scxmlRootTag()->child(0);
    QVERIFY(outer);
    ScxmlTag *finalTag = outer->child("final");
    QVERIFY(finalTag);
    FinalStateItem finalItem;
    finalItem.setTag(finalTag);
    finalItem.updateAttributes();

    finalTag->setAttribute("id", "g");
    finalItem.updateAttributes();

    QCOMPARE(outer->attribute("initial"), QString("g"));
}

void ScxmlEditorTest::testClearSelectionOnFocusOut()
{
    QGraphicsScene scene;
    QEvent activate(QEvent::WindowActivate);
    QCoreApplication::sendEvent(&scene, &activate);

    auto first = new TextItem("first");
    auto second = new TextItem("second");
    scene.addItem(first);
    scene.addItem(second);

    first->setFocus();
    QVERIFY(first->hasFocus());
    QTextCursor cursor = first->textCursor();
    cursor.select(QTextCursor::Document);
    first->setTextCursor(cursor);
    QVERIFY(first->textCursor().hasSelection());

    second->setFocus();
    QVERIFY(second->hasFocus());
    QVERIFY(!first->textCursor().hasSelection());
}

void ScxmlEditorTest::testKeepSelectionOnWindowSwitch()
{
    QGraphicsScene scene;
    QEvent activate(QEvent::WindowActivate);
    QCoreApplication::sendEvent(&scene, &activate);

    auto item = new TextItem("name");
    scene.addItem(item);

    item->setFocus();
    QVERIFY(item->hasFocus());
    QTextCursor cursor = item->textCursor();
    cursor.select(QTextCursor::Document);
    item->setTextCursor(cursor);
    QVERIFY(item->textCursor().hasSelection());

    QFocusEvent focusOut(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
    QCoreApplication::sendEvent(&scene, &focusOut);
    QVERIFY(!item->hasFocus());
    QVERIFY(item->textCursor().hasSelection());

    QFocusEvent focusIn(QEvent::FocusIn, Qt::ActiveWindowFocusReason);
    QCoreApplication::sendEvent(&scene, &focusIn);
    QVERIFY(item->hasFocus());
    QVERIFY(item->textCursor().hasSelection());
}

QObject *createScxmlEditorTest()
{
    return new ScxmlEditorTest;
}

} // ScxmlEditor::Internal

#include "scxmleditor_test.moc"
