// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The connections between a coordinator node and its render nodes over TCP: the
// coordinator node's TcpListener and a render node's TcpDialer
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). What a
// connection is, and how one opens, is in
// include/umbra/network/transport/transport.h. This file owns how umbra sets up
// TCP: small messages that leave at once, the bytes in flight, the bytes not
// yet sent, and keepalive.
//
// Why TCP needs setting up. A program reaches a TCP connection through a
// socket, an object of the operating system. A socket has options, and their
// defaults suit a program that sends a little now and then. A render node does
// two very different things over its one connection. It asks for work in small
// messages, and wants the answer at once. It also sends films of hundreds of
// megabytes, and wants them to go as fast as the network can. umbra sets four
// options for that.
//
// Small messages at once. By default TCP tries not to send many small packets.
// While the other machine has not acknowledged everything sent so far, TCP
// holds a small piece of data back, and waits for more to go with it. This is
// Nagle's algorithm (RFC 896; RFC 9293, section 3.7.4). The other machine may
// also hold its acknowledgement back for a while, to send fewer of them. Linux
// holds one back for 40 ms or more (TCP_DELACK_MIN of its include/net/tcp.h).
// So a request for work could wait 40 ms for nothing, on a network that carries
// it in under one. The option TCP_NODELAY turns Nagle's algorithm off.
//
// A message then leaves as soon as it is written. But umbra writes a header
// first, and then the payload. With TCP_NODELAY alone, the header would leave
// in a packet of its own. So the connection marks each piece that more follows
// (MSG_MORE), and Linux waits for the rest. A small message leaves whole, in
// one packet.
//
// Bytes in flight. The bytes in flight are those that the sender has sent, and
// the receiver has not yet acknowledged. TCP limits them. The receiver says how
// much room it has, its window, and the sender may not send beyond it (RFC
// 9293, section 3.8.6). Once that much is in flight, the sender waits until an
// acknowledgement comes back, a round trip later. If the window is small, the
// network is idle most of the time. The bars show a link over time, with █
// where it carries bytes and ░ where it is idle:
//
//   small window   ██░░░░░░░░░░██░░░░░░░░░░██░░░░░░░░░░
//   large window   ████████████████████████████████████
//                  ├round trip┤
//
// So one window crosses per round trip, whatever the speed of the link. The
// window that keeps a link busy is what the link carries in one round trip. A
// link of 100 Gbit/s carries 12.5 GB per second. With a round trip of 500 µs:
//
//   bytes in flight = bandwidth · round trip
//                   = 12.5 GB/s · 500 µs = 6.25 MB
//
// That number is kBufferSize. With a window of 64 KiB instead, the same link
// would carry at most 64 KiB per 500 µs, or 131 MB per second. A film of 500 MB
// would take 3.8 s, and not 0.04 s.
//
// Socket buffers. The window is the room in the receiver's buffer, which holds
// the bytes that have arrived until the program reads them. The sender needs a
// buffer as large, since it keeps every byte until it is acknowledged, in case
// it has to send the byte again. So both buffers must reach kBufferSize. Linux
// has two limits for each (tcp(7)):
//
// - It grows a buffer by itself as a transfer needs it, up to the last value of
//   net.ipv4.tcp_rmem for receiving and of net.ipv4.tcp_wmem for sending.
// - A program may set the size of a buffer, up to net.core.rmem_max or
//   net.core.wmem_max. Linux stops growing a buffer that a program has set.
//
// So the connection decides for each buffer:
//
// 1. If Linux grows it to kBufferSize by itself, leave it alone.
// 2. If not, but a program may set it to kBufferSize, set it.
// 3. If neither, leave it alone. Linux then grows it as far as it may.
//
// In the third case the buffer stays below what the link needs, and the hints
// of a run say so (LinkFigures in include/umbra/network/transport/connection.h
// gives the size).
//
// The coordinator node sizes the buffers of a connection after it has read its
// hello, when the connection is open. That is not too late. As a connection
// opens, each end fixes the largest window that it can ever announce. Linux
// takes it from the two limits, and not from the size of the socket's buffer
// (tcp_select_initial_window of its net/ipv4/tcp_output.c).
//
// Bytes not yet sent. The send buffer holds two kinds of bytes. The bytes in
// flight have gone out, and wait for their acknowledgement. The bytes not yet
// sent wait for their turn to go out, behind every byte written before them,
// since a TCP stream delivers its bytes in order. A message written now goes
// out only once all of those have:
//
//   send buffer   │ in flight             │ not yet sent       │
//                 └ on the network       └ waits here         └ a heartbeat
//
// Without a limit, the bytes not yet sent fill the send buffer, up to
// kBufferSize. A render node's films fill it, and a heartbeat written behind
// them waits until up to 6.25 MB have gone out: 50 ms at 1 Gbit/s, and 0.5 s at
// 100 Mbit/s. A request for passes waits as long, and the devices may run out
// of passes meanwhile. umbra orders its messages before it writes them. It puts
// a small message between two chunks of a film
// (include/umbra/network/service/outbox.h). But a message that umbra has
// written is out of its hands, and nothing overtakes it.
//
// So the connection limits the bytes not yet sent to kUnsentLimit, one chunk
// of a film, with the option TCP_NOTSENT_LOWAT. A send then takes bytes only
// while the bytes not yet sent are fewer than the limit. Otherwise it waits,
// as for a full buffer. What waits beyond the limit stays in umbra's queues, in
// umbra's order, and a small message there goes ahead of the film's next
// chunk. It waits for the rest of the chunk that is going in, and for the bytes
// not yet sent before it: between one and two chunks on the link, whatever the
// link.
//
// The limit leaves the bytes in flight alone. Those keep the link busy, and
// may still reach kBufferSize. That is why the limit is not a smaller send
// buffer: a buffer of one chunk would hold one chunk in flight too, and a fast
// link would sit idle for most of each round trip. One chunk not yet sent is
// enough to keep the link busy. Linux sends more of it as soon as the
// acknowledgements allow, and the sender writes the next chunk long before the
// first has gone. At 10 Gbit/s a chunk takes 210 µs to go out.
//
// A priority on the socket would not help. The option SO_PRIORITY, or a mark
// in the packets' headers (DSCP), puts the packets of a connection ahead of
// other traffic. But it marks every packet of the connection alike, the film's
// and the heartbeat's. Within the connection, the bytes still leave in the
// order written.
//
// Linux has the option since version 3.12. Where it lacks it, or refuses it,
// the connection holds bytes not yet sent with no limit, as above, and the
// first refusal says so in the log, at debug level. LinkFigures gives the
// bytes not yet sent.
//
// Keepalive. A machine that loses its power says no goodbye. The other end sees
// only silence, and its connection stays open. With keepalive on, TCP asks. If
// nothing has arrived for 10 s, it sends an empty probe, which a machine that
// is there acknowledges. It sends one every 5 s. When 3 go unanswered, the
// connection fails, 10 s + 3 · 5 s = 25 s after the last sign of life:
//
//   last bytes      probe    probe    probe    the connection fails
//   ├───────────────┼────────┼────────┼────────┤
//   0 s             10 s     15 s     20 s     25 s
//
// The probes go out only while no byte of this end waits for its
// acknowledgement (RFC 9293, section 3.8.4). They are a backstop. During a
// render each end sends the other a heartbeat every second, and notices a
// silent peer much sooner (include/umbra/network/protocol/liveness.h). The
// probes also work for a connection that no thread reads.
//
// Privacy. In a cluster with a token, the handshake proves that the other end
// belongs. After it, the messages are not encrypted, and carry no proof of who
// sent them. Whoever can read or change what crosses the network can read or
// change the render's messages too. Keeping them out is the network's work
// (include/umbra/network/transport/token.h says
// what the cluster token protects, and what it does not).
//
// Sources:
// - J. Nagle, "Congestion Control in IP/TCP Internetworks", RFC 896, IETF,
//   1984, https://www.rfc-editor.org/rfc/rfc896; the algorithm that TCP_NODELAY
//   turns off.
// - W. Eddy (ed.), "Transmission Control Protocol (TCP)", RFC 9293, IETF, 2022,
//   https://www.rfc-editor.org/rfc/rfc9293; section 3.7.4 on Nagle's algorithm,
//   3.8.4 on keepalive and 3.8.6 on the window.
// - D. Borman et al., "TCP Extensions for High Performance", RFC 7323, IETF,
//   2014, https://www.rfc-editor.org/rfc/rfc7323; section 1.1, how the window
//   limits a transfer, and section 2, how a window is scaled.
// - E. Dumazet, "tcp: TCP_NOTSENT_LOWAT socket option", Linux kernel commit
//   c9bee3b7fdec, 2013; the limit on the bytes not yet sent, and its use
//   against the delay that a full send buffer adds.
// - The Linux man-pages project, tcp(7),
//   https://man7.org/linux/man-pages/man7/tcp.7.html; tcp_rmem, tcp_wmem, the
//   sizes of the buffers and the keepalive options.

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
// round trip. Those are the bytes in flight that keep the link busy, 6.25 MB.
// The films need it.
inline constexpr base::quantity::Bytes kBufferSize =
    base::quantity::BytesIn(kLinkRate, kLinkRoundTrip);
static_assert(kBufferSize == base::quantity::Bytes(6'250'000));
static_assert(std::in_range<int>(kBufferSize.Value()),
              "setsockopt takes a buffer's size as an int");

// The most bytes that a connection's socket holds and has not yet sent: one
// chunk of a film, 256 KiB. The bytes in flight are apart, and may still reach
// kBufferSize.
inline constexpr base::quantity::Bytes kUnsentLimit =
    256U * base::quantity::kKiB;

// The coordinator node's side over TCP. It listens on one address of the
// machine, or on every address, and accepts one connection per render node.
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
  // which. If another program has the system's choice, on either address, Open
  // asks for another, a few times at most. Open fails with kUnavailable when:
  // - the address is not the machine's;
  // - the port that the caller names is taken on either address;
  // - the caller names none, and every port that Open tries is taken.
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
  // handshakes run one at a time. Each waits at most kHandshakeTimeout for the
  // hello, and as long again for the answer to the challenge.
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
  // its handshake, and gives the Link. The welcome must come within the
  // dialer's wait. The connect, the challenge and the verdict must each come
  // within kHandshakeTimeout. Fails as follows:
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
