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
// - the Build of umbra that sends it (include/umbra/base/core/build.h).
//
// A hello holds a fifth: the host name of the render node's machine. So the
// coordinator node names a render node by its host from its first message
// on, while the render node still opens its stage.
//
// The exchange:
//
//   render node                            coordinator node
//   hello (control, 0, build, host) ───►  checks the build, gives the next
//                                         id, counting up from 1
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
// build lays out the frame's header and the greetings alike up to the
// build, so any two builds get this far. The host is the one field a build
// may lack: docs/adr/0077-a-hello-names-the-render-nodes-host.md says what
// each build then reads. The magic refuses a peer that is not umbra before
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

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

// The longest that one end waits on the other while their connection opens.
// The wait covers the connect, and each greeting. It is longer than any
// round trip of a network a render runs on. It is shorter than a person
// waits to see an error.
inline constexpr std::chrono::milliseconds kHandshakeTimeout{5000};

// An IPv4 address and a TCP port: where one end of a connection is. umbra
// speaks IPv4 only (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
// It is umbra's one endpoint
// (docs/adr/0069-quantities-carry-their-unit.md, rule 9).
struct Endpoint {
  // The address. For a listener, kEveryAddress means every address of the
  // machine.
  base::identity::Ipv4Address address;
  // The port, from 1 to 65535. For a listener, kAnyPort lets the system
  // choose a free port.
  base::identity::Port port{};

  // Whether both the address and the port are equal. A listener's 0.0.0.0
  // equals no other address.
  [[nodiscard]] bool operator==(const Endpoint&) const = default;
};

// The loopback's address, 127.0.0.1. A coordinator node always listens on it,
// so a render node on the same machine connects without leaving it.
inline constexpr base::identity::Ipv4Address kLoopback{
    .octets = {127, 0, 0, 1},
};

// The address 0.0.0.0. A listener given it listens on every address of the
// machine.
inline constexpr base::identity::Ipv4Address kEveryAddress{};

// The port 0. A listener given it listens on a free port, which the system
// chooses.
inline constexpr base::identity::Port kAnyPort{0};

// Whether `endpoint` is on the loopback, 127.0.0.0/8: a peer on the same
// machine. Only the address's first byte decides it (R. Braden (ed.),
// "Requirements for Internet Hosts -- Communication Layers", RFC 1122,
// IETF, 1989, https://www.rfc-editor.org/rfc/rfc1122, section 3.2.1.3).
[[nodiscard]] bool IsLoopback(const Endpoint& endpoint);

// `endpoint` as people write it: "10.0.0.5:7300".
[[nodiscard]] std::string FormatEndpoint(const Endpoint& endpoint);

// A render node's connection to its coordinator node once the handshake is
// over. Both ends hold a Link. Destroying the Link closes the connection.
struct Link {
  // The render node's id. The coordinator node gives the ids from 1 up, in
  // the order the render nodes' connections opened.
  base::identity::RenderNodeId render_node = base::identity::kNoRenderNode;
  // The other end. On a render node, the peer is the coordinator node's
  // endpoint. On the coordinator node, it is the render node's address and
  // port.
  Endpoint peer;
  // The host name of the render node's machine, as its hello says it. Both
  // ends hold the same name.
  base::identity::HostName host;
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
