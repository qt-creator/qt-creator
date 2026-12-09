// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtcoutput_log.h"

namespace QtcOutput {

std::nullopt_t reportFailure(const char *step)
{
    logWarning("%{public}s failed", step);
    return std::nullopt;
}

std::nullopt_t reportFailureWithCode(const char *step, const char *codeName, long long code)
{
    logWarning("%{public}s failed, %{public}s %{public}lld", step, codeName, code);
    return std::nullopt;
}

std::nullopt_t reportFailureWithError(const char *step, int error)
{
    return reportFailureWithCode(step, "errno", error);
}

} // namespace QtcOutput
