// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to libsodium, a library of cryptography. A small mistake in
// cryptography can undo all of it without anyone noticing, so umbra writes none
// of its own. This file owns what a message authentication code and a
// comparison in constant time are.
//
// What umbra uses it for. A coordinator node and a render node prove to each
// other that they hold the same cluster token
// (include/umbra/network/transport/token.h explains that exchange). They need
// four tools, and this bridge gives them on umbra's spans of bytes:
// - a message authentication code;
// - a comparison of two codes in constant time;
// - random bytes;
// - the wiping of a secret from memory.
//
// Message authentication codes. The problem: one machine has to show another
// that it knows a secret key. If it sent the key, anyone who reads the network
// would learn it. So it sends something that only a holder of the key can
// compute. A message authentication code (MAC) is a short tag, computed from
// the key and a message:
//
//   key ──────┐
//             ├──▶ HMAC-SHA-256 ──▶ tag, 32 bytes
//   message ──┘
//
// The other machine holds the key too. It computes the tag of the same message
// itself, and compares the two. If they are equal, the sender has the key. A
// machine without the key can neither make the tag of a new message, nor learn
// the key from the tags that it sees.
//
// How HMAC makes the tag. HMAC builds its tag with a hash function, here
// SHA-256. A hash function turns any bytes into a digest of a fixed size, 32
// bytes for SHA-256. The same bytes always give the same digest. Other bytes
// give a digest that looks unrelated, and nobody knows a way back from a digest
// to the bytes.
//
// Hashing the key followed by the message would seem enough, but it leaves a
// hole. SHA-256 reads its input block by block, and its digest is the state
// that it is in after the last block. Whoever sees a tag knows that state. They
// could go on from it, append bytes to the message, and get the tag of the
// longer message without the key. HMAC closes the hole by hashing twice. It
// hashes the key and the message, and then hashes the key and that digest. The
// first digest, from which someone could go on, never leaves the function.
//
// Comparison in constant time. The natural way to compare two tags stops at the
// first byte that differs. The time it takes then says how many bytes were
// right. Someone without the key could send a guess, measure how long the
// refusal takes, and try the 256 values of the first byte until the refusal
// comes a little later. Then they would go on to the second byte. A tag of 32
// bytes would fall after at most 32 × 256 = 8192 guesses. A comparison in
// constant time reads every byte, even after one differs. It takes the same
// time for every guess, and tells nothing.
//
// Random bytes. The exchange needs numbers that nobody can predict. A generator
// such as std::mt19937 only looks random: whoever sees enough of its output can
// compute the rest. The bytes here come from the operating system's secure
// generator, getrandom(2) on Linux, whose output has no such weakness.
//
// Sources:
// - H. Krawczyk, M. Bellare and R. Canetti, "HMAC: Keyed-Hashing for Message
//   Authentication", RFC 2104, IETF, 1997,
//   https://www.rfc-editor.org/rfc/rfc2104. It gives the construction.
// - National Institute of Standards and Technology, "Secure Hash Standard
//   (SHS)", FIPS 180-4, 2015, doi:10.6028/NIST.FIPS.180-4. It gives SHA-256.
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

// Whether `first` and `second` hold the same bytes. The comparison reads every
// byte, and takes a time that does not depend on them.
[[nodiscard]] bool EqualsInConstantTime(
    std::span<const std::byte, kHmacSha256Bytes> first,
    std::span<const std::byte, kHmacSha256Bytes> second);

// Fills `out` with bytes from the system's cryptographically secure random
// generator.
void RandomBytes(std::span<std::byte> out);

// Overwrites `bytes` with zeros. Memory that is freed keeps its content until
// something else is written there, so a secret must be wiped first. A plain
// loop that writes zeros is not enough: nothing reads them, so the compiler may
// remove the loop. It does not remove this call.
void Wipe(std::span<std::byte> bytes);

}  // namespace umbra::base::bridge::sodium

UMBRA_ASSUME_NONNULL_END
