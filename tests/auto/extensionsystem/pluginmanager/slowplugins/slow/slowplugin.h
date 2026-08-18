// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <extensionsystem/iplugin.h>

#if defined(SLOWPLUGIN_LIBRARY)
#  define SLOWPLUGIN_EXPORT Q_DECL_EXPORT
#elif defined(SLOWPLUGIN_STATIC_LIBRARY)
#  define SLOWPLUGIN_EXPORT
#else
#  define SLOWPLUGIN_EXPORT Q_DECL_IMPORT
#endif

namespace SlowPlugin {

// Stops only when the test emits asynchronousShutdownFinished().
class SLOWPLUGIN_EXPORT MySlowPlugin final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "plugin" FILE "slowplugin.json")

public:
    MySlowPlugin() = default;

    ShutdownFlag aboutToShutdown() final { return AsynchronousShutdown; }
};

} // namespace SlowPlugin
