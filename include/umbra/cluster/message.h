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
// (include/umbra/cluster/transport.h). It is umbra's major version, and 1
// before 1.0.0: before 1.0.0 the protocol changes without a new version,
// and from 1.0.0 on a change to the protocol needs a new major release,
// whose number it takes (see Compatibility policy in CONTRIBUTING.md).
inline constexpr std::uint32_t kProtocolVersion = 1;

// The bytes of a greeting's payload: four little-endian 32-bit fields, the
// magic, the protocol version, the connection's role and the session id
// (src/cluster/handshake.h). Its layout never changes from one version to
// the next, so that two versions can always tell each other theirs.
inline constexpr std::uint64_t kGreetingBytes = 16;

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
// greetings are laid out in src/remote/messages.h, and the run of a
// distributed render that exchanges them is in
// include/umbra/remote/workers.h.
// NOLINTNEXTLINE(performance-enum-size): its width is the field's on the wire.
enum class MessageKind : std::uint32_t {
  // No message: what a Received holds without one. A frame of it is
  // refused, so that a frame of zeros is.
  kNone = 0,
  // The first message of a connection, from the worker that opened it: who
  // it is and what the connection is for. A greeting of kGreetingBytes.
  kHello = 1,
  // The coordinator's answer to a hello: its own protocol version and the
  // worker's session id. A greeting of kGreetingBytes; when the versions
  // differ, the session id is 0 and the coordinator closes the connection
  // after it.
  kWelcome = 2,
  // A worker's first message once its connections are open, on its
  // control connection: its machine and the devices it renders on.
  kJoin = 3,
  // A sign of life, with no payload, sent every second on the control
  // connection by both ends.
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
