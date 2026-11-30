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
// message and their payloads. It changes whenever any of them changes, and
// a coordinator and a worker of different versions refuse each other when
// their connections open (include/umbra/cluster/transport.h).
inline constexpr std::uint32_t kProtocolVersion = 1;

// The bytes of a greeting's payload: four little-endian 32-bit fields, the
// magic, the protocol version, the connection's role and the session id
// (src/cluster/handshake.h). Its layout never changes from one version to
// the next, so that two versions can always tell each other theirs.
inline constexpr std::uint64_t kGreetingBytes = 16;

// What a message is, the second field of its frame, as a little-endian
// 32-bit number, the width of the enum.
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
