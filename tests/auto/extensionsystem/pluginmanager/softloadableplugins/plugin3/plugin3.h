// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <extensionsystem/iplugin.h>

#if defined(SOFTPLUGIN3_LIBRARY)
#  define SOFTPLUGIN3_EXPORT Q_DECL_EXPORT
#elif defined(SOFTPLUGIN3_STATIC_LIBRARY)
#  define SOFTPLUGIN3_EXPORT
#else
#  define SOFTPLUGIN3_EXPORT Q_DECL_IMPORT
#endif

namespace SoftPlugin3 {

class SOFTPLUGIN3_EXPORT MySoftPlugin3 final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "plugin" FILE "plugin3.json")

public:
    MySoftPlugin3() = default;
};

} // namespace SoftPlugin3
