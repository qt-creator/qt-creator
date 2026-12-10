// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#ifdef WITH_TESTS

#include "cppbodyfolding_test.h"

#include "cpptoolstestcase.h"

#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/editormanager/ieditor.h>

#include <texteditor/displaysettings.h>
#include <texteditor/syntaxhighlighter.h>
#include <texteditor/textdocument.h>
#include <texteditor/textdocumentlayout.h>
#include <texteditor/texteditor.h>

#include <utils/link.h>
#include <utils/temporarydirectory.h>

#include <QTest>
#include <QTextBlock>

using namespace Core;
using namespace TextEditor;
using namespace Utils;

namespace CppEditor::Internal {

class CppBodyFoldingTest final : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();
    void testFoldsBodiesWhenOpeningAFile_data();
    void testFoldsBodiesWhenOpeningAFile();
    void testFoldsBodiesWithServerFoldingRanges();
    void testKeepsBodyOfOpenedLineUnfolded();

private:
    bool m_foldFirstComment = false;
    bool m_foldFunctions = false;
    bool m_foldClasses = false;
    bool m_useClangd = false;
};

void CppBodyFoldingTest::init()
{
    DisplaySettings &settings = displaySettings();
    m_foldFirstComment = settings.autoFoldFirstComment();
    m_foldFunctions = settings.autoFoldFunctions();
    m_foldClasses = settings.autoFoldClasses();
    // Folding ranges from clangd would replace the ones of the built-in highlighter
    // that the expected folds are written for.
    if (const auto &setUseClangd = CppEditor::Tests::setUseClangdHook())
        m_useClangd = setUseClangd(false);
}

void CppBodyFoldingTest::cleanup()
{
    EditorManager::closeAllEditors(false);
    DisplaySettings &settings = displaySettings();
    settings.autoFoldFirstComment.setValue(m_foldFirstComment);
    settings.autoFoldFunctions.setValue(m_foldFunctions);
    settings.autoFoldClasses.setValue(m_foldClasses);
    if (const auto &setUseClangd = CppEditor::Tests::setUseClangdHook())
        setUseClangd(m_useClangd);
}

static const char source[] = R"(// Copyright
#include <a>

namespace N {

class Q_CORE_EXPORT C : public Base<decltype(nullptr)>
{
public:
    void inl()
    {
        x();
    }
};

template <typename T>
struct S {
    int a;
};

enum class E : int {
    A,
};

void Foo::bar(int a,
              int b) const
{
    if (a) {
        y();
    }
}

static const int table[] = {
    1, 2,
};

extern "C" {
void g() {
    z();
}
}

Foo::Foo()
    : a(1)
{
    w();
}

S &S::operator=(const S &other)
{
    return *this;
}

const auto handler = [](int result) {
    v(result);
};

struct S *make() {
    return nullptr;
}

const auto check = [](int result) {
    if (result) {
        v();
    } else if (result > 1) {
        u();
    }
    for (int i = 0; i < result; ++i) {
        t();
    }
};

class __declspec(dllexport) Exported {
    int a;
};

struct alignas(16) Vec4 {
    float v[4];
};

struct __attribute__((packed)) Header {
    int a;
};

class QT_DEPRECATED_X("Use Y") Old
{
    int a;
};

void withDefault(const QString &s = {})
{
    use(s);
}

template <typename T>
    requires (sizeof(T) > 1)
class Constrained : public Base<T>
{
    int a;
};

template <typename T>
    requires (sizeof(T) > 1)
void constrained(T t)
{
    use(t);
}

} // namespace N
)";

void CppBodyFoldingTest::testFoldsBodiesWhenOpeningAFile_data()
{
    QTest::addColumn<bool>("functions");
    QTest::addColumn<bool>("classes");
    QTest::addColumn<QList<int>>("foldedLines");

    QTest::newRow("none") << false << false << QList<int>{};
    QTest::newRow("functions") << true << false << QList<int>{9, 25, 37, 43, 48, 57, 89, 103};
    QTest::newRow("classes") << false << true << QList<int>{6, 16, 20, 72, 76, 80, 84, 96};
    QTest::newRow("both") << true << true
                          << QList<int>{6, 16, 20, 25, 37, 43, 48, 57, 72, 76, 80, 84, 89, 96,
                                        103};
}

