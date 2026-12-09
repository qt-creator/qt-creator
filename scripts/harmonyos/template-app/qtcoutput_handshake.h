// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "qtcoutput_launch.h"
#include "qtcoutput_proof.h"
#include "qtcoutput_socket.h"

#include <optional>
#include <string>

namespace QtcOutput {

std::optional<std::string> exchangeWithCreator(
    int channel, const KeyBytes &key, const LaunchTarget &target, Deadline deadline);

} // namespace QtcOutput
