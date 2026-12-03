// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QStringList>

#include <functional>

namespace SerialTerminal::Internal {

void setupSerialDisconnectStep(const std::function<QStringList()> &disconnectAll);

} // SerialTerminal::Internal
