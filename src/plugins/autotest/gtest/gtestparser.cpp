// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "gtestparser.h"

#include "gtesttreeitem.h"
#include "gtest_utils.h"

#include <cplusplus/ASTVisitor.h>
#include <cplusplus/CppDocument.h>
#include <cplusplus/LookupContext.h>
#include <cplusplus/Overview.h>

#include <cppeditor/cppmodelmanager.h>
#include <cppeditor/projectpart.h>

#include <utils/algorithm.h>
#include <utils/qtcassert.h>

#include <QMap>
#include <QPromise>
#include <QRegularExpression>
#include <QRegularExpressionMatch>

using namespace Utils;

namespace Autotest::Internal {

inline bool operator<(const GTestCaseSpec &spec1, const GTestCaseSpec &spec2)
{
    if (spec1.testCaseName != spec2.testCaseName)
        return spec1.testCaseName < spec2.testCaseName;
    if (spec1.parameterized == spec2.parameterized) {
        if (spec1.typed == spec2.typed) {
            if (spec1.disabled == spec2.disabled)
                return false;
            else
                return !spec1.disabled;
        } else {
            return !spec1.typed;
        }
    } else {
        return !spec1.parameterized;
    }
}

class GTestVisitor : public CPlusPlus::ASTVisitor
{
public:
    explicit GTestVisitor(const CPlusPlus::DocumentPtr &doc,
                          const QMap<GTestCaseSpec, GTestCodeLocationList> &knownTests = {},
                          const QByteArray &originalSource = {});
    bool visit(CPlusPlus::FunctionDefinitionAST *ast) override;
    bool visit(CPlusPlus::CallAST *ast) override;

    QMap<GTestCaseSpec, GTestCodeLocationList> gtestFunctions() const { return m_gtestFunctions; }

private:
    QString enclosingNamespaces(CPlusPlus::Symbol *symbol) const;
    void tokenPosition(int token, int *line, int *column) const;
    void addTest(GTestCaseSpec spec, const QString &testCaseName, int line, int column);

