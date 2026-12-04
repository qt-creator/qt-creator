// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "baseeditordocumentparser.h"
#include "cppeditor_global.h"

#include <QObject>

namespace TextEditor { class TextDocument; }
namespace Utils { class FilePath; }

namespace CppEditor {
namespace Internal { class EditorDocumentProcessorPrivate; }

class CPPEDITOR_EXPORT EditorDocumentProcessor : public QObject
{
    Q_OBJECT

public:
    explicit EditorDocumentProcessor(TextEditor::TextDocument *document);
    ~EditorDocumentProcessor() override;

    const Utils::FilePath &filePath() const;
    BaseEditorDocumentParser::Configuration parserConfig() const;

signals:
    void parserConfigChanged(const Utils::FilePath &filePath,
                             const BaseEditorDocumentParser::Configuration &config);

private:
    virtual bool isSemanticHighlightingEnabled() const;
    virtual void forceUpdate(TextEditor::TextDocument *document);

    friend class Internal::EditorDocumentProcessorPrivate;
    Internal::EditorDocumentProcessorPrivate * const d;
};

} // namespace CppEditor
