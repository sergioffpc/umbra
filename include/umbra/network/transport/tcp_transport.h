// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The transport between machines, over TCP on IPv4: a coordinator node's
// TcpListener and a render node's TcpDialer
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). The
// handshake and the one connection are in
// include/umbra/network/transport/transport.h. This file owns the socket
// options of that connection.
//
// The connection carries small messages and films alike. A film crosses in
// chunks, and the small messages go between them. So the connection is set
// for both.
//
// TCP_NODELAY. The connection sets TCP_NODELAY. Without it, Nagle's
// algorithm holds a small segment back while an earlier one is
// unacknowledged. A small message could then wait a round trip for
// nothing, or the peer's delayed acknowledgement: up to 40 ms on Linux
// (RFC 896; RFC 9293, section 3.7.4). Each message still leaves whole. The
// connection holds the header back until the payload follows (MSG_MORE).
// So a small message leaves in one segment.
//
// Socket buffers. The connection sizes its socket buffers for the bytes in
// flight that keep the link full: the bandwidth times the round trip. A
// sender may have at most a receive window of bytes unacknowledged. So a
// transfer through a window w over a round trip t runs at most at w/t
// (RFC 7323, section 1.1). kBufferSize is that product for a link of
// 100 Gbit/s and a round trip of 500 µs: 6.25 MB.
//
// Linux grows a buffer by itself, up to the last value of
// net.ipv4.tcp_rmem or tcp_wmem. It stops once a program sets the buffer.
// Linux also caps a buffer that a program sets, at net.core.rmem_max or
// wmem_max (tcp(7)). So the connection chooses per buffer:
//
// - When Linux grows the buffer to kBufferSize by itself, the connection
//   leaves the buffer to Linux.
// - Otherwise, when the cap allows kBufferSize, the connection sets the
//   buffer to kBufferSize.
// - Otherwise, the connection leaves the buffer to Linux.
//
// Linux takes the window scale that a connection offers from those limits,
// not from the socket's buffer. So the coordinator node may size the buffers of
// a connection it accepted after reading its hello.
//
// Keepalive. The connection turns TCP keepalive on, as a backstop under the
// heartbeats of a distributed render
// (include/umbra/network/protocol/liveness.h). A connection idle for 10 s is
// probed every 5 s. It fails after 3 probes go unanswered. So the connection to
// a peer that vanished ends within about 25 s, even while nobody reads it
// (tcp(7)). The heartbeats notice a silent peer sooner. Keepalive notices a
// dead peer whose connection nothing reads.
//
// The handshake checks the magic, the build and the cluster token. Beyond
// that, neither end authenticates the traffic. The network keeps the
// traffic private
// (docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md).
//
// Sources: J. Nagle, "Congestion Control in IP/TCP Internetworks", RFC 896,
// IETF, 1984, https://www.rfc-editor.org/rfc/rfc896. W. Eddy (ed.),
// "Transmission Control Protocol (TCP)", RFC 9293, IETF, 2022,
// https://www.rfc-editor.org/rfc/rfc9293, section 3.7.4. D. Borman et al.,
// "TCP Extensions for High Performance", RFC 7323, IETF, 2014,
// https://www.rfc-editor.org/rfc/rfc7323, section 1.1. The Linux man-pages
// project, tcp(7), https://man7.org/linux/man-pages/man7/tcp.7.html, on
// tcp_rmem, tcp_wmem and SO_RCVBUF.

#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/byte_rate.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/token.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

