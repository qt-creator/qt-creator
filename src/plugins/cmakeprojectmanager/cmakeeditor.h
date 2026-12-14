// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <texteditor/textdocument.h>

namespace TextEditor { class TextEditorWidget; }

namespace CMakeProjectManager::Internal {

class CMakeOutlineModel;

// The document of the CMake editor. It carries the outline of the file, which
// the outline pane and the combo box of the editor tool bar show.
class CMakeTextDocument final : public TextEditor::TextDocument
{
    Q_OBJECT

public:
    CMakeTextDocument();

    CMakeOutlineModel *outlineModel() const { return m_outlineModel; }

    void reformat(const ReformatCallback &onDone) final;

private:
    CMakeOutlineModel * const m_outlineModel;
};

// Gives an editor that is not the CMake editor itself, such as the snippet
// editor of the preferences, the highlighting and the indentation of one.
void decorateCMakeEditor(TextEditor::TextEditorWidget *editor);

void setupCMakeEditor();

} // CMakeProjectManager::Internal
