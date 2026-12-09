// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "qtcoutput_descriptor.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include <sys/time.h>

namespace QtcOutput {

using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;

inline constexpr auto handshakeTimeout = std::chrono::seconds(2);
inline constexpr ::timeval noSendTimeout = {};
inline constexpr int noFlags = 0;

bool sendBytes(int fd, std::span<const std::byte> bytes);
std::optional<size_t> receiveSome(int fd, void *buffer, size_t size, Deadline deadline);
bool receiveExactly(int fd, uint8_t *bytes, size_t size, Deadline deadline);
bool setSendTimeout(int channel, const ::timeval &timeout);
std::optional<Descriptor> tryConnectToCreator(uint16_t port);

} // namespace QtcOutput
