// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to mjansson/mdns that works on the network. It opens the
// sockets that send and receive mDNS messages on the link, one per
// interface. include/umbra/base/bridge/mdns/records.h owns the messages, and
// what mDNS and DNS-SD are.
//
// mDNS runs on IPv4 multicast (RFC 6762, section 3). A machine joins the
// group 224.0.0.251 on an interface. Every message sent to the group on
// that link, port 5353, reaches every machine that joined the group there.
// A multicast datagram leaves by one interface. So a machine on several
// links has one socket per interface. Each socket joins the group on its
// interface, and sends by it. Loopback carries no multicast, so no socket
// opens on it.
//
// Port 5353 is shared. A machine that runs avahi-daemon already has a
// socket on it. So each socket here has these options:
//
// - SO_REUSEADDR and SO_REUSEPORT, set before it binds, so that the kernel
//   delivers each multicast datagram to every socket on the port;
// - IP_MULTICAST_ALL, cleared, so that the socket hears only the group on
//   its own interface, not the groups other sockets joined;
// - IP_MULTICAST_LOOP, so that the socket hears its own messages, as does
//   every other program of the machine, avahi-browse included;
// - an IP TTL of 255, which RFC 6762 (section 11) asks for, so that a
//   receiver can tell the messages come from its own link.
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762; the group and the port
//   (section 3), the IP TTL of 255 (section 11).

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
#include "umbra/base/quantity/network.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::mdns {

// A datagram received on port 5353.
struct Datagram {
  // The address that sent the datagram. For the machine's own messages, it
  // is the machine's own address.
  quantity::Ipv4Address source;
  // The UDP port the datagram came from. A responder sends from 5353. A
  // client that is not a responder sends its queries from another port.
  // RFC 6762 (section 6) asks a receiver to tell the two apart.
  quantity::Port source_port{};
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
  [[nodiscard]] quantity::Ipv4Address address() const { return address_; }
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
         quantity::Ipv4Address address);

  // The socket's file descriptor, or -1 once moved from or closed.
  int descriptor_;
  // The name of the socket's interface, such as "eth0".
  std::string interface_;
  // The interface's IPv4 address, the first the system lists for it. An A
  // record gives this address for this link.
  quantity::Ipv4Address address_;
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
    quantity::Ipv4Address address);

// Waits until a datagram arrives on any of `sockets`, `timeout` passes, or
// a signal interrupts the wait. Each socket's Receive then returns what it
// has. Fails with kUnavailable when the system fails to wait.
[[nodiscard]] std::expected<void, core::Error> WaitForDatagrams(
    std::span<const Socket> sockets, std::chrono::milliseconds timeout);

}  // namespace umbra::base::bridge::mdns

UMBRA_ASSUME_NONNULL_END
