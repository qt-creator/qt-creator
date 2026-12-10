// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#ifdef WITH_TESTS
class QObject;
#endif

namespace ProjectExplorer { class Kit; }

namespace HarmonyOs::Internal {

void setupHarmonyOsDebugSupport();

bool usesPlatformDebugStart(const ProjectExplorer::Kit *kit);

#ifdef WITH_TESTS
QObject *createHarmonyOsDebugSupportTest();
#endif

} // namespace HarmonyOs::Internal
