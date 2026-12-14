// Copyright (C) 2020 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "core_global.h"

#include <utils/filepath.h>
#include <utils/result.h>

#include <QCoreApplication>

namespace ExtensionSystem { class PluginSpec; }

namespace Core {

enum class InstallResult {
    Success,
    Error,
    NeedsRestart,
};

CORE_EXPORT InstallResult
executePluginInstallWizard(const Utils::FilePath &archive = {}, bool prepareForUpdate = false);

CORE_EXPORT Utils::Result<> checkHostCanLoadPlugin(const ExtensionSystem::PluginSpec &spec);

CORE_EXPORT QString msgPluginChangesRequireRestart();

} // namespace Core
