// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <QDirIterator>
#include <QString>
#include <QStringList>
#include <QFile>
#include <QTextStream>
#include <QDateTime>
#include <QLibraryInfo>
#include <QTest>

#include <QDebug>

#include <qmljs/qmljsinterpreter.h>
#include <qmljs/qmljsdocument.h>
#include <qmljs/qmljsbind.h>
#include <qmljs/qmljslink.h>
#include <qmljs/qmljscontext.h>
#include <qmljs/qmljsviewercontext.h>
#include <qmljs/qmljscheck.h>
#include <qmljs/qmljsimportdependencies.h>
#include <qmljs/parser/qmljsast_p.h>
#include <qmljs/parser/qmljsengine_p.h>
#include <qmljs/qmljsmodelmanagerinterface.h>
#include <qmljstools/qmljssemanticinfo.h>
#include <extensionsystem/pluginmanager.h>

using namespace QmlJS;
using namespace QmlJS::AST;
using namespace QmlJS::StaticAnalysis;

static QString getValue(const QString &data,
                        const QString &re,
                        const QString &defaultValue = QString::number(0))
{
    const QRegularExpressionMatch m = QRegularExpression(re).match(data);
    return m.hasMatch() ? m.captured(1) : defaultValue;
}

struct TestData
{
    TestData(Document::MutablePtr document, int nSemanticMessages, int nStaticMessages)
        : doc(document)
        , semanticMessages(nSemanticMessages)
        , staticMessages(nStaticMessages)
    {}
    Document::MutablePtr doc;
    const int semanticMessages;
    const int staticMessages;
};

static std::optional<TestData> testData(const QString &path)
{
    QFile file(path);
    Utils::FilePath pathPath = Utils::FilePath::fromString(path);
    if (!file.open(QFile::ReadOnly | QFile::Text))
        return std::nullopt;
    const QString content = QString::fromUtf8(file.readAll());
    file.close();

    Document::MutablePtr doc = Document::create(pathPath, Dialect::Qml);
    doc->setSource(content);
    doc->parse();
    const QString nSemantic = getValue(content, "//\\s*ExpectedSemanticMessages: (\\d+)");
    const QString nStatic = getValue(content, "//\\s*ExpectedStaticMessages: (\\d+)");
    return TestData(doc, nSemantic.toInt(), nStatic.toInt());
}

static QStringList readSkipList(const QDir &dir, const QString &filename)
{
    QFile f(dir.absoluteFilePath(filename));
    QStringList result;

    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};

    while (!f.atEnd()) {
        const QString s = QString::fromUtf8(f.readLine().trimmed());
        if (!s.isEmpty())
            result << dir.absoluteFilePath(s);
    }
    return result;
}

void printUnexpectedMessages(const QmlJSTools::SemanticInfo &info, int nSemantic, int nStatic)
{
    if (nSemantic == 0 && info.semanticMessages.length() > 0)
        for (auto msg: std::as_const(info.semanticMessages))
            qDebug() << msg.message;
    if (nStatic == 0 && info.staticAnalysisMessages.length() > 0)
        for (auto msg: std::as_const(info.staticAnalysisMessages))
            qDebug() << msg.message;
    return;
}

class tst_Ecmascript : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void test_data();
    void test();
    void test_mjsModule_data();
    void test_mjsModule();
    void test_asyncAwait_data();
    void test_asyncAwait();
    void test_awaitStatement();
    void test_awaitOperands();
    void test_awaitAtLineStart();

private:
    QFileInfoList m_files;
    QStringList m_basePaths;
};

void tst_Ecmascript::initTestCase()
{
    QDir sampledir(TESTSRCDIR "/samples/");

    QDirIterator it(sampledir, QDirIterator::Subdirectories);

    QStringList skipList = readSkipList(sampledir, QLatin1String("skip.txt"));
    while (it.hasNext()) {
        QString path = it.next();
        if (skipList.contains(path))
            continue;
        QFileInfo f(path);
        if (f.isFile() && f.suffix() == QLatin1String("js"))
            m_files << f;
    }

    m_basePaths.append(QLibraryInfo::path(QLibraryInfo::Qml2ImportsPath));

    if (!ModelManagerInterface::instance())
        new ModelManagerInterface;

    if (!ExtensionSystem::PluginManager::instance())
        new ExtensionSystem::PluginManager;
}

void tst_Ecmascript::test_data()
{
    QTest::addColumn<QString>("filename");
    QTest::addColumn<int>("nSemanticMessages");
    QTest::addColumn<int>("nStaticMessages");


    for (const QFileInfo& f: std::as_const(m_files))
        QTest::newRow(f.fileName().toLatin1().data()) << f.absoluteFilePath();
}

