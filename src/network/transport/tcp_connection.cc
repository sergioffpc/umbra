// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a TcpConnection moves bytes over its socket, and how a socket gets its
// options.
//
// Waiting. By default, a call on a socket waits inside the operating system
// until it can finish, however long that takes. umbra's waits have deadlines.
// So every socket is nonblocking: a call that would wait returns at once, and
// says so. To wait, umbra calls poll, which ends when the socket is ready or a
// given time is over.
//
// WriteSome gives bytes to the socket's buffer:
// 1. Send what the buffer takes, and return how much it was.
// 2. If the buffer takes nothing, poll until it has room, and go back to step
//    1. Each poll lasts at most kStallSlice, and is counted as a stall when it
//    ends. So a long stall shows in the figures while it lasts.
//
// The buffer takes nothing when it is full, or when it holds kUnsentLimit not
// yet sent (include/umbra/network/transport/tcp_transport.h). In the second
// case Linux ends the poll once the bytes not yet sent fall below half the
// limit. So the socket always has bytes to send next, and the bytes that wait
// beyond the limit stay with the caller.
//
// Another thread may Close the connection during the wait. Close shuts the
// socket down, which ends the poll, and the next send fails. A send to a peer
// that has gone would by default raise the signal SIGPIPE, which ends the
// program. MSG_NOSIGNAL makes it an error instead.
//
// ReadSome takes bytes from the socket's buffer:
// 1. Take what is there. When a large message streams in, this alone finds
//    bytes, and saves a poll for each read.
// 2. Only when nothing is there, poll for at most the given time, and take what
//    has arrived. A read of 0 bytes means that the stream has ended.
//
// The bytes not yet sent. The connection limits them to kUnsentLimit with
// TCP_NOTSENT_LOWAT. A kernel that refuses the option leaves them unlimited,
// and the connection works on. Only the first refusal of the process is
// logged, at debug, since every connection of the machine would be refused
// alike.
//
// The buffers. The connection sizes its two buffers one after the other:
// 1. Read the two limits of Linux for the buffer. The last value of
//    net.ipv4.tcp_wmem or tcp_rmem says how far Linux grows it by itself.
//    net.core.wmem_max or rmem_max says how large a program may set it.
// 2. If Linux grows the buffer to kBufferSize by itself, leave it. A buffer
//    that a program has set does not grow any more, so setting it could only
//    make it smaller.
// 3. Otherwise, set the buffer to kBufferSize if a program may. If it may not,
//    or if a limit cannot be read, leave the buffer to Linux.
// 4. Log the sizes that the socket ends with.
//
// The figures of the link. link() reads what Linux knows of the connection
// (TCP_INFO), the bytes not yet sent among it, and the limits above again. The
// ceiling of a buffer is the largest that it can become: kBufferSize when step
// 3 sets it, and otherwise as far as Linux grows it. A ceiling below
// kBufferSize means that the limits of this machine keep the buffer smaller
// than umbra wants.

#include "tcp_connection.h"

