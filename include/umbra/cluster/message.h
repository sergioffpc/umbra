// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The messages a coordinator and its render nodes exchange
// (docs/adr/0022-remote-devices-are-reached-over-tcp.md): the version of
// the protocol they speak, and the kind of every message with the largest
// payload it may carry.
//
// Every message is framed by its length and its kind
// (include/umbra/cluster/frame.h). A receiver reads the kind and the length
// before the payload, so it refuses a kind it does not know, or a length
// beyond the kind's largest, before it allocates anything: a peer that is
// not umbra, or is broken, cannot make it allocate gigabytes. A new kind is
// one enumerator here and one row in MaxPayload and MessageKindName; the
// compiler rejects a switch that misses it.

#ifndef UMBRA_CLUSTER_MESSAGE_H_
#define UMBRA_CLUSTER_MESSAGE_H_

#include <cstdint>
#include <optional>
#include <string_view>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// The version of the protocol this umbra speaks: its frames, its kinds of
// message and their payloads. A coordinator and a render node of different
// versions refuse each other when their connections open
// (include/umbra/cluster/transport.h). The protocol is internal to a build
// of umbra, every machine of a cluster running the same one, and the
// handshake refuses a peer of another build by the build its greeting
// carries (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md); the version
// still changes when no message of a run crosses unchanged, so that a
// refusal names what differs. 2 is the run of a coordinator that hands
// out passes to render nodes that open the stage themselves
// (include/umbra/remote/protocol.h); 3 adds the proofs of the cluster
// token after the greetings (include/umbra/cluster/token.h).
inline constexpr std::uint32_t kProtocolVersion = 3;

// The most bytes of each of the two strings of a build in a greeting, its
// version and its commit: far above a version's "MAJOR.MINOR.PATCH" and a
// commit's hash of 64 hexadecimal digits, "-dirty" after it, or "unknown".
inline constexpr std::uint64_t kMaxBuildFieldBytes = 128;

// The largest payload of a greeting: four little-endian 32-bit fields, the
// magic, the protocol version, the connection's role and the session id,
// then the build of umbra that sends it, its version and its commit, each a
// little-endian 32-bit length and at most kMaxBuildFieldBytes bytes
// (src/cluster/handshake.h). Every build lays it out alike, the fixed
// fields first and the build after them, so that two builds can tell each
// other theirs.
inline constexpr std::uint64_t kMaxGreetingBytes =
    16 + (2 * (4 + kMaxBuildFieldBytes));

// The bytes of a nonce of the token's challenge and answer: 256 bits from
// the system's random generator, far beyond the 128 that make two of a
// cluster's connections never draw the same one
// (include/umbra/cluster/token.h).
inline constexpr std::uint64_t kNonceBytes = 32;

// The bytes of a proof of the cluster token: an HMAC-SHA-256 tag.
inline constexpr std::uint64_t kProofBytes = 32;

// The payload of a challenge: whether the coordinator holds a token, a
// little-endian 32-bit 0 or 1, then its nonce (src/cluster/handshake.h).
inline constexpr std::uint64_t kChallengeBytes = 4 + kNonceBytes;

// The payload of an answer: whether the render node holds a token, its
// nonce, and its proof.
inline constexpr std::uint64_t kAnswerBytes = 4 + kNonceBytes + kProofBytes;

// The payload of a verdict: the coordinator's verdict on the answer, a
// little-endian 32-bit number, then its own proof.
inline constexpr std::uint64_t kVerdictBytes = 4 + kProofBytes;

// The largest payload of every message but the greetings and the token's: a
// render node's join, a block of passes, a chunk of a partial film, a frame's
// figures. 1 MiB, far above any of them: a film crosses in chunks.
inline constexpr std::uint64_t kSmallPayloadBytes = std::uint64_t{1} << 20U;

