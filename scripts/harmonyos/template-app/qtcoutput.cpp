// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtcoutput_handshake.h"
#include "qtcoutput_log.h"
#include "qtcoutput_messages.h"
#include "qtcoutput_proof.h"
#include "qtcoutput_relay.h"
#include "qtcoutput_socket.h"

#include <napi/native_api.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace QtcOutput {

constexpr const char *moduleName = "entry";
constexpr int moduleVersion = 1;
constexpr size_t maxUriLength = 128;
constexpr size_t terminatorBytes = 1;
constexpr size_t overflowProbeBytes = 1;
constexpr size_t uriBufferSize = maxUriLength + terminatorBytes + overflowProbeBytes;
constexpr size_t keyBufferSize = keyHexLength + terminatorBytes + overflowProbeBytes;

enum Argument { UriArgument, KeyArgument, ArgumentCount };

struct StartArguments
{
    std::string_view uri;
    std::string_view key;
};

static std::atomic<bool> started = false;

static std::optional<std::string> startRelayedRun(std::string_view uri, std::string_view key)
{
    const std::optional<KeyBytes> keyBytes = decodeKey(key);
    const std::optional<LaunchTarget> target = parseLaunchUri(uri);
    if (!keyBytes || !target)
        return std::nullopt;

    const Deadline deadline = Clock::now() + handshakeTimeout;
    std::optional<Descriptor> connection = tryConnectToCreator(target->port);
    if (!connection)
        return std::nullopt;
    std::optional<std::string> arguments
        = exchangeWithCreator(connection->get(), *keyBytes, *target, deadline);
    if (!arguments || !setSendTimeout(connection->get(), noSendTimeout))
        return std::nullopt;

    if (!startRelay(std::move(*connection)))
        return std::nullopt;
    copyQtMessagesToStandardError();
    return arguments;
}

static std::optional<std::string> startOnce(std::string_view uri, std::string_view key)
{
    if (started.exchange(true))
        return reportFailure("second start");
    std::optional<std::string> arguments = startRelayedRun(uri, key);
    if (!arguments)
        started.store(false);
    return arguments;
}

static std::optional<std::string_view> readString(
    ::napi_env env, ::napi_value value, std::span<char> buffer, size_t maxLength,
    const char *argumentName)
{
    size_t length = 0;
    const ::napi_status status
        = ::napi_get_value_string_utf8(env, value, buffer.data(), buffer.size(), &length);
    if (status != ::napi_ok)
        return reportFailureWithCode(argumentName, "napi status", status);
    if (length > maxLength)
        return reportFailureWithCode(argumentName, "length", length);
    return std::string_view(buffer.data(), length);
}

static std::optional<StartArguments> readStartArguments(
    ::napi_env env, ::napi_callback_info info, std::span<char> uriBuffer,
    std::span<char> keyBuffer)
{
    std::array<::napi_value, ArgumentCount> args = {};
    size_t argc = args.size();
    const ::napi_status status
        = ::napi_get_cb_info(env, info, &argc, args.data(), nullptr, nullptr);
    if (status != ::napi_ok)
        return reportFailureWithCode("call info", "napi status", status);
    if (argc != args.size())
        return reportFailureWithCode("call arguments", "count", argc);
    const std::optional<std::string_view> uri
        = readString(env, args[UriArgument], uriBuffer, maxUriLength, "uri argument");
    if (!uri)
        return std::nullopt;
    const std::optional<std::string_view> key
        = readString(env, args[KeyArgument], keyBuffer, keyHexLength, "key argument");
    if (!key)
        return std::nullopt;
    return StartArguments{*uri, *key};
}

static ::napi_value startOutput(::napi_env env, ::napi_callback_info info)
{
    std::array<char, uriBufferSize> uriBuffer = {};
    std::array<char, keyBufferSize> keyBuffer = {};
    const std::optional<StartArguments> startArguments
        = readStartArguments(env, info, uriBuffer, keyBuffer);
    if (!startArguments)
        return nullptr;
    const std::optional<std::string> arguments
        = startOnce(startArguments->uri, startArguments->key);
    if (!arguments)
        return nullptr;
    ::napi_value result = nullptr;
    const ::napi_status resultStatus
        = ::napi_create_string_utf8(env, arguments->data(), arguments->size(), &result);
    if (resultStatus != ::napi_ok) {
        reportFailureWithCode("create result", "napi status", resultStatus);
        return nullptr;
    }
    return result;
}

static ::napi_value initialize(::napi_env env, ::napi_value exports)
{
    const std::array methods = {
        ::napi_property_descriptor{
            .utf8name = "startOutput", .method = startOutput, .attributes = ::napi_default},
    };
    const ::napi_status status
        = ::napi_define_properties(env, exports, methods.size(), methods.data());
    if (status != ::napi_ok) {
        reportFailureWithCode("define properties", "napi status", status);
        return nullptr;
    }
    return exports;
}

static ::napi_module moduleDescriptor = {
    .nm_version = moduleVersion,
    .nm_register_func = initialize,
    .nm_modname = moduleName,
};

__attribute__((constructor)) static void registerModule()
{
    ::napi_module_register(&moduleDescriptor);
}

} // namespace QtcOutput
