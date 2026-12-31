// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a driver of discovery waits for messages and reads them.
// src/network/discovery/exchange.h says what the drivers share.

#include "exchange.h"

#include <algorithm>
#include <chrono>
#include <expected>
#include <span>

#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/bridge/mdns/socket.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/discovery/cluster.h"

namespace umbra::network::discovery::internal {
namespace {

// The port that every mDNS responder sends from (RFC 6762, section 6).
constexpr base::identity::Port kMdnsPort{5353};

// Hands `datagram` to `sink` as a message, if the datagram is a
// responder's and decodes. Drops it otherwise.
void Take(const base::bridge::mdns::Datagram& datagram,
          const MessageSink& sink) {
  if (datagram.source_port != kMdnsPort) {
    return;
  }
  const auto message = base::bridge::mdns::Decode(datagram.bytes);
  if (!message.has_value()) {
    UMBRA_LOG_TRACE(kCluster, "mdns: dropped a datagram from {}: {}",
                    datagram.source, message.error().message());
    return;
  }
  sink(*message, datagram.source);
}

// Hands every message that arrived on `socket` to `sink`, as Take does.
// Fails when the socket fails to receive.
std::expected<void, base::core::Error> Drain(
    const base::bridge::mdns::Socket& socket, const MessageSink& sink) {
  while (true) {
    auto datagram = socket.Receive();
    if (!datagram.has_value()) {
      return std::unexpected(datagram.error());
    }
    if (!datagram->has_value()) {
      return {};
    }
    Take(**datagram, sink);
  }
}

}  // namespace

std::expected<void, base::core::Error> WaitUntil(
    std::span<const base::bridge::mdns::Socket> sockets,
    Clock::time_point deadline) {
  const Clock::time_point now = Clock::now();
  // When the deadline is already past, the wait is 0, and only looks whether a
  // datagram has arrived. Clock::time_point::max(), no deadline, gives the
  // longest wait.
  const Clock::duration left =
      deadline > now ? deadline - now : Clock::duration::zero();
  const auto wait = std::chrono::ceil<std::chrono::milliseconds>(
      std::min<Clock::duration>(left, kLongestWait));
  return base::bridge::mdns::WaitForDatagrams(sockets, wait);
}

std::expected<void, base::core::Error> ReceiveAll(
    std::span<const base::bridge::mdns::Socket> sockets,
    const MessageSink& sink) {
  for (const base::bridge::mdns::Socket& socket : sockets) {
    if (auto drained = Drain(socket, sink); !drained.has_value()) {
      return drained;
    }
  }
  return {};
}

}  // namespace umbra::network::discovery::internal
