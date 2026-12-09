// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <CryptoArchitectureKit/crypto_sym_key.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace QtcOutput {

inline constexpr size_t keyByteCount = 32;
inline constexpr size_t hexDigitsPerByte = 2;
inline constexpr size_t keyHexLength = keyByteCount * hexDigitsPerByte;
inline constexpr size_t proofLength = 32;

using Proof = std::array<uint8_t, proofLength>;
using KeyBytes = std::array<uint8_t, keyByteCount>;

struct SecretKey
{
    std::unique_ptr<::OH_CryptoSymKeyGenerator, decltype(&::OH_CryptoSymKeyGenerator_Destroy)>
        generator;
    std::unique_ptr<::OH_CryptoSymKey, decltype(&::OH_CryptoSymKey_Destroy)> key;
};

std::optional<KeyBytes> decodeKey(std::string_view hex);
std::optional<SecretKey> tryMakeSecretKey(const KeyBytes &key);
std::optional<Proof> computeProof(const SecretKey &secret, std::string_view input);

} // namespace QtcOutput
