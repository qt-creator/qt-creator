// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <extensionsystem/iplugin.h>

namespace Failing {

class FailingPlugin final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "plugin" FILE "failing.json")

public:
    Utils::Result<> initialize(const QStringList &) final
    {
        return Utils::ResultError("Initialization failed on purpose.");
    }
};

} // namespace Failing

#include "failing.moc"
