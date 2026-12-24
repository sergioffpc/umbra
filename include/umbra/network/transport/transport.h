// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a coordinator node and a render node connect. This file owns what a
// connection between two machines is, and the handshake that opens one. It also
// declares the types that both ends of a connection use.
//
// The problem. umbra can render one image on several machines. One process, the
// coordinator node, directs the render and hands out the work
// (include/umbra/coordinator/run/coordinator_node.h). The others, the render
// nodes, do the work (include/umbra/network/service/render_node.h). Processes
// share no memory, so everything that one tells another crosses a network. A
// network moves small packets of bytes from machine to machine. It may lose
// some of them, or damage them.
//
// What a connection is. The operating systems of the two machines solve this
// between them, by a set of rules named TCP, the Transmission Control Protocol.
// TCP numbers the bytes, notices the ones that do not arrive whole, and sends
// them again. The two programs see none of that. They see a connection: a
// stream of bytes in each direction. The bytes that one end writes come out at
// the other end in the same order, with none missing (RFC 9293, section 2.2).
// If TCP cannot get them across, the connection fails.
//
// Where an end is. A connection needs to know which machine to reach, and which
// program on it:
//
// - An IPv4 address names the machine. It is four numbers from 0 to 255, such
//   as 10.0.0.5.
// - A port names the program. It is a number from 1 to 65535. A program that
//   waits for connections listens at a port.
//
// The two together are an Endpoint, written 10.0.0.5:7300. The address
// 127.0.0.1 is special: it is the loopback, and always means the machine
// itself. Two processes of one machine connect through it, and no packet leaves
// the machine.
//
// Who connects. The coordinator node listens, and each render node opens one
// connection to it
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md):
//
//   render node ───┐
//   render node ───┼──▶ coordinator node, which listens at 10.0.0.5:7300
//   render node ───┘
//
// So the coordinator node needs to know no render node in advance. The one
// connection carries every message between the two, small or large. A film, the
// samples that a render node computed, may take hundreds of megabytes. It
// crosses in chunks, and small messages go between the chunks. So no small
// message waits for a whole film (include/umbra/network/protocol/protocol.h).
//
// Why a handshake. When a connection opens, neither end knows what is at the
// other. It may be a web browser with a wrong address, an umbra of another
// build, or a machine that does not belong. The handshake is the first few
// messages of a connection. With them each end finds out, before any work
// crosses:
//
//   render node                            coordinator node
//   hello: build, host  ────────────────▶  checks the build
//   checks the build    ◀────────────────  welcome: build, id
//                       ◀────────────────  challenge ┐
//                       ────────────────▶  answer    ├ the cluster token
//                       ◀────────────────  verdict   ┘
//
// 1. The render node sends a hello.
// 2. The coordinator node answers with a welcome. It gives the render node an
//    id: 1 for the first one that it lets in, 2 for the second, and so on.
// 3. Each end proves that it holds the cluster token, the secret of the
//    cluster's machines, or both agree that neither holds one
//    (include/umbra/network/transport/token.h).
//
// Only then does each end get a Link, the connection with what the handshake
// told.
//
// What a greeting says. The hello and the welcome are the greetings. Both hold:
//
// - the magic, the four letters "UMBR". A peer that is not umbra does not send
//   them, so its bytes are never taken for a greeting;
// - the role, what the connection is for. There is one role;
// - the id of the render node. A hello holds 0, the id of no render node, since
//   it asks for one;
// - the Build of umbra that sends the greeting: its version and its commit
//   (include/umbra/base/core/build.h).
//
// A hello also holds the host name of the render node's machine. So the
// coordinator node can name the render node to people from its first message
// on, while the render node opens the scene.
//
// Why the builds must match. The render nodes each render some of the samples
// of an image, and the coordinator node averages them. Two builds may compute a
// sample in two different ways. The average is then the image of neither. So
// every machine of a cluster runs one build
// (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md), and both ends check it.
// One build also means one set of messages, so the messages carry no version
// of their own (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
//
// How two builds refuse each other. The coordinator node finds a build that is
// not its own in the hello. It answers with a welcome that holds its own build
// and the id 0, and closes the connection. Each end then reports an error that
// names both builds, and a person sees which machine to upgrade. For this, two
// builds must be able to read each other's greetings. So the bytes of a
// greeting have the same layout in every build. The host is the one exception:
// docs/adr/0077-a-hello-names-the-render-nodes-host.md says what a build that
// lacks it reads.
//
// The transports. A transport is what moves the bytes. Between processes it is
// TCP (include/umbra/network/transport/tcp_transport.h). The tests use one that
// stays in the memory of one process, needs no network, and does the same on
// every run (tests/network/transport/in_memory_transport.h). The coordinator
// node takes its Links from a Listener, and does not know which of the two is
// under it.
//
// Source: W. Eddy (ed.), "Transmission Control Protocol (TCP)", RFC 9293, IETF,
// 2022, https://www.rfc-editor.org/rfc/rfc9293; section 2.2, what TCP gives.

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

// The longest that one end waits for one step of the other while their
// connection opens: the connect, a greeting, or a message of the token. Each
// step has the whole time again. The time is far longer than a message takes to
// cross a network that a render runs on, and short enough for a person who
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
  // the order it lets the render nodes in.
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
  // A handshake under way when the timeout passes may finish first. The
  // coordinator node waits twice in a handshake, for the hello and for the
  // answer to its challenge. So over TCP, a call may last up to twice
  // kHandshakeTimeout longer.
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
