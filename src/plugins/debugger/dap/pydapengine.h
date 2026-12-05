// Copyright (C) 2023 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0+ OR GPL-3.0 WITH Qt-GPL-exception-1.0

#pragma once

#include "dapengine.h"

namespace Debugger::Internal {

// debugpy, started to wait for Qt Creator, with the main script and its arguments, or to attach;
// in the run configuration's working directory
Utils::ProcessRunData debugpyRunData(const DebuggerRunParameters &rp);

class PyDapEngine : public DapEngine
{
public:
    PyDapEngine();

private:
    void handleDapInitialize() override;
    void quitDebugger() override;

    void setupEngine() override;

    bool acceptsBreakpoint(const BreakpointParameters &bp) const override;

    const QLoggingCategory &logCategory() override;
};

} // Debugger::Internal
