// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The cluster token: a secret text that every machine of a cluster holds. With
// it, a coordinator node and a render node prove to each other that both belong
// to the cluster, as their connection opens
// (docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md). This
// file owns that proof, called challenge and response.
//
// The problem. A coordinator node waits for render nodes on a network. Any
// machine that can reach it can open a connection. A stranger could take work,
// and send back wrong pixels that end up in the image. Or a stranger could play
// the coordinator node, and have a render node open a scene that the stranger
// names. So each end must know that the other belongs to the cluster.
//
// A shared secret. The operator gives all the machines of the cluster the same
// token. An end that knows the token belongs. But it cannot send the token to
// show that it knows it: whoever reads the network would then know it too. So
// the token itself never crosses the network. What crosses is a tag that only
// a holder of the token can compute.
//
// The tag. A message authentication code makes a tag of 32 bytes from a key and
// a message (include/umbra/base/bridge/sodium/sodium.h explains it). The key
// here is the token. The other end holds the same token, computes the tag of
// the same message, and compares the two. Nobody can make the right tag of a
// new message without the token, and the tag does not give the token away.
//
// Why a challenge. If the message were always the same, the tag would be too. A
// stranger could record it on one connection, and send it on the next. This is
// a replay. So the other end chooses part of the message. It draws 32 random
// bytes for this one connection, a nonce, and asks for the tag of them. That is
// the challenge, and the tag is the response. A recorded tag is the tag of an
// old nonce, and is wrong for the new one. A nonce of 32 bytes has 2²⁵⁶
// possible values, so in practice the same one is never drawn twice.
//
// The exchange. Each end challenges the other, after the hello and the welcome
// (include/umbra/network/transport/transport.h). Nc is the coordinator node's
// nonce, Nr is the render node's, and ‖ puts bytes one after the other:
//
//   render node                              coordinator node
//                                    ◀────   challenge: has a token, Nc
//   answer: has a token, Nr,         ────▶   checks the tag
//     tag("umbra render node proof"
//         ‖ Nc ‖ Nr ‖ hello)
//                                    ◀────   verdict: accepted,
//   checks the tag                             tag("umbra coordinator proof"
//                                                  ‖ Nr ‖ Nc);
//                                              or refused, and why
//
// Both ends compare the tags in constant time. So the time that a refusal takes
// tells a stranger nothing about how much of a guess was right.
//
// What each tag covers. Every part of the message is there for a reason:
//
// - The other end's nonce makes the tag new for this connection.
// - The label, the text in quotes, says which end made the tag. So a tag that
//   one end makes is never right as the other's. A stranger gains nothing by
//   sending an end's own tag back to it.
// - The hello holds the build and the host that the render node claims. If
//   someone changes the hello on its way, the tag is wrong. The coordinator
//   node's tag does not cover its welcome.
//
// The coordinator node proves itself too. So a render node with a token never
// renders for a coordinator node that lacks it.
//
// A token on one end only. Each end first says whether it holds a token:
//
// - Both hold one: they prove it to each other, as above.
// - Neither does: they connect. The cluster is open to any machine that reaches
//   it.
// - Only one does: they refuse each other, and each end names the reason. The
//   render node sends its answer even then, so that the coordinator node can
//   name it too.
//
// What the token does not do.
//
// - It hides nothing. The messages after the handshake are not encrypted, so
//   whoever can read the network can read them.
// - It proves who is there only as the connection opens. The later messages
//   carry no tag, since the films are hundreds of megabytes per frame. Someone
//   who can change the traffic between two true machines can let their
//   handshake pass, and then change what follows.
// - It does not tell the machines of a cluster apart, since they all hold the
//   same one.
// - It is only as strong as its text. Someone who records an exchange has the
//   nonces and the tag, and can try one guess after another on a machine of
//   their own. A long random token cannot be found that way, and a word can.
//   umbra checks the length of a token, and not that it is random.
//
// So a cluster whose network carries strangers runs inside a private network or
// a VPN, which encrypts what crosses. The token does not replace it.
//
// Sources:
// - A. J. Menezes, P. C. van Oorschot and S. A. Vanstone, "Handbook of Applied
//   Cryptography", CRC Press, 1996, https://cacr.uwaterloo.ca/hac/; section
//   10.3.1, nonces, and section 10.3.2(ii), challenge and response with a keyed
//   one-way function. The exchange follows its protocol SKID3. It covers a
//   label where SKID3 covers the name of an end, and adds the hello.
// - H. Krawczyk, M. Bellare and R. Canetti, "HMAC: Keyed-Hashing for Message
//   Authentication", RFC 2104, IETF, 1997,
//   https://www.rfc-editor.org/rfc/rfc2104; the tag that each end computes.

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

// The fewest characters of a token. A shorter one is too easy to find by
// trying every text of its length. 16 is a floor, and not a good length: a
// token of 128 random bits, which nobody can find that way, takes 32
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
