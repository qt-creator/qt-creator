// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtcoutput_redirect.h"

#include "qtcoutput_log.h"

#include <array>
#include <cerrno>
#include <cstdio>
#include <tuple>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

namespace QtcOutput {

enum PipeEnd { PipeReadEnd, PipeWriteEnd, PipeEndCount };

bool flushStreams()
{
    if (std::fflush(stdout) != 0 || std::fflush(stderr) != 0) {
        reportFailureWithError("flush streams", errno);
        return false;
    }
    return true;
}

static bool duplicateOnto(int source, int target, const char *step)
{
    if (::dup2(source, target) < 0) {
        reportFailureWithError(step, errno);
        return false;
    }
    return true;
}

static void restoreStream(const Descriptor &original, int target, const char *step)
{
    if (original.isValid())
        std::ignore = duplicateOnto(original.get(), target, step);
}

std::optional<Redirection> redirectStandardStreams()
{
    Descriptor originalOut(::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, firstFreeDescriptor));
    if (!originalOut.isValid() && errno != EBADF)
        return reportFailureWithError("duplicate stdout", errno);
    Descriptor originalError(::fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, firstFreeDescriptor));
    if (!originalError.isValid() && errno != EBADF)
        return reportFailureWithError("duplicate stderr", errno);
    std::array<int, PipeEndCount> pipeEnds = {};
    if (::pipe2(pipeEnds.data(), O_CLOEXEC) < 0)
        return reportFailureWithError("pipe", errno);
    std::optional<Descriptor> input
        = relocateAboveStandardStreams(Descriptor(pipeEnds[PipeReadEnd]));
    std::optional<Descriptor> output
        = relocateAboveStandardStreams(Descriptor(pipeEnds[PipeWriteEnd]));
    if (!input || !output)
        return std::nullopt;

    if (!flushStreams())
        return std::nullopt;
    if (std::setvbuf(stdout, nullptr, _IOLBF, 0) != 0
        || std::setvbuf(stderr, nullptr, _IONBF, 0) != 0) {
        return reportFailure("stream buffering");
    }
    if (!duplicateOnto(output->get(), STDOUT_FILENO, "redirect stdout"))
        return std::nullopt;
    if (!duplicateOnto(output->get(), STDERR_FILENO, "redirect stderr")) {
        restoreStream(originalOut, STDOUT_FILENO, "restore stdout");
        return std::nullopt;
    }
    return Redirection{std::move(*input), std::move(originalOut), std::move(originalError)};
}

void restoreStandardStreams(const Redirection &redirection)
{
    restoreStream(redirection.originalError, STDERR_FILENO, "restore stderr");
    restoreStream(redirection.originalOut, STDOUT_FILENO, "restore stdout");
}

} // namespace QtcOutput
