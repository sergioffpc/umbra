// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The transport between machines: a coordinator's TcpListener and a
// render node's TcpDialer, over TCP on IPv4
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). The
// handshake and the one connection are in include/umbra/cluster/transport.h.
//
// The connection carries small messages and films alike, a film in chunks
// between which the small ones go, so it is set for both. It sets TCP_NODELAY.
// Without it, Nagle's algorithm holds a small segment back while an earlier one
// is unacknowledged, so a small message could wait a round trip, or the peer's
// delayed acknowledgement, up to 40 ms on Linux, for nothing (RFC 896;
// RFC 9293, section 3.7.4). Each message is still written whole before it
// leaves: a connection holds its header back until its payload follows
// (MSG_MORE), so a small message leaves in one segment.
//
// Its socket buffers are sized for the bandwidth of the link times its round
// trip, the bytes in flight that keep the link full: a sender may have at most
// a receive window of bytes unacknowledged, so a transfer through a window w
// over a round trip t runs at most at w/t (RFC 7323, section 1.1). kBufferBytes
// is that product for a link of 100 Gbit/s and a round trip of 500 µs, 6.25 MB.
// Linux grows a buffer by itself up to the last value of net.ipv4.tcp_rmem or
// tcp_wmem, but no longer once a program has set it, and caps a buffer a
// program sets at net.core.rmem_max or wmem_max. So a connection leaves a
// buffer to Linux when Linux grows it to kBufferBytes by itself, and sets it to
// that only when Linux would not and the cap allows it (tcp(7)). Linux takes
// the window scale a connection offers from those limits, not from the socket's
// buffer, so the coordinator may size the buffers of a connection it has
// accepted once its hello is read.
//
// The connection turns TCP keepalive on, as a backstop under the
// heartbeats of a distributed render (include/umbra/remote/liveness.h): a
// connection idle for 10 s is probed every 5 s, and fails after 3 probes
// unanswered, so a peer that vanished ends it within about 25 s, even
// while nobody reads it (tcp(7)). The heartbeats notice a silent peer
// sooner; keepalive notices a dead one whose connection nothing reads.
//
// Beyond the handshake's magic, build and cluster token, neither end
// authenticates the traffic: keeping it private is the network's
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
#include <ratio>
#include <utility>
#include <vector>

#include "umbra/cluster/message.h"
#include "umbra/cluster/token.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// The bandwidth a connection is sized for, in bytes per second: a link of
// 100 Gbit/s.
inline constexpr std::int64_t kLinkBytesPerSecond = 100'000'000'000 / 8;

// The round trip a connection is sized for: a few switches of a render
// farm's network, under load.
inline constexpr std::chrono::microseconds kLinkRoundTrip{500};

// A duration counted in the time the link takes to carry one byte, so that its
// count is the bytes the link carries in that duration.
using LinkByteTimes =
    std::chrono::duration<std::int64_t, std::ratio<1, kLinkBytesPerSecond>>;

// The bandwidth times the round trip: the bytes in flight that keep the link
// full.
inline constexpr std::int64_t kLinkBytesInFlight =
    std::chrono::round<LinkByteTimes>(kLinkRoundTrip).count();
static_assert(std::in_range<int>(kLinkBytesInFlight),
              "setsockopt takes a buffer's size as an int");

// The size, in bytes, of each socket buffer of a connection: the bytes in
// flight that keep the link full, 6.25 MB, for the films.
inline constexpr int kBufferBytes = static_cast<int>(kLinkBytesInFlight);
static_assert(kBufferBytes == 6'250'000);

// The coordinator's side over TCP: a socket listening on one address, or
// every address, of the machine, that accepts the render nodes' connections,
// one each.
class TcpListener final : public Listener {
  // What only Open can make, so that only Open calls the constructor.
  struct Key {
    explicit Key() = default;
  };

 public:
  // Listens at `where`, holding `token` or none
  // (include/umbra/cluster/token.h), as `build`, ThisBuild but in a test of the
  // refusal of another, and on the loopback too, at the same port, when `where`
  // is one address of the machine other than the loopback's: a coordinator
  // always accepts connections on the loopback, from the render nodes of its
  // own machine. A port of 0 has the system choose one; port() says which.
  // Fails with kUnavailable when the address is not the machine's or the port
  // is taken, on either.
  [[nodiscard]] static std::expected<std::unique_ptr<TcpListener>, core::Error>
  Open(const Endpoint& where, std::optional<ClusterToken> token = std::nullopt,
       Build build = ThisBuild());

