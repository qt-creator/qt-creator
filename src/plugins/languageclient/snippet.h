// Copyright (C) 2021 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "languageclient_global.h"

#include <texteditor/snippets/snippetparser.h>

#include <functional>
#include <optional>

namespace TextEditor { class TextEditorWidget; }

namespace LanguageClient {

using SnippetVariableResolver = std::function<std::optional<QString>(const QString &name)>;

LANGUAGECLIENT_EXPORT TextEditor::SnippetParseResult parseSnippet(
    const QString &snippet, const SnippetVariableResolver &resolveVariable = {});
LANGUAGECLIENT_EXPORT SnippetVariableResolver snippetVariableResolver(
    TextEditor::TextEditorWidget *editorWidget);
LANGUAGECLIENT_EXPORT TextEditor::SnippetParser snippetParser(
    TextEditor::TextEditorWidget *editorWidget);

#ifdef WITH_TESTS
QObject *createSnippetParsingTest();
#endif

} // namespace LanguageClient
