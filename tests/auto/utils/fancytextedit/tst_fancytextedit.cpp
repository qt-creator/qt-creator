// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <utils/fancytextedit.h>
#include <utils/hostosinfo.h>

#include <QAbstractItemView>
#include <QAction>
#include <QCompleter>
#include <QDialog>
#include <QFocusFrame>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QStringListModel>
#include <QStyleFactory>
#include <QTest>
#include <QVBoxLayout>

using namespace Utils;

class tst_FancyTextEdit : public QObject
{
    Q_OBJECT

private slots:
    void returnEmitsReturnPressedAndKeepsOneLine();
    void controlReturnInsertsLineBreak();
    void shiftReturnStillReachesItsAction();
    void otherReturnShortcutsStillReachTheirAction();
    void growsWithTheNumberOfLines();
    void stopsGrowingAtMaximumVisibleLines();
    void downOnLastLineOpensCompleter();
    void downOnOtherLinesMovesCursor();
    void completionCanBeMultiLine();
    void returnWhileCompletingEmitsOnce();
    void keysAreNotDroppedAfterReturnOnThePopup();
    void completingEmitsTextChangedOnce();
    void returnOnThePopupDoesNotReachTheDialog();
    void escapeOnThePopupDoesNotTriggerApplicationShortcuts();
    void validationSeesAllLinesAndReportsChanges();
    void showsTheFocusRingAroundTheWholeField();
    void showsNoFocusRingWhenSwitchedOff();
    void showsTheFocusRingWhenItsParentIsLaidOutLater();
    void showsTheFocusInItsFrameWithOtherStyles();
};

// The edit that has the keyboard focus is the one inside the widget.
static QWidget *inputOf(FancyTextEdit &edit)
{
    return edit.focusProxy();
}

static void typeLines(FancyTextEdit &edit, const QStringList &lines)
{
    for (int i = 0; i < lines.size(); ++i) {
        if (i > 0)
            QTest::keyClick(inputOf(edit), Qt::Key_Return, Qt::ControlModifier);
        QTest::keyClicks(inputOf(edit), lines.at(i));
    }
}

void tst_FancyTextEdit::returnEmitsReturnPressedAndKeepsOneLine()
{
    FancyTextEdit edit;
    QSignalSpy returnSpy(&edit, &FancyTextEdit::returnPressed);
    QTest::keyClicks(inputOf(edit), "abc");

    QTest::keyClick(inputOf(edit), Qt::Key_Return);

    QCOMPARE(returnSpy.size(), 1);
    QCOMPARE(edit.text(), "abc");
    QCOMPARE(edit.lineCount(), 1);
}

void tst_FancyTextEdit::controlReturnInsertsLineBreak()
{
    FancyTextEdit edit;
    QSignalSpy returnSpy(&edit, &FancyTextEdit::returnPressed);

    typeLines(edit, {"first", "second"});

    QCOMPARE(edit.text(), "first\nsecond");
    QCOMPARE(edit.lineCount(), 2);
    QCOMPARE(returnSpy.size(), 0);
}

void tst_FancyTextEdit::shiftReturnStillReachesItsAction()
{
    QWidget window;
    auto layout = new QVBoxLayout(&window);
    auto edit = new FancyTextEdit;
    layout->addWidget(edit);
    QAction action;
    action.setShortcut(QKeySequence("Shift+Return"));
    action.setShortcutContext(Qt::WidgetWithChildrenShortcut);
    edit->addAction(&action);
    int triggered = 0;
    connect(&action, &QAction::triggered, &window, [&triggered] { ++triggered; });
    QSignalSpy returnSpy(edit, &FancyTextEdit::returnPressed);

    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    inputOf(*edit)->setFocus();
    QTest::keyClicks(inputOf(*edit), "abc");

    QTest::keyClick(inputOf(*edit), Qt::Key_Return, Qt::ShiftModifier);

    QCOMPARE(triggered, 1);
    QCOMPARE(returnSpy.size(), 0);
    QCOMPARE(edit->text(), "abc");
}

