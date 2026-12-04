// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The transport between machines: a coordinator's TcpListener and a
// render node's TcpDialer, over TCP on IPv4
// (docs/adr/0022-remote-devices-are-reached-over-tcp.md). The handshake and
// the two connections are in include/umbra/cluster/transport.h.
//
// The control connection sets TCP_NODELAY. Without it, Nagle's algorithm
// holds a small segment back while an earlier one is unacknowledged, so a
// small message could wait a round trip, or the peer's delayed
// acknowledgement, up to 40 ms on Linux, for nothing (RFC 896; RFC 9293,
// section 3.7.4). Each message is still written whole before it leaves: a
// connection holds its header back until its payload follows (MSG_MORE), so a
// small message leaves in one segment.
//
// The data connection's socket buffers are sized for the bandwidth of the
// link times its round trip, the bytes in flight that keep the link full: a
// sender may have at most a receive window of bytes unacknowledged, so a
// transfer through a window w over a round trip t runs at most at w/t
// (RFC 7323, section 1.1). kDataBufferBytes is that product for a link of
// 100 Gbit/s and a round trip of 500 µs, 6.25 MB. Linux grows a buffer by
// itself up to the last value of net.ipv4.tcp_rmem or tcp_wmem, but no
// longer once a program has set it, and caps a buffer a program sets at
// net.core.rmem_max or wmem_max. So a connection leaves a buffer to Linux
// when Linux grows it to kDataBufferBytes by itself, and sets it to that only
// when Linux would not and the cap allows it (tcp(7)). Linux takes the window
// scale a connection offers from those limits, not from the socket's buffer, so
// the coordinator may size the buffers of a connection it has accepted once its
// hello says it is the data connection.
//
// Both connections turn TCP keepalive on, as a backstop under the
// heartbeats of a distributed render (include/umbra/remote/liveness.h): a
// connection idle for 10 s is probed every 5 s, and fails after 3 probes
// unanswered, so a peer that vanished ends it within about 25 s, even
// while nobody reads it (tcp(7)). The heartbeats notice a silent peer
// sooner; keepalive notices a dead one whose connection nothing reads.
//
// Neither end checks who it talks to beyond the handshake's magic, version
// and build: a cluster runs on a network its machines trust.
//
// Sources: J. Nagle, "Congestion Control in IP/TCP Internetworks", RFC 896,
// IETF, 1984, https://www.rfc-editor.org/rfc/rfc896. W. Eddy (ed.),
// "Transmission Control Protocol (TCP)", RFC 9293, IETF, 2022,
// https://www.rfc-editor.org/rfc/rfc9293, section 3.7.4. D. Borman et al.,
// "TCP Extensions for High Performance", RFC 7323, IETF, 2014,
// https://www.rfc-editor.org/rfc/rfc7323, section 1.1. The Linux man-pages
// project, tcp(7), https://man7.org/linux/man-pages/man7/tcp.7.html, on
// tcp_rmem, tcp_wmem and SO_RCVBUF.

#ifndef UMBRA_CLUSTER_TCP_TRANSPORT_H_
#define UMBRA_CLUSTER_TCP_TRANSPORT_H_

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <vector>

#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// The bandwidth a data connection is sized for, in bytes per second: a
// link of 100 Gbit/s.
inline constexpr std::int64_t kDataLinkBytesPerSecond = 100'000'000'000 / 8;

// The round trip a data connection is sized for: a few switches of a render
// farm's network, under load.
inline constexpr std::chrono::microseconds kDataRoundTrip{500};

// The size, in bytes, of each socket buffer of a data connection: the
// bandwidth times the round trip, the bytes in flight that keep the link
// full, 6.25 MB.
inline constexpr int kDataBufferBytes = static_cast<int>(
    kDataLinkBytesPerSecond * kDataRoundTrip.count() / 1'000'000);

// The coordinator's side over TCP: a socket listening on one address, or
// every address, of the machine, that accepts the render nodes' connections and
// pairs each render node's two.
class TcpListener final : public Listener {
  // What only Open can make, so that only Open calls the constructor.
  struct Key {
    explicit Key() = default;
  };

