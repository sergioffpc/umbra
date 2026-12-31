// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the Finder searches for a coordinator node.
// include/umbra/network/discovery/finder.h says what it is for.
//
// Next repeats these steps until it is asked to stop:
//
// 1. It forgets the coordinator node if its records have expired.
// 2. It sends the query on every socket, if one is due.
// 3. It returns the coordinator node, if one is ready to be connected to.
// 4. It waits for a message, or for the next time that something is due. Then
//    it hands the browser every message that arrived.

#include "umbra/network/discovery/finder.h"

#include <cstddef>
#include <expected>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "exchange.h"
#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/bridge/mdns/socket.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/discovery/browser.h"
#include "umbra/network/discovery/cluster.h"

namespace umbra::network::discovery {

std::expected<Finder, base::core::Error> Finder::Create(
    std::vector<base::bridge::mdns::Socket> sockets, ClusterName cluster) {
  auto query = base::bridge::mdns::EncodeQuery(kServiceType);
  if (!query.has_value()) {
    return std::unexpected(query.error());
  }
  return Finder(std::move(sockets), std::move(cluster), std::move(*query));
}

Finder::Finder(std::vector<base::bridge::mdns::Socket> sockets,
               ClusterName cluster, std::vector<std::byte> query)
    : sockets_(std::move(sockets)),
      cluster_(std::move(cluster)),
      query_(std::move(query)),
      browser_(cluster_, std::random_device{}(), Clock::now()) {}

std::expected<std::optional<CoordinatorNode>, base::core::Error> Finder::Next(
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
        sockets_, [&](const base::bridge::mdns::Message& message,
                      base::identity::Ipv4Address source) {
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

void Finder::Joined(const CoordinatorNode& coordinator_node) {
  browser_.Joined(coordinator_node);
}

void Finder::Left() { browser_.Left(Clock::now()); }

void Finder::QueryIfDue() {
  const Clock::time_point now = Clock::now();
  if (!browser_.IsQueryDue(now)) {
    return;
  }
  for (const base::bridge::mdns::Socket& socket : sockets_) {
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
  const std::string coordinator_node = Describe(event.coordinator_node);
  switch (event.kind) {
    case BrowseEventKind::kFound:
      UMBRA_LOG_INFO(kCluster, "Found the coordinator node of cluster '{}': {}",
                     cluster_, coordinator_node);
      return;
    case BrowseEventKind::kWithdrawn:
      UMBRA_LOG_INFO(kCluster,
                     "The coordinator node of cluster '{}' on {} withdrew its "
                     "announcement",
                     cluster_, coordinator_node);
      return;
    case BrowseEventKind::kExpired:
      UMBRA_LOG_INFO(kCluster,
                     "The coordinator node of cluster '{}' on {} stopped "
                     "answering; its announcement expired",
                     cluster_, coordinator_node);
      return;
  }
}

}  // namespace umbra::network::discovery
