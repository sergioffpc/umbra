// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The worker's search for its coordinator, as a state machine; querying,
// the coordinator's records, the version and the backoff are explained in
// include/umbra/discovery/browser.h.
//
// How a response is taken in:
//   1. A goodbye of the cluster's instance, its PTR, SRV or TXT record at a
//      TTL of 0, ends there: it forgets the coordinator known when it is
//      that coordinator's, by its SRV record's host and port or, without
//      one, by its source.
//   2. Otherwise the instance's SRV and TXT records are picked out. An SRV
//      record that names another coordinator than the one known, by host or
//      port, replaces what is known; then the SRV and the TXT record update
//      it, the address staying the first one heard.
//   3. A coordinator whose SRV and TXT records are both known, and that
//      has not been reported with that protocol, is reported: found, which
//      makes it ready at once with the wait back at 1 s, or, once per
//      coordinator, of another protocol.

#include "umbra/discovery/browser.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "names.h"
#include "umbra/discovery/cluster.h"
#include "umbra/ext/mdns/records.h"

namespace umbra::discovery {
namespace {

using std::chrono::hours;
using std::chrono::milliseconds;
using std::chrono::seconds;
using ::umbra::discovery::internal::EqualsIgnoringCase;
using ::umbra::discovery::internal::FirstLabel;
using ::umbra::ext::mdns::Message;
using ::umbra::ext::mdns::PtrData;
using ::umbra::ext::mdns::SrvData;
using ::umbra::ext::mdns::TxtData;

// The random delay before the first query (RFC 6762, section 5.2).
constexpr milliseconds kMinFirstQuery{20};
constexpr milliseconds kMaxFirstQuery{120};
// The time between the first two queries, which doubles up to the longest
// (section 5.2).
constexpr seconds kFirstQueryInterval{1};
constexpr hours kMaxQueryInterval{1};
// The refresh queries of a record: at 80% of its TTL, then every 5% up to
// 95% (section 5.2).
constexpr int kRefreshes = 4;
constexpr int kFirstRefreshPercent = 80;
constexpr int kRefreshStepPercent = 5;
constexpr int kPercent = 100;
// The wait after the first failed try to connect, which doubles up to the
// longest (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
constexpr seconds kFirstBackoff{1};
constexpr seconds kMaxBackoff{30};

// Whether `message` withdraws `instance`: a PTR record pointing at it, or a
// record of its own, at a TTL of 0.
bool IsGoodbye(const Message& message, std::string_view instance) {
  return std::ranges::any_of(message.records, [&](const auto& record) {
    if (record.ttl != 0) {
      return false;
    }
    if (const auto* ptr = std::get_if<PtrData>(&record.data)) {
      return EqualsIgnoringCase(ptr->target, instance);
    }
    return EqualsIgnoringCase(record.name, instance);
  });
}

// The value of `key` among `txt`'s strings, keys compared without regard to
// case (RFC 6763, section 6.4); empty when it has none.
std::string TxtValue(const TxtData& txt, std::string_view key) {
  const auto entry =
      std::ranges::find_if(txt.entries, [&](const auto& candidate) {
        return EqualsIgnoringCase(candidate.key, key);
      });
  return entry == txt.entries.end() ? std::string() : entry->value;
}

// The SRV and TXT records of an instance in one message, the last of each.
struct InstanceRecords {
  // Its SRV record's data, if the message has one.
  std::optional<SrvData> srv;
  // That record's TTL, in seconds.
  std::uint32_t srv_ttl = 0;
  // Its TXT record's data, if the message has one.
  std::optional<TxtData> txt;
};

// The records of `instance` in `message`.
InstanceRecords RecordsOf(const Message& message, std::string_view instance) {
  InstanceRecords found;
  for (const auto& record : message.records) {
    if (!EqualsIgnoringCase(record.name, instance)) {
      continue;
    }
    if (const auto* srv = std::get_if<SrvData>(&record.data)) {
      found.srv = *srv;
      found.srv_ttl = record.ttl;
    } else if (const auto* txt = std::get_if<TxtData>(&record.data)) {
      found.txt = *txt;
    }
  }
  return found;
}

}  // namespace

Browser::Browser(std::string_view cluster, std::uint32_t protocol,
                 std::uint64_t seed, Clock::time_point now)
    : instance_name_(internal::InstanceName(cluster)),
      protocol_(std::to_string(protocol)),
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
  if (known_.has_value() && known_->coordinator.has_value()) {
    deadline = std::min(deadline, known_->heard + known_->ttl);
  }
  if (const auto usable = UsableCoordinator();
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
  // One query refreshes every record due; a late one skips the refreshes
  // it overtook.
  while (known_.has_value() && now >= RefreshDue()) {
    ++known_->refreshes;
  }
}

std::vector<BrowseEvent> Browser::Poll(Clock::time_point now) {
  std::vector<BrowseEvent> events;
  if (known_.has_value() && known_->coordinator.has_value() &&
      now >= known_->heard + known_->ttl) {
    if (auto forgotten = Forget()) {
      events.push_back({
          .kind = BrowseEventKind::kExpired,
          .coordinator = std::move(*forgotten),
          .protocol = {},
      });
    }
  }
  return events;
}

std::vector<BrowseEvent> Browser::Receive(const Message& message,
                                          ext::mdns::Ipv4Address source,
                                          Clock::time_point now) {
  std::vector<BrowseEvent> events;
  if (message.kind != ext::mdns::MessageKind::kResponse) {
    return events;
  }
  if (IsGoodbye(message, instance_name_)) {
    // A goodbye withdraws only the coordinator that sends it.
    if (!IsFromKnown(message, source)) {
      return events;
    }
    if (auto forgotten = Forget()) {
      events.push_back({
          .kind = BrowseEventKind::kWithdrawn,
          .coordinator = std::move(*forgotten),
          .protocol = {},
      });
    }
    return events;
  }
  Fold(message, source, now);
  if (auto event = Complete(now)) {
    events.push_back(std::move(*event));
  }
  return events;
}

void Browser::Fold(const Message& message, ext::mdns::Ipv4Address source,
                   Clock::time_point now) {
  const InstanceRecords records = RecordsOf(message, instance_name_);
  if (records.srv.has_value()) {
    Coordinator coordinator{
        .host = FirstLabel(records.srv->target),
        .address = source,
        .port = records.srv->port,
    };
    // Another coordinator replaces what was known of the old one; the
    // first SRV record heard completes what a TXT record began.
    if (!known_.has_value() || (known_->coordinator.has_value() &&
                                known_->coordinator != coordinator)) {
      Forget();
      known_.emplace();
    }
    if (!known_->coordinator.has_value()) {
      known_->coordinator = std::move(coordinator);
    }
    known_->heard = now;
    known_->ttl = seconds(records.srv_ttl);
    known_->refreshes = 0;
  }
  if (records.txt.has_value()) {
    if (!known_.has_value()) {
      known_.emplace();
    }
    known_->protocol = TxtValue(*records.txt, kProtocolKey);
  }
}

bool Browser::IsFromKnown(const Message& message,
                          ext::mdns::Ipv4Address source) const {
  if (!known_.has_value() || !known_->coordinator.has_value()) {
    return false;
  }
  const Coordinator& known = *known_->coordinator;
  const InstanceRecords records = RecordsOf(message, instance_name_);
  if (!records.srv.has_value()) {
    return source == known.address;
  }
  return EqualsIgnoringCase(FirstLabel(records.srv->target), known.host) &&
         records.srv->port == known.port;
}

std::optional<BrowseEvent> Browser::Complete(Clock::time_point now) {
  if (!known_.has_value() || !known_->coordinator.has_value() ||
      !known_->protocol.has_value() || known_->reported == known_->protocol) {
    return std::nullopt;
  }
  known_->reported = known_->protocol;
  const Coordinator& coordinator = *known_->coordinator;
  if (*known_->protocol == protocol_) {
    // A new coordinator is tried at once.
    next_try_ = now;
    backoff_ = kFirstBackoff;
    return BrowseEvent{
        .kind = BrowseEventKind::kFound,
        .coordinator = coordinator,
        .protocol = {},
    };
  }
  if (std::ranges::contains(mismatched_, coordinator)) {
    return std::nullopt;
  }
  mismatched_.push_back(coordinator);
  return BrowseEvent{
      .kind = BrowseEventKind::kMismatch,
      .coordinator = coordinator,
      .protocol = *known_->protocol,
  };
}

std::optional<Coordinator> Browser::Forget() {
  if (!known_.has_value()) {
    return std::nullopt;
  }
  std::optional<Coordinator> forgotten;
  if (known_->reported.has_value()) {
    forgotten = known_->coordinator;
  }
  if (joined_.has_value() && joined_ == known_->coordinator) {
    joined_.reset();
  }
  refused_.reset();
  known_.reset();
  return forgotten;
}

Clock::time_point Browser::RefreshDue() const {
  if (!known_.has_value() || !known_->coordinator.has_value() ||
      known_->refreshes >= kRefreshes) {
    return Clock::time_point::max();
  }
  const int percent =
      kFirstRefreshPercent + (kRefreshStepPercent * known_->refreshes);
  return known_->heard + (known_->ttl * percent / kPercent);
}

std::optional<Coordinator> Browser::UsableCoordinator() const {
  if (!known_.has_value() || known_->protocol != protocol_ ||
      (refused_.has_value() && refused_ == known_->coordinator)) {
    return std::nullopt;
  }
  return known_->coordinator;
}

std::optional<Coordinator> Browser::Ready(Clock::time_point now) const {
  std::optional<Coordinator> usable = UsableCoordinator();
  if (!usable.has_value() || joined_ == usable || now < next_try_) {
    return std::nullopt;
  }
  return usable;
}

void Browser::Failed(Clock::time_point now) {
  next_try_ = now + backoff_;
  backoff_ = std::min<Clock::duration>(2 * backoff_, kMaxBackoff);
}

void Browser::Refused() {
  if (known_.has_value()) {
    refused_ = known_->coordinator;
  }
}

void Browser::Joined(const Coordinator& coordinator) {
  joined_ = coordinator;
  backoff_ = kFirstBackoff;
}

void Browser::Left(Clock::time_point now) {
  joined_.reset();
  next_try_ = now + kFirstBackoff;
  backoff_ = 2 * kFirstBackoff;
}

}  // namespace umbra::discovery