// The bandwidth that a connection is sized for: a link of 100 Gbit/s, at 8
// bits per byte.
inline constexpr base::quantity::BytesPerSecond kLinkRate(100'000'000'000 / 8);

// The round trip that a connection is sized for: a few switches of a
// machine room's network, under load.
inline constexpr std::chrono::microseconds kLinkRoundTrip{500};

// The size of each socket buffer of a connection: the bandwidth times the
// round trip. Those are the bytes in flight that keep the link full, 6.25
// MB. The films need it.
inline constexpr base::quantity::Bytes kBufferSize =
    base::quantity::BytesIn(kLinkRate, kLinkRoundTrip);
static_assert(kBufferSize == base::quantity::Bytes(6'250'000));
static_assert(std::in_range<int>(kBufferSize.Value()),
              "setsockopt takes a buffer's size as an int");

// The coordinator node's side over TCP. A socket listens on one address of the
// machine, or on every address. It accepts one connection per render node.
class TcpListener final : public Listener {
  // A value that only Open can make, so that only Open calls the
  // constructor.
  struct Key {
    explicit Key() = default;
  };

 public:
  // Listens at `where`. The listener holds `token`, or none
  // (include/umbra/network/transport/token.h). It is of `build`, which is
  // ThisBuild except in a test of the refusal of another build.
  //
  // `where` may be one address of the machine other than the loopback's.
  // The listener then listens on the loopback too, at the same port. So a
  // coordinator node always accepts the render nodes of its own machine on the
  // loopback. The port kAnyPort lets the system choose one, and port() says
  // which. Fails with kUnavailable when the address is not the machine's,
  // or the port is taken on either address.
  [[nodiscard]] static std::expected<std::unique_ptr<TcpListener>,
                                     base::core::Error>
  Open(const Endpoint& where, std::optional<ClusterToken> token = std::nullopt,
       base::core::Build build = base::core::ThisBuild());

  // The port that the listener listens on, which render nodes connect to.
  // It is the port that the system chose when Open was given kAnyPort.
  [[nodiscard]] base::identity::Port port() const { return port_; }

  // Takes over the listening `sockets`, each bound to `port`. See Open.
  TcpListener(Key key, std::vector<int> sockets, base::identity::Port port,
              std::optional<ClusterToken> token, base::core::Build build);
  TcpListener(const TcpListener&) = delete;
  TcpListener& operator=(const TcpListener&) = delete;
  TcpListener(TcpListener&&) = delete;
  TcpListener& operator=(TcpListener&&) = delete;
  // Stops listening. The Links that the listener gave stay open.
  ~TcpListener() override;

  // See Listener. The handshake of each connection runs in this call. The
  // handshakes run one at a time, each for at most kHandshakeTimeout.
  [[nodiscard]] std::expected<std::optional<Link>, base::core::Error> Accept(
      std::chrono::milliseconds timeout) override;

 private:
  // Accepts one connection on the listening socket `listening`, and runs
  // its handshake. Gives the render node's Link, or none when the listener
  // refuses the connection with a warning. Fails only when accept itself
  // fails.
  [[nodiscard]] std::expected<std::optional<Link>, base::core::Error> AcceptOne(
      int listening);
  // The first listening socket with a connection waiting. It waits at most
  // `wait`, and gives none when no socket has one by then. Fails when poll
  // fails.
  [[nodiscard]] std::expected<std::optional<int>, base::core::Error>
  ReadyWithin(std::chrono::nanoseconds wait) const;
  // Runs the handshake of `connection`, accepted on `socket` from `peer`.
  // It welcomes the render node with a new id, and gives the render node's
  // Link. Fails when the connection is refused.
  [[nodiscard]] std::expected<std::optional<Link>, base::core::Error> Admit(
      std::unique_ptr<Connection> connection, int socket, const Endpoint& peer);

  // The listening sockets' descriptors: at `where`, and perhaps on the
  // loopback. The destructor closes them.
  std::vector<int> sockets_;
  // See port().
  base::identity::Port port_{};
  // The listener's build. Its welcomes carry it, and it checks each hello
  // against it. ThisBuild, except in a test of the refusal of another.
  base::core::Build build_ = base::core::ThisBuild();
  // The cluster token that each render node must prove it holds. None for
  // a cluster open to any machine.
  std::optional<ClusterToken> token_;
  // The id that the next render node gets, from 1 up. 0 is the id of no
  // render node.
  base::identity::RenderNodeId next_render_node_{1};
};

// The render node's side over TCP. It holds no connection between
// connects. So one dialer may connect to a coordinator node again after a Link
// closes.
class TcpDialer final {
 public:
  // A dialer of the render node on `host`, which its hellos name. It holds
  // `token`, or none. It waits at most `welcome_wait` for the coordinator
  // node's welcome. It is of `build`, which is ThisBuild except in a test of
  // the refusal of another build.
  explicit TcpDialer(base::identity::HostName host,
                     std::optional<ClusterToken> token = std::nullopt,
                     std::chrono::milliseconds welcome_wait = kHandshakeTimeout,
                     base::core::Build build = base::core::ThisBuild())
      : host_(std::move(host)),
        build_(std::move(build)),
        token_(std::move(token)),
        welcome_wait_(welcome_wait) {}

  // Opens the connection to the coordinator node at `coordinator_node`, with
  // its greetings, and gives the Link. The connection must connect within
  // kHandshakeTimeout, and be welcomed within the dialer's wait. Fails as
  // follows:
  // - kFailedPrecondition when the render node would be refused on every
  //   try. Either the coordinator node is of another build, and the error names
  //   both builds. Or the two ends' cluster tokens do not prove each other,
  //   and the error says why.
  // - kPeerGone when the coordinator node is gone. Nothing listens at its
  //   endpoint, or it closed or reset the connection before the handshake
  //   was over.
  // - kUnavailable when the coordinator node cannot be reached otherwise, does
  //   not answer in time, or answers with what is not umbra's.
  // - kInvalidArgument when no hello can name the dialer's host: it is not
  //   printable ASCII of at most kMaxHostBytes.
  [[nodiscard]] std::expected<Link, base::core::Error> Connect(
      const Endpoint& coordinator_node);

 private:
  // The host name of the render node's machine, which its hellos name.
  base::identity::HostName host_;
  // The dialer's build, which its hellos carry.
  base::core::Build build_ = base::core::ThisBuild();
  // The cluster token that the dialer proves it holds. The coordinator node
  // must prove that it holds the same token. None for a cluster open to
  // any machine.
  std::optional<ClusterToken> token_;
  // The longest that the dialer waits for the coordinator node's welcome.
  std::chrono::milliseconds welcome_wait_ = kHandshakeTimeout;
};

}  // namespace umbra::network::transport

UMBRA_ASSUME_NONNULL_END
