// Copyright (C) 2023 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "texteditorconstants.h"
#include "texteditor_global.h"

#include <KSyntaxHighlighting/Definition>

#include <QFuture>
#include <QLabel>
#include <QPointer>
#include <QTextCharFormat>
#include <QTextDocument>

namespace KSyntaxHighlighting { class Format; }
namespace Utils { class FilePath; }

namespace TextEditor {
class TextDocument;

namespace HighlighterHelper {

using Definition = KSyntaxHighlighting::Definition;
using Definitions = QList<Definition>;

Definition definitionForName(const QString &name);

Definitions definitionsForDocument(const TextDocument *document);
Definitions definitionsForMimeType(const QString &mimeType);
TEXTEDITOR_EXPORT Definitions definitionsForFileName(const Utils::FilePath &filePath);

void rememberDefinitionForDocument(const Definition &definition, const TextDocument *document);
void clearDefinitionForDocumentCache();

TEXTEDITOR_EXPORT TextStyle categoryForKateStyle(int style);
TEXTEDITOR_EXPORT QTextCharFormat applyKateFormat(const KSyntaxHighlighting::Format &format,
                                                  QTextCharFormat baseFormat,
                                                  bool useDefinitionColors = true);

TEXTEDITOR_EXPORT void addCustomHighlighterPath(const Utils::FilePath &path);
void downloadDefinitions(const QPointer<QLabel> &logger = {});
void reload();

void handleShutdown();

TEXTEDITOR_EXPORT QFuture<QTextDocument *> highlightCode(const QString &code,
                                                         const QString &mimeType);

} // namespace HighlighterHelper

} // namespace TextEditor
