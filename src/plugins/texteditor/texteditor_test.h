// Copyright (C) 2024 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QObject>

namespace TextEditor::Internal {

QObject *createTextEditorTest();
QObject *createCleanWhitespaceTest();
QObject *createSortLinesTest();
QObject *createSelectAllTest();
QObject *createReformatDocumentTest();
QObject *createUndoCursorTest();
QObject *createRewrapParagraphTest();
QObject *createExternalToolReadOnlyTest();
QObject *createParagraphMovementTest();
QObject *createPasteReindentTest();
QObject *createRevertToSavedTest();
QObject *createFindReplaceTest();
QObject *createSnippetTest();
QObject *createPrintTest();
QObject *createFollowSymbolTest();
QObject *createScopeEndAnnotationsTest();
QObject *createDoubleClickSelectsInParenthesesTest();
QObject *createReadOnlyFilesTest();
QObject *createInlayHintTest();

} // TextEditor::Internal
