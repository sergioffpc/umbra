// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The mjansson/mdns bridge that works on the network. It opens one socket
// per interface with the library, and sets the options the shared port
// needs. include/umbra/base/bridge/mdns/socket.h explains why each option is
// set.
//
// How the sockets open:
//
// 1. List the interfaces with getifaddrs(3). Keep the first IPv4 address of
//    each interface that is up, has multicast and is not loopback. With an
//    interface asked for, keep only that interface, if it meets the same
//    conditions.
// 2. For each interface, create a UDP socket. Set SO_REUSEADDR and
//    SO_REUSEPORT, clear IP_MULTICAST_ALL, and check each result. The
//    library sets the first two as well, but does not check them. A socket
//    that cannot share the port must fail here, rather than bind alone.
// 3. Let the library join the group on the interface's address, send by
//    that address (IP_MULTICAST_IF), bind port 5353 of every address, and
//    make the socket non-blocking.
// 4. Raise the multicast TTL from the library's 1 to 255.
//
// The library sends each message to the group of the socket's family.
// recvfrom(2) receives each datagram, since the library hands what it
// receives only to its own parser. IsOwnAddress reads the same list of
// interfaces, every one of them.

#include "umbra/base/bridge/mdns/socket.h"

#include <asm-generic/socket.h>
#include <ifaddrs.h>
#include <mdns.h>
#include <net/if.h>  // IWYU pragma: keep, for IFF_UP and the other flags.
#include <netinet/in.h>
#include <sys/poll.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::mdns {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::identity::Ipv4Address;
using ::umbra::base::identity::Port;

// The IP TTL of every message sent (RFC 6762, section 11).
constexpr unsigned char kMulticastTtl = 255;

// The interface list of getifaddrs(3), which freeifaddrs frees.
using InterfaceList = core::HandleOwner<ifaddrs*, freeifaddrs>;

// An interface that a socket opens on.
struct Interface {
  // The interface's name, such as "eth0".
  std::string name;
  // The interface's first IPv4 address, with port 0.
  sockaddr_in address{};
};

// The kUnavailable error of a system call that set errno. The message says
// that `what` failed on `interface_name`.
Error SystemError(std::string_view what, std::string_view interface_name) {
  return {ErrorCode::kUnavailable,
          std::format("mdns: cannot {} on {}: {}", what, interface_name,
                      std::generic_category().message(errno))};
}

// The IPv4 address of `address`, an AF_INET socket address.
Ipv4Address AddressOf(const sockaddr_in& address) {
  return {
      .octets =
          std::bit_cast<std::array<std::uint8_t, 4>>(address.sin_addr.s_addr),
  };
}

// Whether `entry` is an IPv4 address of an interface that mDNS runs on: up,
// with multicast, and not loopback. With `wanted`, the interface must also
// have that name.
bool IsCandidate(const ifaddrs& entry, std::optional<std::string_view> wanted) {
  constexpr unsigned kNeeded = IFF_UP | IFF_MULTICAST;
  if (entry.ifa_addr == nullptr || entry.ifa_addr->sa_family != AF_INET ||
      (entry.ifa_flags & kNeeded) != kNeeded ||
      (entry.ifa_flags & IFF_LOOPBACK) != 0) {
    return false;
  }
  return !wanted.has_value() || std::string_view(entry.ifa_name) == *wanted;
}

