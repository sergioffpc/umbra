// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a TcpConnection moves bytes over its socket, and how a socket gets
// the options of its role.
//
// Every socket is nonblocking from its creation, so a call never waits in
// the kernel where a deadline cannot reach it; a wait is always a poll.
//
// WriteSome: send what the socket's buffer takes. When it is full, poll
// until it has room, as long as it takes, then send again: a Close in
// another thread shuts the socket down, which ends the poll, and the next
// send fails.
// MSG_NOSIGNAL turns a peer that closed into an error rather than a
// SIGPIPE, which would end umbra.
//
// ReadSome:
// 1. Take what the socket holds, so that a large message streams in
//    without a poll per read.
// 2. Only when it holds nothing, poll for at most the wait, then take what
//    arrived. A read of 0 bytes is the end of the stream.
//
// The connection's buffers, each in turn:
// 1. Read the kernel's limits: how far Linux grows the buffer by itself,
//    the last value of net.ipv4.tcp_wmem or tcp_rmem, and how large a
//    program may set it, net.core.wmem_max or rmem_max.
// 2. When Linux grows it to kBufferBytes by itself, leave it: a buffer
//    a program sets no longer grows, so setting it could only cap it.
// 3. Otherwise set it to kBufferBytes when the program's limit allows
//    it, and leave it to Linux when not, or when a limit cannot be read.
// 4. Log the sizes the socket ends with.
//
// The link's state reads the socket's TCP_INFO, and the same limits again:
// the ceiling of a connection's buffer is kBufferBytes when step 3
// sets it, and else as far as Linux grows it by itself. Below
// kBufferBytes, the kernel caps what umbra wants.

#include "tcp_connection.h"

