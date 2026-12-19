// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The libsodium bridge: its initialization, HMAC-SHA-256, the comparison in
// constant time, the random bytes and the wiping of a secret.
// include/umbra/base/bridge/sodium/sodium.h says what each is for.
//
// libsodium is C, and throws nothing. It takes its buffers as unsigned char
// pointers and lengths. The bridge views umbra's spans of std::byte as such
// buffers. Only sodium_init can fail. After it succeeds, the functions here
// cannot fail.

#include "umbra/base/bridge/sodium/sodium.h"

#include <sodium/core.h>
#include <sodium/crypto_auth_hmacsha256.h>
#include <sodium/randombytes.h>
#include <sodium/utils.h>
#include <sodium/version.h>

#include <cstddef>
#include <expected>
#include <span>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"

namespace umbra::base::bridge::sodium {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

static_assert(kHmacSha256Bytes == crypto_auth_hmacsha256_BYTES);

// Views `bytes` as libsodium takes a buffer to read. unsigned char may
// alias any object, and std::byte has its size.
const unsigned char* Input(std::span<const std::byte> bytes) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): see above.
  return reinterpret_cast<const unsigned char*>(bytes.data());
}

// Views `bytes` as libsodium takes a buffer to write. See Input.
unsigned char* Output(std::span<std::byte> bytes) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): see Input.
  return reinterpret_cast<unsigned char*>(bytes.data());
}

}  // namespace

std::expected<void, Error> Initialize() {
  // 0 the first time, 1 when it already ran, -1 when it cannot start.
  if (sodium_init() < 0) {
    return std::unexpected(Error(ErrorCode::kUnavailable,
                                 "libsodium: cannot initialize: the system's "
                                 "random generator is unavailable"));
  }
  UMBRA_LOG_DEBUG(kCluster, "libsodium {}", sodium_version_string());
  return {};
}

HmacSha256Tag HmacSha256(std::span<const std::byte> key,
                         std::span<const std::span<const std::byte>> parts) {
  crypto_auth_hmacsha256_state state;
  crypto_auth_hmacsha256_init(&state, Input(key), key.size());
  for (const std::span<const std::byte> part : parts) {
    crypto_auth_hmacsha256_update(&state, Input(part), part.size());
  }
  HmacSha256Tag tag{};
  crypto_auth_hmacsha256_final(&state, Output(tag));
  // The state holds the padded key, so it is wiped as a secret.
  sodium_memzero(&state, sizeof(state));
  return tag;
}

bool EqualsInConstantTime(std::span<const std::byte, kHmacSha256Bytes> first,
                          std::span<const std::byte, kHmacSha256Bytes> second) {
  return sodium_memcmp(first.data(), second.data(), kHmacSha256Bytes) == 0;
}

void RandomBytes(std::span<std::byte> out) {
  randombytes_buf(out.data(), out.size());
}

void Wipe(std::span<std::byte> bytes) {
  sodium_memzero(bytes.data(), bytes.size());
}

}  // namespace umbra::base::bridge::sodium
