// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The cluster token: a secret every machine of a cluster holds, with which
// a coordinator and a render node prove to each other, as their connection
// opens, that both belong to the cluster
// (docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md).
// This file owns the challenge-response of the token; the greetings before
// it are in include/umbra/cluster/transport.h.
//
// Why a challenge. The token itself never crosses the network: a peer that
// sent it would hand it to whoever reads the network. Each end proves it
// holds the token instead, by the HMAC-SHA-256 tag
// (include/umbra/ext/sodium/sodium.h) of a message the other end chose, a
// nonce: random bytes drawn for this one connection. Without the token, no
// one can compute the tag of a nonce, and a tag seen on an earlier
// connection proves nothing on this one, whose nonce is new: replaying an
// old answer fails. A nonce of 256 bits, drawn from the system's secure
// random generator, is never drawn twice.
//
// The exchange, after the welcome (kChallenge, kAnswer, kVerdict in
// include/umbra/cluster/message.h):
//
//   render node                              coordinator
//                                    ◄────   challenge: has a token, Nc
//   answer: has a token, Nr,         ────►   checks the proof, in constant
//     HMAC(token, "umbra render node             time
//          proof" ‖ Nc ‖ Nr ‖ hello)
//                                    ◄────   verdict: accepted,
//   checks the proof, in constant              HMAC(token, "umbra coordinator
//   time                                            proof" ‖ Nr ‖ Nc);
//                                              or refused, and why
//
// The render node's proof covers its hello, the identity it sent, so that
// it vouches for the build it claimed. The coordinator proves itself too,
// over the render node's own nonce, so that a render node never renders
// for a coordinator that lacks the token. The two proofs begin with
// different labels, so that neither is ever the other: a peer cannot
// reflect a coordinator's proof back at it as a render node's.
//
// Both ends say whether they hold a token. Two ends without one connect as
// a cluster always did, open to any machine that reaches it; an end with a
// token refuses one without, and the other way round, each naming why. A
// render node that finds its coordinator's token missing, or present when
// its own is, still sends its answer, so that the coordinator's warning
// names why too, then fails.
//
// What it does not do. The token authenticates the two ends when the
// connection opens; it neither encrypts nor authenticates the messages
// after, the films being hundreds of megabytes a frame. A peer that can
// change the traffic in flight can still relay a handshake and then alter
// what follows it. A cluster on a network it does not trust runs inside a
// private network or a VPN, which gives the confidentiality the token does
// not.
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

#ifndef UMBRA_CLUSTER_TOKEN_H_
#define UMBRA_CLUSTER_TOKEN_H_

#include <cstddef>
#include <expected>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// The fewest characters of a token: 128 bits of a token written as
// hexadecimal digits are 32, and the same of one in base64 are 22; 16 of
// any of them is the least a person may guess no peer will.
inline constexpr std::size_t kMinTokenBytes = 16;

// The most characters of a token, far above any made by a generator.
inline constexpr std::size_t kMaxTokenBytes = 1024;

// A cluster token: printable ASCII without whitespace, from kMinTokenBytes
// to kMaxTokenBytes characters, the key of both ends' proofs. Its bytes are
// overwritten with zeros when it is destroyed or assigned over.
class ClusterToken {
 public:
  // The token `text` is, as an environment variable or a file holds it: a
  // file's one line break at its end is not part of it. Fails with
  // kInvalidArgument when it is too short or too long, or holds whitespace
  // or a character that is not printable ASCII, saying which, and never
  // what the token is.
  [[nodiscard]] static std::expected<ClusterToken, core::Error> FromText(
      std::string_view text);

  ClusterToken(const ClusterToken& other) = default;
  ClusterToken(ClusterToken&& other) noexcept = default;
  // Wipes this token's bytes, then copies `other`'s.
  ClusterToken& operator=(const ClusterToken& other);
  // Wipes this token's bytes, then takes `other`'s.
  ClusterToken& operator=(ClusterToken&& other) noexcept;
  // Wipes its bytes.
  ~ClusterToken();

  // The token's bytes, the key of the proofs.
  [[nodiscard]] std::span<const std::byte> bytes() const { return bytes_; }

 private:
  // Holds `bytes`, which FromText checked.
  explicit ClusterToken(std::vector<std::byte> bytes)
      : bytes_(std::move(bytes)) {}

  // See bytes().
  std::vector<std::byte> bytes_;
};

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CLUSTER_TOKEN_H_
