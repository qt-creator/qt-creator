// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "editordocumentprocessor.h"

#include "builtincursorinfo.h"
#include "cppchecksymbols.h"
#include "cppeditordocument.h"
#include "cppmodelmanager.h"
#include "cpptoolsreuse.h"
#include "cppworkingcopy.h"
#include "editordocumentprocessor_p.h"
#include "semantichighlighter.h"

#include <coreplugin/editormanager/documentmodel.h>

#include <projectexplorer/projectmanager.h>

#include <texteditor/fontsettings.h>
#include <texteditor/textdocument.h>

#include <cplusplus/CppDocument.h>
#include <cplusplus/SimpleLexer.h>

#include <utils/async.h>
#include <utils/qtcassert.h>
#include <utils/textutils.h>

#include <QLoggingCategory>
#include <QPromise>
#include <QTextBlock>

static Q_LOGGING_CATEGORY(log, "qtc.cppeditor.builtineditordocumentprocessor", QtWarningMsg)

using namespace Utils;

namespace CppEditor {
namespace {

QList<QTextEdit::ExtraSelection> toTextEditorSelections(
                const QList<CPlusPlus::DiagnosticMessage> &diagnostics,
                QTextDocument *textDocument)
{
    const TextEditor::FontSettingsData fontSettings = TextEditor::globalFontSettings().data();

    QTextCharFormat warningFormat = fontSettings.toTextCharFormat(TextEditor::C_WARNING);
    QTextCharFormat errorFormat = fontSettings.toTextCharFormat(TextEditor::C_ERROR);

    QList<QTextEdit::ExtraSelection> result;
    for (const CPlusPlus::DiagnosticMessage &m : diagnostics) {
        QTextEdit::ExtraSelection sel;
        if (m.isWarning())
            sel.format = warningFormat;
        else
            sel.format = errorFormat;

        QTextCursor c(textDocument->findBlockByNumber(m.line() - 1));
        const QString text = c.block().text();
        const int startPos = m.column() > 0 ? m.column() - 1 : 0;
        if (m.length() > 0 && startPos + m.length() <= text.size()) {
            c.setPosition(c.position() + startPos);
            c.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, m.length());
        } else {
            for (int i = 0; i < text.size(); ++i) {
                if (!text.at(i).isSpace()) {
                    c.setPosition(c.position() + i);
                    break;
                }
            }
            c.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        }
        sel.cursor = c;
        sel.format.setToolTip(m.text());
        result.append(sel);
    }

    return result;
}

CheckSymbols *createHighlighter(const CPlusPlus::Document::Ptr &doc,
                                          const CPlusPlus::Snapshot &snapshot,
                                          QTextDocument *textDocument)
{
    QTC_ASSERT(doc, return nullptr);
    QTC_ASSERT(doc->translationUnit(), return nullptr);
    QTC_ASSERT(doc->translationUnit()->ast(), return nullptr);
    QTC_ASSERT(textDocument, return nullptr);

    using namespace CPlusPlus;
    using Result = TextEditor::HighlightingResult;
    QList<Result> macroUses;

    using Utils::Text::convertPosition;

    // Get macro definitions
    for (const CPlusPlus::Macro &macro : doc->definedMacros()) {
        int line, column;
        convertPosition(textDocument, macro.utf16CharOffset(), &line, &column);
        QTC_ASSERT(line > 0 && column >= 0, qDebug() << doc->filePath() << macro.toString();
                   continue);

        Result use(line, column + 1, macro.nameToQString().size(), SemanticHighlighter::MacroUse);
        macroUses.append(use);
    }

    const LanguageFeatures features = doc->languageFeatures();

    // Get macro uses
    for (const Document::MacroUse &macro : doc->macroUses()) {
        const QString name = macro.macro().nameToQString();

        //Filter out QtKeywords
        if (features.qtKeywordsEnabled && isQtKeyword(name))
            continue;

        SimpleLexer tokenize;
        tokenize.setLanguageFeatures(features);

        // Filter out C++ keywords
        const Tokens tokens = tokenize(name);
        if (!tokens.isEmpty() && (tokens.at(0).isKeyword() || tokens.at(0).isObjCAtKeyword()))
            continue;

        int line, column;
        convertPosition(textDocument, macro.utf16charsBegin(), &line, &column);
        QTC_ASSERT(line > 0 && column >= 0, qDebug() << doc->filePath()
                                                      << macro.macro().toString(); continue);

        Result use(line, column + 1, name.size(), SemanticHighlighter::MacroUse);
        macroUses.append(use);
    }

    LookupContext context(doc, snapshot);
    return CheckSymbols::create(doc, textDocument->toPlainText(), context, macroUses);
}

QList<TextEditor::BlockRange> toTextEditorBlocks(
        const QList<CPlusPlus::Document::Block> &skippedBlocks)
{
    QList<TextEditor::BlockRange> result;
    result.reserve(skippedBlocks.size());
    for (const CPlusPlus::Document::Block &block : skippedBlocks)
        result.append(TextEditor::BlockRange(block.utf16charsBegin(), block.utf16charsEnd()));
    return result;
}

} // anonymous namespace

