// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a coordinator and a worker connect: the two connections a worker
// opens to its coordinator, how they open, and the interfaces of the
// transports that open them, over TCP (include/umbra/cluster/tcp_transport.h)
// or in memory (include/umbra/cluster/in_memory_transport.h)
// (docs/adr/0022-remote-devices-are-reached-over-tcp.md,
// docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
//
// Two connections. A worker holds two connections to its coordinator, so
// that a small message never waits behind a large one: the control
// connection, for the small ones, and the data connection, for the large
// transfers (include/umbra/cluster/connection.h). Each carries framed
// messages (include/umbra/cluster/frame.h).
//
// The handshake. The worker opens both, control first, and the coordinator
// only listens, so it needs to know no worker in advance. Each connection
// opens with two greetings, the worker's hello and the coordinator's
// welcome, each the magic "UMBR", the protocol version of the end that
// sends it (include/umbra/cluster/message.h), the connection's role and a
// session id:
//
//   worker                                 coordinator
//   ── control connection ─────────────────────────────
//   hello   (version, control, 0)    ───►  checks the version, gives the
//                                          next session id, counting up
//                                          from 1
//           ◄───  welcome (version, control, id)
//   checks the version
//   ── data connection ────────────────────────────────
//   hello   (version, data, id)      ───►  checks the version and pairs
//                                          the connection with control id
//           ◄───  welcome (version, data, id)
//
// Both ends check the version. A coordinator that finds the worker's
// differs answers with its own version and a session id of 0, and closes the
// connection; each end then fails with an error that names both versions.
// The frame's header and the greetings never change from one version to the
// next, so any two versions get that far. The magic refuses a peer that is
// not umbra before its bytes are read as a version. A coordinator holds a
// control connection without its data connection for kHandshakeTimeout at
// most.
//
// A Listener is the coordinator's side, a Dialer the worker's. The logic of
// a cluster runs over either transport alike: over TCP between machines,
// and in memory, in one process and deterministic, with no network.

#ifndef UMBRA_CLUSTER_TRANSPORT_H_
#define UMBRA_CLUSTER_TRANSPORT_H_

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>

#include "umbra/cluster/connection.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// The longest one end waits on the other while their connections open: to
// connect, for each greeting, and, on the coordinator, for a worker's data
// connection after its control connection. Longer than any round trip of a
// network a render runs on, shorter than a person waits to see an error.
inline constexpr std::chrono::milliseconds kHandshakeTimeout{5000};

// An IPv4 address and a TCP port; IPv4 only
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
struct Endpoint {
  // The address's four bytes in the order they are written, 10.0.0.5 as
  // {10, 0, 0, 5}; 0.0.0.0, for a listener, is every address of the
  // machine.
  std::array<std::uint8_t, 4> address{};
  // The port, from 1 to 65535; 0, for a listener, has the system choose a
  // free one.
  std::uint16_t port = 0;

  // Whether both the address and the port are equal; a listener's 0.0.0.0
  // equals no other address.
  [[nodiscard]] bool operator==(const Endpoint&) const = default;
};

// `endpoint` as people write it, "10.0.0.5:7300".
[[nodiscard]] std::string FormatEndpoint(const Endpoint& endpoint);

// A worker's two connections to its coordinator, once both have opened, as
// either end holds them. Destroying it closes them.
struct Link {
  // The worker's session id, given by the coordinator, from 1 up, in the
  // order the workers' control connections opened.
  std::uint32_t session = 0;
  // The other end: the coordinator's endpoint on a worker, the worker's
  // address and port on the coordinator.
  Endpoint peer;
  // The connection of small messages, sent as soon as written.
  std::unique_ptr<Connection> control;
  // The connection of large transfers.
  std::unique_ptr<Connection> data;
};

// The coordinator's side of a transport: it accepts the workers that
// connect, one Link per worker.
class Listener {
 public:
  Listener(const Listener&) = delete;
  Listener& operator=(const Listener&) = delete;
  Listener(Listener&&) = delete;
  Listener& operator=(Listener&&) = delete;
  virtual ~Listener() = default;

  // Waits for a worker to open both its connections, and gives its Link;
  // none when no worker finished within `timeout`. A handshake under way
  // when the timeout passes may finish first, so over TCP a call may last up
  // to kHandshakeTimeout longer. A worker whose
  // handshake fails, such as one of another protocol version, is refused
  // with a warning, and the wait goes on. Fails with kUnavailable only when
  // the listener itself fails. Called from one thread at a time.
  [[nodiscard]] virtual std::expected<std::optional<Link>, core::Error> Accept(
      std::chrono::milliseconds timeout) = 0;

 protected:
  Listener() = default;
};

// The worker's side of a transport: it opens the two connections to a
// coordinator.
class Dialer {
 public:
  Dialer(const Dialer&) = delete;
  Dialer& operator=(const Dialer&) = delete;
  Dialer(Dialer&&) = delete;
  Dialer& operator=(Dialer&&) = delete;
  virtual ~Dialer() = default;

  // Opens the control connection to the coordinator at `coordinator`, then
  // the data connection, each with its greetings, and gives the Link. Fails
  // with kUnavailable when the coordinator cannot be reached, does not
  // answer within kHandshakeTimeout, or refuses the worker, as when their
  // protocol versions differ, which the error names.
  [[nodiscard]] virtual std::expected<Link, core::Error> Connect(
      const Endpoint& coordinator) = 0;

 protected:
  Dialer() = default;
};

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CLUSTER_TRANSPORT_H_
