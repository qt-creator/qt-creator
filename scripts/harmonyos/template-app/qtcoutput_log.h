// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <hilog/log.h>

#include <optional>

namespace QtcOutput {

inline constexpr unsigned int logDomain = 0x0;
inline constexpr const char *logTag = "QtcOutput";

template<typename... Arguments>
void logWarning(const char *format, Arguments... arguments)
{
    ::OH_LOG_Print(::LOG_APP, ::LOG_WARN, logDomain, logTag, format, arguments...);
}

std::nullopt_t reportFailure(const char *step);
std::nullopt_t reportFailureWithCode(const char *step, const char *codeName, long long code);
std::nullopt_t reportFailureWithError(const char *step, int error);

} // namespace QtcOutput
