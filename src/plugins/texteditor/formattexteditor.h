// Copyright (C) 2018 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "texteditor_global.h"

#include "command.h"

#include <utils/result.h>

QT_BEGIN_NAMESPACE
class QTextDocument;
QT_END_NAMESPACE

namespace Utils { class PlainTextEdit; }

namespace TextEditor {

class TextDocument;
class TextEditorWidget;

TEXTEDITOR_EXPORT void formatCurrentFile(const TextEditor::Command &command, int startPos = -1, int endPos = 0);
TEXTEDITOR_EXPORT void formatEditor(TextEditorWidget *editor, const TextEditor::Command &command,
                  int startPos = -1, int endPos = 0);
TEXTEDITOR_EXPORT void formatEditorAsync(TextEditorWidget *editor, const TextEditor::Command &command,
                       int startPos = -1, int endPos = 0);
TEXTEDITOR_EXPORT void updateEditorText(Utils::PlainTextEdit *editor, const QString &text);
TEXTEDITOR_EXPORT void updateDocumentText(QTextDocument *document, const QString &text);
TEXTEDITOR_EXPORT Utils::Result<> formatDocument(TextDocument *document,
                                                 const TextEditor::Command &command);

namespace Internal { QObject *createFormatTextTest(); }

} // namespace TextEditor
