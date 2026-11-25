// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/environment.h>
#include <utils/result.h>

#include <QtGlobal>

#include <optional>

namespace ProjectExplorer { class Kit; }

namespace Debugger::Internal {

void runAttachToRemoteServerDialog();
void runStartAndDebugApplicationDialog();
void runStartRemoteCdbSessionDialog(ProjectExplorer::Kit *kit);
void runAttachToQmlPortDialog();

// The environment to start an inferior with when the one of the device could not be fetched.
Utils::Result<Utils::Environment> environmentForUnknownDevice(
    const Utils::Environment &mergedEnvironment,
    const Utils::EnvironmentChanges &changes,
    Utils::MacroExpander *expander,
    Utils::OsType osType,
    const QString &deviceName);

std::optional<quint64> runAddressDialog(quint64 initialAddress);

} // Debugger::Internal
