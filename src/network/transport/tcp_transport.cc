// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a coordinator node accepts its render nodes over TCP, and how a render
// node connects to its coordinator node.
// include/umbra/network/transport/transport.h explains the handshake.
//
// Where the coordinator node listens. It listens at the address that it is
// given. If that is one address of the machine, and not the loopback, it also
// listens on the loopback. So a render node on the same machine always reaches
// it there.
//
// The coordinator node's Accept:
// 1. Wait until one of the listening sockets has a connection, or until the
//    time is up. Take the connection from the first socket that has one.
// 2. Read the hello. If the hello is refused, warn, close the connection, and
//    go back to waiting. A failure in a later step does the same.
// 3. Set keepalive, TCP_NODELAY and the buffers. Send the welcome, with the id
//    of the next render node.
// 4. Send the challenge of the cluster token, and check the answer
//    (include/umbra/network/transport/token.h). Return the render node's Link.
//
// The render node's Connect:
// 1. Open a socket, and set keepalive, TCP_NODELAY and the buffers.
// 2. Connect to the coordinator node.
// 3. Send the hello, and wait for the welcome, which gives the render node its
//    id.
// 4. Answer the challenge, and check the verdict.

#include "umbra/network/transport/tcp_transport.h"

#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "authentication.h"
#include "handshake.h"
#include "tcp_connection.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/token.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::transport {
namespace {

using base::core::Error;
using base::identity::Port;
using Clock = std::chrono::steady_clock;

// Whether an accept that failed with `error` ran out of descriptors or
// memory. The connection then waits in the queue until some are freed.
bool IsOutOfResources(int error) {
  return error == EMFILE || error == ENFILE || error == ENOBUFS ||
         error == ENOMEM;
}

// Whether an accept that failed with `error` leaves the listener usable.
// The listener then goes on. The accept fails this way in four cases:
//
// - no connection waits (EAGAIN, EWOULDBLOCK);
// - a signal interrupts it (EINTR);
// - the peer gives up on its connection (ECONNABORTED, EPROTO);
// - descriptors or memory run out (IsOutOfResources).
bool IsTransient(int error) {
  return error == EAGAIN || error == EWOULDBLOCK || error == EINTR ||
         error == ECONNABORTED || error == EPROTO || IsOutOfResources(error);
}

// Opens a connection to `coordinator_node`, with the socket options of a render
// node's connection set.
std::expected<std::unique_ptr<Connection>, Error> Dial(
    const Endpoint& coordinator_node) {
  const auto socket = OpenSocket();
  if (!socket.has_value()) {
    return std::unexpected(socket.error());
  }
  auto connection = std::make_unique<TcpConnection>(*socket);
  if (auto set = SetLinkOptions(*socket); !set.has_value()) {
    return std::unexpected(set.error());
  }
  if (auto connected =
          ConnectWithin(*socket, coordinator_node, kHandshakeTimeout);
      !connected.has_value()) {
    return std::unexpected(connected.error());
  }
  return connection;
}

// Opens a connection to `coordinator_node` and greets it with `hello`. Waits at
// most `welcome_wait` for the welcome, then proves `token` to the
// coordinator node. Returns the connection and the welcome's render node
// id.
std::expected<
    std::pair<std::unique_ptr<Connection>, base::identity::RenderNodeId>, Error>
OpenGreeted(const Endpoint& coordinator_node, const Greeting& hello,
            const std::optional<ClusterToken>& token,
            std::chrono::milliseconds welcome_wait) {
  auto connection = Dial(coordinator_node);
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  if (auto sent = SendGreeting(**connection, MessageKind::kHello, hello);
      !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  const auto render_node = AwaitWelcome(**connection, hello, welcome_wait);
  if (!render_node.has_value()) {
    return std::unexpected(render_node.error());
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
  return std::pair(std::move(*connection), *render_node);
}

}  // namespace

std::expected<std::unique_ptr<TcpListener>, Error> TcpListener::Open(
    const Endpoint& where, std::optional<ClusterToken> token,
    base::core::Build build) {
  // The sockets opened so far. They all close when one step fails.
  std::vector<int> sockets;
  const auto fail = [&sockets](Error error) {
    std::ranges::for_each(sockets, close);
    return std::unexpected(std::move(error));
  };
  const auto listen_at =
      [&sockets](const Endpoint& address) -> std::expected<Port, Error> {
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
  // The wildcard address 0.0.0.0 covers the loopback already.
  const Endpoint loopback{.address = kLoopback, .port = *port};
  if (where.address != kEveryAddress && !IsLoopback(where)) {
    if (auto also = listen_at(loopback); !also.has_value()) {
      return fail(also.error());
    }
    UMBRA_LOG_DEBUG(kCluster, "listening for render nodes on {} too",
                    FormatEndpoint(loopback));
  }
  UMBRA_LOG_DEBUG(kCluster, "listening for render nodes on {}",
                  FormatEndpoint({.address = where.address, .port = *port}));
  return std::make_unique<TcpListener>(Key(), std::move(sockets), *port,
                                       std::move(token), std::move(build));
}

TcpListener::TcpListener(Key /*key*/, std::vector<int> sockets, Port port,
                         std::optional<ClusterToken> token,
                         base::core::Build build)
    : sockets_(std::move(sockets)),
      port_(port),
      build_(std::move(build)),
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
  const auto hello = AwaitHello(*connection, build_, kHandshakeTimeout);
  if (!hello.has_value()) {
    return std::unexpected(hello.error());
  }
  if (auto set = SetLinkOptions(socket); !set.has_value()) {
    return std::unexpected(set.error());
  }
  const base::identity::RenderNodeId render_node = next_render_node_;
  const Greeting welcome{
      .role = kControlRole,
      .render_node = render_node,
      .build = build_,
      .host = {},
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
  // A refused render node leaves its id to the next render node. The ids
  // count up by one.
  next_render_node_ =
      base::identity::RenderNodeId{std::to_underlying(render_node) + 1};
  UMBRA_LOG_DEBUG(kCluster, "render node {} connected from {}", render_node,
                  FormatEndpoint(peer));
  return Link{
      .render_node = render_node,
      .peer = peer,
      .host = hello->host,
      .control = std::move(connection),
  };
}

std::expected<Link, Error> TcpDialer::Connect(
    const Endpoint& coordinator_node) {
  const auto failed = [&](const Error& error) {
    return std::unexpected(
        Error(error.code(),
              std::format("cannot join the coordinator node at {}: {}",
                          FormatEndpoint(coordinator_node), error.message())));
  };
  auto control = OpenGreeted(coordinator_node,
                             {
                                 .role = kControlRole,
                                 .render_node = base::identity::kNoRenderNode,
                                 .build = build_,
                                 .host = host_,
                             },
                             token_, welcome_wait_);
  if (!control.has_value()) {
    return failed(control.error());
  }
  return Link{
      .render_node = control->second,
      .peer = coordinator_node,
      .host = host_,
      .control = std::move(control->first),
  };
}

}  // namespace umbra::network::transport