// The interfaces to open sockets on, each once, in the system's order.
std::expected<std::vector<Interface>, Error> FindInterfaces(
    std::optional<std::string_view> wanted) {
  ifaddrs* UMBRA_NULLABLE head = nullptr;
  if (getifaddrs(&head) != 0) {
    return std::unexpected(SystemError("list the interfaces", "this machine"));
  }
  const InterfaceList list(head);
  std::vector<Interface> interfaces;
  for (const ifaddrs* UMBRA_NULLABLE entry = list.get(); entry != nullptr;
       entry = entry->ifa_next) {
    const bool seen = std::ranges::contains(
        interfaces, std::string_view(entry->ifa_name), &Interface::name);
    if (seen || !IsCandidate(*entry, wanted)) {
      continue;
    }
    // An AF_INET address is a sockaddr_in behind the generic sockaddr.
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): see above.
    const auto* const address =
        reinterpret_cast<const sockaddr_in*>(entry->ifa_addr);
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    interfaces.push_back({.name = entry->ifa_name, .address = *address});
  }
  if (interfaces.empty()) {
    return std::unexpected(
        Error(ErrorCode::kNotFound,
              wanted ? std::format("mdns: the interface {} is not up with IPv4 "
                                   "multicast, or does not exist",
                                   *wanted)
                     : std::string("mdns: no interface but loopback is up with "
                                   "IPv4 multicast")));
  }
  return interfaces;
}

// An integer socket option, and the value that a socket on the shared port
// needs.
struct Option {
  // The protocol level of the option, SOL_SOCKET or IPPROTO_IP.
  int level;
  // The option, such as SO_REUSEADDR.
  int name;
  // The value of the option: 1 turns a flag on, and 0 turns it off.
  int value;
  // What setting the option does, for an error message, such as "set
  // SO_REUSEADDR".
  std::string_view what;
};

// The options of a socket on the shared port, set before it binds.
constexpr std::array<Option, 3> kSharedPortOptions{
    {
        {
            .level = SOL_SOCKET,
            .name = SO_REUSEADDR,
            .value = 1,
            .what = "set SO_REUSEADDR",
        },
        {
            .level = SOL_SOCKET,
            .name = SO_REUSEPORT,
            .value = 1,
            .what = "set SO_REUSEPORT",
        },
        {
            .level = IPPROTO_IP,
            .name = IP_MULTICAST_ALL,
            .value = 0,
            .what = "clear IP_MULTICAST_ALL",
        },
    },
};

// Sets the options of kSharedPortOptions on `descriptor`.
std::expected<void, Error> ShareThePort(int descriptor,
                                        std::string_view interface_name) {
  for (const Option& option : kSharedPortOptions) {
    if (setsockopt(descriptor, option.level, option.name, &option.value,
                   sizeof(option.value)) != 0) {
      return std::unexpected(SystemError(option.what, interface_name));
    }
  }
  return {};
}

// Sets up `descriptor`, a new UDP socket, on `interface`.
std::expected<void, Error> SetUp(int descriptor, const Interface& interface) {
  if (auto shared = ShareThePort(descriptor, interface.name); !shared) {
    return shared;
  }
  sockaddr_in address = interface.address;
  address.sin_port = htons(MDNS_PORT);
  if (mdns_socket_setup_ipv4(descriptor, &address) != 0) {
    return std::unexpected(
        SystemError("join the mDNS group and bind port 5353", interface.name));
  }
  if (setsockopt(descriptor, IPPROTO_IP, IP_MULTICAST_TTL, &kMulticastTtl,
                 sizeof(kMulticastTtl)) != 0) {
    return std::unexpected(SystemError("set IP_MULTICAST_TTL", interface.name));
  }
  return {};
}

}  // namespace

std::expected<bool, Error> IsOwnAddress(Ipv4Address address) {
  ifaddrs* UMBRA_NULLABLE head = nullptr;
  if (getifaddrs(&head) != 0) {
    return std::unexpected(SystemError("list the interfaces", "this machine"));
  }
  const InterfaceList list(head);
  for (const ifaddrs* UMBRA_NULLABLE entry = list.get(); entry != nullptr;
       entry = entry->ifa_next) {
    if (entry->ifa_addr == nullptr || entry->ifa_addr->sa_family != AF_INET) {
      continue;
    }
    // An AF_INET address is a sockaddr_in behind the generic sockaddr.
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): see above.
    const auto* const own =
        reinterpret_cast<const sockaddr_in*>(entry->ifa_addr);
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    if (AddressOf(*own) == address) {
      return true;
    }
  }
  return false;
}

