// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/filepath.h>

namespace ProjectExplorer {
enum class BuildAction;
class BuildSystem;
class ProjectNode;
}

namespace CMakeProjectManager {

class CMakeProject;

namespace Internal {

void setupCMakeManager();
void setupOnlineHelpManager();

void runCMake(ProjectExplorer::BuildSystem *buildSystem);
// Returns the file the trace goes to, or nothing if the run did not start.
Utils::FilePath runCMakeWithProfiling(ProjectExplorer::BuildSystem *buildSystem);
void reloadCMakePresets(CMakeProject *project);

void runSubprojectOperation(
    ProjectExplorer::BuildSystem *bs,
    const ProjectExplorer::ProjectNode *node,
    ProjectExplorer::BuildAction action);

} // namespace Internal
} // namespace CMakeProjectManager