 public:
  // Listens at `where`, speaking protocol `version`, and on the loopback
  // too, at the same port, when `where` is one address of the machine
  // other than the loopback's: a coordinator always accepts connections on
  // the loopback, from the render nodes of its own machine. A port of 0 has
  // the system choose one; port() says which. Fails with kUnavailable when
  // the address is not the machine's or the port is taken, on either.
  [[nodiscard]] static std::expected<std::unique_ptr<TcpListener>, core::Error>
  Open(const Endpoint& where, std::uint32_t version = kProtocolVersion);

  // The port it listens on, the one the system chose when Open was given 0;
  // render nodes connect to it.
  [[nodiscard]] std::uint16_t port() const { return port_; }

  // Takes over the listening `sockets`, each bound to `port`; see Open.
  TcpListener(Key key, std::vector<int> sockets, std::uint16_t port,
              std::uint32_t version);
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
  // A render node's control connection, welcomed, whose data connection has
  // not arrived yet.
  struct Pending {
    // The session id its welcome gave.
    std::uint32_t session = 0;
    // The render node's address and port.
    Endpoint peer;
    // The control connection, welcomed; it moves into the Link.
    std::unique_ptr<Connection> control;
    // When it was welcomed: it is dropped kHandshakeTimeout later.
    std::chrono::steady_clock::time_point welcomed;
  };

  // Accepts one connection on the listening socket `listening` and runs its
  // handshake: the render node's Link, once its data connection pairs with its
  // control connection; none otherwise, with a warning when the connection
  // is refused. Fails only when accept itself fails.
  [[nodiscard]] std::expected<std::optional<Link>, core::Error> AcceptOne(
      int listening);
  // The first listening socket with a connection waiting, waiting at most
  // `wait`; none when none has one by then. Fails when poll fails.
  [[nodiscard]] std::expected<std::optional<int>, core::Error> ReadyWithin(
      std::chrono::nanoseconds wait) const;
  // Runs the handshake of `connection`, accepted on `socket` from `peer`:
  // the render node's Link once it is whole, none while it waits for its data
  // connection. Fails when the connection is refused.
  [[nodiscard]] std::expected<std::optional<Link>, core::Error> Admit(
      std::unique_ptr<Connection> connection, int socket, const Endpoint& peer);
  // Welcomes a control connection from `peer`, with a new session id, and
  // holds it until its data connection arrives.
  [[nodiscard]] std::expected<void, core::Error> WelcomeControl(
      std::unique_ptr<Connection> control, const Endpoint& peer);
  // Welcomes the data connection of `session` from `peer` and pairs it with
  // its control connection, giving the render node's Link.
  [[nodiscard]] std::expected<Link, core::Error> WelcomeData(
      std::unique_ptr<Connection> data, std::uint32_t session,
      const Endpoint& peer);
  // Drops, with a warning, the control connections that have waited
  // kHandshakeTimeout for their data connection.
  void DropStale();

  // The listening sockets' descriptors, at `where` and maybe on the
  // loopback, closed by the destructor.
  std::vector<int> sockets_;
  // See port().
  std::uint16_t port_ = 0;
  // The protocol version it speaks, kProtocolVersion but in a check of the
  // refusal of another.
  std::uint32_t version_ = kProtocolVersion;
  // The build it is, which its welcomes carry and each hello is checked
  // against.
  Build build_ = ThisBuild();
  // The session id the next render node gets, from 1 up; 0 is no session.
  std::uint32_t next_session_ = 1;
  // The render nodes whose control connection is open and data connection is
  // not, in the order they came.
  std::vector<Pending> pending_;
};

// The render node's side over TCP: it holds nothing between connects, so one
// dialer may connect to a coordinator again after a Link closes.
class TcpDialer final : public Dialer {
 public:
  // A dialer that speaks protocol `version`, kProtocolVersion but in a
  // check of the refusal of another.
  explicit TcpDialer(std::uint32_t version = kProtocolVersion)
      : version_(version) {}

  // See Dialer. Each connection must connect within kHandshakeTimeout.
  [[nodiscard]] std::expected<Link, core::Error> Connect(
      const Endpoint& coordinator) override;

 private:
  // See the constructor.
  std::uint32_t version_ = kProtocolVersion;
  // The build it is, which its hellos carry.
  Build build_ = ThisBuild();
};

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CLUSTER_TCP_TRANSPORT_H_
