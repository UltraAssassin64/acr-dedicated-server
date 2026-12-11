#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace acr::crypto {

// Quazal "Kerberos" helpers.
// Verified against captures: the PC client derives its key from the fixed password "UbiDummyPwd"
// (real credentials travel separately in UbiAuthenticationLoginCustomData).
std::array<uint8_t, 16> derive_user_key(const std::string& password, uint32_t pid);

// RC4(key, plain) followed by HMAC-MD5(key, ciphertext).
std::vector<uint8_t> kerberos_encrypt(const uint8_t* key, size_t keylen, const std::vector<uint8_t>& plain);
// Returns plaintext if the HMAC matches.
std::optional<std::vector<uint8_t>> kerberos_decrypt(const uint8_t* key, size_t keylen,
                                                     const std::vector<uint8_t>& data);

constexpr const char* kDummyPassword = "UbiDummyPwd";
// Password of the built-in "Tracking" account (PID 105); verified against a captured ticket.
constexpr const char* kTrackingPassword = "JaDe!";
}  // namespace acr::crypto