#include <asm-generic/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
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
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/tcp_transport.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::transport {
namespace {

using base::core::Error;
using base::core::ErrorCode;
using base::identity::Port;

// The most connections that wait on a listening socket until the program
// accepts them. All the render nodes of a cluster may connect at once.
constexpr int kBacklog = 128;

// The value of a socket option that is on.
constexpr int kOn = 1;

// The longest a send waits for room in one poll, before it counts the wait
// as a stall and polls again.
constexpr std::chrono::milliseconds kStallSlice{100};

// How long a connection is idle before TCP keepalive sends its first probe.
// Keepalive is the backstop under the heartbeats
// (include/umbra/network/transport/tcp_transport.h).
constexpr std::chrono::seconds kKeepIdle{10};
// The time between two keepalive probes.
constexpr std::chrono::seconds kKeepInterval{5};
// The keepalive probes that go unanswered before the connection fails.
constexpr int kKeepProbes = 3;

// Sets option `name` of `level` on `socket` to `value`.
std::expected<void, Error> SetOption(int socket, int level, int name,
                                     int value) {
  if (setsockopt(socket, level, name, &value, sizeof(value)) != 0) {
    return std::unexpected(SocketError("setsockopt", errno));
  }
  return {};
}

// Sets the TCP option `name` of `socket` to `time`. TCP takes such a time as
// whole seconds in an int.
std::expected<void, Error> SetSeconds(int socket, int name,
                                      std::chrono::seconds time) {
  return SetOption(socket, IPPROTO_TCP, name, static_cast<int>(time.count()));
}

// Turns TCP keepalive on for `socket`, with the timings above.
std::expected<void, Error> KeepAlive(int socket) {
  return SetOption(socket, SOL_SOCKET, SO_KEEPALIVE, kOn)
      .and_then(
          [socket] { return SetSeconds(socket, TCP_KEEPIDLE, kKeepIdle); })
      .and_then(
          [socket] { return SetSeconds(socket, TCP_KEEPINTVL, kKeepInterval); })
      .and_then([socket] {
        return SetOption(socket, IPPROTO_TCP, TCP_KEEPCNT, kKeepProbes);
      });
}

// Converts `endpoint` to the address type that the socket calls take. The
// sockets API has no bridge, so umbra's endpoint becomes the system's here.
sockaddr_in ToSockaddr(const Endpoint& endpoint) {
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(std::to_underlying(endpoint.port));
  // The octets in the order written are the address in network byte order.
  address.sin_addr.s_addr = std::bit_cast<in_addr_t>(endpoint.address.octets);
  return address;
}

// Converts `address`, as a socket call gives it, to umbra's endpoint.
Endpoint ToEndpoint(const sockaddr_in& address) {
  // The address in network byte order is the octets in the order written.
  const auto octets =
      std::bit_cast<std::array<std::uint8_t, 4>>(address.sin_addr.s_addr);
  return {
      .address = {.octets = octets},
      .port = Port{ntohs(address.sin_port)},
  };
}

// The milliseconds poll waits for `wait`, rounded up. A wait of less than a
// millisecond then still waits.
// NOLINTNEXTLINE(custom-umbra-unit-time): poll takes its timeout as an int.
int PollMilliseconds(std::chrono::nanoseconds wait) {
  const auto milliseconds =
      std::chrono::ceil<std::chrono::milliseconds>(wait).count();
  return static_cast<int>(std::clamp<std::int64_t>(
      milliseconds, 0, std::numeric_limits<int>::max()));
}

// Waits at most `wait` for `events` on `socket`. Returns whether
// something happened: one of the events, an error or a hang-up. Returns the
// errno when the poll fails. The function retries an interrupted wait for the
// whole time, so a signal may lengthen the wait.
std::expected<bool, int> HasEventWithin(int socket,
                                        decltype(pollfd::events) events,
                                        std::chrono::nanoseconds wait) {
  pollfd ready{.fd = socket, .events = events, .revents = 0};
  for (;;) {
    const int count = poll(&ready, 1, PollMilliseconds(wait));
    if (count >= 0) {
      return count > 0;
    }
    if (errno != EINTR) {
      return std::unexpected(errno);
    }
  }
}

// The kernel's limits on one of a socket's buffers, read from
// /proc/sys/net, which gives them in bytes.
struct BufferLimits {
  // The largest size a program may set: net.core.wmem_max or rmem_max.
  base::quantity::Bytes settable{0};
  // The largest size Linux grows the buffer to by itself. It is the last
  // of the three values of net.ipv4.tcp_wmem or tcp_rmem.
  base::quantity::Bytes grown{0};
};

// The last of the sizes in /proc/sys/net/<path>, which holds them in
// bytes. Returns none when the file cannot be read, as in a sandbox without
// /proc/sys.
std::optional<base::quantity::Bytes> LastValue(std::string_view path) {
  std::ifstream file(std::format("/proc/sys/net/{}", path));
  std::optional<base::quantity::Bytes> last;
  for (std::int64_t value = 0; file >> value;) {
    last = base::quantity::Bytes(
        static_cast<std::uint64_t>(std::max<std::int64_t>(value, 0)));
  }
  return last;
}

// The limits of a buffer, read from the files `settable` and `grown`. For
// the send buffer, these are "core/wmem_max" and "ipv4/tcp_wmem". Returns
// none when either file is unreadable.
std::optional<BufferLimits> ReadLimits(std::string_view settable,
                                       std::string_view grown) {
  const auto most = LastValue(settable);
  const auto tuned = LastValue(grown);
  if (!most.has_value() || !tuned.has_value()) {
    return std::nullopt;
  }
  return BufferLimits{.settable = *most, .grown = *tuned};
}

// Whether umbra sets a buffer itself under `limits`. It does when Linux
// does not grow the buffer to kBufferSize by itself, but lets a program
// set it that large.
bool IsSetByUmbra(const BufferLimits& limits) {
  return limits.grown < kBufferSize && limits.settable >= kBufferSize;
}

// The largest size a connection's buffer reaches under `limits`. It is
// what umbra sets the buffer to, or else as far as Linux grows it by
// itself. Returns none when the limits cannot be read.
std::optional<base::quantity::Bytes> Ceiling(
    std::optional<BufferLimits> limits) {
  if (!limits.has_value()) {
    return std::nullopt;
  }
  return IsSetByUmbra(*limits) ? kBufferSize : limits->grown;
}

// Sets the buffer `option` (SO_SNDBUF or SO_RCVBUF) of `socket` to
// kBufferSize when IsSetByUmbra holds. See the file's description.
std::expected<void, Error> SizeBuffer(int socket, int option,
                                      std::optional<BufferLimits> limits) {
  if (!limits.has_value() || !IsSetByUmbra(*limits)) {
    return {};
  }
  // setsockopt takes the size as an int of bytes.
  const int size = static_cast<int>(kBufferSize.Value());
  if (setsockopt(socket, SOL_SOCKET, option, &size, sizeof(size)) != 0) {
    return std::unexpected(SocketError("setsockopt", errno));
  }
  return {};
}

// The size `socket` reports for its buffer `option`. Linux doubles the
// size for its bookkeeping. Returns 0 when the size cannot be read.
// getsockopt gives the size as an int of bytes.
base::quantity::Bytes BufferSize(int socket, int option) {
  int size = 0;
  socklen_t length = sizeof(size);
  if (getsockopt(socket, SOL_SOCKET, option, &size, &length) != 0) {
    return {};
  }
  return base::quantity::Bytes(static_cast<std::uint64_t>(std::max(size, 0)));
}

// Sizes the connection's buffers. See the file's description.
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
                  "connection buffers: {} to send, {} to receive, as the "
                  "kernel reports them, its bookkeeping included",
                  BufferSize(socket, SO_SNDBUF), BufferSize(socket, SO_RCVBUF));
  return {};
}

