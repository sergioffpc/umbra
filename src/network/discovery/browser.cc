// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the browser updates what it knows of the coordinator node.
// include/umbra/network/discovery/browser.h explains the search, the records
// and the backoff.
//
// How the browser takes in a response:
//
// 1. Is it a goodbye of the cluster's instance? It is when it holds the
//    instance's PTR, SRV or TXT record at a TTL of 0. The browser then forgets
//    the coordinator node it knows, if the goodbye is that one's, and is done.
//    The goodbye is that one's when its SRV record names the same host and
//    port. Without an SRV record, it has to come from the same address.
// 2. Otherwise the browser looks for the instance's SRV record. A response
//    without one changes nothing.
//    a. The record names the host and port of the coordinator node known. Its
//       TTL starts again. The address stays the first one heard.
//    b. The record names another host or port. The browser forgets the old
//       coordinator node, if it knew one, and reports the new one as found.
//       The new one is ready at once, and the wait after a failed try goes
//       back to 1 s.

#include "umbra/network/discovery/browser.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "names.h"
#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/network/discovery/cluster.h"

namespace umbra::network::discovery {
namespace {

using std::chrono::hours;
using std::chrono::milliseconds;
using std::chrono::seconds;
using ::umbra::base::bridge::mdns::Message;
using ::umbra::base::bridge::mdns::PtrData;
using ::umbra::base::bridge::mdns::SrvData;
using ::umbra::network::discovery::internal::EqualsIgnoringCase;
using ::umbra::network::discovery::internal::FirstLabel;

// The bounds of the random delay before the first query (RFC 6762,
// section 5.2).
constexpr milliseconds kMinFirstQuery{20};
constexpr milliseconds kMaxFirstQuery{120};
// The time between the first two queries, and the longest time between two
// queries. The time doubles after each query (section 5.2).
constexpr seconds kFirstQueryInterval{1};
constexpr hours kMaxQueryInterval{1};
// The refresh queries of a record (section 5.2): the share of the TTL at
// which each goes. The first goes at 80% of the TTL, then one every 5% up to
// 95%.
constexpr Browser::RefreshCount kRefreshes(4);
constexpr std::array<base::quantity::Fraction, kRefreshes.Value()>
    kRefreshShares{
        base::quantity::Fraction(0.80F),
        base::quantity::Fraction(0.85F),
        base::quantity::Fraction(0.90F),
        base::quantity::Fraction(0.95F),
    };
// The wait after the first failed try of a coordinator node, and the longest
// wait. The wait doubles after each failed try
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
constexpr seconds kFirstBackoff{1};
constexpr seconds kMaxBackoff{30};

// Whether `message` withdraws `instance`. It does when it holds, at a TTL
// of 0, a PTR record that points at `instance` or a record of `instance`.
bool IsGoodbye(const Message& message, std::string_view instance) {
  return std::ranges::any_of(message.records, [&](const auto& record) {
    if (record.ttl != seconds::zero()) {
      return false;
    }
    if (const auto* const ptr = std::get_if<PtrData>(&record.data)) {
      return EqualsIgnoringCase(ptr->target, instance);
    }
    return EqualsIgnoringCase(record.name, instance);
  });
}

// The SRV record of an instance in one message. When the message holds
// several, it is the last.
struct InstanceRecords {
  // The SRV record's data, if the message has one.
  std::optional<SrvData> srv;
  // That record's TTL.
  seconds srv_ttl{};
};

// Picks out the SRV record of `instance` in `message`.
InstanceRecords RecordsOf(const Message& message, std::string_view instance) {
  InstanceRecords found;
  for (const auto& record : message.records) {
    if (!EqualsIgnoringCase(record.name, instance)) {
      continue;
    }
    if (const auto* const srv = std::get_if<SrvData>(&record.data)) {
      found.srv = *srv;
      found.srv_ttl = record.ttl;
    }
  }
  return found;
}

}  // namespace

Browser::Browser(const ClusterName& cluster, std::uint64_t seed,
                 Clock::time_point now)
    : instance_name_(internal::InstanceName(cluster.Text())),
      random_(seed),
      query_interval_(kFirstQueryInterval),
      next_try_(now),
      backoff_(kFirstBackoff) {
  std::uniform_int_distribution<Clock::rep> draw(
      Clock::duration(kMinFirstQuery).count(),
      Clock::duration(kMaxFirstQuery).count());
  next_query_ = now + Clock::duration(draw(random_));
}

Clock::time_point Browser::Deadline() const {
  Clock::time_point deadline = std::min(next_query_, RefreshDue());
  if (known_.has_value()) {
    deadline = std::min(deadline, known_->heard + known_->ttl);
  }
  if (const auto usable = UsableCoordinatorNode();
      usable.has_value() && joined_ != usable) {
    deadline = std::min(deadline, next_try_);
  }
  return deadline;
}

bool Browser::IsQueryDue(Clock::time_point now) const {
  return now >= next_query_ || now >= RefreshDue();
}

void Browser::Queried(Clock::time_point now) {
  if (now >= next_query_) {
    next_query_ = now + query_interval_;
    query_interval_ =
        std::min<Clock::duration>(2 * query_interval_, kMaxQueryInterval);
  }
  // One query refreshes every record due. A late query skips the refreshes
  // that it overtakes.
  while (known_.has_value() && now >= RefreshDue()) {
    known_->refreshes += RefreshCount(1);
  }
}

std::vector<BrowseEvent> Browser::Poll(Clock::time_point now) {
  std::vector<BrowseEvent> events;
  if (known_.has_value() && now >= known_->heard + known_->ttl) {
    if (auto forgotten = Forget()) {
      events.push_back({
          .kind = BrowseEventKind::kExpired,
          .coordinator_node = std::move(*forgotten),
      });
    }
  }
  return events;
}

std::vector<BrowseEvent> Browser::Receive(const Message& message,
                                          base::identity::Ipv4Address source,
                                          Clock::time_point now) {
  std::vector<BrowseEvent> events;
  if (message.kind != base::bridge::mdns::MessageKind::kResponse) {
    return events;
  }
  if (IsGoodbye(message, instance_name_)) {
    // A goodbye withdraws only the coordinator node that sends it.
    if (!IsFromKnown(message, source)) {
      return events;
    }
    if (auto forgotten = Forget()) {
      events.push_back({
          .kind = BrowseEventKind::kWithdrawn,
          .coordinator_node = std::move(*forgotten),
      });
    }
    return events;
  }
  if (auto event = Fold(message, source, now)) {
    events.push_back(std::move(*event));
  }
  return events;
}

std::optional<BrowseEvent> Browser::Fold(const Message& message,
                                         base::identity::Ipv4Address source,
                                         Clock::time_point now) {
  const InstanceRecords records = RecordsOf(message, instance_name_);
  if (!records.srv.has_value()) {
    return std::nullopt;
  }
  CoordinatorNode coordinator_node{
      .host = base::identity::HostName(FirstLabel(records.srv->target)),
      .endpoint = {.address = source, .port = records.srv->port},
  };
  // Another coordinator node replaces what is known of the old one.
  if (known_.has_value() && known_->coordinator_node != coordinator_node) {
    Forget();
  }
  // A record of the coordinator node known refreshes it. The coordinator node
  // keeps the address that the browser first heard it from.
  if (known_.has_value()) {
    known_->heard = now;
    known_->ttl = records.srv_ttl;
    known_->refreshes = RefreshCount();
    return std::nullopt;
  }
  known_.emplace(Known{
      .coordinator_node = std::move(coordinator_node),
      .heard = now,
      .ttl = records.srv_ttl,
      .refreshes = RefreshCount(),
  });
  // A new coordinator node is tried at once.
  next_try_ = now;
  backoff_ = kFirstBackoff;
  return BrowseEvent{
      .kind = BrowseEventKind::kFound,
      .coordinator_node = known_->coordinator_node,
  };
}

bool Browser::IsFromKnown(const Message& message,
                          base::identity::Ipv4Address source) const {
  if (!known_.has_value()) {
    return false;
  }
  const CoordinatorNode& known = known_->coordinator_node;
  const InstanceRecords records = RecordsOf(message, instance_name_);
  if (!records.srv.has_value()) {
    return source == known.endpoint.address;
  }
  return EqualsIgnoringCase(FirstLabel(records.srv->target),
                            known.host.Text()) &&
         records.srv->port == known.endpoint.port;
}

std::optional<CoordinatorNode> Browser::Forget() {
  if (!known_.has_value()) {
    return std::nullopt;
  }
  std::optional<CoordinatorNode> forgotten = known_->coordinator_node;
  if (joined_.has_value() && joined_ == known_->coordinator_node) {
    joined_.reset();
  }
  refused_.reset();
  known_.reset();
  return forgotten;
}

Clock::time_point Browser::RefreshDue() const {
  if (!known_.has_value() || known_->refreshes >= kRefreshes) {
    return Clock::time_point::max();
  }
  const base::quantity::Fraction share =
      kRefreshShares.at(static_cast<std::size_t>(known_->refreshes.Value()));
  return known_->heard + std::chrono::duration_cast<Clock::duration>(
                             known_->ttl * double{share.Value()});
}

std::optional<CoordinatorNode> Browser::UsableCoordinatorNode() const {
  if (!known_.has_value() ||
      (refused_.has_value() && refused_ == known_->coordinator_node)) {
    return std::nullopt;
  }
  return known_->coordinator_node;
}

std::optional<CoordinatorNode> Browser::Ready(Clock::time_point now) const {
  std::optional<CoordinatorNode> usable = UsableCoordinatorNode();
  if (!usable.has_value() || joined_ == usable || now < next_try_) {
    return std::nullopt;
  }
  return usable;
}

void Browser::Failed(Clock::time_point now) {
  joined_.reset();
  next_try_ = now + backoff_;
  backoff_ = std::min<Clock::duration>(2 * backoff_, kMaxBackoff);
}

void Browser::Refused() {
  if (known_.has_value()) {
    refused_ = known_->coordinator_node;
  }
}

void Browser::Joined(const CoordinatorNode& coordinator_node) {
  joined_ = coordinator_node;
}

void Browser::Left(Clock::time_point now) {
  joined_.reset();
  next_try_ = now + kFirstBackoff;
  backoff_ = 2 * kFirstBackoff;
}

}  // namespace umbra::network::discovery
