// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#ifdef WITH_TESTS

#include "qmljsreformat_test.h"

#include "qmljseditorsettings.h"

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/command.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/idocument.h>

#include <qmljstools/qmljssettings.h>

#include <texteditor/texteditor.h>
#include <texteditor/texteditorconstants.h>

#include <utils/temporarydirectory.h>

#include <QScopeGuard>
#include <QTest>
#include <QTextCursor>

#include <optional>

using namespace Core;
using namespace QmlJSTools;
using namespace Utils;

namespace QmlJSEditor::Internal {

static const char unformatted[] = "import QtQuick\nItem{width:  10}\n";

class QmlJSReformatTest final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void testReformatFormatsADocumentThatIsNotCurrent();
    void testFormatOnSaveFormatsTheSavedDocument();
    void testReformatKeepsTheSelection();
    void testReformatReportsAFailingCustomFormatter();
    void testReformatActionFormatsTheDocumentInOneUndoStep();

private:
    IEditor *open(const QString &fileName, const QByteArray &text);

    TemporaryDirectory m_dir{"qtc-qmljsreformat-XXXXXX"};
    TextEditor::ICodeStylePreferences *m_savedDelegate = nullptr;
    QmlJSCodeStyleSettings m_savedSettings;
};

// The built-in formatter needs no qmlformat from a Qt installation.
void QmlJSReformatTest::initTestCase()
{
    QVERIFY(m_dir.isValid());
    QmlJSCodeStylePreferences *codeStyle = globalQmlJSCodeStyle();
    m_savedDelegate = codeStyle->currentDelegate();
    m_savedSettings = codeStyle->codeStyleSettings();
    QmlJSCodeStyleSettings builtIn = codeStyle->currentCodeStyleSettings();
    builtIn.formatter = QmlJSCodeStyleSettings::Formatter::Builtin;
    codeStyle->setCurrentDelegate(nullptr);
    codeStyle->setCodeStyleSettings(builtIn);
}

void QmlJSReformatTest::cleanupTestCase()
{
    QmlJSCodeStylePreferences *codeStyle = globalQmlJSCodeStyle();
    codeStyle->setCodeStyleSettings(m_savedSettings);
    codeStyle->setCurrentDelegate(m_savedDelegate);
}

IEditor *QmlJSReformatTest::open(const QString &fileName, const QByteArray &text)
{
    const FilePath filePath = m_dir.filePath(fileName);
    if (!filePath.writeFileContents(text))
        return nullptr;
    return EditorManager::openEditor(filePath);
}

void QmlJSReformatTest::testReformatFormatsADocumentThatIsNotCurrent()
{
    const QScopeGuard closeEditors([] { EditorManager::closeAllEditors(false); });
    IEditor *target = open("target.qml", unformatted);
    QVERIFY(target);
    IEditor *current = open("current.qml", unformatted);
    QVERIFY(current);
    QCOMPARE(EditorManager::currentEditor(), current);

    std::optional<Result<>> result;
    target->document()->reformat([&result](const Result<> &done) { result = done; });
    // The built-in formatter answers right away.
    QVERIFY(result);
    QVERIFY2(*result, *result ? "" : qPrintable(result->error()));

    QCOMPARE(target->document()->contents(),
             QByteArray("import QtQuick\n\nItem {\n    width: 10\n}\n"));
    QCOMPARE(current->document()->contents(), QByteArray(unformatted));
}

void QmlJSReformatTest::testFormatOnSaveFormatsTheSavedDocument()
{
    const QScopeGuard closeEditors([] { EditorManager::closeAllEditors(false); });
    const bool savedOnSave = settings().autoFormatOnSave();
    const bool savedOnlyCurrentProject = settings().autoFormatOnlyCurrentProject();
    const QScopeGuard restoreSettings([savedOnSave, savedOnlyCurrentProject] {
        settings().autoFormatOnSave.setValue(savedOnSave);
        settings().autoFormatOnlyCurrentProject.setValue(savedOnlyCurrentProject);
    });
    settings().autoFormatOnSave.setValue(true);
    settings().autoFormatOnlyCurrentProject.setValue(false);

    IEditor *saved = open("saved.qml", unformatted);
    QVERIFY(saved);
    IEditor *current = open("current.qml", unformatted);
    QVERIFY(current);
    QCOMPARE(EditorManager::currentEditor(), current);

    QVERIFY(EditorManager::saveDocument(saved->document()));

    QCOMPARE(saved->document()->filePath().fileContents().value_or(QByteArray()),
             QByteArray("import QtQuick\n\nItem {\n    width: 10\n}\n"));
    QCOMPARE(current->document()->contents(), QByteArray(unformatted));
}