  // The port it listens on, the one the system chose when Open was given 0;
  // render nodes connect to it.
  [[nodiscard]] std::uint16_t port() const { return port_; }

  // Takes over the listening `sockets`, each bound to `port`; see Open.
  TcpListener(Key key, std::vector<int> sockets, std::uint16_t port,
              std::optional<ClusterToken> token, Build build);
  TcpListener(const TcpListener&) = delete;
  TcpListener& operator=(const TcpListener&) = delete;
  TcpListener(TcpListener&&) = delete;
  TcpListener& operator=(TcpListener&&) = delete;
  // Stops listening; the Links it gave stay open.
  ~TcpListener() override;

  // See Listener. The handshake of each connection runs in this call, one
  // at a time, each for at most kHandshakeTimeout.
  [[nodiscard]] std::expected<std::optional<Link>, core::Error> Accept(
      std::chrono::milliseconds timeout) override;

 private:
  // Accepts one connection on the listening socket `listening` and runs its
  // handshake: the render node's Link; none when the connection is refused,
  // with a warning. Fails only when accept itself fails.
  [[nodiscard]] std::expected<std::optional<Link>, core::Error> AcceptOne(
      int listening);
  // The first listening socket with a connection waiting, waiting at most
  // `wait`; none when none has one by then. Fails when poll fails.
  [[nodiscard]] std::expected<std::optional<int>, core::Error> ReadyWithin(
      std::chrono::nanoseconds wait) const;
  // Runs the handshake of `connection`, accepted on `socket` from `peer`,
  // and welcomes it with a new session id: the render node's Link. Fails
  // when the connection is refused.
  [[nodiscard]] std::expected<std::optional<Link>, core::Error> Admit(
      std::unique_ptr<Connection> connection, int socket, const Endpoint& peer);

  // The listening sockets' descriptors, at `where` and maybe on the
  // loopback, closed by the destructor.
  std::vector<int> sockets_;
  // See port().
  std::uint16_t port_ = 0;
  // The build it is, which its welcomes carry and each hello is checked
  // against: ThisBuild but in a test of the refusal of another.
  Build build_ = ThisBuild();
  // The cluster token each render node must prove it holds; none for a
  // cluster open to any machine.
  std::optional<ClusterToken> token_;
  // The session id the next render node gets, from 1 up; 0 is no session.
  std::uint32_t next_session_ = 1;
};

// The render node's side over TCP: it holds nothing between connects, so one
// dialer may connect to a coordinator again after a Link closes.
class TcpDialer final {
 public:
  // A dialer that holds `token`, or none, and waits at most `welcome_wait`
  // for the coordinator's welcome, as `build`, ThisBuild but in a test of
  // the refusal of another.
  explicit TcpDialer(std::optional<ClusterToken> token = std::nullopt,
                     std::chrono::milliseconds welcome_wait = kHandshakeTimeout,
                     Build build = ThisBuild())
      : build_(std::move(build)),
        token_(std::move(token)),
        welcome_wait_(welcome_wait) {}

  // Opens the connection to the coordinator at `coordinator`, with its
  // greetings, and gives the Link. The connection must connect within
  // kHandshakeTimeout, and be welcomed within the dialer's wait. Fails with
  // kFailedPrecondition when the coordinator is of another build, which the
  // error names, both its and this umbra's, or when the two ends' cluster
  // tokens do not prove each other, saying why: the render node would be
  // refused on every try. Fails with kPeerGone when the coordinator is gone:
  // nothing listens at its endpoint, or it closed or reset the connection
  // before the handshake was over. Fails with kUnavailable when the
  // coordinator cannot be reached otherwise, does not answer in time, or
  // answers with what is not umbra's.
  [[nodiscard]] std::expected<Link, core::Error> Connect(
      const Endpoint& coordinator);

 private:
  // The build it is, which its hellos carry.
  Build build_ = ThisBuild();
  // The cluster token it proves it holds, and the coordinator must prove
  // it holds too; none for a cluster open to any machine.
  std::optional<ClusterToken> token_;
  // The longest it waits for the coordinator's welcome.
  std::chrono::milliseconds welcome_wait_ = kHandshakeTimeout;
};

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END