static void runParser(QPromise<void> &promise,
                      BaseEditorDocumentParser::Ptr parser,
                      BaseEditorDocumentParser::UpdateParams updateParams)
{
    promise.setProgressRange(0, 1);
    if (promise.isCanceled()) {
        promise.setProgressValue(1);
        return;
    }

    parser->update(promise, updateParams);
    CppModelManager::finishedRefreshingSourceFiles({parser->filePath()});

    promise.setProgressValue(1);
}

/*!
    \class CppEditor::EditorDocumentProcessor

    \brief The EditorDocumentProcessor class controls and executes all
           document relevant actions (reparsing, semantic highlighting, additional
           semantic calculations) after a text document has changed.
*/

EditorDocumentProcessor::EditorDocumentProcessor(TextEditor::TextDocument *document)
    : d(new Internal::EditorDocumentProcessorPrivate(this, document))
{
}

EditorDocumentProcessor::~EditorDocumentProcessor()
{
    delete d;
}

const FilePath &EditorDocumentProcessor::filePath() const
{
    return d->filePath();
}

BaseEditorDocumentParser::Configuration EditorDocumentProcessor::parserConfig() const
{
    return d->parser()->configuration();
}

bool EditorDocumentProcessor::isSemanticHighlightingEnabled() const
{
    return true;
}

void EditorDocumentProcessor::forceUpdate(TextEditor::TextDocument *) {}

