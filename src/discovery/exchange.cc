// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The waits and receives that the drivers of discovery share, declared in
// src/discovery/exchange.h.

#include "exchange.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <span>

#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/discovery/cluster.h"
#include "umbra/ext/mdns/records.h"
#include "umbra/ext/mdns/socket.h"

namespace umbra::discovery::internal {
namespace {

// The port of every mDNS responder (RFC 6762, section 6).
constexpr std::uint16_t kMdnsPort = 5353;

// Hands `datagram` to `sink` as a message, if the datagram is a
// responder's and decodes. Drops it otherwise.
void Take(const ext::mdns::Datagram& datagram, const MessageSink& sink) {
  if (datagram.source_port != kMdnsPort) {
    return;
  }
  const auto message = ext::mdns::Decode(datagram.bytes);
  if (!message.has_value()) {
    UMBRA_LOG_TRACE(kCluster, "mdns: dropped a datagram from {}: {}",
                    ext::mdns::ToString(datagram.source),
                    message.error().message());
    return;
  }
  sink(*message, datagram.source);
}

// Hands every message that arrived on `socket` to `sink`, as Take does.
// Fails when the socket fails to receive.
std::expected<void, core::Error> Drain(const ext::mdns::Socket& socket,
                                       const MessageSink& sink) {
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

std::expected<void, core::Error> WaitUntil(
    std::span<const ext::mdns::Socket> sockets, Clock::time_point deadline) {
  const Clock::time_point now = Clock::now();
  // A deadline already past polls without waiting. Clock::time_point::max()
  // waits the longest.
  const Clock::duration left =
      deadline > now ? deadline - now : Clock::duration::zero();
  const auto wait = std::chrono::ceil<std::chrono::milliseconds>(
      std::min<Clock::duration>(left, kLongestWait));
  return ext::mdns::WaitForDatagrams(sockets, wait);
}

std::expected<void, core::Error> ReceiveAll(
    std::span<const ext::mdns::Socket> sockets, const MessageSink& sink) {
  for (const ext::mdns::Socket& socket : sockets) {
    if (auto drained = Drain(socket, sink); !drained.has_value()) {
      return drained;
    }
  }
  return {};
}

}  // namespace umbra::discovery::internal