void tst_FancyTextEdit::otherReturnShortcutsStillReachTheirAction()
{
    QWidget window;
    auto layout = new QVBoxLayout(&window);
    auto edit = new FancyTextEdit;
    layout->addWidget(edit);
    QAction action;
    action.setShortcut(QKeySequence("Ctrl+Alt+Return"));
    action.setShortcutContext(Qt::WidgetWithChildrenShortcut);
    edit->addAction(&action);
    int triggered = 0;
    connect(&action, &QAction::triggered, &window, [&triggered] { ++triggered; });

    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    inputOf(*edit)->setFocus();
    QTest::keyClicks(inputOf(*edit), "abc");

    QTest::keyClick(inputOf(*edit), Qt::Key_Return, Qt::ControlModifier | Qt::AltModifier);

    QCOMPARE(triggered, 1);
    QCOMPARE(edit->text(), "abc");
}

void tst_FancyTextEdit::growsWithTheNumberOfLines()
{
    QWidget window;
    auto layout = new QVBoxLayout(&window);
    auto edit = new FancyTextEdit;
    layout->addWidget(edit);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const int oneLine = edit->height();
    QCOMPARE(oneLine, edit->sizeHint().height());

    typeLines(*edit, {"a", "b", "c"});

    const int lineHeight = edit->fontMetrics().lineSpacing();
    QTRY_COMPARE(edit->height(), oneLine + 2 * lineHeight);

    edit->setText("single");
    QTRY_COMPARE(edit->height(), oneLine);
}

void tst_FancyTextEdit::stopsGrowingAtMaximumVisibleLines()
{
    FancyTextEdit edit;
    edit.setMaximumVisibleLines(3);
    typeLines(edit, {"a", "b", "c"});
    const int atMaximum = edit.sizeHint().height();
    edit.setText({});

    typeLines(edit, {"a", "b", "c", "d", "e"});

    QCOMPARE(edit.lineCount(), 5);
    QCOMPARE(edit.sizeHint().height(), atMaximum);
}

static QCompleter *historyCompleter(QObject *parent)
{
    auto completer = new QCompleter(new QStringListModel({"foo", "foo\nbar"}, parent), parent);
    completer->setCompletionMode(QCompleter::PopupCompletion);
    return completer;
}

void tst_FancyTextEdit::downOnLastLineOpensCompleter()
{
    FancyTextEdit edit;
    QCompleter *completer = historyCompleter(&edit);
    edit.setSpecialCompleter(completer);
    edit.show();
    QVERIFY(QTest::qWaitForWindowExposed(&edit));
    edit.setText("foo");
    QVERIFY(!completer->popup()->isVisible());

    QTest::keyClick(inputOf(edit), Qt::Key_Down);

    QVERIFY(completer->popup()->isVisible());
}

void tst_FancyTextEdit::downOnOtherLinesMovesCursor()
{
    FancyTextEdit edit;
    QCompleter *completer = historyCompleter(&edit);
    edit.setSpecialCompleter(completer);
    edit.show();
    QVERIFY(QTest::qWaitForWindowExposed(&edit));
    edit.setText("foo\nbar");
    QTest::keyClick(inputOf(edit), Qt::Key_Home, Qt::ControlModifier);

    QTest::keyClick(inputOf(edit), Qt::Key_Down);

    QVERIFY(!completer->popup()->isVisible());
    auto *input = qobject_cast<QPlainTextEdit *>(inputOf(edit));
    QVERIFY(input);
    QCOMPARE(input->textCursor().blockNumber(), 1);
}

void tst_FancyTextEdit::completionCanBeMultiLine()
{
    FancyTextEdit edit;
    QCompleter *completer = historyCompleter(&edit);
    edit.setSpecialCompleter(completer);
    edit.show();
    QVERIFY(QTest::qWaitForWindowExposed(&edit));
    QSignalSpy returnSpy(&edit, &FancyTextEdit::returnPressed);
    edit.setText("foo\n");
    QTest::keyClick(inputOf(edit), Qt::Key_Down);
    QVERIFY(completer->popup()->isVisible());
    QTest::keyClick(completer->popup(), Qt::Key_Down);

    QTest::keyClick(completer->popup(), Qt::Key_Return);

    QCOMPARE(edit.text(), "foo\nbar");
    QCOMPARE(returnSpy.size(), 1);
}

void tst_FancyTextEdit::returnWhileCompletingEmitsOnce()
{
    FancyTextEdit edit;
    QCompleter *completer = historyCompleter(&edit);
    edit.setSpecialCompleter(completer);
    edit.show();
    QVERIFY(QTest::qWaitForWindowExposed(&edit));
    QSignalSpy returnSpy(&edit, &FancyTextEdit::returnPressed);
    edit.setText("foo");
    QTest::keyClick(inputOf(edit), Qt::Key_Down);
    QVERIFY(completer->popup()->isVisible());

    QTest::keyClick(inputOf(edit), Qt::Key_Return);

    QCOMPARE(returnSpy.size(), 1);
}

