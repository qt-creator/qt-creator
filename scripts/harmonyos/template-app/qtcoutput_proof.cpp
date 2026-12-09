// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtcoutput_proof.h"

#include "qtcoutput_log.h"

#include <CryptoArchitectureKit/crypto_mac.h>

#include <algorithm>
#include <charconv>
#include <system_error>
#include <vector>

namespace QtcOutput {

constexpr int hexBase = 16;
constexpr const char *keyAlgorithm = "HMAC|SHA256";
constexpr const char *macAlgorithm = "HMAC";
constexpr std::string_view macDigest = "SHA256";

std::optional<KeyBytes> decodeKey(std::string_view hex)
{
    if (hex.size() != keyHexLength)
        return reportFailure("key length");
    KeyBytes bytes = {};
    for (size_t i = 0; i < bytes.size(); ++i) {
        const char *begin = hex.data() + hexDigitsPerByte * i;
        const char *end = begin + hexDigitsPerByte;
        const auto parsed = std::from_chars(begin, end, bytes[i], hexBase);
        if (parsed.ec != std::errc{} || parsed.ptr != end)
            return reportFailure("key digits");
    }
    return bytes;
}

static bool checkCrypto(const char *step, ::OH_Crypto_ErrCode code)
{
    if (code == ::CRYPTO_SUCCESS)
        return true;
    reportFailureWithCode(step, "crypto error", code);
    return false;
}

std::optional<SecretKey> tryMakeSecretKey(const KeyBytes &key)
{
    ::OH_CryptoSymKeyGenerator *rawGenerator = nullptr;
    if (!checkCrypto(
            "create key generator",
            ::OH_CryptoSymKeyGenerator_Create(keyAlgorithm, &rawGenerator))) {
        return std::nullopt;
    }
    SecretKey secret = {
        {rawGenerator, ::OH_CryptoSymKeyGenerator_Destroy},
        {nullptr, ::OH_CryptoSymKey_Destroy}};

    KeyBytes writableKey = key;
    const ::Crypto_DataBlob keyBlob = {writableKey.data(), writableKey.size()};
    ::OH_CryptoSymKey *rawKey = nullptr;
    if (!checkCrypto(
            "convert key",
            ::OH_CryptoSymKeyGenerator_Convert(secret.generator.get(), &keyBlob, &rawKey))) {
        return std::nullopt;
    }
    secret.key.reset(rawKey);
    return secret;
}

std::optional<Proof> computeProof(const SecretKey &secret, std::string_view input)
{
    ::OH_CryptoMac *rawMac = nullptr;
    if (!checkCrypto("create mac", ::OH_CryptoMac_Create(macAlgorithm, &rawMac)))
        return std::nullopt;
    const std::unique_ptr<::OH_CryptoMac, decltype(&::OH_CryptoMac_Destroy)>
        mac(rawMac, ::OH_CryptoMac_Destroy);

    std::vector<uint8_t> writableDigestName(macDigest.begin(), macDigest.end());
    const ::Crypto_DataBlob digest = {writableDigestName.data(), writableDigestName.size()};
    std::vector<uint8_t> writableMessage(input.begin(), input.end());
    const ::Crypto_DataBlob data = {writableMessage.data(), writableMessage.size()};
    ::Crypto_DataBlob output = {};
    const bool computed
        = checkCrypto(
              "set digest",
              ::OH_CryptoMac_SetParam(mac.get(), ::CRYPTO_MAC_DIGEST_NAME_STR, &digest))
        && checkCrypto("init mac", ::OH_CryptoMac_Init(mac.get(), secret.key.get()))
        && checkCrypto("update mac", ::OH_CryptoMac_Update(mac.get(), &data))
        && checkCrypto("finish mac", ::OH_CryptoMac_Final(mac.get(), &output));
    if (!computed)
        return std::nullopt;
    const std::unique_ptr<::Crypto_DataBlob, decltype(&::OH_Crypto_FreeDataBlob)>
        outputOwner(&output, ::OH_Crypto_FreeDataBlob);

    if (output.len != proofLength)
        return reportFailure("proof length");
    Proof proof = {};
    std::copy_n(output.data, proof.size(), proof.begin());
    return proof;
}

} // namespace QtcOutput
