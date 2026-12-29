// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The transport in memory connects a coordinator node and its render nodes in
// one process, with no network. One object holds the coordinator node's
// Listener and the render nodes' end. Its connections pass queues of bytes.
// They carry the same message frames as TCP
// (include/umbra/network/transport/frame.h). They open with the same handshake
// (include/umbra/network/transport/transport.h).
//
// The transport in memory is a test double: umbra itself never runs over it.
// The library umbra_network_transport_test_support holds it
// (tests/network/transport/CMakeLists.txt). These link that library:
//
// - the tests of transport, protocol, service and run;
// - the connection benchmark.
//
// The transport in memory is deterministic. Nothing in it reads a clock. A
// Receive takes what the peer has sent, or times out at once, whatever its
// timeout. So a test that steps both ends from one thread, with its own
// clock, runs the same every time. Connect runs the handshake of both ends
// in one call. Accept then gives the coordinator node's end of the Link.
//
// A test makes the failures of a network by hand:
//
// - A test closes either end to close the connection. The other end receives
//   what was sent before the close, then finds the connection closed. Its
//   Sends then fail.
// - A peer that sends nothing is silent, like a machine that vanished with
//   its connections open.
// - A render node that stops reading stalls the coordinator node's sends to
//   it, once its connection holds as many bytes as SetRoom allows. A send
//   then waits for room, as over TCP once the socket's buffers fill. It is
//   the one wait of the transport, and a close ends it.
// - FailAccept makes the Listener fail, as a TCP listener whose socket fails
//   does. Every later Accept gives the error. The connections that are open
//   go on.
//
// A close in memory is gentler than a TCP close. The end that closes drops
// the bytes it has not read. Its peer still receives every byte that the end
// sent. Over TCP, an end that closes with bytes unread sends a reset, which
// ends the connection at once. The reset may drop bytes still on their way to
// the peer. Without SetRoom, a Send in memory never waits for room.

#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/token.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

// The two ends of one connection in memory, with no handshake.
struct ConnectionPair {
  // The render node's end, which opened the connection.
  std::unique_ptr<Connection> render_node;
  // The coordinator node's end, which accepted the connection.
  std::unique_ptr<Connection> coordinator_node;
};

// Makes two connected ends in memory. What one end sends, the other receives,
// in order. Any thread may use or destroy each end, apart from the other.
[[nodiscard]] ConnectionPair MakeConnectionPair();

// An in-memory network holds one coordinator node and the render nodes that
// connect to it. Any thread may call its methods.
class InMemoryNetwork final : public Listener {
 public:
  // Makes a network whose coordinator node is of `coordinator_node_build`. The
  // build is ThisBuild, except in a test that refuses another build.
  explicit InMemoryNetwork(
      base::core::Build coordinator_node_build = base::core::ThisBuild())
      : coordinator_node_build_(std::move(coordinator_node_build)) {}

  // Makes a network whose coordinator node holds `coordinator_node_token`
  // (include/umbra/network/transport/token.h). Render nodes that connect with
  // Connect hold the same token.
  explicit InMemoryNetwork(ClusterToken coordinator_node_token)
      : coordinator_node_token_(std::move(coordinator_node_token)) {}

  // Connects a render node of this build, on `host`, that holds the
  // coordinator node's token, if any. ConnectAs gives the details.
  [[nodiscard]] std::expected<Link, base::core::Error> Connect(
      const Endpoint& coordinator_node, base::identity::HostName host = {});

  // Connects a render node of this build that holds `token`, or none,
  // whatever the coordinator node holds. ConnectAs gives the details.
  [[nodiscard]] std::expected<Link, base::core::Error> ConnectHolding(
      const Endpoint& coordinator_node,
      const std::optional<ClusterToken>& token);
  // Connects a render node of `build` that holds `token`, or none. Its hello
  // names `host`, which both ends' Links then hold. The render node reaches
  // the network's coordinator node, whatever `coordinator_node` says.
  // `coordinator_node` becomes the peer of the render node's Link. The
  // render node's one connection opens. The coordinator node's end of the Link
  // waits for Accept.
  //
  // The coordinator node's end has the peer 127.0.0.1, or the address that
  // SetPeerAddress set. The peer's port counts the render nodes that tried to
  // connect, this one included.
  //
  // ConnectAs fails as TcpDialer::Connect does:
  //
  // - when the builds differ, the error names both;
  // - when the cluster tokens do not prove each other, the error says why.
  //
  // On a failure, the coordinator node warns as Listener::Accept does.
  [[nodiscard]] std::expected<Link, base::core::Error> ConnectAs(
      const Endpoint& coordinator_node, const base::core::Build& build,
      const std::optional<ClusterToken>& token = std::nullopt,
      base::identity::HostName host = {});

  // Makes later render nodes seem to connect from `address`. Until the first
  // call, they connect from 127.0.0.1. A test uses it to play a machine
  // beyond the loopback.
  void SetPeerAddress(const base::identity::Ipv4Address& address);

  // Makes the connections of later render nodes hold at most `room` bytes
  // that the coordinator node sent and the render node has not read. A send
  // of the coordinator node then waits for room while the render node reads
  // nothing. A test uses it to play a render node that stops reading. The
  // handshake runs before the limit holds, so the limit never stalls it.
  void SetRoom(base::quantity::Bytes room);

  // Makes the Listener fail: every later Accept gives `error`, and none of
  // the render nodes that wait for it. A test uses it to play a coordinator
  // node that nobody can join any more.
  void FailAccept(base::core::Error error);

  // Gives the next render node that connected, in the order of connection.
  // It gives none at once, whatever `timeout`, when no render node waits.
  // Fails with the error of FailAccept, once that is set. Listener describes
  // the contract.
  [[nodiscard]] std::expected<std::optional<Link>, base::core::Error> Accept(
      std::chrono::milliseconds timeout) override;

 private:
  // Guards the render node ids, the peer's address and port, and the Links
  // that wait for Accept.
  std::mutex mutex_;
  // The build of the coordinator node, as the constructor gives it.
  base::core::Build coordinator_node_build_ = base::core::ThisBuild();
  // The cluster token the coordinator node holds, if any.
  std::optional<ClusterToken> coordinator_node_token_;
  // The id of the next render node, counting from 1. kNoRenderNode, 0, is
  // no render node's.
  base::identity::RenderNodeId next_render_node_ UMBRA_GUARDED_BY(mutex_){1};
  // The address that the coordinator node sees for the next render node.
  base::identity::Ipv4Address peer_address_ UMBRA_GUARDED_BY(mutex_) =
      kLoopback;
  // The most bytes that a later connection holds for its render node to
  // read, or none for no limit.
  std::optional<base::quantity::Bytes> room_ UMBRA_GUARDED_BY(mutex_);
  // The error that every Accept gives, once FailAccept has set it.
  std::optional<base::core::Error> accept_failure_ UMBRA_GUARDED_BY(mutex_);
  // The count of render nodes that tried to connect. It is also the port that
  // the coordinator node sees for the latest one.
  std::uint16_t render_nodes_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The coordinator node's ends of the Links that Accept has yet to give. They
  // are in the order the render nodes connected.
  std::deque<Link> accepted_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::network::transport

UMBRA_ASSUME_NONNULL_END
