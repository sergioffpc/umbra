// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the responder steps through a claim, and how it compares two probes.
// include/umbra/network/discovery/responder.h explains probing, announcing and
// answering.
//
// How Poll steps through the claim:
//
// 1. Probing. At each deadline, Poll returns a probe, until it has returned
//    three. At the deadline after the third, the name is the coordinator
//    node's.
// 2. Announcing. Poll returns the announcement at once, and again a second
//    later. The claim is then over.
// 3. Answering. Whenever an answer is due, Poll returns the announcement. Every
//    announcement answers all the queries that wait, since it holds all the
//    records and everyone hears it.
//
// How the responder breaks a tie between two probes (RFC 6762, section 8.2).
// Both machines have to compare the same bytes, those of the records as they
// travel in a message. But the bridge hands over decoded fields. So the
// responder builds the bytes again:
//
// 1. An SRV record is its priority, weight, port and target name. The bridge
//    leaves out the priority and the weight. The responder takes them as 0,
//    which is what umbra writes. The name is written out in full, where a
//    message may shorten it.
// 2. A TXT record is its strings, each after its length. A string without a
//    value is written without its `=`.
// 3. It sorts each side's records by type, then by data.
// 4. It compares the two sorted lists record by record, and byte by byte. Equal
//    lists are the coordinator node's own probe. Otherwise the list that is
//    later in that order wins.

#include "umbra/network/discovery/responder.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "names.h"
#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/discovery/cluster.h"

namespace umbra::network::discovery {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;
using ::umbra::base::bridge::mdns::Message;
using ::umbra::base::bridge::mdns::PtrData;
using ::umbra::base::bridge::mdns::RecordType;
using ::umbra::base::bridge::mdns::Section;
using ::umbra::base::bridge::mdns::SrvData;
using ::umbra::base::bridge::mdns::TxtData;
using ::umbra::base::bridge::mdns::TxtEntry;
using ::umbra::network::discovery::internal::EqualsIgnoringCase;
using ::umbra::network::discovery::internal::FirstLabel;

// How many probes claim a name, and the time between them (RFC 6762,
// section 8.1). The same time follows the last probe. An answer within it
// means a conflict.
constexpr Responder::ProbeCount kProbes(3);
constexpr milliseconds kProbeInterval{250};
// The longest random wait before the first probe (section 8.1).
constexpr milliseconds kMaxProbeDelay{250};
// How long a machine that loses a tie-break waits before it probes again
// (section 8.2).
constexpr seconds kTieBreakDelay{1};
// How many unsolicited announcements follow the probes, and the time
// between them (section 8.3).
constexpr Responder::AnnouncementCount kAnnouncements(2);
constexpr seconds kAnnouncementInterval{1};
// The shortest time between an announcement and an answer after it, and the
// same for an answer to a probe (section 6).
constexpr seconds kAnswerInterval{1};
constexpr milliseconds kProbeAnswerInterval{250};
// The bounds of the random delay before an answer to a question for a
// shared record (section 6). The shared record is the PTR record of the
// service type.
constexpr milliseconds kMinSharedDelay{20};
constexpr milliseconds kMaxSharedDelay{120};
// The TTL of a PTR record of the service type, as the bridge announces it
// (section 10). A known answer with half of the TTL left suppresses the
// answer (section 7.1).
constexpr seconds kPtrTtl{4500};

// One record proposed for the name, as the tie-break compares it: its type,
// then its data as on the wire. All records are of class IN.
struct Proposed {
  // The record's type, by its number on the wire.
  std::uint16_t type = 0;
  // The record's data, uncompressed.
  std::vector<std::byte> data;

