// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <cppeditor/editordocumentprocessor.h>

namespace ClangCodeModel::Internal {

class ClangEditorDocumentProcessor : public CppEditor::EditorDocumentProcessor
{
    Q_OBJECT

public:
    using EditorDocumentProcessor::EditorDocumentProcessor;

    static ClangEditorDocumentProcessor *get(const Utils::FilePath &filePath);

private:
    bool isSemanticHighlightingEnabled() const override;
    void forceUpdate(TextEditor::TextDocument *document) override;
};

} // namespace ClangCodeModel::Internal
