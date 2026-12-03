// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The messages a coordinator and its workers exchange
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
// message and their payloads. A coordinator and a worker of different
// versions refuse each other when their connections open
// (include/umbra/cluster/transport.h). The protocol is internal to a build
// of umbra, every machine of a cluster running the same one, and the
// handshake refuses a peer of another build by the build its greeting
// carries (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md); the version
// still changes when no message of a run crosses unchanged, so that a
// refusal names what differs. 2 is the run of a coordinator that hands
// out passes to render nodes that open the stage themselves
// (include/umbra/remote/protocol.h), beside the run of the workers it
// replaces.
inline constexpr std::uint32_t kProtocolVersion = 2;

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

// The largest payload of a small message, those of the control connection
// but the greetings: a worker's devices, a render product's frame
// parameters, a block of passes, an error. 1 MiB, far above any of them.
inline constexpr std::uint64_t kSmallPayloadBytes = std::uint64_t{1} << 20U;

// The largest payload of a transfer on the data connection, a change set or
// a film: 1 TiB, beyond the memory of any machine a render runs on, so that
// only a peer that is not umbra, or is broken, reaches it.
inline constexpr std::uint64_t kTransferPayloadBytes = std::uint64_t{1} << 40U;

// What a message is, the second field of its frame, as a little-endian
// 32-bit number, the width of the enum. The payloads of the kinds after the
// greetings are laid out in src/remote/messages.h for the run of workers
// (include/umbra/remote/workers.h), and in include/umbra/remote/protocol.h
// for the run of render nodes, which gives some of the same kinds payloads
// of its own: a connection carries the messages of one run or the other.
// NOLINTNEXTLINE(performance-enum-size): its width is the field's on the wire.
enum class MessageKind : std::uint32_t {
  // No message: what a Received holds without one. A frame of it is
  // refused, so that a frame of zeros is.
  kNone = 0,
  // The first message of a connection, from the worker that opened it: who
  // it is and what the connection is for. A greeting, of at most
  // kMaxGreetingBytes.
  kHello = 1,
  // The coordinator's answer to a hello: its own protocol version and
  // build, and the worker's session id. A greeting, of at most
  // kMaxGreetingBytes; when the versions or the builds differ, the session
  // id is 0 and the coordinator closes the connection after it.
  kWelcome = 2,
  // A worker's first message once its connections are open, on its
  // control connection: its machine and the devices it renders on.
  kJoin = 3,
  // A sign of life, sent every second on the control connection by both
  // ends: with no payload from a coordinator or a worker, and with the
  // passes its devices have finished from a render node
  // (include/umbra/remote/protocol.h).
  kHeartbeat = 4,
  // A commit's change set, from the coordinator, on the data connection.
  kChangeSet = 5,
  // A worker's answer to a change set, on its control connection: its
  // devices have committed it.
  kCommitted = 6,
  // A render product to render, its frame parameters, from the coordinator
  // on the control connection.
  kProduct = 7,
  // A worker's request for a block of passes of the product, on its
  // control connection.
  kBlockRequest = 8,
  // A block of passes, the answer to a request; an empty block says the
  // product has no pass left to hand out.
  kBlock = 9,
  // A worker's film of a product, the merge of its devices' films with its
  // count of passes, on its data connection.
  kFilm = 10,
  // A worker's failure to commit or render, on its control connection: the
  // coordinator's render stops with it.
  kFailure = 11,
  // The coordinator's run is over, on the control connection, before it
  // closes both connections; it also answers a worker's leave, which the
  // worker waits for before it closes its own.
  kEnd = 12,
  // A worker leaves the run, on its control connection, once it has sent
  // the film of the passes it rendered: the passes it returns.
  kLeave = 13,
  // The coordinator asks a worker for its film of a product so far, for a
  // checkpoint, on the control connection.
  kFilmRequest = 14,
  // A worker's film of a product so far, the answer to a film request: the
  // merge of its devices' copies, with the ranges of passes it holds, on
  // its data connection.
  kFilmCopy = 15,
  // The coordinator's run, to a render node it has welcomed: the scene, the
  // settings, the frames and the partial-film interval.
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
