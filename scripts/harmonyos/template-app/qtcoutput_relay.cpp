// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtcoutput_relay.h"

#include "qtcoutput_interrupt.h"
#include "qtcoutput_log.h"
#include "qtcoutput_redirect.h"
#include "qtcoutput_socket.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <tuple>
#include <utility>

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace QtcOutput {

constexpr size_t relayChunkSize = 4096;
constexpr auto drainTimeout = std::chrono::milliseconds(200);
constexpr auto drainStep = std::chrono::milliseconds(10);
constexpr int infiniteTimeout = -1;
constexpr char readyMarker = 'R';
constexpr char stopCommand = 'S';

enum class RelayEnd { Stopped, ChannelClosed, Failed };
enum class Relayed { Data, Done, Failed };
enum class CommandStatus { Received, Closed, Failed };
enum Watched { WatchedChannel, WatchedInput, WatchedCount };

struct RelayChannels
{
    Descriptor connection;
    Descriptor input;
};

struct RelayState
{
    std::atomic<int> input = invalidDescriptor;
    std::atomic<bool> idle = false;
};

struct ReceivedCommand
{
    CommandStatus status = CommandStatus::Failed;
    char value = 0;
};

static RelayState relayState;

static bool isDrained(int input)
{
    int pending = 0;
    if (::ioctl(input, FIONREAD, &pending) < 0) {
        reportFailureWithError("pending output", errno);
        return true;
    }
    return pending == 0 && relayState.idle.load();
}

static void flushBeforeExit()
{
    std::ignore = flushStreams();
    const int input = relayState.input.load();
    if (input == invalidDescriptor)
        return;
    const Deadline deadline = Clock::now() + drainTimeout;
    while (Clock::now() < deadline && !isDrained(input))
        std::this_thread::sleep_for(drainStep);
}

static Relayed relayChunk(int channel, int input, std::span<char> buffer)
{
    const ssize_t count = retryOnInterrupt([&] {
        return ::read(input, buffer.data(), buffer.size());
    });
    if (count < 0 && errno != EAGAIN) {
        reportFailureWithError("read output", errno);
        return Relayed::Failed;
    }
    if (count <= 0)
        return Relayed::Done;
    if (!sendBytes(channel, std::as_bytes(buffer.first(count)))) {
        reportFailure("send output");
        return Relayed::Failed;
    }
    return Relayed::Data;
}

static bool forwardPending(int channel, int input)
{
    const int flags = ::fcntl(input, F_GETFL);
    if (flags < 0) {
        reportFailureWithError("read descriptor flags", errno);
        return false;
    }
    if (::fcntl(input, F_SETFL, flags | O_NONBLOCK) < 0) {
        reportFailureWithError("set output nonblocking", errno);
        return false;
    }
    std::array<char, relayChunkSize> output = {};
    const Deadline deadline = Clock::now() + drainTimeout;
    for (;;) {
        const Relayed relayed = relayChunk(channel, input, output);
        if (relayed != Relayed::Data)
            return relayed == Relayed::Done;
        if (Clock::now() >= deadline) {
            reportFailure("drain output, timeout");
            return false;
        }
    }
}

static ReceivedCommand receiveCommand(int fd)
{
    char command = 0;
    const ssize_t size = retryOnInterrupt([&] {
        return ::recv(fd, &command, sizeof(command), noFlags);
    });
    if (size < 0) {
        reportFailureWithError("receive command", errno);
        return {};
    }
    return {size == 0 ? CommandStatus::Closed : CommandStatus::Received, command};
}

static RelayEnd relayOutput(int channel, int input)
{
    if (!sendBytes(channel, std::as_bytes(std::span(&readyMarker, sizeof(readyMarker))))) {
        reportFailure("send ready");
        return RelayEnd::Failed;
    }

    std::array<::pollfd, WatchedCount> watched = {};
    watched[WatchedChannel] = {channel, POLLIN, 0};
    watched[WatchedInput] = {input, POLLIN, 0};
    std::array<char, relayChunkSize> output = {};
    for (;;) {
        relayState.idle.store(true);
        const int events = retryOnInterrupt([&] {
            return ::poll(watched.data(), watched.size(), infiniteTimeout);
        });
        relayState.idle.store(false);
        if (events < 0) {
            reportFailureWithError("poll", errno);
            return RelayEnd::Failed;
        }
        if (watched[WatchedChannel].revents) {
            const ReceivedCommand command = receiveCommand(channel);
            if (command.status == CommandStatus::Failed)
                return RelayEnd::Failed;
            if (command.status == CommandStatus::Closed)
                return RelayEnd::ChannelClosed;
            if (command.value == stopCommand)
                return forwardPending(channel, input) ? RelayEnd::Stopped : RelayEnd::Failed;
            logWarning("unknown command %{public}d", command.value);
        }
        if (watched[WatchedInput].revents) {
            const Relayed relayed = relayChunk(channel, input, output);
            if (relayed == Relayed::Failed)
                return RelayEnd::Failed;
            if (relayed == Relayed::Done)
                watched[WatchedInput].fd = invalidDescriptor;
        }
    }
}

static void *runRelay(void *argument)
{
    const std::unique_ptr<RelayChannels> channels(static_cast<RelayChannels *>(argument));
    const RelayEnd end = relayOutput(channels->connection.get(), channels->input.get());
    std::_Exit(end == RelayEnd::Failed ? EXIT_FAILURE : EXIT_SUCCESS);
}

static bool startRelayThread(Descriptor connection, Descriptor pipeInput)
{
    relayState.input.store(pipeInput.get());
    auto channels = std::make_unique<RelayChannels>(
        RelayChannels{std::move(connection), std::move(pipeInput)});
    ::pthread_t thread = {};
    const int error = ::pthread_create(&thread, nullptr, runRelay, channels.get());
    if (error != 0) {
        relayState.input.store(invalidDescriptor);
        reportFailureWithError("relay thread", error);
        return false;
    }
    channels.release();
    const int detachError = ::pthread_detach(thread);
    if (detachError != 0)
        reportFailureWithError("detach relay thread", detachError);
    return true;
}

bool startRelay(Descriptor connection)
{
    std::optional<Redirection> redirection = redirectStandardStreams();
    if (!redirection)
        return false;
    if (!startRelayThread(std::move(connection), std::move(redirection->input))) {
        restoreStandardStreams(*redirection);
        return false;
    }
    if (std::atexit(flushBeforeExit) != 0)
        reportFailure("exit handler");
    return true;
}

} // namespace QtcOutput
