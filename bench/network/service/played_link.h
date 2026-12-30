// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A connection between a render node and a coordinator node of one process,
// carried by a played link (link_emulator.h). A benchmark opens one to see how
// the two ends behave on a link slower than the loopback.
//
// The render node dials the relay, and the relay dials the listener of the
// coordinator node. Both ends go through the handshake of a real connection
// (include/umbra/network/transport/tcp_transport.h):
//
//   render node ──▶ relay ──▶ listener ──▶ coordinator node

#pragma once

#include <chrono>
#include <expected>
#include <memory>

#include "link_emulator.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/network/transport/tcp_transport.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

// How long an end waits for the handshake, and for a message it expects.
inline constexpr std::chrono::seconds kPatience{20};

// The two ends of a connection through a played link, with what carries it.
struct Ends {
  // The coordinator node's listener, which accepted the connection.
  std::unique_ptr<transport::TcpListener> listener;
  // The relay that plays the link.
  std::unique_ptr<LinkEmulator> link;
  // The render node's end, and the coordinator node's.
  transport::Link render_node;
  transport::Link coordinator_node;
};

// Opens a connection between a render node and a coordinator node of this
// process, over a link of `shape`. Fails when the system refuses a socket,
// or when the handshake does not end within kPatience.
[[nodiscard]] std::expected<Ends, base::core::Error> Open(LinkShape shape);

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