namespace Internal {

EditorDocumentProcessorPrivate::EditorDocumentProcessorPrivate(EditorDocumentProcessor *q,
                                                               TextEditor::TextDocument *document)
    : q(q)
    , m_filePath(document->filePath())
    , m_textDocument(document->document())
    , m_settings(CppCodeModelSettings::settingsForFile(m_filePath))
    , m_parser(new BuiltinEditorDocumentParser(m_filePath,
                                               m_settings.effectiveIndexerFileSizeLimitInMb()))
    , m_semanticHighlighter(new SemanticHighlighter(document))
{
    BaseEditorDocumentParser::Configuration config = m_parser->configuration();
    config.setUsePrecompiledHeaders(m_settings.pchUsage != PchUsage::PchUse_None);
    m_parser->setConfiguration(config);

    m_semanticHighlighter->setHighlightingRunner(
                [this]() -> QFuture<TextEditor::HighlightingResult> {
                    const SemanticInfo semanticInfo = m_semanticInfoUpdater.semanticInfo();
                    CheckSymbols *checkSymbols = createHighlighter(semanticInfo.doc, semanticInfo.snapshot,
                    m_textDocument);
                    QTC_ASSERT(checkSymbols, return QFuture<TextEditor::HighlightingResult>());
                    connect(checkSymbols, &CheckSymbols::codeWarningsUpdated,
                    this, &EditorDocumentProcessorPrivate::onCodeWarningsUpdated);
                    return checkSymbols->start();
                });

    connect(m_parser.data(), &BuiltinEditorDocumentParser::projectPartInfoUpdated,
            this, &EditorDocumentProcessorPrivate::projectPartInfoUpdated);
    connect(m_parser.data(), &BuiltinEditorDocumentParser::finished,
            this, &EditorDocumentProcessorPrivate::onParserFinished);
    connect(m_parser.data(), &BuiltinEditorDocumentParser::finished, this, [this] {
        emit this->q->parserConfigChanged(m_filePath, m_parser->configuration());
    });
    connect(&m_semanticInfoUpdater, &SemanticInfoUpdater::updated,
            this, &EditorDocumentProcessorPrivate::onSemanticInfoUpdated);
}

EditorDocumentProcessorPrivate::~EditorDocumentProcessorPrivate()
{
    m_parserFuture.cancel();
}

EditorDocumentProcessorPrivate *EditorDocumentProcessorPrivate::get(
    EditorDocumentProcessor *processor)
{
    QTC_ASSERT(processor, return nullptr);
    return processor->d;
}

void EditorDocumentProcessorPrivate::run(bool projectsUpdated)
{
    if (projectsUpdated)
        m_settings = CppCodeModelSettings::settingsForFile(m_filePath);

    const Language languagePreference
        = m_settings.interpretAmbiguousHeadersAsC ? Language::C : Language::Cxx;

    const BaseEditorDocumentParser::UpdateParams updateParams{
        CppModelManager::workingCopy(),
        ProjectExplorer::ProjectManager::startupProject(),
        languagePreference,
        projectsUpdated};
    m_parserFuture = Utils::asyncRun(CppModelManager::sharedThreadPool(),
                                     runParser, parser(), updateParams);
}

BaseEditorDocumentParser::Ptr EditorDocumentProcessorPrivate::parser()
{
    return m_parser;
}

CPlusPlus::Snapshot EditorDocumentProcessorPrivate::snapshot()
{
    return m_parser->snapshot();
}

void EditorDocumentProcessorPrivate::recalculateSemanticInfoDetached(bool force)
{
    const auto source = createSemanticInfoSource(force);
    m_semanticInfoUpdater.updateDetached(source);
}

void EditorDocumentProcessorPrivate::semanticRehighlight()
{
    if (!q->isSemanticHighlightingEnabled())
        return;

    if (m_semanticInfoUpdater.semanticInfo().doc) {
        if (const CPlusPlus::Document::Ptr document = m_documentSnapshot.document(m_filePath)) {
            m_codeWarnings = toTextEditorSelections(document->diagnosticMessages(), m_textDocument);
            m_codeWarningsUpdated = false;
        }

        m_semanticHighlighter->updateFormatMapFromFontSettings();
        m_semanticHighlighter->run();
    }
}

SemanticInfo EditorDocumentProcessorPrivate::recalculateSemanticInfo()
{
    const auto source = createSemanticInfoSource(false);
    return m_semanticInfoUpdater.update(source);
}

bool EditorDocumentProcessorPrivate::isParserRunning() const
{
    return m_parserFuture.isRunning();
}

void EditorDocumentProcessorPrivate::setParserConfig(
        const BaseEditorDocumentParser::Configuration &config)
{
    m_parser->setConfiguration(config);
    emit q->parserConfigChanged(m_filePath, config);
}

QFuture<CursorInfo>
EditorDocumentProcessorPrivate::cursorInfo(const CursorInfoParams &params)
{
    return BuiltinCursorInfo::run(params);
}

void EditorDocumentProcessorPrivate::onParserFinished(CPlusPlus::Document::Ptr document,
                                                      CPlusPlus::Snapshot snapshot)
{
    if (document.isNull())
        return;

    if (document->filePath() != m_filePath)
        return; // some other document got updated

    if (document->editorRevision() != revision())
        return; // outdated content, wait for a new document to be parsed

    qCDebug(log) << "document parsed" << document->filePath() << document->editorRevision();

    // Emit ifdefed out blocks
    if (q->isSemanticHighlightingEnabled()) {
        const auto ifdefoutBlocks = toTextEditorBlocks(document->skippedBlocks());
        emit ifdefedOutBlocksUpdated(revision(), ifdefoutBlocks);
    }

    // Store parser warnings
    m_codeWarnings = toTextEditorSelections(document->diagnosticMessages(), m_textDocument);
    m_codeWarningsUpdated = false;

    emit cppDocumentUpdated(document);

    m_documentSnapshot = snapshot;
    const auto source = createSemanticInfoSource(false);
    QTC_CHECK(source.snapshot.contains(document->filePath()));
    m_semanticInfoUpdater.updateDetached(source);

    const QList<Core::IDocument *> openDocuments = Core::DocumentModel::openedDocuments();
    for (Core::IDocument * const openDocument : openDocuments) {
        const auto cppEditorDoc = qobject_cast<CppEditorDocument *>(openDocument);
        if (!cppEditorDoc)
            continue;
        if (cppEditorDoc->filePath() == document->filePath())
            continue;
        CPlusPlus::Document::Ptr cppDoc
            = CppModelManager::document(cppEditorDoc->filePath(), DocumentLookup::SnapshotOnly);
        if (!cppDoc)
            continue;
        if (!cppDoc->includedFiles().contains(document->filePath()))
            continue;
        cppEditorDoc->scheduleProcessDocument();
        q->forceUpdate(cppEditorDoc);
    }
}

void EditorDocumentProcessorPrivate::onSemanticInfoUpdated(const SemanticInfo semanticInfo)
{
    qCDebug(log) << "semantic info updated"
                 << semanticInfo.doc->filePath() << semanticInfo.revision << semanticInfo.complete;

    emit semanticInfoUpdated(semanticInfo);

    if (q->isSemanticHighlightingEnabled())
        m_semanticHighlighter->run();
}

void EditorDocumentProcessorPrivate::onCodeWarningsUpdated(
    CPlusPlus::Document::Ptr document,
    const QList<CPlusPlus::DiagnosticMessage> &codeWarnings)
{
    if (document.isNull())
        return;

    if (document->filePath() != m_filePath)
        return; // some other document got updated

    if (document->editorRevision() != revision())
        return; // outdated content, wait for a new document to be parsed

    if (m_codeWarningsUpdated)
        return; // code warnings already updated

    m_codeWarnings += toTextEditorSelections(codeWarnings, m_textDocument);
    m_codeWarningsUpdated = true;
    emit codeWarningsUpdated(revision(),
                             m_codeWarnings,
                             TextEditor::RefactorMarkers());
}

SemanticInfo::Source EditorDocumentProcessorPrivate::createSemanticInfoSource(bool force) const
{
    QByteArray source;
    int revision = 0;
    if (const auto entry = CppModelManager::workingCopy().get(m_filePath)) {
        source = entry->first;
        revision = entry->second;
    }
    return SemanticInfo::Source(m_filePath, source, revision, m_documentSnapshot, force);
}

} // namespace Internal
} // namespace CppEditor
