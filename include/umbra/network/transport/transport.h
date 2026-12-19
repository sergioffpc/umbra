// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a coordinator node and a render node connect. A render node opens one
// connection to its coordinator node. This file owns the handshake that opens
// it, and declares the interfaces of the transports that carry it
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md).
// Between machines, the transport is TCP
// (include/umbra/network/transport/tcp_transport.h). The tests use a transport
// in memory (tests/network/transport/in_memory_transport.h).
//
// One connection. A render node holds one connection to its coordinator node.
// The connection carries framed messages
// (include/umbra/network/transport/frame.h). Most messages are small. A film
// crosses in chunks, and small messages go between the chunks. So a small
// message never waits behind a whole film
// (include/umbra/network/protocol/protocol.h).
//
// The handshake. The render node opens the connection, and the coordinator node
// only listens. So the coordinator node needs to know no render node in
// advance. The connection opens with two greetings: the render node's hello,
// then the coordinator node's welcome. Each greeting holds four fields:
//
// - the magic "UMBR";
// - the connection's role;
// - the render node's id;
// - the Build of umbra that sends it.
//
// The exchange:
//
//   render node                            coordinator node
//   hello   (control, 0, build)    ───►  checks the build, gives the next
//                                        id, counting up from 1
//           ◄───  welcome (control, id, build)
//   checks the build
//
// Both ends check the build. A cluster runs one build of umbra: the same
// version, built from the same commit
// (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md). Two builds may
// compute a sample pass differently. A film of passes from two builds is
// then an image of neither. The protocol has no version of its own, so the
// build is all that the two ends compare
// (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
//
// A coordinator node may find that the render node's build differs. It then
// answers with its own build and the id of no render node, 0, and closes
// the connection. Each end fails with an error that names both builds. Every
// build lays out the frame's header and the greetings alike, so any two
// builds get this far. The magic refuses a peer that is not umbra before
// its bytes are read as a greeting.
//
// After the welcome, each end proves that it holds the cluster token, or
// both agree that neither holds one. The coordinator node sends a challenge,
// the render node an answer, and the coordinator node a verdict
// (include/umbra/network/transport/token.h). Only then does the transport give
// the Link.
//
// A Listener is the coordinator node's side. The logic of a cluster runs over a
// Listener, whatever the transport. Between machines the transport is TCP.
// In the tests it is in memory: one process, deterministic, with no
// network. The render node's side opens its connection over TCP
// (include/umbra/network/transport/tcp_transport.h).

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/identity.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

// The longest that one end waits on the other while their connection opens.
// The wait covers the connect, and each greeting. It is longer than any
// round trip of a network a render runs on. It is shorter than a person
// waits to see an error.
inline constexpr std::chrono::milliseconds kHandshakeTimeout{5000};

// An IPv4 address and a TCP port. umbra speaks IPv4 only
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
struct Endpoint {
  // The address's four bytes in the order they are written: 10.0.0.5 is
  // {10, 0, 0, 5}. For a listener, 0.0.0.0 means every address of the
  // machine.
  std::array<std::uint8_t, 4> address{};
  // The port, from 1 to 65535. For a listener, 0 lets the system choose a
  // free port.
  std::uint16_t port = 0;

  // Whether both the address and the port are equal. A listener's 0.0.0.0
  // equals no other address.
  [[nodiscard]] bool operator==(const Endpoint&) const = default;
};

// The loopback's address, 127.0.0.1. A coordinator node always listens on it,
// so a render node on the same machine connects without leaving it.
inline constexpr std::array<std::uint8_t, 4> kLoopback = {127, 0, 0, 1};

// Whether `endpoint` is on the loopback, 127.0.0.0/8: a peer on the same
// machine. Only the address's first byte decides it (R. Braden (ed.),
// "Requirements for Internet Hosts -- Communication Layers", RFC 1122,
// IETF, 1989, https://www.rfc-editor.org/rfc/rfc1122, section 3.2.1.3).
[[nodiscard]] bool IsLoopback(const Endpoint& endpoint);

// `endpoint` as people write it: "10.0.0.5:7300".
[[nodiscard]] std::string FormatEndpoint(const Endpoint& endpoint);

// A build of umbra (GLOSSARY.md, "Build"): one version of umbra, built from
// one commit. Each greeting carries one, so that two builds refuse each
// other. The commit is all that a Build knows of the sources. Two builds of
// one commit with uncommitted changes are the same Build: each commit ends
// in "-dirty". So are two builds outside a git checkout, each "unknown".
struct Build {
  // The version of umbra, "MAJOR.MINOR.PATCH"
  // (include/umbra/base/core/version.h).
  std::string version;
  // The commit the build comes from, as include/umbra/base/core/build_info.h
  // gives it: a full hash. "-dirty" follows the hash when tracked files
  // had changes.
  std::string commit;

  // Whether both the version and the commit are equal: the same build.
  [[nodiscard]] bool operator==(const Build&) const = default;
};

// The build of this umbra, from base::core::Version and
// base::core::GetBuildInfo.
[[nodiscard]] Build ThisBuild();

// `build` as people read it: "umbra 0.4.0 built from 1a2b3c...".
[[nodiscard]] std::string FormatBuild(const Build& build);

// A render node's connection to its coordinator node once the handshake is
// over. Both ends hold a Link. Destroying the Link closes the connection.
struct Link {
  // The render node's id. The coordinator node gives the ids from 1 up, in
  // the order the render nodes' connections opened.
  base::quantity::RenderNodeId render_node = base::quantity::kNoRenderNode;
  // The other end. On a render node, the peer is the coordinator node's
  // endpoint. On the coordinator node, it is the render node's address and
  // port.
  Endpoint peer;
  // The one connection. It carries every message, and each film in chunks.
  std::unique_ptr<Connection> control;
};

// The coordinator node's side of a transport. It accepts the render nodes that
// connect, and gives one Link per render node.
class Listener {
 public:
  Listener(const Listener&) = delete;
  Listener& operator=(const Listener&) = delete;
  Listener(Listener&&) = delete;
  Listener& operator=(Listener&&) = delete;
  virtual ~Listener() = default;

  // Waits for a render node to open its connection, and gives its Link.
  // Gives none when no render node finished its handshake within `timeout`.
  // A handshake under way when the timeout passes may finish first. So
  // over TCP, a call may last up to kHandshakeTimeout longer.
  //
  // A handshake may fail, as for a render node of another build or without
  // the cluster's token. The listener then refuses that render node with a
  // warning, and goes on waiting. Fails with kUnavailable only when the
  // listener itself fails. One thread at a time calls it.
  [[nodiscard]] virtual std::expected<std::optional<Link>, base::core::Error>
  Accept(std::chrono::milliseconds timeout) = 0;

 protected:
  Listener() = default;
};

}  // namespace umbra::network::transport

UMBRA_ASSUME_NONNULL_END