void tst_Ecmascript::test()
{
    QFETCH(QString, filename);

    ModelManagerInterface *modelManager = ModelManagerInterface::instance();

    PathsAndLanguages lPaths;
    QStringList paths(m_basePaths);
    for (auto p: paths)
        lPaths.maybeInsert(Utils::FilePath::fromString(p), Dialect::Qml);
    ModelManagerInterface::importScan(ModelManagerInterface::workingCopy(), lPaths,
                                      ModelManagerInterface::instance(), false);
    ModelManagerInterface::instance()->test_joinAllThreads();
    auto data = testData(filename);
    QVERIFY(data);
    Document::MutablePtr doc = data->doc;
    int nExpectedSemanticMessages = data->semanticMessages;
    int nExpectedStaticMessages = data->staticMessages;
    QVERIFY(!doc->source().isEmpty());

    Snapshot snapshot = modelManager->snapshot();

    QmlJSTools::SemanticInfo semanticInfo;
    semanticInfo.document = doc;
    semanticInfo.snapshot = snapshot;

    Link link(semanticInfo.snapshot, modelManager->defaultVContext(doc->language(), doc),
              modelManager->builtins(doc));

    semanticInfo.context = link(doc, &semanticInfo.semanticMessages);

    ScopeChain *scopeChain = new ScopeChain(doc, semanticInfo.context);
    semanticInfo.setRootScopeChain(QSharedPointer<const ScopeChain>(scopeChain));

    Check checker(doc, semanticInfo.context);
    semanticInfo.staticAnalysisMessages = checker();

    printUnexpectedMessages(semanticInfo, nExpectedSemanticMessages, nExpectedStaticMessages);

    QCOMPARE(semanticInfo.semanticMessages.length(), nExpectedSemanticMessages);
    QCOMPARE(semanticInfo.staticAnalysisMessages.length(), nExpectedStaticMessages);
}

void tst_Ecmascript::test_mjsModule_data()
{
    QTest::addColumn<QString>("source");

    QTest::newRow("export/import")
        << QString("export const answer = 42;\n"
                   "import { foo } from \"./foo.mjs\";\n");
    QTest::newRow("export *")
        << QString("export * from \"./mod.mjs\";\n");
    QTest::newRow("export default function")
        << QString("export default function() {}\n");
    QTest::newRow("import default + named")
        << QString("import fn, { x } from \"./mod.mjs\";\n");
    QTest::newRow("import namespace")
        << QString("import * as mod from \"./mod.mjs\";\n");
    QTest::newRow("import renamed")
        << QString("import { x as y } from \"./mod.mjs\";\n");
    QTest::newRow("import async")
        << QString("import async from \"./lib.mjs\";\n"
                   "import { async as a } from \"./mod.mjs\";\n");
    QTest::newRow("top-level await")
        << QString("const data = await fetch(\"./data.json\");\n");
}

void tst_Ecmascript::test_mjsModule()
{
    // QTCREATORBUG-27738: a .mjs file is an ES module, so top-level
    // export/import must parse without syntax errors.
    QFETCH(QString, source);

    Document::MutablePtr doc = Document::create(
        Utils::FilePath::fromString("test.mjs"), Dialect::JavaScript);
    doc->setSource(source);
    const bool ok = doc->parse();
    for (const DiagnosticMessage &m : doc->diagnosticMessages())
        qDebug() << m.message;
    QVERIFY(doc->diagnosticMessages().isEmpty());
    QVERIFY(ok);
}

void tst_Ecmascript::test_asyncAwait_data()
{
    QTest::addColumn<QString>("source");
    QTest::addColumn<bool>("hasSkippedTokens");

    QTest::newRow("async function")
        << QString("async function f(a) { return await g(a); }\n")
        << true;
    QTest::newRow("async function expression")
        << QString("var f = async function() { await g(); };\n")
        << true;
    QTest::newRow("async generator function")
        << QString("async function* gen() { yield await g(); }\n")
        << true;
    QTest::newRow("async arrow function")
        << QString("var f = async (a, b) => { await g(a, b); };\n"
                   "var g = async (sep = \")\") => sep;\n"
                   "var h = async (a /* ( */) => a;\n")
        << true;
    QTest::newRow("async arrow function single parameter")
        << QString("var f = async a => await g(a);\n")
        << true;
    QTest::newRow("async methods")
        << QString("class C { async m() { await g(); } async *n() { yield 1; } }\n"
                   "var o = { async m() { await this.n(); }, async *[Symbol.iterator]() {} };\n"
                   "class D { async [Symbol.asyncDispose]() {} async 'm'() {} }\n")
        << true;
    QTest::newRow("await operands")
        << QString("async function f() {\n"
                   "    var a = await (g());\n"
                   "    var b = await [1, 2];\n"
                   "    var c = await 'x';\n"
                   "    var d = !await g();\n"
                   "    for await (const x of g()) {}\n"
                   "}\n")
        << true;
    QTest::newRow("line break after async")
        << QString("var async = 1;\n"
                   "async\n"
                   "function f() {}\n")
        << false;
    QTest::newRow("async as identifier")
        << QString("var async = function(x) { return x; };\n"
                   "async(1);\n"
                   "var o = { async: 1, async() {} };\n"
                   "o.async(2);\n"
                   "var b = async in o;\n"
                   "var y = async * 3;\n"
                   "f(a, async * 3);\n"
                   "var arr = [x, async * y];\n"
                   "var z = Math.max(1, async * g(x));\n")
        << false;
    QTest::newRow("await as identifier")
        << QString("var await = 1;\n"
                   "var o = { await: await };\n"
                   "o.await = await instanceof Object;\n"
                   "if (await != 1 && await !== 2) {}\n"
                   "var r = await(g());\n"
                   "var s = await[0];\n")
        << false;
    QTest::newRow("await as binding name")
        << QString("function await(p) { return p; }\n"
                   "class Deferred { await() {} }\n"
                   "var o = { await(x) { return x; } };\n")
        << false;
    QTest::newRow("await as name after async")
        << QString("async function f() { await g(); }\n"
                   "class Deferred { await() {} }\n"
                   "var o = { await(x) { return x; } };\n"
                   "var t = await instanceof Object;\n"
                   "if (await != 1 && await !== 2) {}\n")
        << true;
}

