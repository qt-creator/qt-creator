// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0+ OR GPL-3.0 WITH Qt-GPL-exception-1.0

#pragma once

#include <QList>

#include <functional>

namespace Terminal {

class TerminalWidget;

namespace Internal {

void setupTerminalEditor(const std::function<void(TerminalWidget *)> &moveToPane);
enum class EditorActivation { Activate, OpenInBackground };

bool openTerminalInEditor(TerminalWidget *terminal,
                          EditorActivation activation = EditorActivation::Activate);
QList<TerminalWidget *> terminalsInEditors();
void closeAllTerminalEditors();

} // namespace Internal
} // namespace Terminal