void tst_FancyTextEdit::keysAreNotDroppedAfterReturnOnThePopup()
{
    FancyTextEdit edit;
    QCompleter *completer = historyCompleter(&edit);
    edit.setSpecialCompleter(completer);
    edit.show();
    QVERIFY(QTest::qWaitForWindowExposed(&edit));
    edit.setText("foo\n");
    QTest::keyClick(inputOf(edit), Qt::Key_Down);
    QVERIFY(completer->popup()->isVisible());
    QTest::keyClick(completer->popup(), Qt::Key_Down);
    QTest::keyClick(completer->popup(), Qt::Key_Return);
    QCOMPARE(edit.text(), "foo\nbar");

    // Typing a term that matches the history shows the popup again.
    edit.setText(QString());
    QTest::keyClick(inputOf(edit), Qt::Key_F);
    QTRY_VERIFY(completer->popup()->isVisible());
    QTest::keyClick(completer->popup(), Qt::Key_O);

    QCOMPARE(edit.text(), "fo");
}

void tst_FancyTextEdit::completingEmitsTextChangedOnce()
{
    FancyTextEdit edit;
    QCompleter *completer = historyCompleter(&edit);
    edit.setSpecialCompleter(completer);
    edit.show();
    QVERIFY(QTest::qWaitForWindowExposed(&edit));
    edit.setText("foo\n");
    QTest::keyClick(inputOf(edit), Qt::Key_Down);
    QVERIFY(completer->popup()->isVisible());
    QTest::keyClick(completer->popup(), Qt::Key_Down);
    QSignalSpy textChangedSpy(&edit, &FancyTextEdit::textChanged);

    QTest::keyClick(completer->popup(), Qt::Key_Return);

    QCOMPARE(edit.text(), "foo\nbar");
    QCOMPARE(textChangedSpy.size(), 1);
}

void tst_FancyTextEdit::returnOnThePopupDoesNotReachTheDialog()
{
    QDialog dialog;
    auto layout = new QVBoxLayout(&dialog);
    auto edit = new FancyTextEdit;
    layout->addWidget(edit);
    auto button = new QPushButton;
    button->setDefault(true);
    layout->addWidget(button);
    QSignalSpy clickedSpy(button, &QPushButton::clicked);
    QCompleter *completer = historyCompleter(edit);
    edit->setSpecialCompleter(completer);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    edit->setText("foo\n");
    QTest::keyClick(inputOf(*edit), Qt::Key_Down);
    QVERIFY(completer->popup()->isVisible());
    QTest::keyClick(completer->popup(), Qt::Key_Down);

    QTest::keyClick(completer->popup(), Qt::Key_Return);

    QCOMPARE(clickedSpy.size(), 0);
    QVERIFY(!completer->popup()->isVisible());
    QCOMPARE(edit->text(), "foo\nbar");
}

void tst_FancyTextEdit::escapeOnThePopupDoesNotTriggerApplicationShortcuts()
{
    QDialog window;
    auto layout = new QVBoxLayout(&window);
    auto edit = new FancyTextEdit;
    layout->addWidget(edit);
    QCompleter *completer = historyCompleter(edit);
    edit->setSpecialCompleter(completer);
    QAction action;
    action.setShortcut(QKeySequence(Qt::Key_Escape));
    action.setShortcutContext(Qt::ApplicationShortcut);
    window.addAction(&action);
    int triggered = 0;
    connect(&action, &QAction::triggered, &window, [&triggered] { ++triggered; });
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    inputOf(*edit)->setFocus();
    edit->setText("foo");
    QTest::keyClick(inputOf(*edit), Qt::Key_Down);
    QVERIFY(completer->popup()->isVisible());

    QTest::keyClick(completer->popup()->windowHandle(), Qt::Key_Escape);

    QCOMPARE(triggered, 0);
    QVERIFY(!completer->popup()->isVisible());
    QVERIFY(window.isVisible());
    QVERIFY(inputOf(*edit)->hasFocus());

    QTest::keyClick(window.windowHandle(), Qt::Key_Escape);
    QCOMPARE(triggered, 1);
}

