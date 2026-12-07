// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render node's search for its coordinator over the network, declared in
// include/umbra/discovery/finder.h.
//
// How Next searches:
//   1. Forget the coordinator if its records expired, and send the query if
//      one is due.
//   2. Return the coordinator if one is ready.
//   3. Wait for the browser's next deadline or a datagram, then hand the
//      browser every message heard, and start again; stop once asked.

#include "umbra/discovery/finder.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "exchange.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/discovery/browser.h"
#include "umbra/discovery/cluster.h"
#include "umbra/ext/mdns/records.h"
#include "umbra/ext/mdns/socket.h"

namespace umbra::discovery {

std::expected<Finder, core::Error> Finder::Create(
    std::vector<ext::mdns::Socket> sockets, std::string_view cluster,
    std::uint32_t protocol) {
  auto query = ext::mdns::EncodeQuery(kServiceType);
  if (!query.has_value()) {
    return std::unexpected(query.error());
  }
  return Finder(std::move(sockets), cluster, protocol, std::move(*query));
}

Finder::Finder(std::vector<ext::mdns::Socket> sockets, std::string_view cluster,
               std::uint32_t protocol, std::vector<std::byte> query)
    : sockets_(std::move(sockets)),
      cluster_(cluster),
      protocol_(protocol),
      query_(std::move(query)),
      browser_(cluster, protocol, std::random_device{}(), Clock::now()) {}

std::expected<std::optional<Coordinator>, core::Error> Finder::Next(
    const std::function<bool()>& should_stop) {
  while (!should_stop()) {
    Report(browser_.Poll(Clock::now()));
    QueryIfDue();
    if (auto ready = browser_.Ready(Clock::now())) {
      return ready;
    }
    if (auto waited = internal::WaitUntil(sockets_, browser_.Deadline());
        !waited.has_value()) {
      return std::unexpected(waited.error());
    }
    auto received = internal::ReceiveAll(
        sockets_,
        [&](const ext::mdns::Message& message, ext::mdns::Ipv4Address source) {
          Report(browser_.Receive(message, source, Clock::now()));
        });
    if (!received.has_value()) {
      return std::unexpected(received.error());
    }
  }
  return std::nullopt;
}

void Finder::Failed() { browser_.Failed(Clock::now()); }

void Finder::Refused() { browser_.Refused(); }

void Finder::Joined(const Coordinator& coordinator) {
  browser_.Joined(coordinator);
}

void Finder::Left() { browser_.Left(Clock::now()); }

void Finder::QueryIfDue() {
  const Clock::time_point now = Clock::now();
  if (!browser_.IsQueryDue(now)) {
    return;
  }
  for (const ext::mdns::Socket& socket : sockets_) {
    if (auto sent = socket.Send(query_); !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "mdns: no query on {}: {}",
                      socket.interface_name(), sent.error().message());
    }
  }
  browser_.Queried(now);
}

void Finder::Report(const std::vector<BrowseEvent>& events) const {
  for (const BrowseEvent& event : events) {
    Report(event);
  }
}

void Finder::Report(const BrowseEvent& event) const {
  const std::string coordinator = Describe(event.coordinator);
  switch (event.kind) {
    case BrowseEventKind::kFound:
      UMBRA_LOG_INFO(kCluster, "Found the coordinator of cluster '{}': {}",
                     cluster_, coordinator);
      return;
    case BrowseEventKind::kMismatch:
      UMBRA_LOG_WARNING(kCluster,
                        "ignoring the coordinator of cluster '{}' on {}: it "
                        "speaks protocol {}, this render node {}",
                        cluster_, coordinator,
                        event.protocol.empty() ? "unknown" : event.protocol,
                        protocol_);
      return;
    case BrowseEventKind::kWithdrawn:
      UMBRA_LOG_INFO(kCluster,
                     "The coordinator of cluster '{}' on {} withdrew its "
                     "announcement",
                     cluster_, coordinator);
      return;
    case BrowseEventKind::kExpired:
      UMBRA_LOG_INFO(kCluster,
                     "The coordinator of cluster '{}' on {} stopped "
                     "answering; its announcement expired",
                     cluster_, coordinator);
      return;
  }
}

}  // namespace umbra::discovery