Socket::Socket(int descriptor, std::string interface_name, Ipv4Address address)
    : descriptor_(descriptor),
      interface_(std::move(interface_name)),
      address_(address) {}

Socket::Socket(Socket&& other) noexcept
    : descriptor_(std::exchange(other.descriptor_, -1)),
      interface_(std::move(other.interface_)),
      address_(other.address_) {}

Socket& Socket::operator=(Socket&& other) noexcept {
  if (this != &other) {
    Close();
    descriptor_ = std::exchange(other.descriptor_, -1);
    interface_ = std::move(other.interface_);
    address_ = other.address_;
  }
  return *this;
}

Socket::~Socket() { Close(); }

void Socket::Close() {
  if (descriptor_ >= 0) {
    mdns_socket_close(std::exchange(descriptor_, -1));
  }
}

std::expected<void, Error> Socket::Send(
    std::span<const std::byte> message) const {
  if (message.size() > kMaxMessageSize) {
    return std::unexpected(
        Error(ErrorCode::kOutOfRange,
              std::format("mdns: a message of {} bytes is longer than {}",
                          message.size(), kMaxMessageSize)));
  }
  // When a signal interrupts the send before it sends anything, the loop
  // sends again (CONTRIBUTING.md, "Interrupted system calls").
  while (mdns_multicast_send(descriptor_, message.data(), message.size()) !=
         0) {
    if (errno != EINTR) {
      return std::unexpected(SystemError("send", interface_));
    }
  }
  return {};
}

std::expected<std::optional<Datagram>, Error> Socket::Receive() const {
  std::vector<std::byte> bytes(kMaxMessageSize);
  sockaddr_in source{};
  socklen_t source_size = sizeof(source);
  // The call takes the generic sockaddr. An AF_INET socket fills it as a
  // sockaddr_in.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): see above.
  auto* const generic_source = reinterpret_cast<sockaddr*>(&source);
  const auto received = recvfrom(descriptor_, bytes.data(), bytes.size(), 0,
                                 generic_source, &source_size);
  if (received < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
      return std::nullopt;
    }
    return std::unexpected(SystemError("receive", interface_));
  }
  bytes.resize(static_cast<std::size_t>(received));
  return Datagram{
      .source = AddressOf(source),
      .source_port = Port{ntohs(source.sin_port)},
      .bytes = std::move(bytes),
  };
}

std::expected<std::vector<Socket>, Error> OpenSockets(
    std::optional<std::string_view> interface_name) {
  auto interfaces = FindInterfaces(interface_name);
  if (!interfaces) {
    return std::unexpected(std::move(interfaces).error());
  }
  std::vector<Socket> sockets;
  for (const Interface& interface : *interfaces) {
    const int descriptor =
        socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
    if (descriptor < 0) {
      return std::unexpected(
          SystemError("create a UDP socket", interface.name));
    }
    // The Socket owns the descriptor at once, so a failed setup closes it.
    Socket owned(descriptor, interface.name, AddressOf(interface.address));
    if (auto set_up = SetUp(descriptor, interface); !set_up) {
      return std::unexpected(std::move(set_up).error());
    }
    sockets.push_back(std::move(owned));
  }
  return sockets;
}

std::expected<void, Error> WaitForDatagrams(std::span<const Socket> sockets,
                                            std::chrono::milliseconds timeout) {
  std::vector<pollfd> descriptors;
  descriptors.reserve(sockets.size());
  for (const Socket& socket : sockets) {
    descriptors.push_back({
        .fd = socket.descriptor(),
        .events = POLLIN,
        .revents = 0,
    });
  }
  if (poll(descriptors.data(), static_cast<nfds_t>(descriptors.size()),
           static_cast<int>(timeout.count())) < 0 &&
      errno != EINTR) {
    return std::unexpected(
        SystemError("wait for a datagram", "the mDNS sockets"));
  }
  return {};
}

}  // namespace umbra::base::bridge::mdns

UMBRA_ASSUME_NONNULL_END
