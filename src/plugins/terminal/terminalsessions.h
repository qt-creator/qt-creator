// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0+ OR GPL-3.0 WITH Qt-GPL-exception-1.0

#pragma once

#include <QString>

namespace Terminal {

class TerminalPane;
class TerminalWidget;

namespace Internal {

void setupTerminalSessions(TerminalPane *pane);
TerminalWidget *takeSavedEditorTerminal(const QString &key);
void removeSavedOutput(const QString &key);

} // namespace Internal
} // namespace Terminal
