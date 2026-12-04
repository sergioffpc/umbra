// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to libsodium, the cryptography umbra does not write itself:
// the message authentication code, the comparison of two codes and the
// random bytes with which a coordinator and a render node prove to each
// other that they hold the same cluster token
// (include/umbra/cluster/token.h).
//
// A message authentication code (MAC) is a short tag computed from a
// secret key and a message: whoever holds the key can compute the tag of
// any message and check one, and whoever does not can neither forge a tag
// nor learn the key from tags they see. HMAC builds one from a hash
// function, here SHA-256, as H((K ⊕ opad) ‖ H((K ⊕ ipad) ‖ m)), so that
// the key enters the hash twice and the length-extension of a plain
// H(K ‖ m) does not apply. Its tag is 32 bytes.
//
// A tag is checked by comparing it with the one computed, and the
// comparison must take the same time whatever the bytes: one that stops at
// the first differing byte tells a peer, by its timing, how many leading
// bytes of a forged tag were right, and lets it find a valid tag a byte at
// a time.
//
// The random bytes come from the operating system's cryptographically
// secure generator (getrandom(2) on Linux), never from a seeded generator
// such as std::mt19937, whose output a peer that sees enough of it can
// predict.
//
// Sources:
// - H. Krawczyk, M. Bellare and R. Canetti, "HMAC: Keyed-Hashing for
//   Message Authentication", RFC 2104, IETF, 1997,
//   https://www.rfc-editor.org/rfc/rfc2104; the construction.
// - National Institute of Standards and Technology, "Secure Hash Standard
//   (SHS)", FIPS 180-4, 2015, doi:10.6028/NIST.FIPS.180-4; SHA-256.
// - libsodium's documentation, https://doc.libsodium.org/, sections
//   "HMAC-SHA-2", "Helpers" (sodium_memcmp) and "Generating random data".

#ifndef UMBRA_EXT_SODIUM_SODIUM_H_
#define UMBRA_EXT_SODIUM_SODIUM_H_

#include <array>
#include <cstddef>
#include <expected>
#include <span>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::sodium {

// The bytes of an HMAC-SHA-256 tag: SHA-256's output.
inline constexpr std::size_t kHmacSha256Bytes = 32;

// An HMAC-SHA-256 tag.
using HmacSha256Tag = std::array<std::byte, kHmacSha256Bytes>;

// Initializes libsodium for the process: picks its fastest implementations
// for this CPU and opens the system's random generator, then logs its
// version at debug. Fails with kUnavailable when libsodium cannot start.
// Call it once at startup, after core::ConfigureLogging, before any other
// function here.
[[nodiscard]] std::expected<void, core::Error> Initialize();

// The HMAC-SHA-256 tag of the message made of `parts`, one after another,
// under `key`, of any length.
[[nodiscard]] HmacSha256Tag HmacSha256(
    std::span<const std::byte> key,
    std::span<const std::span<const std::byte>> parts);

// Whether `first` and `second` hold the same bytes, compared in a time that
// does not depend on them.
[[nodiscard]] bool EqualsInConstantTime(
    std::span<const std::byte, kHmacSha256Bytes> first,
    std::span<const std::byte, kHmacSha256Bytes> second);

// Fills `out` with bytes from the system's cryptographically secure random
// generator.
void RandomBytes(std::span<std::byte> out);

// Overwrites `bytes` with zeros, in a way the compiler does not remove as a
// store nothing reads: for a secret, before its memory is freed.
void Wipe(std::span<std::byte> bytes);

}  // namespace umbra::ext::sodium

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_SODIUM_SODIUM_H_
