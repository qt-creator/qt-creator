// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "harmonyospackager.h"

#include <QString>

namespace ProjectExplorer { class BuildConfiguration; }

#ifdef WITH_TESTS
class QObject;
#endif

namespace Utils { class FilePath; }

namespace HarmonyOs::Internal {

bool isThisDeviceDeployment(const ProjectExplorer::BuildConfiguration *bc);
Utils::Result<InstalledRunInfo> installedRunInfo(const ProjectExplorer::BuildConfiguration *bc);

Utils::Result<uint> directoryOwnerId(const Utils::FilePath &directory);
// Whether the package installed on this device can be held for a debugger, and if so the
// bundle name its application process has.
Utils::Result<QString> checkInstalledDebugging(const ProjectExplorer::BuildConfiguration *bc);

void setupHarmonyOsDeployStep();
void setupHarmonyOsDeployConfiguration();

QString gateDebugServerProblem(const Utils::FilePath &deviceServer, const Utils::FilePath &project);

#ifdef WITH_TESTS
QObject *createHarmonyOsManifestTest();
#endif

} // namespace HarmonyOs::Internal