// Limits the bytes that `socket` holds and has not yet sent to
// kUnsentLimit. Where the kernel lacks the option or refuses it, the
// connection goes on without the limit, and the first refusal of the process
// is logged at debug.
void LimitUnsent(int socket) {
  static std::atomic_flag refused;
  // setsockopt takes the limit as an int of bytes.
  const auto limit = static_cast<int>(kUnsentLimit.Value());
  if (auto set = SetOption(socket, IPPROTO_TCP, TCP_NOTSENT_LOWAT, limit);
      !set.has_value() && !refused.test_and_set()) {
    UMBRA_LOG_DEBUG(kCluster,
                    "connections hold any bytes not yet sent, with no limit: "
                    "TCP_NOTSENT_LOWAT refused: {}",
                    set.error().message());
  }
}

// Waits at most `timeout` for the connect of `socket` in progress. Returns
// its errno, 0 when it connected, or ETIMEDOUT when the time runs out.
int AwaitConnect(int socket, std::chrono::milliseconds timeout) {
  const auto ready = HasEventWithin(socket, POLLOUT, timeout);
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

// Whether a socket call that failed with `error` found its peer gone. The
// errno says which case:
//
// - ECONNREFUSED: nothing listens at the peer's address;
// - ECONNRESET: the first call after the peer closed or reset the
//   connection;
// - EPIPE: a later send after that, or a send that this end's own Shut
//   interrupts (send(2)).
bool IsPeerGone(int error) {
  return error == ECONNREFUSED || error == ECONNRESET || error == EPIPE;
}

// Says why a socket cannot listen. The socket call `what` failed with errno
// `error`.
std::unexpected<ListenFailure> ListenFailed(std::string_view what, int error) {
  return std::unexpected(ListenFailure{
      .fault =
          error == EADDRINUSE ? ListenFault::kPortTaken : ListenFault::kOther,
      .error = SocketError(what, error),
  });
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

std::expected<Port, ListenFailure> Listen(int socket, const Endpoint& where) {
  // After a connection closes, Linux keeps its port in use for a while, in the
  // state TIME_WAIT, in case late packets of it arrive. SO_REUSEADDR lets a
  // coordinator node that starts again at once take its port all the same.
  if (setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &kOn, sizeof(kOn)) != 0) {
    return ListenFailed("setsockopt", errno);
  }
  sockaddr_in address = ToSockaddr(where);
  socklen_t length = sizeof(address);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the sockets
  // API takes every address family's address as a sockaddr.
  if (bind(socket, reinterpret_cast<const sockaddr*>(&address), length) != 0) {
    const int error = errno;
    return ListenFailed(std::format("bind to {}", FormatEndpoint(where)),
                        error);
  }
  if (listen(socket, kBacklog) != 0) {
    const int error = errno;
    return ListenFailed(std::format("listen at {}", FormatEndpoint(where)),
                        error);
  }
  if (getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length) !=
      0) {
    return ListenFailed("getsockname", errno);
  }
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  return ToEndpoint(address).port;
}