#include <asm-generic/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/tcp_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::cluster {
namespace {

using core::Error;
using core::ErrorCode;

// The connections a listening socket queues before it accepts them: a
// cluster's render nodes may all connect at once.
constexpr int kBacklog = 128;

// The value of a socket option that is on.
constexpr int kOn = 1;

// A poll that waits as long as it takes.
constexpr int kForever = -1;

// TCP keepalive, the backstop under the heartbeats
// (include/umbra/cluster/tcp_transport.h): the seconds a connection is
// idle before its first probe, the seconds between probes, and the probes
// unanswered before the connection fails.
constexpr int kKeepIdleSeconds = 10;
constexpr int kKeepIntervalSeconds = 5;
constexpr int kKeepProbes = 3;

// Sets option `name` of `level` on `socket` to `value`.
std::expected<void, Error> SetOption(int socket, int level, int name,
                                     int value) {
  if (setsockopt(socket, level, name, &value, sizeof(value)) != 0) {
    return std::unexpected(SocketError("setsockopt", errno));
  }
  return {};
}

// Turns TCP keepalive on for `socket`, with its timings.
std::expected<void, Error> KeepAlive(int socket) {
  return SetOption(socket, SOL_SOCKET, SO_KEEPALIVE, kOn)
      .and_then([socket] {
        return SetOption(socket, IPPROTO_TCP, TCP_KEEPIDLE, kKeepIdleSeconds);
      })
      .and_then([socket] {
        return SetOption(socket, IPPROTO_TCP, TCP_KEEPINTVL,
                         kKeepIntervalSeconds);
      })
      .and_then([socket] {
        return SetOption(socket, IPPROTO_TCP, TCP_KEEPCNT, kKeepProbes);
      });
}

// `endpoint` as the socket calls take it.
sockaddr_in ToSockaddr(const Endpoint& endpoint) {
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(endpoint.port);
  // The bytes in the order written are the address in network byte order.
  address.sin_addr.s_addr = std::bit_cast<in_addr_t>(endpoint.address);
  return address;
}

// The milliseconds poll waits for `wait`, rounded up, so that a wait of
// less than a millisecond still waits.
int PollMilliseconds(std::chrono::nanoseconds wait) {
  const auto milliseconds =
      std::chrono::ceil<std::chrono::milliseconds>(wait).count();
  return static_cast<int>(std::clamp<std::int64_t>(
      milliseconds, 0, std::numeric_limits<int>::max()));
}

// Waits at most `milliseconds`, or forever for kForever, for `events` on
// `socket`: whether something happened to it, its events or an error or
// hang-up, or the errno of the failure. Interrupted waits are retried for
// the whole time, so a signal may lengthen one.
std::expected<bool, int> HasEventWithin(int socket,
                                        decltype(pollfd::events) events,
                                        int milliseconds) {
  pollfd ready{.fd = socket, .events = events, .revents = 0};
  for (;;) {
    const int count = poll(&ready, 1, milliseconds);
    if (count >= 0) {
      return count > 0;
    }
    if (errno != EINTR) {
      return std::unexpected(errno);
    }
  }
}

// The kernel's limits on one of a socket's buffers, in bytes, from
// /proc/sys/net.
struct BufferLimits {
  // The largest a program may set it to: net.core.wmem_max or rmem_max.
  std::int64_t settable = 0;
  // The largest Linux grows it to by itself: the last of net.ipv4.tcp_wmem's
  // or tcp_rmem's three values.
  std::int64_t grown = 0;
};

// The last of the integers in /proc/sys/net/<path>; none when it cannot be
// read, as in a sandbox without /proc/sys.
std::optional<std::int64_t> LastValue(std::string_view path) {
  std::ifstream file(std::format("/proc/sys/net/{}", path));
  std::optional<std::int64_t> last;
  for (std::int64_t value = 0; file >> value;) {
    last = value;
  }
  return last;
}

// The limits of the send buffer, for `settable` "core/wmem_max" and `grown`
// "ipv4/tcp_wmem", or of the receive buffer; none when either is unreadable.
std::optional<BufferLimits> ReadLimits(std::string_view settable,
                                       std::string_view grown) {
  const auto most = LastValue(settable);
  const auto tuned = LastValue(grown);
  if (!most.has_value() || !tuned.has_value()) {
    return std::nullopt;
  }
  return BufferLimits{.settable = *most, .grown = *tuned};
}

// Whether a connection sets a buffer under `limits` itself: Linux
// would not grow it to kBufferBytes by itself, and lets a program set
// it that large.
bool IsSetByUmbra(const BufferLimits& limits) {
  return limits.grown < kBufferBytes && limits.settable >= kBufferBytes;
}

// The largest a connection's buffer grows under `limits`: what umbra
// sets it to, or else as far as Linux grows it by itself; none when the
// limits cannot be read.
std::optional<std::uint64_t> Ceiling(std::optional<BufferLimits> limits) {
  if (!limits.has_value()) {
    return std::nullopt;
  }
  const std::int64_t ceiling =
      IsSetByUmbra(*limits) ? kBufferBytes : limits->grown;
  return ceiling < 0 ? 0 : static_cast<std::uint64_t>(ceiling);
}

// Sets the buffer `option` (SO_SNDBUF or SO_RCVBUF) of `socket` to
// kBufferBytes when Linux would not grow it that far by itself and lets
// a program set it that large; see the file's description.
std::expected<void, Error> SizeBuffer(int socket, int option,
                                      std::optional<BufferLimits> limits) {
  if (!limits.has_value() || !IsSetByUmbra(*limits)) {
    return {};
  }
  if (setsockopt(socket, SOL_SOCKET, option, &kBufferBytes,
                 sizeof(kBufferBytes)) != 0) {
    return std::unexpected(SocketError("setsockopt", errno));
  }
  return {};
}

// The size `socket` reports for its buffer `option`, which Linux doubles
// for its bookkeeping; 0 when it cannot be read.
int BufferSize(int socket, int option) {
  int size = 0;
  socklen_t length = sizeof(size);
  if (getsockopt(socket, SOL_SOCKET, option, &size, &length) != 0) {
    return 0;
  }
  return size;
}

// Sizes the connection's buffers; see the file's description.
std::expected<void, Error> SizeBuffers(int socket) {
  if (auto sized = SizeBuffer(socket, SO_SNDBUF,
                              ReadLimits("core/wmem_max", "ipv4/tcp_wmem"));
      !sized.has_value()) {
    return sized;
  }
  if (auto sized = SizeBuffer(socket, SO_RCVBUF,
                              ReadLimits("core/rmem_max", "ipv4/tcp_rmem"));
      !sized.has_value()) {
    return sized;
  }
  UMBRA_LOG_DEBUG(kCluster,
                  "connection buffers: {} bytes to send, {} to "
                  "receive, as the kernel reports them, its bookkeeping "
                  "included",
                  BufferSize(socket, SO_SNDBUF), BufferSize(socket, SO_RCVBUF));
  return {};
}

// The errno of a connect of `socket` that is in progress, once it ends
// within `timeout`: 0 when it connected.
int AwaitConnect(int socket, std::chrono::milliseconds timeout) {
  const auto ready = HasEventWithin(socket, POLLOUT, PollMilliseconds(timeout));
  if (!ready.has_value()) {
    return ready.error();
  }
  if (!*ready) {
    return ETIMEDOUT;
  }
  int error = 0;
  socklen_t length = sizeof(error);
  if (getsockopt(socket, SOL_SOCKET, SO_ERROR, &error, &length) != 0) {
    return errno;
  }
  return error;
}

// Whether a socket call that failed with `error` found its peer gone: nothing
// listens at its address (ECONNREFUSED), or it closed or reset the connection,
// which the first call after the reset reads as ECONNRESET and a later send as
// EPIPE. A send that this end's own Shut interrupts reads EPIPE too (send(2)).
bool IsPeerGone(int error) {
  return error == ECONNREFUSED || error == ECONNRESET || error == EPIPE;
}

}  // namespace