  // Orders by type first, then by data as unsigned bytes. The shorter data
  // comes first when one is a prefix of the other (RFC 6762, section 8.2).
  friend auto operator<=>(const Proposed&, const Proposed&) = default;
};

// Writes `text` after its length, in one byte, as a label or a TXT string
// is written. The caller checks that `text` is at most 255 bytes.
std::vector<std::byte> Counted(std::string_view text) {
  std::vector<std::byte> bytes;
  bytes.reserve(text.size() + 1);
  bytes.push_back(static_cast<std::byte>(text.size()));
  for (const char byte : text) {
    bytes.push_back(static_cast<std::byte>(byte));
  }
  return bytes;
}

// Builds the data of an SRV record of `srv`:
// - a priority and weight of 0;
// - the port, big-endian;
// - the target uncompressed, each label after its length, then the root's 0.
Proposed SrvRecord(const SrvData& srv) {
  constexpr unsigned kByteBits = 8;
  constexpr unsigned kByteMask = 0xffU;
  // The port as the record's data holds it, a number.
  const unsigned port = std::to_underlying(srv.port);
  Proposed record{
      .type = static_cast<std::uint16_t>(RecordType::kSrv),
      .data =
          {
              std::byte{0},
              std::byte{0},
              std::byte{0},
              std::byte{0},
              static_cast<std::byte>(port >> kByteBits),
              static_cast<std::byte>(port & kByteMask),
          },
  };
  std::string_view name = srv.target;
  while (!name.empty()) {
    const std::size_t dot = std::min(name.find('.'), name.size());
    const std::vector<std::byte> label = Counted(name.substr(0, dot));
    record.data.insert(record.data.end(), label.begin(), label.end());
    name.remove_prefix(std::min(dot + 1, name.size()));
  }
  record.data.push_back(std::byte{0});
  return record;
}

// Builds the data of a TXT record of `entries`: each string after its
// length. With no entries, the data is one empty string (RFC 6763,
// section 6.1).
Proposed TxtRecord(std::span<const TxtEntry> entries) {
  Proposed record{
      .type = static_cast<std::uint16_t>(RecordType::kTxt),
      .data = {},
  };
  for (const TxtEntry& entry : entries) {
    const std::vector<std::byte> text = Counted(
        entry.value.empty() ? entry.key
                            : std::format("{}={}", entry.key, entry.value));
    record.data.insert(record.data.end(), text.begin(), text.end());
  }
  if (entries.empty()) {
    record.data.push_back(std::byte{0});
  }
  return record;
}

// The records that `message` proposes for `name` in its authority section,
// sorted for the tie-break. Empty when `message` is not a probe for the
// name.
std::vector<Proposed> ProposedFor(const Message& message,
                                  std::string_view name) {
  std::vector<Proposed> proposed;
  for (const auto& record : message.records) {
    if (record.section != Section::kAuthority ||
        !EqualsIgnoringCase(record.name, name)) {
      continue;
    }
    if (const auto* const srv = std::get_if<SrvData>(&record.data)) {
      proposed.push_back(SrvRecord(*srv));
    } else if (const auto* const txt = std::get_if<TxtData>(&record.data)) {
      proposed.push_back(TxtRecord(txt->entries));
    }
  }
  std::ranges::sort(proposed);
  return proposed;
}

// The records that a message holds of a name, and who holds them.
struct Claim {
  // The SRV and TXT records, sorted.
  std::vector<Proposed> records;
  // The machine that sent them. Its host comes from the SRV record, if the
  // message holds one.
  Rival rival;
};

// The records of `name` that `message` holds in any section, and the
// machine that holds them. The records are sorted, as the tie-break compares
// them. Nullopt when `message`, from `source`, holds none. A goodbye's
// records, at a TTL of 0, claim nothing.
std::optional<Claim> ClaimOf(const Message& message, std::string_view name,
                             base::identity::Ipv4Address source) {
  std::optional<Claim> claim;
  for (const auto& record : message.records) {
    if (record.ttl == seconds::zero() ||
        !EqualsIgnoringCase(record.name, name)) {
      continue;
    }
    if (!claim.has_value()) {
      claim = Claim{.records = {}, .rival = {.host = {}, .address = source}};
    }
    if (const auto* const srv = std::get_if<SrvData>(&record.data)) {
      claim->rival.host = base::identity::HostName(FirstLabel(srv->target));
      claim->records.push_back(SrvRecord(*srv));
    } else if (const auto* const txt = std::get_if<TxtData>(&record.data)) {
      claim->records.push_back(TxtRecord(txt->entries));
    }
  }
  if (claim.has_value()) {
    std::ranges::sort(claim->records);
  }
  return claim;
}

// The SRV and TXT records that `instance` proposes and announces as its
// own, sorted for the tie-break.
std::vector<Proposed> OwnRecords(const base::bridge::mdns::Instance& instance) {
  std::vector<Proposed> own = {
      SrvRecord({
          .port = instance.port,
          .target = std::format("{}.local.", instance.host),
      }),
      TxtRecord(instance.txt),
  };
  std::ranges::sort(own);
  return own;
}

// Whether `message` holds a known answer: the PTR record of the service
// type that points at `name`, with at least half its TTL left.
bool HasKnownAnswer(const Message& message, std::string_view name) {
  return std::ranges::any_of(message.records, [&](const auto& record) {
    const auto* const ptr = std::get_if<PtrData>(&record.data);
    return ptr != nullptr && record.section == Section::kAnswer &&
           EqualsIgnoringCase(record.name, kServiceType) &&
           EqualsIgnoringCase(ptr->target, name) && record.ttl >= kPtrTtl / 2;
  });
}

// Whether a question of `type` asks for an instance's own records, its SRV
// or TXT record.
bool IsInstanceQuestion(RecordType type) {
  return type == RecordType::kAny || type == RecordType::kSrv ||
         type == RecordType::kTxt;
}

// Whether a question of `type` asks for the PTR records of the service
// type.
bool IsPointerQuestion(RecordType type) {
  return type == RecordType::kAny || type == RecordType::kPtr;
}

}  // namespace

