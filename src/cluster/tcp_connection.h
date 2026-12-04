// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A Connection over a TCP socket, and the socket options of each role:
// keepalive on both, the control connection's TCP_NODELAY and the data
// connection's buffers, which include/umbra/cluster/tcp_transport.h
// explains.

#ifndef UMBRA_CLUSTER_TCP_CONNECTION_H_
#define UMBRA_CLUSTER_TCP_CONNECTION_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// The kUnavailable error of a socket call `what` that failed with errno
// `error`.
[[nodiscard]] core::Error SocketError(std::string_view what, int error);

// A new IPv4 TCP socket's descriptor, nonblocking and closed on exec.
[[nodiscard]] std::expected<int, core::Error> OpenSocket();

// Binds `socket` to `where` and listens on it, giving the port it bound,
// which the system chose when where's is 0.
[[nodiscard]] std::expected<std::uint16_t, core::Error> Listen(
    int socket, const Endpoint& where);

// Waits at most `wait` for `socket` to have something to read, or, for a
// listening socket, a connection to accept: whether it has.
[[nodiscard]] std::expected<bool, core::Error> IsReadableWithin(
    int socket, std::chrono::nanoseconds wait);

// Waits at most `wait` for one of `sockets`, listening, to have a
// connection to accept: the first that has, or none when none has by then.
[[nodiscard]] std::expected<std::optional<int>, core::Error>
FirstReadableWithin(std::span<const int> sockets,
                    std::chrono::nanoseconds wait);

// Connects `socket`, nonblocking, to `endpoint`, waiting at most
// `timeout`.
[[nodiscard]] std::expected<void, core::Error> ConnectWithin(
    int socket, const Endpoint& endpoint, std::chrono::milliseconds timeout);

// Sets the options of a `role` connection on `socket`: TCP keepalive on
// both, TCP_NODELAY on the control connection, the buffers on the data
// connection, as far as the kernel's limits let it. Before a connect, or once
// an accepted connection's hello names its role.
[[nodiscard]] std::expected<void, core::Error> SetRoleOptions(
    int socket, ConnectionRole role);

// The endpoint of the other end of `socket`'s connection.
[[nodiscard]] std::expected<Endpoint, core::Error> PeerOf(int socket);

// A connection over a connected, nonblocking TCP socket, which it owns and
// closes when destroyed.
class TcpConnection final : public Connection {
 public:
  // Takes over `socket`, connected and nonblocking.
  explicit TcpConnection(int socket) : socket_(socket) {}
  TcpConnection(const TcpConnection&) = delete;
  TcpConnection& operator=(const TcpConnection&) = delete;
  TcpConnection(TcpConnection&&) = delete;
  TcpConnection& operator=(TcpConnection&&) = delete;
  // Closes the socket.
  ~TcpConnection() override;

  // See Connection: the socket's TCP_INFO, and the ceilings of a data
  // connection's buffers under this machine's limits.
  [[nodiscard]] std::optional<LinkFigures> link() const override;

 private:
  // The flags of a send of part of a message: MSG_MORE holds it back while
  // more of the message follows.
  [[nodiscard]] static int SendFlags(Flush flush);
  // See Connection; it waits for room in the socket's buffer as long as it
  // takes, then gives what the buffer took.
  [[nodiscard]] std::expected<std::size_t, core::Error> WriteSome(
      std::span<const std::byte> bytes, Flush flush) override;
  // See Connection.
  [[nodiscard]] std::expected<Chunk, core::Error> ReadSome(
      std::span<std::byte> into, std::chrono::nanoseconds wait) override;
  // Takes what the socket holds into `into`, without waiting: kQuiet when
  // it holds nothing.
  [[nodiscard]] std::expected<Chunk, core::Error> Take(
      std::span<std::byte> into) const;
  // Shuts the socket down both ways, which wakes a send or a poll blocked
  // on it in another thread; the descriptor stays open until destruction,
  // so no other socket can take its number while one is.
  void Shut() override;

  // The descriptor of the socket, open until the destructor closes it,
  // after Shut too.
  int socket_;
};

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CLUSTER_TCP_CONNECTION_H_