Error SocketError(std::string_view what, int error) {
  return {IsPeerGone(error) ? ErrorCode::kPeerGone : ErrorCode::kUnavailable,
          std::format("{}: {}", what, std::generic_category().message(error))};
}

std::expected<int, Error> OpenSocket() {
  const int socket =
      ::socket(AF_INET,
               static_cast<int>(static_cast<unsigned int>(SOCK_STREAM) |
                                static_cast<unsigned int>(SOCK_NONBLOCK) |
                                static_cast<unsigned int>(SOCK_CLOEXEC)),
               0);
  if (socket < 0) {
    return std::unexpected(SocketError("socket", errno));
  }
  return socket;
}

std::expected<std::uint16_t, Error> Listen(int socket, const Endpoint& where) {
  // A coordinator started again at once takes its port back, while the
  // connections of the last one wait out TIME_WAIT.
  if (setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &kOn, sizeof(kOn)) != 0) {
    return std::unexpected(SocketError("setsockopt", errno));
  }
  sockaddr_in address = ToSockaddr(where);
  socklen_t length = sizeof(address);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the sockets
  // API takes every address family's address as a sockaddr.
  if (bind(socket, reinterpret_cast<const sockaddr*>(&address), length) != 0) {
    return std::unexpected(
        SocketError(std::format("bind to {}", FormatEndpoint(where)), errno));
  }
  if (listen(socket, kBacklog) != 0) {
    return std::unexpected(SocketError("listen", errno));
  }
  if (getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length) !=
      0) {
    return std::unexpected(SocketError("getsockname", errno));
  }
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  return ntohs(address.sin_port);
}

std::expected<bool, Error> IsReadableWithin(int socket,
                                            std::chrono::nanoseconds wait) {
  const auto ready = HasEventWithin(socket, POLLIN, PollMilliseconds(wait));
  if (!ready.has_value()) {
    return std::unexpected(SocketError("poll", ready.error()));
  }
  return *ready;
}

std::expected<std::optional<int>, Error> FirstReadableWithin(
    std::span<const int> sockets, std::chrono::nanoseconds wait) {
  std::vector<pollfd> ready;
  ready.reserve(sockets.size());
  for (const int socket : sockets) {
    ready.push_back({.fd = socket, .events = POLLIN, .revents = 0});
  }
  for (;;) {
    const int count = poll(ready.data(), ready.size(), PollMilliseconds(wait));
    if (count > 0) {
      break;
    }
    if (count == 0) {
      return std::nullopt;
    }
    if (errno != EINTR) {
      return std::unexpected(SocketError("poll", errno));
    }
  }
  const auto first = std::ranges::find_if(
      ready, [](const pollfd& socket) { return socket.revents != 0; });
  return first == ready.end() ? std::nullopt : std::optional(first->fd);
}

