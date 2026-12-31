// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Opens the two ends of a connection through a played link. played_link.h
// says what they are. The render node dials on a thread of its own, since the
// coordinator node's accept and the render node's dial each wait for the
// other's half of the handshake.

#include "played_link.h"

#include <expected>
#include <future>
#include <utility>

#include "link_emulator.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/transport/tcp_transport.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::service {

using base::core::Error;
using base::core::ErrorCode;

std::expected<Ends, Error> Open(LinkShape shape) {
  auto listener = transport::TcpListener::Open(
      {.address = transport::kLoopback, .port = transport::kAnyPort});
  if (!listener.has_value()) {
    return std::unexpected(listener.error());
  }
  auto link = LinkEmulator::Open((*listener)->port(), shape);
  if (!link.has_value()) {
    return std::unexpected(link.error());
  }
  auto dialed = std::async(std::launch::async, [port = (*link)->port()] {
    transport::TcpDialer dialer(base::identity::HostName("render-node"));
    return dialer.Connect({.address = transport::kLoopback, .port = port});
  });
  auto accepted = (*listener)->Accept(kPatience);
  auto render_node = dialed.get();
  if (!render_node.has_value()) {
    return std::unexpected(render_node.error());
  }
  if (!accepted.has_value() || !accepted->has_value()) {
    return std::unexpected(Error(ErrorCode::kUnavailable, "no handshake"));
  }
  return Ends{.listener = std::move(*listener),
              .link = std::move(*link),
              .render_node = std::move(*render_node),
              .coordinator_node = std::move(**accepted)};
}

}  // namespace umbra::network::service
