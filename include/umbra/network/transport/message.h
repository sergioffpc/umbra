// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The kinds of message that a coordinator node and its render nodes exchange,
// and how large each may be. This file owns both.
//
// Why a message has a kind. A message arrives as a run of bytes. The same bytes
// could be a request for work or a piece of an image. So each message carries a
// number, its kind, that says what it is and so how to read it. The kind and
// the length go before the message, in the frame's header
// (include/umbra/network/transport/frame.h).
//
// Why a kind has a limit. The receiver has to make room for a message before it
// can read it. The header tells it how much. But the peer writes the header,
// and the peer may be broken, or not umbra at all. A web browser sends text.
// The first 8 characters of its request, "GET / HT", read as a length, claim
// about 6 billion gigabytes. So each kind has a largest payload (MaxPayload).
// The receiver checks the kind and the length before it allocates anything, and
// refuses an unknown kind, or a length over the limit.
//
// No version. Every machine of a cluster runs the same build of umbra
// (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md). The first two messages,
// the hello and the welcome, carry the build, and two different builds refuse
// each other (include/umbra/network/transport/transport.h). So two ends that
// get past them have the same kinds, with the same numbers and payloads. A
// change to any of those needs only a new build
// (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
//
// A few things stay the same in every build, so that two builds can read each
// other's hello and welcome, and refuse each other:
//
// - the header of a frame;
// - the numbers of kHello and kWelcome;
// - the layout of the two, except for the host at the end of a hello, which a
//   build may lack (docs/adr/0077-a-hello-names-the-render-nodes-host.md).
//
// A new kind is one enumerator here, and one case each in MaxPayload and
// MessageKindName. The compiler rejects a switch that misses a kind.

#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

// The most bytes of each of the two strings of a build in a greeting: its
// version and its commit. The limit is far above a version's
// "MAJOR.MINOR.PATCH". It is far above a commit's hash of 64 hexadecimal
// digits with "-dirty" after it, or "unknown", too.
inline constexpr std::uint64_t kMaxBuildFieldBytes = 128;

// The most bytes of the host's name in a hello. A DNS name takes at most
// 255 bytes (P. Mockapetris, "Domain Names - Implementation and
// Specification", RFC 1035, IETF, 1987,
// https://www.rfc-editor.org/rfc/rfc1035, section 2.3.4). A render node
// names its machine by a DNS label, of at most 63.
inline constexpr std::uint64_t kMaxHostBytes = 255;

// The largest payload of a greeting, in bytes
// (src/network/transport/handshake.h). A greeting holds, in order:
// 1. three little-endian 32-bit fields: the magic, the connection's role
//    and the render node's id;
// 2. the build of umbra that sends it: its version, then its commit. Each
//    is a little-endian 32-bit length, then at most kMaxBuildFieldBytes
//    bytes;
// 3. in a hello, the host name of the render node's machine: a
//    little-endian 32-bit length, then at most kMaxHostBytes bytes. A
//    welcome ends at the commit.
// Every build lays out a greeting alike up to the commit, so two builds can
// tell each other their builds. The greeting is one of the formats that
// outlive a build (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
// docs/adr/0077-a-hello-names-the-render-nodes-host.md says what a build
// without the host makes of a hello with one.
inline constexpr std::uint64_t kMaxGreetingBytes =
    12 + (2 * (4 + kMaxBuildFieldBytes)) + (4 + kMaxHostBytes);

// The bytes of a nonce of the token's challenge and of its answer. A nonce is
// 256 random bits, drawn for one connection
// (include/umbra/network/transport/token.h). Half as many would be enough for
// no two connections of a cluster to draw the same one.
inline constexpr std::uint64_t kNonceBytes = 32;

// The bytes of a proof of the cluster token: an HMAC-SHA-256 tag
// (include/umbra/base/bridge/sodium/sodium.h).
inline constexpr std::uint64_t kProofBytes = 32;

// The bytes of a challenge's payload: whether the coordinator node holds a
// token, as a little-endian 32-bit 0 or 1, then its nonce
// (src/network/transport/handshake.h).
inline constexpr std::uint64_t kChallengeBytes = 4 + kNonceBytes;

// The bytes of an answer's payload: whether the render node holds a token,
// its nonce, and its proof.
inline constexpr std::uint64_t kAnswerBytes = 4 + kNonceBytes + kProofBytes;

// The bytes of a verdict's payload: the coordinator node's verdict on the
// answer, as a little-endian 32-bit number, then its own proof.
inline constexpr std::uint64_t kVerdictBytes = 4 + kProofBytes;

// The largest payload of every other message that has one: a render node's
// join, a block of passes, a chunk of a partial film, a frame's figures. It
// is 1 MiB, far above any of them, since a film crosses in chunks. kEnd,
// kAccepted and kStop carry no payload.
inline constexpr std::uint64_t kSmallPayloadBytes =
    base::quantity::kMiB.Value();

// The largest payload of a guiding field (kField): 64 MiB. A field of a
// large scene holds thousands of regions of up to 32 lobes, a few MiB, so
// the limit leaves room for more. A field is one message, sent once to each
// render node per frame.
inline constexpr std::uint64_t kFieldPayloadBytes =
    64U * base::quantity::kMiB.Value();

