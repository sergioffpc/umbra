// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A network link played in the process: a relay on the loopback that carries
// a TCP connection's bytes at a chosen rate, and late by a chosen round trip.
// A benchmark puts it between a render node and its coordinator node, to see
// how the connection behaves on a slower link than the loopback.
//
// The problem. On the loopback, the bytes of a connection go from one socket
// to the other as fast as memory copies them, and at once. A real link carries
// a fixed number of bits per second, such as 1 Gbit/s, and each byte takes some
// time to cross it. A message written behind many bytes then waits for those
// bytes to cross first. Linux can slow a network interface down (tc and its
// netem discipline), but that needs the right to change the network, which a
// container rarely has.
//
// The solution. The relay listens on the loopback. The render node connects to
// it, and the relay connects to the coordinator node. In each direction, one
// thread reads the bytes from one side, and another writes them to the other
// side:
//
//   render node ──▶ relay ──▶ coordinator node
//                ◀──      ◀──
//
//   in each direction:
//
//   socket ─▶ queue ─▶ reader ─▶ delay line ─▶ writer ─▶ socket
//            (kQueue)  (rate)    (round trip / 2)
//
// - The reader takes the bytes at the link's rate, no faster. It keeps a
//   budget of bytes that grows with time, at the rate, and spends it on what
//   it reads. The budget holds at most a millisecond of the link, kBurst at
//   least, so an idle link does not save up a long burst.
// - Each byte then waits half the round trip in the delay line, the time to
//   cross the link one way. The writer writes it once that time has passed.
// - The bytes that the reader has not taken yet wait in its socket's receive
//   buffer, sized to kQueue. That buffer is the queue of the switch in front
//   of the link. Once it is full, the sender's own socket buffer fills, as it
//   does in front of a real link.
//
// What it leaves out. A real link loses packets when its queue overflows, and
// TCP then slows down. The relay loses nothing, and the sender's TCP sees the
// loopback's round trip, not the link's, so it never slows down for the link.
// The rate counts the bytes that umbra writes, without the headers of TCP and
// IP, which take a few percent of a real link. And a byte held in the delay
// line has left the sender's buffer, where on a real link it would still be
// there until it is acknowledged. So the bytes waiting in front of a message
// are about the same, but the relay counts some of them twice: once in the
// sender's buffer, once in the delay line. A delay that it measures is thus
// high by about half a round trip at most.

#pragma once

#include <chrono>
#include <expected>
#include <memory>
#include <thread>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/byte_rate.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

// The link that a LinkEmulator plays, the same in both directions.
struct LinkShape {
  // The bytes per second that it carries.
  base::quantity::BytesPerSecond rate;
  // The time a byte takes to cross it and an answer to come back, on an idle
  // link.
  std::chrono::microseconds round_trip;
};

// A relay on the loopback that carries one TCP connection over a played link.
// The file's description says how.
class LinkEmulator {
  // A value that only Open can make, so that only Open calls the
  // constructor.
  struct Key {
    explicit Key() = default;
  };

 public:
  // The queue in front of the link: the bytes that wait for it once the
  // link is busy.
  static constexpr base::quantity::Bytes kQueue = 256U * base::quantity::kKiB;
  // The smallest burst the link lets through at once.
  static constexpr base::quantity::Bytes kBurst = 16U * base::quantity::kKiB;

  // Listens on a free port of the loopback, and relays the first connection
  // that comes to `target`, a port of the loopback, over a link of `shape`.
  // Fails when the system refuses a socket.
  [[nodiscard]] static std::expected<std::unique_ptr<LinkEmulator>,
                                     base::core::Error>
  Open(base::identity::Port target, LinkShape shape);

  // Takes over `listening`, a socket that listens at `port`. See Open.
  LinkEmulator(Key key, int listening, base::identity::Port port,
               base::identity::Port target, LinkShape shape);
  LinkEmulator(const LinkEmulator&) = delete;
  LinkEmulator& operator=(const LinkEmulator&) = delete;
  LinkEmulator(LinkEmulator&&) = delete;
  LinkEmulator& operator=(LinkEmulator&&) = delete;
  // Ends the relay: closes both sides of the connection relayed, and
  // drops the bytes still on the link.
  ~LinkEmulator();

  // The port that the relay listens at: the one to connect to.
  [[nodiscard]] base::identity::Port port() const { return port_; }

 private:
  // Accepts one connection, connects it to the target, and relays it until
  // `stop` is requested.
  void Serve(const std::stop_token& stop) const;

  // See the constructor.
  int listening_;
  base::identity::Port port_;
  base::identity::Port target_;
  LinkShape shape_;
  // The thread of Serve. It is the last member, so it starts once the rest
  // is made.
  std::jthread serving_;
};

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