std::expected<void, Error> ConnectWithin(int socket, const Endpoint& endpoint,
                                         std::chrono::milliseconds timeout) {
  const sockaddr_in address = ToSockaddr(endpoint);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the sockets
  // API takes every address family's address as a sockaddr.
  const int connected = connect(
      socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (connected == 0) {
    return {};
  }
  const int error =
      errno == EINPROGRESS ? AwaitConnect(socket, timeout) : errno;
  if (error != 0) {
    return std::unexpected(SocketError("connect", error));
  }
  return {};
}

std::expected<void, Error> SetLinkOptions(int socket) {
  if (auto kept = KeepAlive(socket); !kept.has_value()) {
    return kept;
  }
  if (auto set = SetOption(socket, IPPROTO_TCP, TCP_NODELAY, kOn);
      !set.has_value()) {
    return set;
  }
  return SizeBuffers(socket);
}

std::expected<Endpoint, Error> PeerOf(int socket) {
  sockaddr_in address{};
  socklen_t length = sizeof(address);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the sockets
  // API takes every address family's address as a sockaddr.
  const int named =
      getpeername(socket, reinterpret_cast<sockaddr*>(&address), &length);
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (named != 0) {
    return std::unexpected(SocketError("getpeername", errno));
  }
  return Endpoint{
      .address =
          std::bit_cast<std::array<std::uint8_t, 4>>(address.sin_addr.s_addr),
      .port = ntohs(address.sin_port),
  };
}

TcpConnection::~TcpConnection() { close(socket_); }

std::optional<LinkFigures> TcpConnection::link() const {
  tcp_info info{};
  socklen_t length = sizeof(info);
  if (getsockopt(socket_, IPPROTO_TCP, TCP_INFO, &info, &length) != 0) {
    return std::nullopt;
  }
  return LinkFigures{
      .segments_sent = info.tcpi_segs_out,
      .segments_retransmitted = info.tcpi_total_retrans,
      .round_trip = std::chrono::microseconds(info.tcpi_rtt),
      .send_buffer_ceiling =
          Ceiling(ReadLimits("core/wmem_max", "ipv4/tcp_wmem")),
      .receive_buffer_ceiling =
          Ceiling(ReadLimits("core/rmem_max", "ipv4/tcp_rmem")),
  };
}

int TcpConnection::SendFlags(Flush flush) {
  auto flags = static_cast<unsigned int>(MSG_NOSIGNAL) |
               static_cast<unsigned int>(MSG_DONTWAIT);
  if (flush == Flush::kMore) {
    flags |= static_cast<unsigned int>(MSG_MORE);
  }
  return static_cast<int>(flags);
}

std::expected<std::size_t, Error> TcpConnection::WriteSome(
    std::span<const std::byte> bytes, Flush flush) {
  const int flags = SendFlags(flush);
  for (;;) {
    const auto sent = send(socket_, bytes.data(), bytes.size(), flags);
    if (sent > 0) {
      return static_cast<std::size_t>(sent);
    }
    if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
      return std::unexpected(SocketError("send", errno));
    }
    if (const auto room = HasEventWithin(socket_, POLLOUT, kForever);
        !room.has_value()) {
      return std::unexpected(SocketError("poll", room.error()));
    }
  }
}

std::expected<Connection::Chunk, Error> TcpConnection::ReadSome(
    std::span<std::byte> into, std::chrono::nanoseconds wait) {
  const auto read = Take(into);
  if (!read.has_value() || read->stream != Stream::kQuiet) {
    return read;
  }
  const auto ready = IsReadableWithin(socket_, wait);
  if (!ready.has_value()) {
    return std::unexpected(ready.error());
  }
  if (!*ready) {
    return Chunk{.stream = Stream::kQuiet, .bytes = 0};
  }
  return Take(into);
}

std::expected<Connection::Chunk, Error> TcpConnection::Take(
    std::span<std::byte> into) const {
  for (;;) {
    const auto read = recv(socket_, into.data(), into.size(), MSG_DONTWAIT);
    if (read > 0) {
      return Chunk{
          .stream = Stream::kBytes,
          .bytes = static_cast<std::size_t>(read),
      };
    }
    if (read == 0) {
      return Chunk{.stream = Stream::kEnded, .bytes = 0};
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      return Chunk{.stream = Stream::kQuiet, .bytes = 0};
    }
    if (errno != EINTR) {
      return std::unexpected(SocketError("recv", errno));
    }
  }
}

void TcpConnection::Shut() { shutdown(socket_, SHUT_RDWR); }

}  // namespace umbra::cluster
