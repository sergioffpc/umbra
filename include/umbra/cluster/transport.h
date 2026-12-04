// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a coordinator and a render node connect: the two connections a render
// node opens to its coordinator, how they open, and the interfaces of the
// transports that open them, over TCP (include/umbra/cluster/tcp_transport.h)
// or in memory (include/umbra/cluster/in_memory_transport.h)
// (docs/adr/0022-remote-devices-are-reached-over-tcp.md, ADR 0024).
//
// Two connections. A render node holds two connections to its coordinator, so
// that a small message never waits behind a large one: the control
// connection, for the small ones, and the data connection, for the large
// transfers (include/umbra/cluster/connection.h). Each carries framed
// messages (include/umbra/cluster/frame.h).
//
// The handshake. The render node opens both, control first, and the coordinator
// only listens, so it needs to know no render node in advance. Each connection
// opens with two greetings, the render node's hello and the coordinator's
// welcome, each the magic "UMBR", the protocol version of the end that
// sends it (include/umbra/cluster/message.h), the connection's role, a
// session id and the Build of umbra that sends it:
//
//   render node                            coordinator
//   ── control connection ─────────────────────────────
//   hello   (version, control, 0,        ───►  checks the version and the
//            build)                            build, gives the next
//                                              session id, counting up
//                                              from 1
//           ◄───  welcome (version, control, id, build)
//   checks the version and the build
//   ── data connection ────────────────────────────────
//   hello   (version, data, id, build)   ───►  checks them and pairs the
//                                              connection with control id
//           ◄───  welcome (version, data, id, build)
//
// Both ends check the version and the build. A cluster runs one build of
// umbra, the same version built from the same commit, since two builds may
// compute a sample pass differently and a film of passes from two builds
// is an image of neither
// (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md); the protocol
// version stays 1, and only the build tells two builds apart. A
// coordinator that finds the render node's version or build differs answers
// with its own and a session id of 0, and closes the connection; each end
// then fails with an error that names both versions, or both builds. The
// frame's header and the greetings are laid out alike in every build, so
// any two builds get that far. The magic refuses a peer that is
// not umbra before its bytes are read as a version. A coordinator holds a
// control connection without its data connection for kHandshakeTimeout at
// most.
//
// A Listener is the coordinator's side, a Dialer the render node's. The logic
// of a cluster runs over either transport alike: over TCP between machines, and
// in memory, in one process and deterministic, with no network.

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
// connect, for each greeting, and, on the coordinator, for a render node's data
// connection after its control connection. Longer than any round trip of a
// network a render runs on, shorter than a person waits to see an error.
inline constexpr std::chrono::milliseconds kHandshakeTimeout{5000};

// An IPv4 address and a TCP port; IPv4 only
// (ADR 0024).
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

// The loopback's address, 127.0.0.1, on which a coordinator always
// listens, so that a render node on its machine connects without leaving
// it.
inline constexpr std::array<std::uint8_t, 4> kLoopback = {127, 0, 0, 1};

// Whether `endpoint` is on the loopback, 127.0.0.0/8: a peer on the same
// machine (R. Braden (ed.), "Requirements for Internet Hosts --
// Communication Layers", RFC 1122, IETF, 1989,
// https://www.rfc-editor.org/rfc/rfc1122, section 3.2.1.3).
[[nodiscard]] bool IsLoopback(const Endpoint& endpoint);

// `endpoint` as people write it, "10.0.0.5:7300".
[[nodiscard]] std::string FormatEndpoint(const Endpoint& endpoint);

// A build of umbra (GLOSSARY.md, "Build"): one version of umbra built from
// one commit, which a greeting carries so that two builds refuse each
// other. The commit is all it knows of the sources: two builds of one
// commit with uncommitted changes, each "-dirty", or two built outside a
// git checkout, each "unknown", are the same build to it.
struct Build {
  // The version of umbra, "MAJOR.MINOR.PATCH" (include/umbra/core/version.h).
  std::string version;
  // The commit it was built from, as include/umbra/core/build_info.h gives
  // it: a full hash, "-dirty" after it when tracked files had changes.
  std::string commit;

  // Whether both the version and the commit are equal: the same build.
  [[nodiscard]] bool operator==(const Build&) const = default;
};

// The build of this umbra, from core::Version and core::GetBuildInfo.
[[nodiscard]] Build ThisBuild();

// `build` as people read it, "umbra 0.4.0 built from 1a2b3c...".
[[nodiscard]] std::string FormatBuild(const Build& build);

// A render node's two connections to its coordinator, once both have opened, as
// either end holds them. Destroying it closes them.
struct Link {
  // The render node's session id, given by the coordinator, from 1 up, in the
  // order the render nodes' control connections opened.
  std::uint32_t session = 0;
  // The other end: the coordinator's endpoint on a render node, the render
  // node's address and port on the coordinator.
  Endpoint peer;
  // The connection of small messages, sent as soon as written.
  std::unique_ptr<Connection> control;
  // The connection of large transfers.
  std::unique_ptr<Connection> data;
};

// The coordinator's side of a transport: it accepts the render nodes that
// connect, one Link per render node.
class Listener {
 public:
  Listener(const Listener&) = delete;
  Listener& operator=(const Listener&) = delete;
  Listener(Listener&&) = delete;
  Listener& operator=(Listener&&) = delete;
  virtual ~Listener() = default;

  // Waits for a render node to open both its connections, and gives its Link;
  // none when no render node finished within `timeout`. A handshake under way
  // when the timeout passes may finish first, so over TCP a call may last up
  // to kHandshakeTimeout longer. A render node whose
  // handshake fails, such as one of another build, is refused with a
  // warning, and the wait goes on. Fails with kUnavailable only when
  // the listener itself fails. Called from one thread at a time.
  [[nodiscard]] virtual std::expected<std::optional<Link>, core::Error> Accept(
      std::chrono::milliseconds timeout) = 0;

 protected:
  Listener() = default;
};

// The render node's side of a transport: it opens the two connections to a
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
  // with kFailedPrecondition when the coordinator is of another build or
  // protocol version, which the error names, both its and this umbra's:
  // the render node would be refused on every try. Fails with kUnavailable when
  // the coordinator cannot be reached, does not answer within
  // kHandshakeTimeout, or refuses the render node otherwise.
  [[nodiscard]] virtual std::expected<Link, core::Error> Connect(
      const Endpoint& coordinator) = 0;

 protected:
  Dialer() = default;
};

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CLUSTER_TRANSPORT_H_
