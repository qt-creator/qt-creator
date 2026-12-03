// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QtTaskTree/QTaskTree>

namespace ProjectExplorer { class RunControl; }
namespace Utils {
class CommandLine;
class ProcessRunData;
} // Utils

namespace Valgrind::Internal {

enum ToolMode {
    DebugMode     = 0x1,
    ProfileMode   = 0x2,
    ReleaseMode   = 0x4,
    SymbolsMode   = DebugMode   | ProfileMode,
    OptimizedMode = ProfileMode | ReleaseMode,
};

bool wantRunTool(ToolMode toolMode, const QString &toolName);

class ValgrindProcess;
class ValgrindSettings;

void loadValgrindSettings(ValgrindSettings &settings,
                          const ProjectExplorer::RunControl *runControl);
QtTaskTree::ExecutableItem initValgrindRecipe(const QtTaskTree::Storage<ValgrindSettings> &storage,
                                           ProjectExplorer::RunControl *runControl);
Utils::ProcessRunData debuggeeRunData(const Utils::ProcessRunData &runnable,
                                      const ValgrindSettings &settings);
void setupValgrindProcess(ValgrindProcess *process, ProjectExplorer::RunControl *runControl,
                          const Utils::CommandLine &valgrindCommand,
                          const ValgrindSettings &settings);
Utils::CommandLine defaultValgrindCommand(ProjectExplorer::RunControl *runControl,
                                          const ValgrindSettings &settings);

} // Valgrind::Internal