// What a message is, the second field of its frame, as a little-endian
// 32-bit number, the width of the enum. The payloads of the kinds after the
// greetings are laid out in include/umbra/remote/protocol.h. The numbers of
// the kinds of the render nodes' run it replaced, 5, 7, 10, 11, 14 and 15, are
// no kind: a frame of one is refused.
// NOLINTNEXTLINE(performance-enum-size): its width is the field's on the wire.
enum class MessageKind : std::uint32_t {
  // No message: what a Received holds without one. A frame of it is
  // refused, so that a frame of zeros is.
  kNone = 0,
  // The first message of a connection, from the render node that opened it: who
  // it is and what the connection is for. A greeting, of at most
  // kMaxGreetingBytes.
  kHello = 1,
  // The coordinator's answer to a hello: its own protocol version and
  // build, and the render node's session id. A greeting, of at most
  // kMaxGreetingBytes; when the versions or the builds differ, the session
  // id is 0 and the coordinator closes the connection after it.
  kWelcome = 2,
  // A render node's first message once it has the run: its machine, its
  // devices and the identity of the stage it opened.
  kJoin = 3,
  // A sign of life, sent every second by both ends: with no payload from
  // the coordinator, and with the passes its devices have finished from a
  // render node (include/umbra/remote/protocol.h).
  kHeartbeat = 4,
  // A render node's devices have committed the frame announced, or sat it
  // out.
  kCommitted = 6,
  // A render node's request for a block of passes of the frame.
  kBlockRequest = 8,
  // A block of passes, the answer to a request, with the render node's film
  // interval; an empty block says the product frame has no pass left to
  // hand out.
  kBlock = 9,
  // The coordinator's run is over, before it closes the connection.
  kEnd = 12,
  // A render node leaves the run, once it has sent the films of the passes
  // it rendered: why, and its figures.
  kLeave = 13,
  // The coordinator's run, to a render node it has welcomed: the scene, the
  // settings, the frames and the frame in progress.
  kRun = 16,
  // The coordinator accepts a render node that joined: it takes part from
  // the current frame.
  kAccepted = 17,
  // The coordinator refuses a render node that joined, with the reason,
  // before it closes the connection.
  kRefused = 18,
  // The coordinator announces a frame: its number, its time code and its
  // products.
  kFrame = 19,
  // The head of a render node's partial film of a product frame: its pass
  // ranges and its floats, which kFilmChunk messages carry after it.
  kFilmHeader = 20,
  // The next bytes of the planes of the partial film whose header came
  // last for its product frame.
  kFilmChunk = 21,
  // A render node has a partial film of a product frame to send, and waits
  // for the coordinator to let it.
  kFilmReady = 22,
  // The coordinator lets a render node send its partial film of a product
  // frame: the product's film is free to fold it.
  kFilmSend = 23,
  // The coordinator asks a render node to leave the run cleanly: to send
  // the films of what it rendered, then leave (kLeave).
  kStop = 24,
  // A render node's figures of a frame, once the frame is over: as the
  // next frame is announced, or the run ends.
  kFigures = 25,
  // The coordinator's challenge, after its welcome: whether it holds a
  // cluster token, and a nonce for the render node to prove it holds the
  // same one over. kChallengeBytes exactly.
  kChallenge = 26,
  // The render node's answer to the challenge: whether it holds a token, a
  // nonce of its own, and its proof over the challenge's nonce and its
  // hello. kAnswerBytes exactly.
  kAnswer = 27,
  // The coordinator's verdict on the answer: accepted, with its own proof
  // over the render node's nonce, or refused, and why. kVerdictBytes
  // exactly.
  kVerdict = 28,
};

// The largest payload, in bytes, a message of `kind` may carry; none for
// kNone and for a value that is not a kind. Cheap: a switch.
[[nodiscard]] std::optional<std::uint64_t> MaxPayload(MessageKind kind);

// The name of `kind` for diagnostics ("hello"), or "unknown" for a value
// that is not a kind. The view is of a string literal.
[[nodiscard]] std::string_view MessageKindName(MessageKind kind);

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CLUSTER_MESSAGE_H_
