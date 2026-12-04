// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a coordinator accepts its workers over TCP and a worker connects to
// its coordinator; the handshake is in include/umbra/cluster/transport.h.
//
// The coordinator's Accept:
// 1. Drop the control connections that waited too long for their data
//    connection.
// 2. Poll the listening sockets, at the address given and, for one address
//    of the machine's other than the loopback's, on the loopback too, until
//    the deadline; accept a connection on the first with one waiting.
// 3. Read its hello. A refused one is warned about and closed, and the
//    wait goes on.
// 4. A control connection gets keepalive and TCP_NODELAY, the next session
//    id in its welcome, and waits for its data connection.
// 5. A data connection gets keepalive, its buffers and its welcome, and
//    pairs with the control connection of its session, from the same
//    address: that worker's Link is returned.
//
// The worker's Connect:
// 1. Open the control connection, keepalive and TCP_NODELAY set before the
//    connect; send the hello and wait for the welcome, which gives the
//    session id.
// 2. Open the data connection, keepalive set and its buffers sized before
//    the connect; send its hello, with the session id, and wait for its
//    welcome.

#include "umbra/cluster/tcp_transport.h"

#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "handshake.h"
#include "tcp_connection.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::cluster {
namespace {

using core::Error;
using core::ErrorCode;
using Clock = std::chrono::steady_clock;

// Whether an accept that failed with `error` ran out of descriptors or
// memory: the connection waits in the queue until some are freed.
bool IsOutOfResources(int error) {
  return error == EMFILE || error == ENFILE || error == ENOBUFS ||
         error == ENOMEM;
}

// Whether an accept that failed with `error` failed only for the one
// connection it would have accepted, which the peer gave up on: the
// listener goes on.
bool IsTransient(int error) {
  return error == EAGAIN || error == EWOULDBLOCK || error == EINTR ||
         error == ECONNABORTED || error == EPROTO || IsOutOfResources(error);
}

// Opens a connection of `role` to `coordinator` with the socket options of
// its role.
std::expected<std::unique_ptr<Connection>, Error> Dial(
    const Endpoint& coordinator, ConnectionRole role) {
  const auto socket = OpenSocket();
  if (!socket.has_value()) {
    return std::unexpected(socket.error());
  }
  auto connection = std::make_unique<TcpConnection>(*socket);
  if (auto set = SetRoleOptions(*socket, role); !set.has_value()) {
    return std::unexpected(set.error());
  }
  if (auto connected = ConnectWithin(*socket, coordinator, kHandshakeTimeout);
      !connected.has_value()) {
    return std::unexpected(connected.error());
  }
  return connection;
}

// Opens a connection of `role` to `coordinator` and greets it with `hello`,
// giving the connection and the session id of its welcome.
std::expected<std::pair<std::unique_ptr<Connection>, std::uint32_t>, Error>
OpenGreeted(const Endpoint& coordinator, const Greeting& hello) {
  auto connection = Dial(coordinator, hello.role);
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  if (auto sent = SendGreeting(**connection, MessageKind::kHello, hello);
      !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  const auto session = AwaitWelcome(**connection, hello, kHandshakeTimeout);
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  return std::pair(std::move(*connection), *session);
}

}  // namespace

std::expected<std::unique_ptr<TcpListener>, Error> TcpListener::Open(
    const Endpoint& where, std::uint32_t version) {
  // Each socket opened so far, closed when one fails.
  std::vector<int> sockets;
  const auto fail = [&sockets](Error error) {
    std::ranges::for_each(sockets, close);
    return std::unexpected(std::move(error));
  };
  const auto listen_at =
      [&sockets](
          const Endpoint& address) -> std::expected<std::uint16_t, Error> {
    const auto socket = OpenSocket();
    if (!socket.has_value()) {
      return std::unexpected(socket.error());
    }
    sockets.push_back(*socket);
    return Listen(*socket, address);
  };
  const auto port = listen_at(where);
  if (!port.has_value()) {
    return fail(port.error());
  }
  // Every address, 0.0.0.0, holds the loopback's already.
  const Endpoint loopback{.address = kLoopback, .port = *port};
  if (where.address != Endpoint{}.address && !IsLoopback(where)) {
    if (auto also = listen_at(loopback); !also.has_value()) {
      return fail(also.error());
    }
    UMBRA_LOG_DEBUG(kCluster, "listening for render nodes on {} too",
                    FormatEndpoint(loopback));
  }
  UMBRA_LOG_DEBUG(kCluster, "listening for render nodes on {}",
                  FormatEndpoint({.address = where.address, .port = *port}));
  return std::make_unique<TcpListener>(Key(), std::move(sockets), *port,
                                       version);
}

TcpListener::TcpListener(Key /*key*/, std::vector<int> sockets,
                         std::uint16_t port, std::uint32_t version)
    : sockets_(std::move(sockets)), port_(port), version_(version) {}

TcpListener::~TcpListener() { std::ranges::for_each(sockets_, close); }

std::expected<std::optional<int>, Error> TcpListener::ReadyWithin(
    std::chrono::nanoseconds wait) const {
  return FirstReadableWithin(sockets_, wait);
}

std::expected<std::optional<Link>, Error> TcpListener::Accept(
    std::chrono::milliseconds timeout) {
  const Clock::time_point deadline = Clock::now() + timeout;
  for (;;) {
    DropStale();
    const auto left =
        std::max(Clock::duration::zero(), deadline - Clock::now());
    const auto ready = ReadyWithin(left);
    if (!ready.has_value()) {
      return std::unexpected(ready.error());
    }
    auto link = ready->has_value() ? AcceptOne(**ready) : std::optional<Link>();
    if (!link.has_value() || link->has_value()) {
      return link;
    }
    if (Clock::now() >= deadline) {
      return std::nullopt;
    }
  }
}

std::expected<std::optional<Link>, Error> TcpListener::AcceptOne(
    int listening) {
  const int socket =
      accept4(listening, nullptr, nullptr,
              static_cast<int>(static_cast<unsigned int>(SOCK_NONBLOCK) |
                               static_cast<unsigned int>(SOCK_CLOEXEC)));
  if (socket < 0) {
    if (IsOutOfResources(errno)) {
      UMBRA_LOG_DEBUG(kCluster, "cannot accept a worker yet: {}",
                      SocketError("accept", errno).message());
    }
    if (IsTransient(errno)) {
      return std::nullopt;
    }
    return std::unexpected(SocketError("accept", errno));
  }
  auto connection = std::make_unique<TcpConnection>(socket);
  const Endpoint peer = PeerOf(socket).value_or(Endpoint{});
  auto admitted = Admit(std::move(connection), socket, peer);
  if (!admitted.has_value()) {
    WarnRefused(peer, admitted.error());
    return std::nullopt;
  }
  return std::move(*admitted);
}

std::expected<std::optional<Link>, Error> TcpListener::Admit(
    std::unique_ptr<Connection> connection, int socket, const Endpoint& peer) {
  const auto hello =
      AwaitHello(*connection, version_, build_, kHandshakeTimeout);
  if (!hello.has_value()) {
    return std::unexpected(hello.error());
  }
  if (auto set = SetRoleOptions(socket, hello->role); !set.has_value()) {
    return std::unexpected(set.error());
  }
  if (hello->role == ConnectionRole::kControl) {
    if (auto held = WelcomeControl(std::move(connection), peer);
        !held.has_value()) {
      return std::unexpected(held.error());
    }
    return std::nullopt;
  }
  auto link = WelcomeData(std::move(connection), hello->session, peer);
  if (!link.has_value()) {
    return std::unexpected(link.error());
  }
  return std::move(*link);
}

std::expected<void, Error> TcpListener::WelcomeControl(
    std::unique_ptr<Connection> control, const Endpoint& peer) {
  const std::uint32_t session = next_session_;
  const Greeting welcome{
      .version = version_,
      .role = ConnectionRole::kControl,
      .session = session,
      .build = build_,
  };
  if (auto sent = SendGreeting(*control, MessageKind::kWelcome, welcome);
      !sent.has_value()) {
    return sent;
  }
  ++next_session_;
  pending_.push_back({
      .session = session,
      .peer = peer,
      .control = std::move(control),
      .welcomed = Clock::now(),
  });
  return {};
}

std::expected<Link, Error> TcpListener::WelcomeData(
    std::unique_ptr<Connection> data, std::uint32_t session,
    const Endpoint& peer) {
  const auto pending =
      std::ranges::find_if(pending_, [&](const Pending& entry) {
        return entry.session == session && entry.peer.address == peer.address;
      });
  if (session == 0 || pending == pending_.end()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("a data connection for session {}, which has no "
                          "control connection from that address",
                          session)));
  }
  const Greeting welcome{
      .version = version_,
      .role = ConnectionRole::kData,
      .session = session,
      .build = build_,
  };
  if (auto sent = SendGreeting(*data, MessageKind::kWelcome, welcome);
      !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  Link link{
      .session = session,
      .peer = pending->peer,
      .control = std::move(pending->control),
      .data = std::move(data),
  };
  pending_.erase(pending);
  UMBRA_LOG_DEBUG(kCluster, "worker {} connected from {}", link.session,
                  FormatEndpoint(link.peer));
  return link;
}