std::expected<bool, Error> IsReadableWithin(int socket,
                                            std::chrono::nanoseconds wait) {
  const auto ready = HasEventWithin(socket, POLLIN, wait);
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
  LimitUnsent(socket);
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
  return ToEndpoint(address);
}

TcpConnection::~TcpConnection() { close(socket_); }

std::optional<LinkFigures> TcpConnection::link() const {
  tcp_info info{};
  socklen_t length = sizeof(info);
  if (getsockopt(socket_, IPPROTO_TCP, TCP_INFO, &info, &length) != 0) {
    return std::nullopt;
  }
  return LinkFigures{
      .segments_sent = base::quantity::SegmentCount(info.tcpi_segs_out),
      .segments_retransmitted =
          base::quantity::SegmentCount(info.tcpi_total_retrans),
      .round_trip = std::chrono::microseconds(info.tcpi_rtt),
      .send_buffer_ceiling =
          Ceiling(ReadLimits("core/wmem_max", "ipv4/tcp_wmem")),
      .receive_buffer_ceiling =
          Ceiling(ReadLimits("core/rmem_max", "ipv4/tcp_rmem")),
      .unsent = base::quantity::Bytes(info.tcpi_notsent_bytes),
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
    const auto stall_start = std::chrono::steady_clock::now();
    const auto room = HasEventWithin(socket_, POLLOUT, kStallSlice);
    CountStall(std::chrono::steady_clock::now() - stall_start);
    if (!room.has_value()) {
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
    return Chunk{.stream = Stream::kQuiet, .bytes = base::quantity::Bytes()};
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
          .bytes = base::quantity::Bytes(static_cast<std::uint64_t>(read)),
      };
    }
    if (read == 0) {
      return Chunk{.stream = Stream::kEnded, .bytes = base::quantity::Bytes()};
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      return Chunk{.stream = Stream::kQuiet, .bytes = base::quantity::Bytes()};
    }
    if (errno != EINTR) {
      return std::unexpected(SocketError("recv", errno));
    }
  }
}

void TcpConnection::Shut() { shutdown(socket_, SHUT_RDWR); }

}  // namespace umbra::network::transport
