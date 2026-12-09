// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "qtcoutput_descriptor.h"

#include <optional>

namespace QtcOutput {

struct Redirection
{
    Descriptor input;
    Descriptor originalOut;
    Descriptor originalError;
};

bool flushStreams();
std::optional<Redirection> redirectStandardStreams();
void restoreStandardStreams(const Redirection &redirection);

} // namespace QtcOutput