std::string Describe(const Rival& rival) {
  return rival.host.IsEmpty()
             ? std::format("{}", rival.address)
             : std::format("{} ({})", rival.host, rival.address);
}

Responder::Responder(base::bridge::mdns::Instance instance, std::uint64_t seed,
                     Clock::time_point now)
    : instance_(std::move(instance)),
      instance_name_(internal::InstanceName(instance_.name)),
      random_(seed) {
  next_ = now + Jitter(Clock::duration::zero(), kMaxProbeDelay);
}

Clock::time_point Responder::Deadline() const {
  switch (state_) {
    case ResponderState::kProbing:
      return next_;
    case ResponderState::kAnnouncing:
    case ResponderState::kAnnounced:
      return std::min(next_, answer_.value_or(Clock::time_point::max()));
    case ResponderState::kConflict:
      break;
  }
  return Clock::time_point::max();
}

std::optional<Outgoing> Responder::Poll(Clock::time_point now) {
  switch (state_) {
    case ResponderState::kProbing:
      if (now < next_) {
        return std::nullopt;
      }
      if (probes_sent_ < kProbes) {
        probes_sent_ += ProbeCount(1);
        next_ = now + kProbeInterval;
        return Outgoing::kProbe;
      }
      // Nobody answered the probes, so the name is the coordinator node's.
      state_ = ResponderState::kAnnouncing;
      next_ = now;
      return PollAnnouncements(now);
    case ResponderState::kAnnouncing:
    case ResponderState::kAnnounced:
      return PollAnnouncements(now);
    case ResponderState::kConflict:
      break;
  }
  return std::nullopt;
}

std::optional<Outgoing> Responder::PollAnnouncements(Clock::time_point now) {
  const bool unsolicited =
      state_ == ResponderState::kAnnouncing && now >= next_;
  const bool answer = answer_.has_value() && now >= *answer_;
  if (!unsolicited && !answer) {
    return std::nullopt;
  }
  if (unsolicited) {
    announcements_sent_ += AnnouncementCount(1);
    if (announcements_sent_ < kAnnouncements) {
      next_ = now + kAnnouncementInterval;
    } else {
      state_ = ResponderState::kAnnounced;
      next_ = Clock::time_point::max();
    }
  }
  // One announcement answers every pending query, whenever it is due.
  answer_.reset();
  last_sent_ = now;
  return Outgoing::kAnnouncement;
}