void tst_Ecmascript::test_asyncAwait()
{
    // QTCREATORBUG-35067: async functions and await must not be syntax errors in .js files.
    QFETCH(QString, source);
    QFETCH(bool, hasSkippedTokens);

    Document::MutablePtr doc = Document::create(
        Utils::FilePath::fromString("test.js"), Dialect::JavaScript);
    doc->setSource(source);
    const bool ok = doc->parse();
    for (const DiagnosticMessage &m : doc->diagnosticMessages())
        qDebug() << m.loc.startLine << m.loc.startColumn << m.message;
    QVERIFY(doc->diagnosticMessages().isEmpty());
    QVERIFY(ok);
    QCOMPARE(doc->hasSkippedTokens(), hasSkippedTokens);
}

class AwaitIdentifierCounter : public Visitor
{
public:
    using Visitor::visit;

    bool visit(IdentifierExpression *ast) override
    {
        if (ast->name == u"await")
            ++count;
        return true;
    }

    void throwRecursionDepthError() override {}

    int count = 0;
};

void tst_Ecmascript::test_awaitOperands()
{
    Document::MutablePtr doc = Document::create(
        Utils::FilePath::fromString("test.js"), Dialect::JavaScript);
    doc->setSource("async function f() {\n"
                   "    var a = await (g());\n"
                   "    var b = await [1, 2];\n"
                   "}\n");
    QVERIFY(doc->parse());
    QVERIFY(doc->diagnosticMessages().isEmpty());

    AwaitIdentifierCounter counter;
    Node::accept(doc->ast(), &counter);
    QCOMPARE(counter.count, 0);
}

class ExpressionStatementCounter : public Visitor
{
public:
    using Visitor::visit;

    bool visit(ExpressionStatement *) override
    {
        ++count;
        return true;
    }

    void throwRecursionDepthError() override {}

    int count = 0;
};

void tst_Ecmascript::test_awaitAtLineStart()
{
    Document::MutablePtr doc = Document::create(
        Utils::FilePath::fromString("test.js"), Dialect::JavaScript);
    doc->setSource("async function f() {\n"
                   "    init()\n"
                   "    await (async () => { work() })()\n"
                   "    x = y\n"
                   "    await [a, b]\n"
                   "    z\n"
                   "    await `t`\n"
                   "}\n");
    QVERIFY(doc->parse());
    QVERIFY(doc->diagnosticMessages().isEmpty());

    ExpressionStatementCounter counter;
    Node::accept(doc->ast(), &counter);
    QCOMPARE(counter.count, 7);
}

void tst_Ecmascript::test_awaitStatement()
{
    Document::MutablePtr doc = Document::create(
        Utils::FilePath::fromString("test.js"), Dialect::JavaScript);
    doc->setSource("async function sleep(ms) {\n"
                   "    await new Promise(resolve => setTimeout(resolve, ms));\n"
                   "}\n"
                   "async function f(p) { await p; await (p); }\n"
                   "var o = { await: 1 };\n"
                   "o.await\n"
                   "p;\n");
    QVERIFY(doc->parse());

    Snapshot snapshot;
    snapshot.insert(doc);
    const ContextPtr context = Link(snapshot, ViewerContext(), LibraryInfo())();
    Check checker(doc, context);
    QList<int> lines;
    for (const StaticAnalysis::Message &m : checker()) {
        if (m.type == StaticAnalysis::WarnConfusingExpressionStatement)
            lines.append(int(m.location.startLine));
    }
    QCOMPARE(lines, QList<int>({6, 7}));
}

QTEST_GUILESS_MAIN(tst_Ecmascript)

#include "tst_ecmascript7.moc"
