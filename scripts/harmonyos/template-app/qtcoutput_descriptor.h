// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "qtcoutput_log.h"

#include <cerrno>
#include <optional>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

namespace QtcOutput {

inline constexpr int invalidDescriptor = -1;
inline constexpr int firstFreeDescriptor = STDERR_FILENO + 1;

class Descriptor final
{
public:
    explicit Descriptor(int fd) : m_fd(fd) {}
    Descriptor(Descriptor &&other) noexcept : m_fd(std::exchange(other.m_fd, invalidDescriptor)) {}
    ~Descriptor()
    {
        if (m_fd != invalidDescriptor && ::close(m_fd) < 0)
            reportFailureWithError("close", errno);
    }

    int get() const { return m_fd; }
    bool isValid() const { return m_fd != invalidDescriptor; }

private:
    int m_fd;
};

inline std::optional<Descriptor> relocateAboveStandardStreams(Descriptor descriptor)
{
    if (descriptor.get() >= firstFreeDescriptor)
        return descriptor;
    Descriptor relocated(::fcntl(descriptor.get(), F_DUPFD_CLOEXEC, firstFreeDescriptor));
    if (!relocated.isValid())
        return reportFailureWithError("relocate descriptor", errno);
    return relocated;
}

} // namespace QtcOutput
