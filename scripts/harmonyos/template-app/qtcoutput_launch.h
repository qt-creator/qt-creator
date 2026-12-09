// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace QtcOutput {

struct LaunchTarget
{
    uint16_t port = 0;
    std::string_view token;
};

enum class ArgumentsState { Incomplete, Complete, Invalid };

std::optional<LaunchTarget> parseLaunchUri(std::string_view uri);
ArgumentsState appendArguments(std::string &arguments, std::string_view received);

} // namespace QtcOutput
