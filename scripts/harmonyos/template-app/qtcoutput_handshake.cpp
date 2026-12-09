// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtcoutput_handshake.h"

#include "qtcoutput_log.h"

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace QtcOutput {

constexpr char targetSeparator = '/';
constexpr std::string_view appProofPrefix = "app:";
constexpr std::string_view creatorProofPrefix = "creator:";
constexpr size_t readChunkSize = 1024;

static bool checkProof(int fd, const Proof &expected, Deadline deadline)
{
    Proof received = {};
    if (!receiveExactly(fd, received.data(), received.size(), deadline))
        return false;
    unsigned difference = 0;
    for (size_t i = 0; i < received.size(); ++i)
        difference |= received[i] ^ expected[i];
    return difference == 0;
}

static std::optional<std::string> readArguments(int fd, Deadline deadline)
{
    std::array<char, readChunkSize> buffer = {};
    std::string result;
    for (;;) {
        const std::optional<size_t> count = receiveSome(fd, buffer.data(), buffer.size(), deadline);
        if (!count)
            return std::nullopt;
        switch (appendArguments(result, std::string_view(buffer.data(), *count))) {
        case ArgumentsState::Incomplete:
            break;
        case ArgumentsState::Complete:
            return result;
        case ArgumentsState::Invalid:
            return std::nullopt;
        }
    }
}

std::optional<std::string> exchangeWithCreator(
    int channel, const KeyBytes &key, const LaunchTarget &target, Deadline deadline)
{
    const std::optional<SecretKey> secret = tryMakeSecretKey(key);
    if (!secret)
        return std::nullopt;
    const std::string challenge
        = std::to_string(target.port) + targetSeparator + std::string(target.token);
    const std::optional<Proof> appProof
        = computeProof(*secret, std::string(appProofPrefix) + challenge);
    const std::optional<Proof> creatorProof
        = computeProof(*secret, std::string(creatorProofPrefix) + challenge);
    if (!appProof || !creatorProof)
        return std::nullopt;
    if (!sendBytes(channel, std::as_bytes(std::span(*appProof))))
        return reportFailure("send proof");
    if (!checkProof(channel, *creatorProof, deadline))
        return reportFailure("creator proof");
    std::optional<std::string> arguments = readArguments(channel, deadline);
    if (!arguments)
        return reportFailure("launch arguments");
    return arguments;
}

} // namespace QtcOutput
