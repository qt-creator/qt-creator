// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "slowoptional.h"

#include <QCoreApplication>
#include <QPointer>

using namespace SlowOptional;

// Runs the event loop, as a plugin that waits for something here does.
// The first pass may let another plugin report that it finished, the second
// runs what that queued.
ExtensionSystem::IPlugin::ShutdownFlag MySlowOptional::aboutToShutdown()
{
    const QPointer<IPlugin> self = this;
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    if (!self)
        qWarning("slowoptional: deleted during aboutToShutdown");
    return SynchronousShutdown;
}
