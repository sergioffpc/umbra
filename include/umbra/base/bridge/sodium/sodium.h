// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to libsodium, the cryptography umbra does not write itself. A
// coordinator node and a render node prove to each other that they hold the
// same cluster token (include/umbra/network/transport/token.h). They prove it
// with three tools from this bridge:
// - a message authentication code;
// - the comparison of two codes in constant time;
// - random bytes.
//
// A message authentication code (MAC) is a short tag computed from a secret
// key and a message. Whoever holds the key can compute the tag of any
// message, and check a tag. Whoever does not hold the key can neither forge
// a tag nor learn the key from the tags they see. HMAC builds a MAC from a
// hash function H, here SHA-256:
//
//   HMAC(K, m) = H((K ⊕ opad) ‖ H((K ⊕ ipad) ‖ m))
//
// with K the key, m the message, ‖ concatenation, and opad and ipad two
// fixed byte patterns. The key enters the hash twice. A plain H(K ‖ m)
// lets anyone extend m and compute the new tag. HMAC's nesting prevents
// that length extension. An HMAC-SHA-256 tag is 32 bytes.
//
// A tag is checked by comparing it with the one computed. The comparison
// takes the same time whatever the bytes. A comparison that stops at the
// first differing byte leaks, by its timing, how many leading bytes of a
// forged tag were right. A peer could then find a valid tag a byte at a
// time.
//
// The random bytes come from the operating system's cryptographically
// secure generator: getrandom(2) on Linux. They never come from a seeded
// generator such as std::mt19937. A peer that sees enough of such a
// generator's output can predict the rest.
//
// Sources:
// - H. Krawczyk, M. Bellare and R. Canetti, "HMAC: Keyed-Hashing for
//   Message Authentication", RFC 2104, IETF, 1997,
//   https://www.rfc-editor.org/rfc/rfc2104. It gives the construction.
// - National Institute of Standards and Technology, "Secure Hash Standard
//   (SHS)", FIPS 180-4, 2015, doi:10.6028/NIST.FIPS.180-4. It gives
//   SHA-256.
// - libsodium's documentation, https://doc.libsodium.org/, sections
//   "HMAC-SHA-2", "Helpers" (sodium_memcmp) and "Generating random data".

#pragma once

#include <array>
#include <cstddef>
#include <expected>
#include <span>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::sodium {

// The size of an HMAC-SHA-256 tag in bytes, which is the size of SHA-256's
// output.
inline constexpr std::size_t kHmacSha256Bytes = 32;

// An HMAC-SHA-256 tag.
using HmacSha256Tag = std::array<std::byte, kHmacSha256Bytes>;

// Initializes libsodium for the process. It picks libsodium's fastest
// implementations for this CPU and opens the system's random generator.
// Then it logs libsodium's version at debug. Fails with kUnavailable when
// libsodium cannot start. Call it once at startup, after
// diagnostic::SetLogSink, and before any other function here.
[[nodiscard]] std::expected<void, core::Error> Initialize();

// Returns the HMAC-SHA-256 tag under `key` of the message made of `parts`,
// one after another. The key may have any length.
[[nodiscard]] HmacSha256Tag HmacSha256(
    std::span<const std::byte> key,
    std::span<const std::span<const std::byte>> parts);

// Whether `first` and `second` hold the same bytes. The comparison takes a
// time that does not depend on the bytes.
[[nodiscard]] bool EqualsInConstantTime(
    std::span<const std::byte, kHmacSha256Bytes> first,
    std::span<const std::byte, kHmacSha256Bytes> second);

// Fills `out` with bytes from the system's cryptographically secure random
// generator.
void RandomBytes(std::span<std::byte> out);

// Overwrites `bytes` with zeros, in a way the compiler does not remove. A
// compiler may drop a plain store that nothing reads. Call it on a secret
// before its memory is freed.
void Wipe(std::span<std::byte> bytes);

}  // namespace umbra::base::bridge::sodium

UMBRA_ASSUME_NONNULL_END
