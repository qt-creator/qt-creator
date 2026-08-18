// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <extensionsystem/iplugin.h>

#if defined(SLOWBASE_LIBRARY)
#  define SLOWBASE_EXPORT Q_DECL_EXPORT
#elif defined(SLOWBASE_STATIC_LIBRARY)
#  define SLOWBASE_EXPORT
#else
#  define SLOWBASE_EXPORT Q_DECL_IMPORT
#endif

namespace SlowBase {

class SLOWBASE_EXPORT MySlowBase final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "plugin" FILE "slowbase.json")

public:
    MySlowBase() = default;
};

} // namespace SlowBase