    QByteArray m_originalSource;
    CPlusPlus::Overview m_overview;
    QMap<GTestCaseSpec, GTestCodeLocationList> m_gtestFunctions;
};

GTestVisitor::GTestVisitor(const CPlusPlus::DocumentPtr &doc,
                           const QMap<GTestCaseSpec, GTestCodeLocationList> &knownTests,
                           const QByteArray &originalSource)
    : CPlusPlus::ASTVisitor(doc->translationUnit())
    , m_originalSource(originalSource)
    , m_gtestFunctions(knownTests)
{
}

bool GTestVisitor::visit(CPlusPlus::FunctionDefinitionAST *ast)
{
    if (!ast || !ast->declarator || !ast->declarator->core_declarator)
        return false;

    CPlusPlus::DeclaratorIdAST *id = ast->declarator->core_declarator->asDeclaratorId();
    if (!id || !ast->symbol)
        return false;

    QString prettyName =
            m_overview.prettyName(CPlusPlus::LookupContext::fullyQualifiedName(ast->symbol));

    // get surrounding namespace(s) and strip them out
    const QString namespaces = enclosingNamespaces(ast->symbol);
    if (!namespaces.isEmpty()) {
        QTC_CHECK(prettyName.startsWith(namespaces));
        prettyName = prettyName.mid(namespaces.size());
    }

    if (!GTestUtils::isGTestMacro(prettyName))
        return false;

    QString testSuiteName;
    QString testCaseName;
    if (ast->symbol->argumentCount() != 2 && ast->declarator->initializer) {
        // we might have a special case when second parameter is a literal starting with a number
        if (auto expressionListParenAST = ast->declarator->initializer->asExpressionListParen()) {
            // only try if we have 3 tokens between left and right paren (2 parameters and a comma)
            if (expressionListParenAST->rparen_token - expressionListParenAST->lparen_token != 4)
                return false;

            const CPlusPlus::Token parameter1
                    = translationUnit()->tokenAt(expressionListParenAST->lparen_token + 1);
            const CPlusPlus::Token parameter2
                    = translationUnit()->tokenAt(expressionListParenAST->rparen_token - 1);
            const CPlusPlus::Token comma
                    = translationUnit()->tokenAt(expressionListParenAST->lparen_token + 2);
            if (!comma.is(CPlusPlus::T_COMMA))
                return false;

            testSuiteName = QString::fromUtf8(parameter1.spell());
            testCaseName = QString::fromUtf8(parameter2.spell());
            // test (suite) name needs to be a alpha numerical literal ( _ and $ allowed)
            static const QRegularExpression alnum("^[[:alnum:]_$]+$");
            // test suite must not start with a number, test case may
            if (!alnum.match(testSuiteName).hasMatch()
                    || (!testSuiteName.isEmpty() && testSuiteName.at(0).isNumber())) {
                testSuiteName.clear();
            }
            if (!alnum.match(testCaseName).hasMatch())
                testCaseName.clear();
        }
    } else {
        const CPlusPlus::Symbol *firstArg = ast->symbol->argumentAt(0);
        const CPlusPlus::Symbol *secondArg = ast->symbol->argumentAt(1);
        if (!firstArg || !secondArg)
            return false;
        const CPlusPlus::Argument *testSuiteNameArg = firstArg->asArgument();
        const CPlusPlus::Argument *testCaseNameArg = secondArg->asArgument();
        if (testSuiteNameArg && testCaseNameArg) {
            testSuiteName = m_overview.prettyType(testSuiteNameArg->type());
            testCaseName = m_overview.prettyType(testCaseNameArg->type());
        }
    }
    if (testSuiteName.isEmpty() || testCaseName.isEmpty())
        return false;

    int line = 0;
    int column = 0;
    tokenPosition(id->firstToken(), &line, &column);
    GTestCaseSpec spec;
    // FIXME GTestCaseSpec structure wrong nowadays (suite vs case / case vs function)
    spec.testCaseName = testSuiteName;
    spec.parameterized = GTestUtils::isGTestParameterized(prettyName);
    spec.typed = GTestUtils::isGTestTyped(prettyName);
    addTest(spec, testCaseName, line, column);
    return false;
}

bool GTestVisitor::visit(CPlusPlus::CallAST *ast)
{
    if (!ast || !ast->base_expression || !ast->expression_list)
        return true;

    CPlusPlus::IdExpressionAST *idExpression = ast->base_expression->asIdExpression();
    if (!idExpression || !idExpression->name)
        return true;
    CPlusPlus::NameAST *name = idExpression->name;
    if (CPlusPlus::QualifiedNameAST *qualifiedName = name->asQualifiedName())
        name = qualifiedName->unqualified_name;
    CPlusPlus::SimpleNameAST *simpleName = name ? name->asSimpleName() : nullptr;
    if (!simpleName)
        return true;
    const CPlusPlus::Identifier *identifier
        = translationUnit()->identifier(simpleName->identifier_token);
    if (!identifier || !identifier->match(translationUnit()->control()->identifier(
                           "MakeAndRegisterTestInfo"))) {
        return true;
    }

    const auto stringArgument = [this](CPlusPlus::ExpressionListAST *argument) {
        if (!argument || !argument->value)
            return QString();
        CPlusPlus::StringLiteralAST *literal = argument->value->asStringLiteral();
        if (!literal || literal->next)
            return QString();
        const CPlusPlus::Token &token = translationUnit()->tokenAt(literal->literal_token);
        if (token.kind() != CPlusPlus::T_STRING_LITERAL)
            return QString();
        const QString raw = QString::fromUtf8(token.spell());
        QString text;
        for (int i = 0; i < raw.size(); ++i) {
            if (raw.at(i) != '\\') {
                text.append(raw.at(i));
                continue;
            }
            // other escape sequences are unlikely inside a test name
            if (++i == raw.size() || !QStringView(u"\"'?\\").contains(raw.at(i)))
                return QString();
            text.append(raw.at(i));
        }
        return text;
    };
    const QString testSuiteName = stringArgument(ast->expression_list);
    const QString testCaseName = stringArgument(ast->expression_list->next);
    if (testSuiteName.isEmpty() || testCaseName.isEmpty())
        return false;

    // tests registered by a gtest macro may have been found already
    for (auto it = m_gtestFunctions.cbegin(); it != m_gtestFunctions.cend(); ++it) {
        if (it.key().testCaseName == testSuiteName
            && Utils::anyOf(it.value(), [&testCaseName](const GTestCodeLocationAndType &location) {
                   return location.m_name == testCaseName;
               })) {
            return false;
        }
    }

    int line = 0;
    int column = 0;
    tokenPosition(ast->firstToken(), &line, &column);
    GTestCaseSpec spec;
    spec.testCaseName = testSuiteName;
    addTest(spec, testCaseName, line, column);
    return false;
}

void GTestVisitor::addTest(GTestCaseSpec spec, const QString &testCaseName, int line, int column)
{
    static const QString disabledPrefix("DISABLED_");
    const bool disabled = testCaseName.startsWith(disabledPrefix);
    GTestCodeLocationAndType locationAndType;
    locationAndType.m_name = testCaseName;
    locationAndType.m_line = line;
    locationAndType.m_column = column - 1;
    locationAndType.m_type = TestTreeItem::TestCase;
    locationAndType.m_state = disabled ? GTestTreeItem::Disabled
                                       : GTestTreeItem::Enabled;
    spec.disabled = spec.testCaseName.startsWith(disabledPrefix);
    m_gtestFunctions[spec].append(locationAndType);
}

void GTestVisitor::tokenPosition(int token, int *line, int *column) const
{
    if (!translationUnit()->tokenAt(token).generated() || m_originalSource.isEmpty()) {
        translationUnit()->getTokenPosition(token, line, column);
        return;
    }
    // use the position of the macro invocation inside the original source
    const int offset = translationUnit()->getExpansionPosition(token).first;
    const QByteArrayView source(m_originalSource);
    const QByteArrayView before = source.first(qMin<qsizetype>(offset, source.size()));
    *line = before.count('\n') + 1;
    *column = QString::fromUtf8(before.sliced(before.lastIndexOf('\n') + 1)).size() + 1;
}

QString GTestVisitor::enclosingNamespaces(CPlusPlus::Symbol *symbol) const
{
    QString enclosing;
    if (!symbol)
        return enclosing;

    CPlusPlus::Symbol *currentSymbol = symbol;
    while (CPlusPlus::Namespace *ns = currentSymbol->enclosingNamespace()) {
        if (ns->name()) // handle anonymous namespaces as well
            enclosing.prepend(m_overview.prettyName(ns->name()).append("::"));
        currentSymbol = ns;
    }
    return enclosing;
}

TestTreeItem *GTestParseResult::createTestTreeItem() const
{
    if (itemType != TestTreeItem::TestSuite && itemType != TestTreeItem::TestCase)
        return nullptr;
    GTestTreeItem *item = new GTestTreeItem(framework, name, fileName, itemType);
    item->setProFile(proFile);
    item->setLine(line);
    item->setColumn(column);

    if (parameterized)
        item->setState(GTestTreeItem::Parameterized);
    if (typed)
        item->setState(GTestTreeItem::Typed);
    if (disabled)
        item->setState(GTestTreeItem::Disabled);
    for (const TestParseResult *testSet : children)
        item->appendChild(testSet->createTestTreeItem());
    return item;
}

static bool includesGTest(const FilePath &fileName)
{
    static const QString gtestH("gtest/gtest.h");
    return CppParser::includeClosureReaches(fileName,
                                            [](const FilePath &include) {
                                                return include.path().endsWith(gtestH);
                                            })
           || CppParser::precompiledHeaderContains(fileName, gtestH);
}

static bool hasGTestNames(const CPlusPlus::Document::Ptr &document)
{
    for (const CPlusPlus::Document::MacroUse &macro : document->macroUses()) {
        if (!macro.isFunctionLike())
            continue;
        if (GTestUtils::isGTestMacro(QLatin1String(macro.macro().name()))) {
            const QList<CPlusPlus::Document::Block> args = macro.arguments();
            if (args.size() != 2)
                continue;
            return true;
        }
    }
    return false;
}

static bool usesCustomGTestMacros(const CPlusPlus::Document::Ptr &document)
{
    static const QRegularExpression regex(
        "\\b(TestBody|TEST(_F)?|GTEST_TEST_?|MakeAndRegisterTestInfo)\\b");
    // macro uses include the macros used inside the expansion of other macros
    QSet<QByteArray> checked;
    for (const CPlusPlus::Document::MacroUse &use : document->macroUses()) {
        const CPlusPlus::Macro &macro = use.macro();
        if (!Utils::insert(checked, macro.name()))
            continue;
        if (GTestUtils::isGTestMacro(QLatin1String(macro.name())))
            continue;
        if (macro.name().startsWith("GTEST_"))
            continue;
        if (regex.match(QString::fromUtf8(macro.definitionText())).hasMatch())
            return true;
    }
    return false;
}

DocumentProcessor GTestParser::init(const QSet<FilePath> &filesToParse, bool fullParse)
{
    Q_UNUSED(filesToParse)
    Q_UNUSED(fullParse)
    return [this, context = createContext()](QPromise<TestParseResultPtr> &promise,
                                             const FilePath &fileName) {
        return processDocument(promise, *context, fileName);
    };
}

bool GTestParser::processDocument(QPromise<TestParseResultPtr> &promise,
                                  const CppParseContext &context,
                                  const FilePath &fileName)
{
    CPlusPlus::Document::Ptr doc = document(fileName);
    if (doc.isNull())
        return false;

    // After document(), which may read the file and its headers into the snapshot.
    const CPlusPlus::Snapshot snapshot = CppEditor::CppModelManager::snapshot();

    if (!includesGTest(fileName))
        return false;

    const QByteArray &fileContent = getFileContent(context, fileName);
    const bool customMacros = usesCustomGTestMacros(doc);
    if (!customMacros && !hasGTestNames(doc)) {
        static const QRegularExpression regex("\\b(TEST(_[FP])?|TYPED_TEST(_P)?|(GTEST_TEST))");
        if (!regex.match(QString::fromUtf8(fileContent)).hasMatch())
            return false;
    }

    const FilePath filePath = doc->filePath();
    CPlusPlus::Document::Ptr document = snapshot.preprocessedDocument(fileContent, fileName, false);
    document->check();
    CPlusPlus::AST *ast = document->translationUnit()->ast();
    GTestVisitor visitor(document, {}, fileContent);
    visitor.accept(ast);

    QMap<GTestCaseSpec, GTestCodeLocationList> result = visitor.gtestFunctions();
    if (customMacros) {
        CPlusPlus::Document::Ptr expanded
            = snapshot.preprocessedDocument(fileContent, fileName, true);
        expanded->check();
        GTestVisitor expandedVisitor(expanded, result, fileContent);
        expandedVisitor.accept(expanded->translationUnit()->ast());
        result = expandedVisitor.gtestFunctions();
    }
    FilePath proFile;
    const QList<CppEditor::ProjectPart::ConstPtr> &ppList =
        CppEditor::CppModelManager::projectPart(filePath);
    if (!ppList.isEmpty())
        proFile = ppList.first()->projectFile;
    else
        return false; // happens if shutting down while parsing

    for (auto it = result.cbegin(); it != result.cend(); ++it) {
        const GTestCaseSpec &testSpec = it.key();
        GTestParseResult *parseResult = new GTestParseResult(framework());
        parseResult->itemType = TestTreeItem::TestSuite;
        parseResult->fileName = fileName;
        parseResult->name = testSpec.testCaseName;
        parseResult->parameterized = testSpec.parameterized;
        parseResult->typed = testSpec.typed;
        parseResult->disabled = testSpec.disabled;
        parseResult->proFile = proFile;

        for (const GTestCodeLocationAndType &location : it.value()) {
            GTestParseResult *testSet = new GTestParseResult(framework());
            testSet->name = location.m_name;
            testSet->fileName = fileName;
            testSet->line = location.m_line;
            testSet->column = location.m_column;
            testSet->disabled = location.m_state & GTestTreeItem::Disabled;
            testSet->itemType = location.m_type;
            testSet->proFile = proFile;

            parseResult->children.append(testSet);
        }

        promise.addResult(TestParseResultPtr(parseResult));
    }
    return !result.isEmpty();
}

} // namespace Autotest::Internal
