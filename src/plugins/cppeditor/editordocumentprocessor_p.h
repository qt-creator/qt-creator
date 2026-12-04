// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "builtineditordocumentparser.h"
#include "cppcodemodelsettings.h"
#include "cppcursorinfo.h"
#include "cppsemanticinfo.h"
#include "cppsemanticinfoupdater.h"

#include <texteditor/blockrange.h>
#include <texteditor/refactoroverlay.h>

#include <QFuture>
#include <QObject>
#include <QScopedPointer>
#include <QTextEdit>

namespace TextEditor { class TextDocument; }

namespace CppEditor {

class EditorDocumentProcessor;
class SemanticHighlighter;

namespace Internal {

class EditorDocumentProcessorPrivate final : public QObject
{
    Q_OBJECT

public:
    EditorDocumentProcessorPrivate(EditorDocumentProcessor *q, TextEditor::TextDocument *document);
    ~EditorDocumentProcessorPrivate() override;

    static EditorDocumentProcessorPrivate *get(EditorDocumentProcessor *processor);

    void run(bool projectsUpdated);
    void semanticRehighlight();
    void recalculateSemanticInfoDetached(bool force);
    SemanticInfo recalculateSemanticInfo();
    CPlusPlus::Snapshot snapshot();
    BaseEditorDocumentParser::Ptr parser();
    bool isParserRunning() const;
    void setParserConfig(const BaseEditorDocumentParser::Configuration &config);
    QFuture<CursorInfo> cursorInfo(const CursorInfoParams &params);

    const Utils::FilePath &filePath() const { return m_filePath; }

signals:
    void projectPartInfoUpdated(const ProjectPartInfo &projectPartInfo);

    void codeWarningsUpdated(unsigned revision,
                             const QList<QTextEdit::ExtraSelection> &selections,
                             const TextEditor::RefactorMarkers &refactorMarkers);

    void ifdefedOutBlocksUpdated(unsigned revision,
                                 const QList<TextEditor::BlockRange> &ifdefedOutBlocks);

    void cppDocumentUpdated(const CPlusPlus::DocumentPtr &document);    // TODO: Remove me
    void semanticInfoUpdated(const SemanticInfo semanticInfo); // TODO: Remove me

private:
    void onParserFinished(CPlusPlus::Document::Ptr document, CPlusPlus::Snapshot snapshot);
    void onSemanticInfoUpdated(const SemanticInfo semanticInfo);
    void onCodeWarningsUpdated(CPlusPlus::Document::Ptr document,
                               const QList<CPlusPlus::DiagnosticMessage> &codeWarnings);

    SemanticInfo::Source createSemanticInfoSource(bool force) const;
    unsigned revision() const { return static_cast<unsigned>(m_textDocument->revision()); }

    EditorDocumentProcessor * const q;
    const Utils::FilePath m_filePath;
    QTextDocument * const m_textDocument;
    CppCodeModelSettingsData m_settings;

    BuiltinEditorDocumentParser::Ptr m_parser;
    QFuture<void> m_parserFuture;

    CPlusPlus::Snapshot m_documentSnapshot;
    QList<QTextEdit::ExtraSelection> m_codeWarnings;
    bool m_codeWarningsUpdated = false;

    SemanticInfoUpdater m_semanticInfoUpdater;
    QScopedPointer<SemanticHighlighter> m_semanticHighlighter;
};

} // namespace Internal
} // namespace CppEditor
