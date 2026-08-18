// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <extensionsystem/iplugin.h>

#if defined(SLOWOPTIONAL_LIBRARY)
#  define SLOWOPTIONAL_EXPORT Q_DECL_EXPORT
#elif defined(SLOWOPTIONAL_STATIC_LIBRARY)
#  define SLOWOPTIONAL_EXPORT
#else
#  define SLOWOPTIONAL_EXPORT Q_DECL_IMPORT
#endif

namespace SlowOptional {

class SLOWOPTIONAL_EXPORT MySlowOptional final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "plugin" FILE "slowoptional.json")

public:
    MySlowOptional() = default;

    ShutdownFlag aboutToShutdown() final;
};

} // namespace SlowOptional
