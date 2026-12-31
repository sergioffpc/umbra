// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to mjansson/mdns that works on the network. It opens the sockets
// through which umbra sends and hears mDNS messages, one per network interface.
// include/umbra/base/bridge/mdns/records.h explains the messages, and what mDNS
// is.
//
// One socket per interface. A machine may have several network interfaces, such
// as a cable and a wireless card, each on a network of its own. A message to
// the mDNS group leaves by one interface only. So a machine opens one socket on
// each of them. The socket joins the group there, to hear its messages, and
// sends by that interface:
//
//                 ┌── socket on eth0  ◀──▶ group on the network of eth0
//   this machine ─┤
//                 └── socket on wlan0 ◀──▶ group on the network of wlan0
//
// The loopback interface, through which a machine talks to itself, carries no
// multicast, so no socket opens on it.
//
// Sharing the port. All mDNS messages go to port 5353, and normally one program
// alone may use a port. But other programs of the machine speak mDNS too, such
// as avahi-daemon. So the port has to be shared, and each socket has these
// options:
//
// - SO_REUSEADDR and SO_REUSEPORT let several sockets use the port. They are
//   set before the socket takes it. The system then delivers each message of
//   the group to every one of them.
// - IP_MULTICAST_ALL is cleared, so that the socket hears only the group on its
//   own interface. Otherwise it would hear the groups that other sockets joined
//   too.
// - IP_MULTICAST_LOOP is set, so that the messages that this machine sends also
//   reach the machine's own sockets. Another program of the machine, such as
//   avahi-browse, then hears umbra.
// - The IP TTL is 255, as RFC 6762 (section 11) asks. Each router that passes a
//   message on lowers this number by one. So a message that arrives with 255
//   has crossed no router, and comes from the receiver's own network. This TTL
//   is not the one of a DNS record.
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762; the group and the port (section 3),
//   the IP TTL of 255 (section 11).

#pragma once

#include <chrono>
#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::mdns {

// A datagram received on port 5353.
struct Datagram {
  // The address that sent the datagram. For the machine's own messages, it
  // is the machine's own address.
  identity::Ipv4Address source;
  // The UDP port the datagram came from. A responder sends from 5353. A
  // client that is not a responder sends its queries from another port.
  // RFC 6762 (section 6) asks a receiver to tell the two apart.
  identity::Port source_port{};
  // The UDP payload, at most kMaxMessageSize bytes: an mDNS message for
  // Decode, or any bytes a peer sent. A longer datagram arrives cut to that
  // size.
  std::vector<std::byte> bytes;
};

// A UDP socket on port 5353, joined to the mDNS group on one interface,
// which it sends by. The socket closes when destroyed. It never blocks:
// Receive returns what has arrived, and WaitForDatagrams waits.
class UMBRA_OWNER Socket {
 public:
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  // Takes `other`'s socket, and leaves `other` closed.
  Socket(Socket&& other) noexcept;
  // Closes its own socket, takes `other`'s, and leaves `other` closed.
  Socket& operator=(Socket&& other) noexcept;
  // Closes the socket.
  ~Socket();

  // See interface_.
  [[nodiscard]] std::string_view interface_name() const UMBRA_LIFETIMEBOUND {
    return interface_;
  }
  // See address_.
  [[nodiscard]] identity::Ipv4Address address() const { return address_; }
  // See descriptor_. Lets poll(2) wait on the socket alongside other
  // descriptors. The socket keeps owning the descriptor.
  [[nodiscard]] int descriptor() const { return descriptor_; }

  // Sends `message` to the mDNS group by the socket's interface. Fails with
  // kOutOfRange when `message` is longer than kMaxMessageSize. Fails with
  // kUnavailable when the system refuses to send it.
  [[nodiscard]] std::expected<void, core::Error> Send(
      std::span<const std::byte> message) const;

  // Returns the next datagram that has arrived. Returns nullopt when none
  // has, or when a signal interrupts the call. Fails with kUnavailable when
  // the system fails to receive.
  [[nodiscard]] std::expected<std::optional<Datagram>, core::Error> Receive()
      const;

 private:
  friend std::expected<std::vector<Socket>, core::Error> OpenSockets(
      std::optional<std::string_view> interface_name);

  // Closes the socket, if it owns one. The socket then owns none.
  void Close();

  // Takes ownership of `descriptor`, a socket set up on `interface_name` at
  // `address`.
  Socket(int descriptor, std::string interface_name,
         identity::Ipv4Address address);

  // The socket's file descriptor, or -1 once moved from or closed.
  int descriptor_;
  // The name of the socket's interface, such as "eth0".
  std::string interface_;
  // The interface's IPv4 address, the first the system lists for it. An A
  // record gives this address for this link.
  identity::Ipv4Address address_;
};

// Opens one socket per interface that is up, has multicast and an IPv4
// address, and is not loopback. With `interface_name`, opens one socket on
// that interface alone. Fails with kNotFound when no interface qualifies,
// and names `interface_name` when given. Fails with kUnavailable when the
// system refuses a socket.
[[nodiscard]] std::expected<std::vector<Socket>, core::Error> OpenSockets(
    std::optional<std::string_view> interface_name);

// Whether `address` belongs to this machine, on any interface, loopback
// included. A coordinator node found at such an address runs on this machine.
// Fails with kUnavailable when the system cannot list the interfaces.
[[nodiscard]] std::expected<bool, core::Error> IsOwnAddress(
    identity::Ipv4Address address);

// Waits until a datagram arrives on any of `sockets`, `timeout` passes, or
// a signal interrupts the wait. Each socket's Receive then returns what it
// has. Fails with kUnavailable when the system fails to wait.
[[nodiscard]] std::expected<void, core::Error> WaitForDatagrams(
    std::span<const Socket> sockets, std::chrono::milliseconds timeout);

}  // namespace umbra::base::bridge::mdns

UMBRA_ASSUME_NONNULL_END
