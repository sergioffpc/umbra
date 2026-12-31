// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A Connection over a TCP socket, and the calls to the operating system that
// open one. A socket is one end of a connection, as a program holds it. This
// file also sets the options of a render node's connection: keepalive,
// TCP_NODELAY, the limit on the bytes not yet sent and the size of the buffers.
// include/umbra/network/transport/tcp_transport.h explains them.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

// The error of the socket call `what` that failed with errno `error`. The
// code is kPeerGone when the peer refused, reset or closed the connection.
// It is kUnavailable otherwise.
[[nodiscard]] base::core::Error SocketError(std::string_view what, int error);

// Opens a new IPv4 TCP socket and returns its descriptor. The socket is
// nonblocking and closes on exec.
[[nodiscard]] std::expected<int, base::core::Error> OpenSocket();

// Why a socket cannot listen, for a caller that may choose another port.
enum class ListenFault : std::uint8_t {
  // Another socket has the port at that address (EADDRINUSE).
  kPortTaken,
  // Anything else. Another port may not help.
  kOther,
};

// A failure to listen: why, and the error that explains it.
struct ListenFailure {
  // Why the socket cannot listen.
  ListenFault fault = ListenFault::kOther;
  // The error, for a person.
  base::core::Error error;
};

// Binds `socket` to `where`, listens on it, and returns the bound port.
// When the port of `where` is kAnyPort, the system chooses the port.
[[nodiscard]] std::expected<base::identity::Port, ListenFailure> Listen(
    int socket, const Endpoint& where);

// Waits at most `wait` for `socket` to have something to read. For a
// listening socket, that is a connection to accept. Returns whether one
// came.
[[nodiscard]] std::expected<bool, base::core::Error> IsReadableWithin(
    int socket, std::chrono::nanoseconds wait);

// Waits at most `wait` for one of the listening `sockets` to have a
// connection to accept. Returns the first socket that has one, or none
// when none has by then.
[[nodiscard]] std::expected<std::optional<int>, base::core::Error>
FirstReadableWithin(std::span<const int> sockets,
                    std::chrono::nanoseconds wait);

// Connects the nonblocking `socket` to `endpoint`, and waits at most
// `timeout` for the connection.
[[nodiscard]] std::expected<void, base::core::Error> ConnectWithin(
    int socket, const Endpoint& endpoint, std::chrono::milliseconds timeout);

// Sets the options of a render node's connection on `socket`: TCP
// keepalive, TCP_NODELAY, the limit on the bytes not yet sent and the
// buffers. The buffers grow as far as the kernel's limits allow. A kernel that
// refuses the limit leaves the bytes not yet sent unlimited, and the call
// still succeeds. The render node calls this before it connects.
// The coordinator node calls it once it reads an accepted connection's hello.
[[nodiscard]] std::expected<void, base::core::Error> SetLinkOptions(int socket);

// The endpoint of the other end of `socket`'s connection.
[[nodiscard]] std::expected<Endpoint, base::core::Error> PeerOf(int socket);

// A connection over a connected, nonblocking TCP socket. The connection
// owns the socket and closes it when destroyed.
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

  // See Connection. The figures, the bytes not yet sent among them, come
  // from the socket's TCP_INFO. The buffers' ceilings come from this
  // machine's limits.
  [[nodiscard]] std::optional<LinkFigures> link() const override;

 private:
  // The flags of a send of part of a message. MSG_MORE holds the part back
  // while more of the message follows.
  [[nodiscard]] static int SendFlags(Flush flush);
  // See Connection. Waits for room in the socket's buffer as long as it
  // takes, then returns how many bytes the buffer took.
  [[nodiscard]] std::expected<std::size_t, base::core::Error> WriteSome(
      std::span<const std::byte> bytes, Flush flush) override;
  // See Connection.
  [[nodiscard]] std::expected<Chunk, base::core::Error> ReadSome(
      std::span<std::byte> into, std::chrono::nanoseconds wait) override;
  // Takes what the socket holds into `into`, without waiting. Returns
  // kQuiet when the socket holds nothing.
  [[nodiscard]] std::expected<Chunk, base::core::Error> Take(
      std::span<std::byte> into) const;
  // Shuts the socket down both ways. This wakes a send or a poll blocked on
  // the socket in another thread. The descriptor stays open until
  // destruction. So no other socket can take its number while a call uses
  // it.
  void Shut() override;

  // The descriptor of the socket. It stays open after Shut, until the
  // destructor closes it.
  int socket_;
};

}  // namespace umbra::network::transport

UMBRA_ASSUME_NONNULL_END
