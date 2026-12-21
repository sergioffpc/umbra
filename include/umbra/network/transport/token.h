// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The cluster token: the secret that every machine of a cluster holds. With
// it, a coordinator node and a render node prove to each other that both belong
// to the cluster, as their connection opens
// (docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md).
// This file owns the token's challenge and response. The greetings before
// them are in include/umbra/network/transport/transport.h.
//
// Why a challenge. The cluster token itself never crosses the network. A
// peer that sent it would hand it to whoever reads the network. Instead,
// each end proves that it holds the token. The proof is an HMAC-SHA-256
// tag (include/umbra/base/bridge/sodium/sodium.h), keyed by the token. It
// covers a message that the other end chose: a nonce, random bytes drawn for
// this one connection.
//
// Without the token, no one can compute the tag of a nonce. A tag seen on
// an earlier connection proves nothing on this one, whose nonce is new. So
// replaying an old answer fails. A nonce of 256 bits from the system's
// secure random generator is never drawn twice.
//
// The exchange, after the welcome (kChallenge, kAnswer and kVerdict in
// include/umbra/network/transport/message.h):
//
//   render node                              coordinator node
//                                    ◄────   challenge: has a token, Nc
//   answer: has a token, Nr,         ────►   checks the proof, in constant
//     HMAC(token, "umbra render node             time
//          proof" ‖ Nc ‖ Nr ‖ hello)
//                                    ◄────   verdict: accepted,
//   checks the proof, in constant              HMAC(token, "umbra coordinator
//   time                                            proof" ‖ Nr ‖ Nc);
//                                              or refused, and why
//
// Nc is the coordinator node's nonce, and Nr the render node's. The render
// node's proof covers its hello, the identity it sent. So the render node
// vouches for the build it claimed. The coordinator node proves itself too,
// over the render node's nonce. So a render node never renders for a
// coordinator node that lacks the token. The two proofs begin with different
// labels, so neither proof is ever the other. A peer cannot reflect a
// coordinator node's proof back at it as a render node's.
//
// Both ends say whether they hold a token:
//
// - Two ends without a token connect, and the cluster is open to any
//   machine that reaches it.
// - An end with a token refuses an end without one, and the other way
//   round. Each end names why.
//
// A render node may find its coordinator node's token missing, or present when
// its own is not. The render node still sends its answer, so that the
// coordinator node's warning names why too. Then the render node fails.
//
// What the token does not do. The token authenticates the two ends when
// the connection opens. It neither encrypts nor authenticates the messages
// after that, since the films are hundreds of megabytes per frame. A peer
// that can change the traffic in flight can relay a handshake, then alter
// what follows it. A cluster on a network that it does not trust runs
// inside a private network or a VPN. That network gives the
// confidentiality that the token does not.
//
// Sources:
// - A. J. Menezes, P. C. van Oorschot and S. A. Vanstone, "Handbook of
//   Applied Cryptography", CRC Press, 1996, section 10.3.1 (challenge-
//   response by symmetric-key techniques, with nonces) and 10.3.1(iii)
//   (mutual authentication with a keyed one-way function);
//   https://cacr.uwaterloo.ca/hac/.
// - H. Krawczyk, M. Bellare and R. Canetti, "HMAC: Keyed-Hashing for
//   Message Authentication", RFC 2104, IETF, 1997,
//   https://www.rfc-editor.org/rfc/rfc2104; the tag each end computes.

#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

// The fewest characters of a token. A token shorter than 16 characters is
// too short to trust as unguessable. For scale, 128 random bits take 32
// hexadecimal digits, or 22 characters of base64.
inline constexpr std::size_t kMinTokenBytes = 16;

// The most characters of a token, far above any token a generator makes.
inline constexpr std::size_t kMaxTokenBytes = 1024;

// A cluster token: printable ASCII without whitespace, from kMinTokenBytes
// to kMaxTokenBytes characters. It keys the HMAC of both ends' proofs. The
// class overwrites the token's bytes with zeros when the token is destroyed
// or assigned over.
class ClusterToken {
 public:
  // The token that `text` holds, as an environment variable or a file
  // holds it. One line break at the end of the text, "\n" or "\r\n", is
  // not part of the token. Fails with kInvalidArgument when the token is
  // too short or too long. It fails too when the token holds whitespace or
  // a character that is not printable ASCII. The error says which, and
  // never says what the token is.
  [[nodiscard]] static std::expected<ClusterToken, base::core::Error> FromText(
      std::string_view text);

  ClusterToken(const ClusterToken& other) = default;
  ClusterToken(ClusterToken&& other) noexcept = default;
  // Wipes this token's bytes, then copies `other`'s.
  ClusterToken& operator=(const ClusterToken& other);
  // Wipes this token's bytes, then takes `other`'s.
  ClusterToken& operator=(ClusterToken&& other) noexcept;
  // Wipes its bytes.
  ~ClusterToken();

  // The token's bytes, which key the proofs.
  [[nodiscard]] std::span<const std::byte> bytes() const { return bytes_; }

 private:
  // Holds `bytes`, which FromText checked.
  explicit ClusterToken(std::vector<std::byte> bytes)
      : bytes_(std::move(bytes)) {}

  // See bytes().
  std::vector<std::byte> bytes_;
};

}  // namespace umbra::network::transport

UMBRA_ASSUME_NONNULL_END
