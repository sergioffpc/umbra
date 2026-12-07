// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a coordinator accepts its render nodes over TCP and a render node
// connects to its coordinator; the handshake is in
// include/umbra/cluster/transport.h.
//
// The coordinator's Accept:
// 1. Poll the listening sockets, at the address given and, for one address
//    of the machine's other than the loopback's, on the loopback too, until
//    the deadline; accept a connection on the first with one waiting.
// 2. Read its hello. A refused one is warned about and closed, and the
//    wait goes on.
// 3. The connection gets keepalive, TCP_NODELAY and its buffers, and the
//    next session id in its welcome.
// 4. The challenge of the cluster token, then its answer, checked: that
//    render node's Link is returned (include/umbra/cluster/token.h).
//
// The render node's Connect: open the connection, keepalive, TCP_NODELAY
// and its buffers set before the connect; send the hello and wait for the
// welcome, which gives the session id; answer the challenge and check the
// verdict.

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

#include "authentication.h"
#include "handshake.h"
#include "tcp_connection.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/token.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::cluster {
namespace {

using core::Error;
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

// Opens a connection to `coordinator`, its socket options set.
std::expected<std::unique_ptr<Connection>, Error> Dial(
    const Endpoint& coordinator) {
  const auto socket = OpenSocket();
  if (!socket.has_value()) {
    return std::unexpected(socket.error());
  }
  auto connection = std::make_unique<TcpConnection>(*socket);
  if (auto set = SetLinkOptions(*socket); !set.has_value()) {
    return std::unexpected(set.error());
  }
  if (auto connected = ConnectWithin(*socket, coordinator, kHandshakeTimeout);
      !connected.has_value()) {
    return std::unexpected(connected.error());
  }
  return connection;
}

// Opens a connection to `coordinator`, greets it with `hello`, waits at
// most `welcome_wait` for its welcome, and proves `token` to it, giving the
// connection and the session id of the welcome.
std::expected<std::pair<std::unique_ptr<Connection>, std::uint32_t>, Error>
OpenGreeted(const Endpoint& coordinator, const Greeting& hello,
            const std::optional<ClusterToken>& token,
            std::chrono::milliseconds welcome_wait) {
  auto connection = Dial(coordinator);
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  if (auto sent = SendGreeting(**connection, MessageKind::kHello, hello);
      !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  const auto session = AwaitWelcome(**connection, hello, welcome_wait);
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  const auto exchange =
      AnswerTokenChallenge(**connection, hello, token, kHandshakeTimeout);
  if (!exchange.has_value()) {
    return std::unexpected(exchange.error());
  }
  if (auto verdict =
          AwaitTokenVerdict(**connection, *exchange, token, kHandshakeTimeout);
      !verdict.has_value()) {
    return std::unexpected(verdict.error());
  }
  return std::pair(std::move(*connection), *session);
}

}  // namespace

std::expected<std::unique_ptr<TcpListener>, Error> TcpListener::Open(
    const Endpoint& where, std::uint32_t version,
    std::optional<ClusterToken> token) {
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
                                       version, std::move(token));
}

TcpListener::TcpListener(Key /*key*/, std::vector<int> sockets,
                         std::uint16_t port, std::uint32_t version,
                         std::optional<ClusterToken> token)
    : sockets_(std::move(sockets)),
      port_(port),
      version_(version),
      token_(std::move(token)) {}

TcpListener::~TcpListener() { std::ranges::for_each(sockets_, close); }

std::expected<std::optional<int>, Error> TcpListener::ReadyWithin(
    std::chrono::nanoseconds wait) const {
  return FirstReadableWithin(sockets_, wait);
}

std::expected<std::optional<Link>, Error> TcpListener::Accept(
    std::chrono::milliseconds timeout) {
  const Clock::time_point deadline = Clock::now() + timeout;
  for (;;) {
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
      UMBRA_LOG_DEBUG(kCluster, "cannot accept a render node yet: {}",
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
  if (auto set = SetLinkOptions(socket); !set.has_value()) {
    return std::unexpected(set.error());
  }
  const std::uint32_t session = next_session_;
  const Greeting welcome{
      .version = version_,
      .role = ConnectionRole::kControl,
      .session = session,
      .build = build_,
  };
  if (auto sent = SendGreeting(*connection, MessageKind::kWelcome, welcome);
      !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  const auto challenge = SendTokenChallenge(*connection, token_);
  if (!challenge.has_value()) {
    return std::unexpected(challenge.error());
  }
  if (auto judged = JudgeTokenAnswer(*connection, *challenge, *hello, token_,
                                     kHandshakeTimeout);
      !judged.has_value()) {
    return std::unexpected(judged.error());
  }
  // A render node refused for its token leaves its session id to the next.
  ++next_session_;
  UMBRA_LOG_DEBUG(kCluster, "render node {} connected from {}", session,
                  FormatEndpoint(peer));
  return Link{
      .session = session,
      .peer = peer,
      .control = std::move(connection),
  };
}

std::expected<Link, Error> TcpDialer::Connect(const Endpoint& coordinator) {
  const auto failed = [&](const Error& error) {
    return std::unexpected(
        Error(error.code(),
              std::format("cannot join the coordinator at {}: {}",
                          FormatEndpoint(coordinator), error.message())));
  };
  auto control = OpenGreeted(coordinator,
                             {
                                 .version = version_,
                                 .role = ConnectionRole::kControl,
                                 .session = 0,
                                 .build = build_,
                             },
                             token_, welcome_wait_);
  if (!control.has_value()) {
    return failed(control.error());
  }
  return Link{
      .session = control->second,
      .peer = coordinator,
      .control = std::move(control->first),
  };
}

}  // namespace umbra::cluster