void tst_FancyTextEdit::validationSeesAllLinesAndReportsChanges()
{
    FancyTextEdit edit;
    // Valid as long as the term has no second line.
    edit.setValidationFunction([](const QString &text) -> Result<> {
        if (text.contains('\n'))
            return ResultError(QString("multi-line"));
        return ResultOk;
    });
    QVERIFY(edit.isValid());
    QSignalSpy validSpy(&edit, &FancyTextEdit::validChanged);

    typeLines(edit, {"first", "second"});

    QVERIFY(!edit.isValid());
    QCOMPARE(validSpy.size(), 1);
    QCOMPARE(validSpy.last().at(0).toBool(), false);
    QCOMPARE(edit.toolTip(), "multi-line");

    edit.setText("one line");

    QVERIFY(edit.isValid());
    QCOMPARE(validSpy.size(), 2);
    QCOMPARE(validSpy.last().at(0).toBool(), true);
}

// The focus frame that is drawn around the field, if there is one.
static QFocusFrame *focusRingOf(FancyTextEdit *edit)
{
    const QList<QFocusFrame *> frames = edit->window()->findChildren<QFocusFrame *>();
    for (QFocusFrame *frame : frames) {
        if (frame->widget() == edit && frame->isVisible())
            return frame;
    }
    return nullptr;
}

static void focusInWindow(QWidget &window, FancyTextEdit *edit)
{
    window.show();
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    inputOf(*edit)->setFocus();
    QTRY_VERIFY(inputOf(*edit)->hasFocus());
}

void tst_FancyTextEdit::showsTheFocusRingAroundTheWholeField()
{
    if (!HostOsInfo::isMacHost())
        QSKIP("Only macOS draws a focus ring around text fields");
    QWidget window;
    auto layout = new QVBoxLayout(&window);
    auto edit = new FancyTextEdit;
    edit->setButtonVisible(FancyTextEdit::Left, true); // The inner edit is narrower then
    layout->addWidget(edit);
    QVERIFY(edit->testAttribute(Qt::WA_MacShowFocusRect)); // As for a line edit

    focusInWindow(window, edit);

    QTRY_VERIFY(focusRingOf(edit));
    QVERIFY(focusRingOf(edit)->geometry().contains(edit->geometry()));

    auto other = new QLineEdit;
    layout->addWidget(other);
    other->setFocus();

    QTRY_VERIFY(!focusRingOf(edit));
}

void tst_FancyTextEdit::showsNoFocusRingWhenSwitchedOff()
{
    QWidget window;
    auto layout = new QVBoxLayout(&window);
    auto edit = new FancyTextEdit;
    edit->setAttribute(Qt::WA_MacShowFocusRect, false);
    layout->addWidget(edit);

    focusInWindow(window, edit);

    QVERIFY(!focusRingOf(edit)); // The ring would be shown with the focus
}

void tst_FancyTextEdit::showsTheFocusRingWhenItsParentIsLaidOutLater()
{
    if (!HostOsInfo::isMacHost())
        QSKIP("Only macOS draws a focus ring around text fields");
    // As in a pane that is just being opened: the field gets the focus while its parent still
    // has an outdated size, and the field itself does not move when the parent gets its size.
    QWidget window;
    window.resize(400, 200);
    auto parent = new QWidget(&window);
    auto edit = new FancyTextEdit(parent);
    edit->setGeometry(20, 20, 200, edit->sizeHint().height());
    parent->resize(0, 0);
    focusInWindow(window, edit);

    parent->resize(300, 100);

    QTRY_VERIFY(focusRingOf(edit));
}

void tst_FancyTextEdit::showsTheFocusInItsFrameWithOtherStyles()
{
    // Fusion is the style on Linux. Other styles than the one of macOS draw the focus as part of
    // the frame of a line edit.
    const std::unique_ptr<QStyle> fusion(QStyleFactory::create("Fusion"));
    QVERIFY(fusion);
    QWidget window;
    window.setStyle(fusion.get());
    auto layout = new QVBoxLayout(&window);
    auto edit = new FancyTextEdit;
    edit->setStyle(fusion.get());
    auto other = new QLineEdit;
    other->setStyle(fusion.get());
    layout->addWidget(edit);
    layout->addWidget(other);
    const auto frame = [edit] { return edit->grab(QRect(0, 0, edit->width(), 2)).toImage(); };
    focusInWindow(window, edit);
    const QImage focused = frame();

    other->setFocus();

    QTRY_VERIFY(!inputOf(*edit)->hasFocus());
    QTRY_VERIFY(frame() != focused);
}

QTEST_MAIN(tst_FancyTextEdit)

#include "tst_fancytextedit.moc"