// What a message is. The kind is the second field of a frame's header, a
// little-endian 32-bit number as wide as the enum.
// include/umbra/network/protocol/protocol.h lays out the payloads of the kinds
// after the greetings. The numbers 5, 7, 10, 11, 14 and 15 name no kind, and a
// frame of one is refused.
// NOLINTNEXTLINE(performance-enum-size): its width is the field's on the wire.
enum class MessageKind : std::uint32_t {
  // No message: what a Received holds without one. A frame of kNone is
  // refused, so a frame of zeros is refused too.
  kNone = 0,
  // The first message of a connection, from the render node that opened
  // it. It says what the connection is for, the render node's build and its
  // host. A greeting, of at most kMaxGreetingBytes.
  kHello = 1,
  // The coordinator node's answer to a hello: its own build, and the render
  // node's id. A greeting, of at most kMaxGreetingBytes. When the builds
  // differ, the id is that of no render node, 0, and the coordinator node
  // closes the connection after the welcome.
  kWelcome = 2,
  // A render node has opened the stage, and is ready to render. The message
  // names the render node's devices, and the identity of the stage it
  // opened.
  kReady = 3,
  // A sign of life that both ends send every second. The coordinator node's has
  // no payload. A render node's carries the passes its devices have
  // finished (include/umbra/network/protocol/protocol.h).
  kHeartbeat = 4,
  // A render node's devices have committed the announced frame, or sat it
  // out.
  kCommitted = 6,
  // A render node's request for a block of passes of the frame.
  kBlockRequest = 8,
  // A block of passes, the answer to a request, with the render node's film
  // interval. An empty block says the product frame has no pass left to
  // hand out.
  kBlock = 9,
  // The coordinator node's run is over. The coordinator node sends it before it
  // closes the connection.
  kEnd = 12,
  // A render node leaves the run, once it has sent the films of the passes
  // it rendered, if any. The message says why, and whether the render node was
  // asked to leave or has a problem. A render node that was asked to leave
  // gives its figures too, once it renders a frame. The message closes the
  // dialog that kHello and
  // kWelcome open.
  kBye = 13,
  // The coordinator node's run, sent to a render node it has welcomed: the
  // scene, the settings, the frames and the frame in progress.
  kRun = 16,
  // The coordinator node accepts a render node that joined. The render node
  // takes part from the current frame on.
  kAccepted = 17,
  // The coordinator node refuses a render node that joined, and says why. It
  // closes the connection after this message.
  kRefused = 18,
  // The coordinator node announces a frame: its number, its time code and its
  // products.
  kFrame = 19,
  // The header of a render node's partial film of a product frame. It holds
  // the film's pass ranges and its count of floats. kFilmChunk messages
  // carry the floats after it.
  kFilmHeader = 20,
  // The next bytes of the planes of the partial film whose header came
  // last for its product frame.
  kFilmChunk = 21,
  // A render node has a partial film of a product frame to send. It waits
  // for the coordinator node to grant the film.
  kFilmReady = 22,
  // The coordinator node grants a render node's partial film of a product
  // frame. The product film is free to fold it, so the render node sends
  // it.
  kFilmSend = 23,
  // The coordinator node asks a render node to leave the run cleanly. The
  // render node sends the films of what it rendered, then leaves (kBye).
  kStop = 24,
  // A render node's figures of a frame, once the frame is over. The render
  // node sends them when the next frame is announced, or the run ends.
  kFigures = 25,
  // The coordinator node's challenge, after its welcome. It says whether the
  // coordinator node holds a cluster token. It carries a nonce, over which the
  // render node proves that it holds the same token. kChallengeBytes
  // exactly.
  kChallenge = 26,
  // The render node's answer to the challenge. It says whether the render
  // node holds a token. It carries a nonce of its own, and its proof over
  // the challenge's nonce and its hello. kAnswerBytes exactly.
  kAnswer = 27,
  // The coordinator node's verdict on the answer. Either it accepts, with its
  // own proof over the render node's nonce, or it refuses, and says why.
  // kVerdictBytes exactly.
  kVerdict = 28,
  // A device of the render node failed as it rendered, and lost passes of a
  // product frame. The message holds their ranges. The coordinator node
  // hands them out again.
  kPassesLost = 29,
  // The coordinator node asks its own render node to trace a round of a
  // frame's learning phase, through the cameras it names.
  kLearn = 30,
  // A guiding field, for the next round of a learning phase or for the
  // frame's render, of at most kFieldPayloadBytes. An empty field for the
  // render says that the frame renders unguided.
  kField = 31,
  // Light samples of a round of a learning phase, from the own render
  // node. The last of a round says that the round is traced.
  kSamples = 32,
};

// The largest payload, in bytes, that a message of `kind` may carry. None
// for kNone, and for a value that is not a kind. Cheap: a switch.
[[nodiscard]] std::optional<std::uint64_t> MaxPayload(MessageKind kind);

// The name of `kind` for diagnostics, such as "hello". "unknown" for a
// value that is not a kind. The view is of a string literal. A diagnostic
// names what the render node does: kReady is its "join", and kBye its
// "leave".
[[nodiscard]] std::string_view MessageKindName(MessageKind kind);

}  // namespace umbra::network::transport

UMBRA_ASSUME_NONNULL_END
