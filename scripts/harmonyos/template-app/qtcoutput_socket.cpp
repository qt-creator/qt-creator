// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtcoutput_socket.h"

#include "qtcoutput_interrupt.h"
#include "qtcoutput_log.h"

#include <cerrno>
#include <chrono>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>

namespace QtcOutput {

using PollTimeout = std::chrono::duration<int, std::milli>;

constexpr int defaultProtocol = 0;
constexpr ::nfds_t singleWatched = 1;

static bool waitReadable(int fd, Deadline deadline)
{
    for (;;) {
        const PollTimeout remaining = std::chrono::ceil<PollTimeout>(deadline - Clock::now());
        if (remaining <= PollTimeout::zero()) {
            reportFailure("wait for data, timeout");
            return false;
        }
        ::pollfd watched = {fd, POLLIN, 0};
        const int events = ::poll(&watched, singleWatched, remaining.count());
        if (events == 0 || (events < 0 && errno == EINTR))
            continue;
        if (events < 0) {
            reportFailureWithError("wait for data", errno);
            return false;
        }
        return true;
    }
}

bool sendBytes(int fd, std::span<const std::byte> bytes)
{
    while (!bytes.empty()) {
        const ssize_t sent = retryOnInterrupt([&] {
            return ::send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
        });
        if (sent < 0) {
            reportFailureWithError("send", errno);
            return false;
        }
        if (sent == 0) {
            reportFailure("send, no progress");
            return false;
        }
        bytes = bytes.subspan(sent);
    }
    return true;
}

std::optional<size_t> receiveSome(int fd, void *buffer, size_t size, Deadline deadline)
{
    if (!waitReadable(fd, deadline))
        return std::nullopt;
    const ssize_t count = retryOnInterrupt([&] {
        return ::recv(fd, buffer, size, noFlags);
    });
    if (count < 0)
        return reportFailureWithError("receive", errno);
    if (count == 0)
        return reportFailure("receive, connection closed");
    return count;
}

bool receiveExactly(int fd, uint8_t *bytes, size_t size, Deadline deadline)
{
    while (size > 0) {
        const std::optional<size_t> count = receiveSome(fd, bytes, size, deadline);
        if (!count)
            return false;
        bytes += *count;
        size -= *count;
    }
    return true;
}

bool setSendTimeout(int channel, const ::timeval &timeout)
{
    if (::setsockopt(channel, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
        reportFailureWithError("send timeout", errno);
        return false;
    }
    return true;
}

std::optional<Descriptor> tryConnectToCreator(uint16_t port)
{
    Descriptor created(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, defaultProtocol));
    if (!created.isValid())
        return reportFailureWithError("socket", errno);
    std::optional<Descriptor> channel = relocateAboveStandardStreams(std::move(created));
    if (!channel)
        return std::nullopt;
    ::sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = ::htons(port);
    address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    ::timeval handshakeSendTimeout = {};
    handshakeSendTimeout.tv_sec = handshakeTimeout.count();
    if (!setSendTimeout(channel->get(), handshakeSendTimeout))
        return std::nullopt;
    const auto *const peer = reinterpret_cast<const ::sockaddr *>(&address);
    if (::connect(channel->get(), peer, sizeof(address)) < 0)
        return reportFailureWithError("connect", errno);
    return channel;
}

} // namespace QtcOutput