std::optional<Rival> Responder::Receive(const Message& message,
                                        base::identity::Ipv4Address source,
                                        Clock::time_point now) {
  if (state_ == ResponderState::kConflict) {
    return std::nullopt;
  }
  if (message.kind == base::bridge::mdns::MessageKind::kResponse) {
    return ReceiveResponse(message, source, now);
  }
  ReceiveQuery(message, now);
  return std::nullopt;
}

std::optional<Rival> Responder::ReceiveResponse(
    const Message& message, base::identity::Ipv4Address source,
    Clock::time_point now) {
  const std::optional<Claim> claim = ClaimOf(message, instance_name_, source);
  if (!claim.has_value()) {
    return std::nullopt;
  }
  if (state_ == ResponderState::kProbing) {
    // Any answer while probing is another machine's, even one equal to the
    // coordinator node's own records. A probing coordinator node sends no
    // response.
    state_ = ResponderState::kConflict;
    conflict_ = claim->rival;
    return claim->rival;
  }
  const std::vector<Proposed> own = OwnRecords(instance_);
  if (std::ranges::all_of(claim->records, [&](const Proposed& record) {
        return std::ranges::contains(own, record);
      })) {
    // The coordinator node's own announcement, which the system loops back.
    return std::nullopt;
  }
  if (std::ranges::contains(rivals_, claim->rival)) {
    return std::nullopt;
  }
  // Announces the name again, once per rival. A render node then hears the
  // coordinator node last, and goes by its records. An answer to every
  // announcement of the rival would have two coordinator nodes announce at each
  // other without end.
  ScheduleAnswer(now, kProbeAnswerInterval);
  rivals_.push_back(claim->rival);
  return claim->rival;
}

void Responder::ReceiveQuery(const Message& message, Clock::time_point now) {
  const std::vector<Proposed> theirs = ProposedFor(message, instance_name_);
  if (state_ == ResponderState::kProbing) {
    const std::vector<Proposed> own = OwnRecords(instance_);
    // Equal lists are the coordinator node's own probe. A later list wins.
    if (!theirs.empty() &&
        std::lexicographical_compare_three_way(
            own.begin(), own.end(), theirs.begin(), theirs.end()) < 0) {
      probes_sent_ = ProbeCount();
      next_ = now + kTieBreakDelay;
    }
    return;
  }
  bool unique = false;
  bool shared = false;
  for (const auto& question : message.questions) {
    unique = unique || (EqualsIgnoringCase(question.name, instance_name_) &&
                        IsInstanceQuestion(question.type));
    shared = shared || (EqualsIgnoringCase(question.name, kServiceType) &&
                        IsPointerQuestion(question.type));
  }
  if (unique) {
    ScheduleAnswer(now, theirs.empty() ? Clock::duration(kAnswerInterval)
                                       : Clock::duration(kProbeAnswerInterval));
  } else if (shared && !HasKnownAnswer(message, instance_name_)) {
    ScheduleAnswer(now + Jitter(kMinSharedDelay, kMaxSharedDelay),
                   kAnswerInterval);
  }
}

void Responder::ScheduleAnswer(Clock::time_point earliest,
                               Clock::duration interval) {
  Clock::time_point due = earliest;
  if (last_sent_.has_value()) {
    due = std::max(due, *last_sent_ + interval);
  }
  answer_ = answer_.has_value() ? std::min(*answer_, due) : due;
}

Clock::duration Responder::Jitter(Clock::duration low, Clock::duration high) {
  std::uniform_int_distribution<Clock::rep> draw(low.count(), high.count());
  return Clock::duration(draw(random_));
}

}  // namespace umbra::network::discovery