void QmlJSReformatTest::testReformatKeepsTheSelection()
{
    const QScopeGuard closeEditors([] { EditorManager::closeAllEditors(false); });
    IEditor *editor = open("selection.qml", unformatted);
    QVERIFY(editor);
    QCOMPARE(EditorManager::currentEditor(), editor);
    TextEditor::TextEditorWidget *widget = TextEditor::TextEditorWidget::fromEditor(editor);
    QVERIFY(widget);
    QTextCursor cursor(widget->document());
    cursor.setPosition(7);
    cursor.setPosition(14, QTextCursor::KeepAnchor); // "QtQuick"
    widget->setTextCursor(cursor);

    std::optional<Result<>> result;
    editor->document()->reformat([&result](const Result<> &done) { result = done; });
    QVERIFY(result);
    QVERIFY2(*result, *result ? "" : qPrintable(result->error()));

    QCOMPARE(editor->document()->contents(),
             QByteArray("import QtQuick\n\nItem {\n    width: 10\n}\n"));
    QCOMPARE(widget->textCursor().anchor(), 7);
    QCOMPARE(widget->textCursor().position(), 14);
}

void QmlJSReformatTest::testReformatReportsAFailingCustomFormatter()
{
    const FilePath failing = FilePath::fromString("/usr/bin/false");
    if (!failing.isExecutableFile())
        QSKIP("There is no /usr/bin/false to stand in for a failing formatter.");
    const QScopeGuard closeEditors([] { EditorManager::closeAllEditors(false); });
    QmlJSCodeStylePreferences *codeStyle = globalQmlJSCodeStyle();
    const QmlJSCodeStyleSettings builtIn = codeStyle->codeStyleSettings();
    const QScopeGuard restoreSettings(
        [codeStyle, builtIn] { codeStyle->setCodeStyleSettings(builtIn); });
    QmlJSCodeStyleSettings custom = builtIn;
    custom.formatter = QmlJSCodeStyleSettings::Formatter::Custom;
    custom.customFormatterPath = failing;
    custom.customFormatterArguments.clear();
    codeStyle->setCodeStyleSettings(custom);

    IEditor *editor = open("failing.qml", unformatted);
    QVERIFY(editor);

    std::optional<Result<>> result;
    editor->document()->reformat([&result](const Result<> &done) { result = done; });
    QVERIFY(result);
    QVERIFY(!*result);
    // The error names the cause, not just that formatting failed.
    QVERIFY2(result->error().contains(failing.toUserOutput()), qPrintable(result->error()));
    QCOMPARE(editor->document()->contents(), QByteArray(unformatted));
}

void QmlJSReformatTest::testReformatActionFormatsTheDocumentInOneUndoStep()
{
    const QScopeGuard closeEditors([] { EditorManager::closeAllEditors(false); });
    IEditor *editor = open("action.qml", unformatted);
    QVERIFY(editor);
    EditorManager::activateEditor(editor);

    Command *command = ActionManager::command(TextEditor::Constants::REFORMAT_FILE);
    QVERIFY(command);
    QTRY_VERIFY(command->action()->isEnabled());
    command->action()->trigger();

    QCOMPARE(editor->document()->contents(),
             QByteArray("import QtQuick\n\nItem {\n    width: 10\n}\n"));
    // The new text and its indentation are one undo step.
    TextEditor::TextEditorWidget *widget = TextEditor::TextEditorWidget::fromEditor(editor);
    QVERIFY(widget);
    widget->document()->undo();
    QCOMPARE(editor->document()->contents(), QByteArray(unformatted));
}

QObject *createQmlJSReformatTest()
{
    return new QmlJSReformatTest;
}

} // namespace QmlJSEditor::Internal

#include "qmljsreformat_test.moc"

#endif // WITH_TESTS