void TcpListener::DropStale() {
  const Clock::time_point now = Clock::now();
  std::erase_if(pending_, [&](const Pending& pending) {
    const bool is_stale = now - pending.welcomed > kHandshakeTimeout;
    if (is_stale) {
      UMBRA_LOG_WARNING(kCluster,
                        "dropped worker {} at {}: no data connection within "
                        "{} ms of its control connection",
                        pending.session, FormatEndpoint(pending.peer),
                        kHandshakeTimeout.count());
    }
    return is_stale;
  });
}

std::expected<Link, Error> TcpDialer::Connect(const Endpoint& coordinator) {
  const auto failed = [&](const Error& error) {
    return std::unexpected(
        Error(error.code(),
              std::format("cannot join the coordinator at {}: {}",
                          FormatEndpoint(coordinator), error.message())));
  };
  auto control = OpenGreeted(coordinator, {
                                              .version = version_,
                                              .role = ConnectionRole::kControl,
                                              .session = 0,
                                              .build = build_,
                                          });
  if (!control.has_value()) {
    return failed(control.error());
  }
  const std::uint32_t session = control->second;
  auto data = OpenGreeted(coordinator, {
                                           .version = version_,
                                           .role = ConnectionRole::kData,
                                           .session = session,
                                           .build = build_,
                                       });
  if (!data.has_value()) {
    return failed(data.error());
  }
  return Link{
      .session = session,
      .peer = coordinator,
      .control = std::move(control->first),
      .data = std::move(data->first),
  };
}

}  // namespace umbra::cluster
