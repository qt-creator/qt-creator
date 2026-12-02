// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QObject>
#include <QScopeGuard>

#include <functional>

namespace Profiler::Internal {

QScopeGuard<std::function<void()>> restoreLaunchTarget();

class ProfilerRecorderTest : public QObject
{
    Q_OBJECT

private slots:
    void testBackendsShareTheLaunchTarget();
    void testSeedingKeepsWhatTheUserTyped();
};

} // namespace Profiler::Internal
