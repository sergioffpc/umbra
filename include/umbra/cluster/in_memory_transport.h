// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A transport in memory, in one process, with no network: a coordinator's
// Listener and its render nodes' Dialer in one object, whose connections carry
// the same frames as TCP's (include/umbra/cluster/frame.h) and open with the
// same handshake (include/umbra/cluster/transport.h), through queues of bytes.
//
// It is deterministic. Nothing in it waits or reads a clock: a Receive
// takes what the peer has sent, or times out at once, whatever its timeout,
// so a test that steps both ends from one thread, against a clock of its
// own, runs the same every time. Connect runs both ends' handshake in the
// one call, and Accept then gives the coordinator's end of the Link.
//
// A test makes the failures of a network by hand. Closing either end of a
// connection is a connection that closed: the other end receives what was
// sent before it, then finds it closed, and its Sends fail. A peer that
// sends nothing is silence, as of a machine that vanished with its
// connections open.
//
// A close is gentler than TCP's. The end that closes drops what it had not
// read, and its peer still receives all that it had sent; over TCP, an end
// that closes with bytes unread sends a reset, which may drop bytes still on
// their way to the peer. Nor does a Send ever wait for room: a peer that
// stops reading stalls a TCP sender, and nothing in memory.

#ifndef UMBRA_CLUSTER_IN_MEMORY_TRANSPORT_H_
#define UMBRA_CLUSTER_IN_MEMORY_TRANSPORT_H_

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/token.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// The two ends of one connection in memory, with no handshake.
struct ConnectionPair {
  // The end that opened it, a render node's.
  std::unique_ptr<Connection> render_node;
  // The end that accepted it, the coordinator's.
  std::unique_ptr<Connection> coordinator;
};

// Two connected ends in memory: what one sends, the other receives, in
// order. Each end may be used and destroyed apart from the other, from any
// thread.
[[nodiscard]] ConnectionPair MakeConnectionPair();

// One coordinator and the render nodes that connect to it, in memory. Its
// methods may be called from any thread.
class InMemoryNetwork final : public Listener, public Dialer {
 public:
  // A network whose coordinator speaks protocol `coordinator_version` and
  // is of `coordinator_build`: kProtocolVersion and ThisBuild but in a test
  // of the refusal of another.
  explicit InMemoryNetwork(std::uint32_t coordinator_version = kProtocolVersion,
                           Build coordinator_build = ThisBuild())
      : coordinator_version_(coordinator_version),
        coordinator_build_(std::move(coordinator_build)) {}

  // A network whose coordinator holds `coordinator_token`
  // (include/umbra/cluster/token.h), and whose render nodes, connecting
  // with Connect, hold it too.
  explicit InMemoryNetwork(ClusterToken coordinator_token)
      : coordinator_token_(std::move(coordinator_token)) {}

  // A render node of kProtocolVersion and of this build connects, holding
  // the coordinator's token, if any; see ConnectSpeaking.
  [[nodiscard]] std::expected<Link, core::Error> Connect(
      const Endpoint& coordinator) override;

  // A render node of kProtocolVersion and of this build connects, holding
  // `token`, or none, whatever the coordinator's; see ConnectSpeaking.
  [[nodiscard]] std::expected<Link, core::Error> ConnectHolding(
      const Endpoint& coordinator, const std::optional<ClusterToken>& token);
  // A render node of protocol `version` and of `build` connects to the
  // network's coordinator, whatever `coordinator` says, which becomes its
  // Link's peer: both its connections open, control first, and the
  // coordinator's end of its Link waits for Accept. The coordinator's end has
  // the peer 127.0.0.1, or the address SetPeerAddress set, with the count of
  // render nodes that tried to connect, this one included, as the port. It
  // holds `token`, or none. Fails as Dialer::Connect, when the versions or
  // the builds differ, naming both, or the cluster tokens do not prove each
  // other, saying why, and the coordinator warns as Listener::Accept does.
  [[nodiscard]] std::expected<Link, core::Error> ConnectSpeaking(
      const Endpoint& coordinator, std::uint32_t version,
      const Build& build = ThisBuild(),
      const std::optional<ClusterToken>& token = std::nullopt);

  // Has the render nodes that connect from now on seem to the coordinator to
  // connect from `address`, 127.0.0.1 until then: a machine beyond the
  // loopback, for a test of what the coordinator does for one.
  void SetPeerAddress(const std::array<std::uint8_t, 4>& address);

  // See Listener: the next render node that connected, in the order they did;
  // none at once, whatever `timeout`, when no other has.
  [[nodiscard]] std::expected<std::optional<Link>, core::Error> Accept(
      std::chrono::milliseconds timeout) override;

 private:
  // Guards the session ids and the Links waiting for Accept.
  std::mutex mutex_;
  // See the constructor.
  std::uint32_t coordinator_version_ = kProtocolVersion;
  // See the constructor.
  Build coordinator_build_ = ThisBuild();
  // The cluster token the coordinator holds, if any.
  std::optional<ClusterToken> coordinator_token_;
  // The session id the next render node gets, from 1 up; 0 is no session.
  std::uint32_t next_session_ UMBRA_GUARDED_BY(mutex_) = 1;
  // The address of the next render node's peer.
  std::array<std::uint8_t, 4> peer_address_ UMBRA_GUARDED_BY(mutex_) =
      kLoopback;
  // How many render nodes tried to connect: the port of the next one's peer.
  std::uint16_t render_nodes_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The coordinator's ends of the Links Accept has yet to give, in the
  // order the render nodes connected.
  std::deque<Link> accepted_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CLUSTER_IN_MEMORY_TRANSPORT_H_
