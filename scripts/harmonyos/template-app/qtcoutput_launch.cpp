// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtcoutput_launch.h"

#include "qtcoutput_log.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <system_error>

namespace QtcOutput {

constexpr std::string_view schemePrefix = "qtcreator-run-";
constexpr std::string_view runPath = "://run/";
constexpr char targetSeparator = '/';
constexpr char argumentTerminator = '\0';
constexpr size_t tokenLength = 32;
constexpr size_t maxArgumentBytes = 64 * 1024;

static bool isLowerHex(char character)
{
    return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
}

std::optional<LaunchTarget> parseLaunchUri(std::string_view uri)
{
    if (!uri.starts_with(schemePrefix))
        return reportFailure("launch uri scheme");
    const size_t runPathPosition = uri.find(runPath);
    if (runPathPosition == std::string_view::npos)
        return reportFailure("launch uri path");
    uri.remove_prefix(runPathPosition + runPath.size());
    const size_t separator = uri.find(targetSeparator);
    if (separator == std::string_view::npos)
        return reportFailure("launch uri separator");

    LaunchTarget target = {};
    const char *const portEnd = uri.data() + separator;
    const auto parsed = std::from_chars(uri.data(), portEnd, target.port);
    if (parsed.ec != std::errc{} || parsed.ptr != portEnd || !target.port)
        return reportFailure("launch port");

    target.token = uri.substr(separator + sizeof(targetSeparator));
    const bool isToken = target.token.size() == tokenLength
        && std::all_of(target.token.begin(), target.token.end(), isLowerHex);
    if (!isToken)
        return reportFailure("launch token");
    return target;
}

ArgumentsState appendArguments(std::string &arguments, std::string_view received)
{
    const size_t end = received.find(argumentTerminator);
    if (end != std::string_view::npos && end + sizeof(argumentTerminator) < received.size()) {
        reportFailure("bytes after the arguments");
        return ArgumentsState::Invalid;
    }
    arguments.append(received.substr(0, end));
    if (arguments.size() > maxArgumentBytes) {
        reportFailure("arguments too long");
        return ArgumentsState::Invalid;
    }
    return end == std::string_view::npos ? ArgumentsState::Incomplete : ArgumentsState::Complete;
}

} // namespace QtcOutput