void CppBodyFoldingTest::testFoldsBodiesWhenOpeningAFile()
{
    QFETCH(bool, functions);
    QFETCH(bool, classes);
    QFETCH(QList<int>, foldedLines);

    DisplaySettings &settings = displaySettings();
    settings.autoFoldFirstComment.setValue(false);
    settings.autoFoldFunctions.setValue(functions);
    settings.autoFoldClasses.setValue(classes);

    TemporaryDirectory tempDir("qtc-cpp-bodyfolding-XXXXXX");
    QVERIFY(tempDir.isValid());
    const FilePath filePath = tempDir.filePath("folding.cpp");
    QVERIFY(filePath.writeFileContents(source));

    IEditor *editor = EditorManager::openEditor(filePath);
    QVERIFY(editor);
    auto widget = TextEditorWidget::fromEditor(editor);
    QVERIFY(widget);
    SyntaxHighlighter *highlighter = widget->textDocument()->syntaxHighlighter();
    QVERIFY(highlighter);
    QTRY_VERIFY(highlighter->syntaxHighlighterUpToDate());

    QList<int> actuallyFolded;
    for (QTextBlock block = widget->document()->begin(); block.isValid(); block = block.next()) {
        if (TextBlockUserData::isFolded(block))
            actuallyFolded << block.blockNumber() + 1;
    }
    QCOMPARE(actuallyFolded, foldedLines);
}

// clangd starts a fold at a brace that starts its line, not at the line in front of it,
// and its ranges can be in place by the time highlighting is done.
void CppBodyFoldingTest::testFoldsBodiesWithServerFoldingRanges()
{
    DisplaySettings &settings = displaySettings();
    settings.autoFoldFirstComment.setValue(false);
    settings.autoFoldFunctions.setValue(false);
    settings.autoFoldClasses.setValue(false);

    TemporaryDirectory tempDir("qtc-cpp-bodyfolding-XXXXXX");
    QVERIFY(tempDir.isValid());
    const FilePath filePath = tempDir.filePath("folding.cpp");
    QVERIFY(filePath.writeFileContents(source));

    IEditor *editor = EditorManager::openEditor(filePath);
    QVERIFY(editor);
    auto widget = TextEditorWidget::fromEditor(editor);
    QVERIFY(widget);
    SyntaxHighlighter *highlighter = widget->textDocument()->syntaxHighlighter();
    QVERIFY(highlighter);
    QTRY_VERIFY(highlighter->syntaxHighlighterUpToDate());

    QTextDocument *doc = widget->document();
    for (QTextBlock block = doc->begin(); block.next().isValid(); block = block.next()) {
        if (TextBlockUserData::canFold(block) && block.next().text().trimmed() == "{")
            TextBlockUserData::setFoldingIndent(block.next(), TextBlockUserData::foldingIndent(block));
    }

    DisplaySettingsData data = widget->displaySettings();
    data.m_autoFoldFunctions = true;
    data.m_autoFoldClasses = true;
    widget->setDisplaySettings(data);
    widget->restoreState({});

    QList<int> actuallyFolded;
    for (QTextBlock block = doc->begin(); block.isValid(); block = block.next()) {
        if (TextBlockUserData::isFolded(block))
            actuallyFolded << block.blockNumber() + 1;
    }
    QCOMPARE(actuallyFolded,
             QList<int>({7, 16, 20, 26, 37, 44, 49, 57, 72, 76, 80, 85, 90, 97, 104}));
}

// Opening a file at a line, as from a search result, puts the cursor into a body that
// would be folded otherwise.
void CppBodyFoldingTest::testKeepsBodyOfOpenedLineUnfolded()
{
    DisplaySettings &settings = displaySettings();
    settings.autoFoldFirstComment.setValue(false);
    settings.autoFoldFunctions.setValue(true);
    settings.autoFoldClasses.setValue(true);

    TemporaryDirectory tempDir("qtc-cpp-bodyfolding-XXXXXX");
    QVERIFY(tempDir.isValid());
    const FilePath filePath = tempDir.filePath("folding.cpp");
    QVERIFY(filePath.writeFileContents(source));

    IEditor *editor = EditorManager::openEditorAt(Link(filePath, 11));
    QVERIFY(editor);
    auto widget = TextEditorWidget::fromEditor(editor);
    QVERIFY(widget);
    SyntaxHighlighter *highlighter = widget->textDocument()->syntaxHighlighter();
    QVERIFY(highlighter);
    QTRY_VERIFY(highlighter->syntaxHighlighterUpToDate());

    QCOMPARE(widget->textCursor().blockNumber() + 1, 11);
    QVERIFY(widget->textCursor().block().isVisible());
    QList<int> actuallyFolded;
    for (QTextBlock block = widget->document()->begin(); block.isValid(); block = block.next()) {
        if (TextBlockUserData::isFolded(block))
            actuallyFolded << block.blockNumber() + 1;
    }
    QCOMPARE(actuallyFolded,
             QList<int>({16, 20, 25, 37, 43, 48, 57, 72, 76, 80, 84, 89, 96, 103}));
}

QObject *createCppBodyFoldingTest()
{
    return new CppBodyFoldingTest;
}

} // namespace CppEditor::Internal

#include "cppbodyfolding_test.moc"

#endif // WITH_TESTS
