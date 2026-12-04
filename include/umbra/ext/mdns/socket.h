// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to mjansson/mdns, the half on the network: the sockets that
// send and receive mDNS messages on the link, one per interface. The
// messages themselves, and what mDNS and DNS-SD are, are in
// include/umbra/ext/mdns/records.h.
//
// mDNS runs on IPv4 multicast: a machine joins the group 224.0.0.251 on an
// interface, and every message sent to the group on that link, port 5353,
// reaches every machine that joined it there (RFC 6762, section 3). A
// multicast datagram leaves by one interface, so a machine on several links
// has one socket per interface, each joined to the group on its interface
// and sending by it. Loopback carries no multicast, and is left out.
//
// Port 5353 is shared. A machine that runs avahi-daemon has a socket on it
// already, so every socket here sets SO_REUSEADDR and SO_REUSEPORT before it
// binds, and the kernel delivers each multicast datagram to every socket on
// the port. Each socket also clears IP_MULTICAST_ALL, so it hears only the
// group on its own interface and not every group any socket of the machine
// joined: a socket restricted to one interface stays restricted. A socket
// hears its own messages too (IP_MULTICAST_LOOP), as does every other
// program of the machine, avahi-browse included. Messages leave with an IP
// TTL of 255, which RFC 6762 (section 11) asks for, so a receiver can tell
// they come from its own link.
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762; the group and the port
//   (section 3), the IP TTL of 255 (section 11).

#ifndef UMBRA_EXT_MDNS_SOCKET_H_
#define UMBRA_EXT_MDNS_SOCKET_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/ext/mdns/records.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::mdns {

// A datagram received on port 5353.
struct Datagram {
  // The address that sent it, which is the machine's own for its own
  // messages.
  Ipv4Address source;
  // The UDP port it was sent from: 5353 for a message of a responder, which
  // RFC 6762 (section 6) asks a receiver to tell from the queries of a
  // client that is not one, on another port.
  std::uint16_t source_port = 0;
  // Its UDP payload, at most kMaxMessageSize bytes: an mDNS message for
  // Decode, or any bytes a peer sent.
  std::vector<std::byte> bytes;
};

// A UDP socket on port 5353, joined to the mDNS group on one interface,
// which it sends by; closed when destroyed. It never blocks: Receive returns
// what has arrived, and WaitForDatagrams waits.
class UMBRA_OWNER Socket {
 public:
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  // Takes `other`'s socket, leaving it closed.
  Socket(Socket&& other) noexcept;
  // Closes its own socket and takes `other`'s, leaving it closed.
  Socket& operator=(Socket&& other) noexcept;
  // Closes the socket.
  ~Socket();

  // See interface_.
  [[nodiscard]] std::string_view interface_name() const UMBRA_LIFETIMEBOUND {
    return interface_;
  }
  // See address_.
  [[nodiscard]] Ipv4Address address() const { return address_; }
  // See descriptor_. For poll(2) alongside other descriptors; it stays
  // owned by the socket.
  [[nodiscard]] int descriptor() const { return descriptor_; }

  // Sends `message` to the mDNS group by the socket's interface. Fails
  // with kUnavailable when the system refuses it, kOutOfRange when it is
  // longer than kMaxMessageSize.
  [[nodiscard]] std::expected<void, core::Error> Send(
      std::span<const std::byte> message) const;

  // The next datagram that has arrived, or nullopt when none has. Fails
  // with kUnavailable when the system fails to receive.
  [[nodiscard]] std::expected<std::optional<Datagram>, core::Error> Receive()
      const;

 private:
  friend std::expected<std::vector<Socket>, core::Error> OpenSockets(
      std::optional<std::string_view> interface_name);

  // Closes the socket, if it owns one, and owns none.
  void Close();

  // Owns `descriptor`, a socket set up on `interface_name` at `address`.
  Socket(int descriptor, std::string interface_name, Ipv4Address address);

  // The socket's file descriptor; -1 once moved from.
  int descriptor_;
  // The name of its interface, "eth0".
  std::string interface_;
  // The interface's IPv4 address, the first the system lists for it: the
  // address an A record gives for this link.
  Ipv4Address address_;
};

// One socket per interface that is up, has multicast and an IPv4 address
// and is not loopback, or, with `interface_name`, one on that interface
// alone. Fails with kNotFound when there is no such interface, naming it
// when it was given, and with kUnavailable when the system refuses a
// socket.
[[nodiscard]] std::expected<std::vector<Socket>, core::Error> OpenSockets(
    std::optional<std::string_view> interface_name);

// Whether `address` is one of this machine's, on any interface, the
// loopback's included: a coordinator found there runs on this machine.
// Fails with kUnavailable when the system cannot list the interfaces.
[[nodiscard]] std::expected<bool, core::Error> IsOwnAddress(
    Ipv4Address address);

// Waits until a datagram has arrived on any of `sockets`, or `timeout` has
// passed, or a signal interrupted the wait; then each socket's Receive
// returns what it has. Fails with kUnavailable when the system fails to
// wait.
[[nodiscard]] std::expected<void, core::Error> WaitForDatagrams(
    std::span<const Socket> sockets, std::chrono::milliseconds timeout);

}  // namespace umbra::ext::mdns

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_MDNS_SOCKET_H_
