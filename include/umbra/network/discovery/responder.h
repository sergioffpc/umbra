// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator node's half of discovery, as a state machine. It claims the
// name of the cluster on the link, announces it, and answers the queries for
// it. So every render node of the cluster finds the coordinator node. The state
// machine sends nothing itself. It says which message is due and when, and
// takes the messages that the coordinator node hears. So a test drives it
// without a network or a clock. Announcer
// (include/umbra/network/discovery/announcer.h) drives it over the sockets of
// include/umbra/base/bridge/mdns/socket.h. What a cluster is, and how a render
// node finds it, is in include/umbra/network/discovery/cluster.h.
//
// The claim moves through four states:
//
//   kProbing ──► kAnnouncing ──► kAnnounced
//      │
//      └──► kConflict
//
// Probing (RFC 6762, section 8.1). Before a machine announces a name, it asks
// the link whether anyone owns the name:
//
// 1. The machine waits a random 0 to 250 ms. So machines powered on together
//    do not probe in step.
// 2. It sends three probes, 250 ms apart. Each probe is a query for the name,
//    with the proposed records in its authority section.
// 3. It waits 250 ms after the last probe.
//
// A response that holds a record of the name, from anyone, means the name is
// taken. A goodbye, at a TTL of 0, does not count. The coordinator node then
// refuses to start, and names the machine that answered. It does not take
// another name (docs/adr/0024-workers-find-their-coordinator-by-mdns.md). A
// failed coordinator node answers no probe. So a new coordinator node takes the
// name at once, whatever the caches still hold.
//
// Simultaneous probes (section 8.2). Two machines that probe for one name at
// the same time each hear the other's probe. A probe is a query, not a
// response, so neither machine sees a conflict. They break the tie by their
// proposed records:
//
// 1. Each side sorts its records by class, type and data.
// 2. The two sides compare their records as sequences of unsigned bytes.
// 3. The machine whose records are lexicographically later wins and goes on.
// 4. The other machine waits one second and probes again. By then the winner
//    has announced. So the second probe draws an answer, and the loser
//    refuses to start.
//
// A probe whose records equal the coordinator node's own is its own probe. The
// system loops it back (IP_MULTICAST_LOOP), and the responder ignores it.
//
// Announcing (section 8.3). Once the name is its own, the coordinator node
// sends its records unsolicited twice, one second apart. So every cache on the
// link learns them, even when one message is lost.
//
// Answering (section 6). The coordinator node then answers every query for its
// records with the announcement:
//
// - A question for the instance name gets an answer at once. Only the
//   coordinator node owns the instance's SRV and TXT records.
// - A question for the PTR records of the service type gets an answer after a
//   random 20 to 120 ms. Many machines answer it, and the delay keeps their
//   answers apart.
// - The coordinator node answers at most once per second (section 6.2). It
//   answers a probe as often as every 250 ms, to defend its name quickly.
// - The coordinator node does not answer a query that lists its PTR record with
//   at least half its TTL left. The asker knows that record already. This is
//   known-answer suppression (section 7.1).
//
// Conflicts after announcing (section 9). Another machine may respond with
// records of the name that differ from the coordinator node's. The responder
// reports each such machine once, for a warning. The coordinator node then
// announces again, as soon as the 250 ms rate allows. The cache-flush bit of
// its SRV and TXT records makes every cache drop the rival's records.
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762. The sections used: responding
//   (6), its rate (6.2), known-answer suppression (7.1), probing (8.1), the
//   tie-break of simultaneous probes (8.2), announcing (8.3), and conflicts
//   after announcing (9).

#pragma once

#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/index.h"
#include "umbra/network/discovery/cluster.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::discovery {

// Where the coordinator node stands in claiming its name.
enum class ResponderState : std::uint8_t {
  // The coordinator node sends its probes, or waits for answers to them.
  kProbing,
  // The name is the coordinator node's. It sends its two unsolicited
  // announcements, and answers queries.
  kAnnouncing,
  // Both announcements are sent. The coordinator node answers queries until it
  // withdraws the name.
  kAnnounced,
  // Another machine owns the name. The responder sends nothing more.
  kConflict,
};

// The message that Poll says is due. The bridge encodes the bytes, with
// base::bridge::mdns::EncodeProbe and EncodeAnnouncement of the instance.
enum class Outgoing : std::uint8_t {
  // A probe for the instance name.
  kProbe,
  // The announcement of the instance, sent unsolicited or as an answer.
  kAnnouncement,
};

// A machine other than the coordinator node that announces the cluster's name.
struct Rival {
  // The label of the host that the rival's SRV record names, such as
  // "render-02". Empty when the rival's response held no SRV record of the
  // name.
  base::identity::HostName host;
  // The address that the rival's response came from.
  base::identity::Ipv4Address address;

  // Two rivals are the same machine when their host and address are the
  // same.
  friend bool operator==(const Rival&, const Rival&) = default;
};

// Describes `rival` for messages to people, such as
// "render-02 (192.168.1.8)". It gives the address alone when the host is
// unknown.
[[nodiscard]] std::string Describe(const Rival& rival);

// The coordinator node's claim to the name of its cluster, from its first probe
// to its last answer. It is not thread-safe: one thread drives it.
class Responder {
 public:
  // Is the tag of the probes that claim a name.
  struct Probe {
    using Rep = std::uint32_t;
  };
  // Is the tag of the unsolicited announcements that follow the probes.
  struct Announcement {
    using Rep = std::uint32_t;
  };
  // How many probes went out.
  using ProbeCount = base::quantity::Count<Probe>;
  // How many unsolicited announcements went out.
  using AnnouncementCount = base::quantity::Count<Announcement>;

  // Claims `instance`, whose name is the cluster's, starting at `now`.
  // `seed` draws the random delays. A test fixes the seed so that the delays
  // repeat. The responder never compares `instance`'s addresses, and they
  // may be empty. Each socket announces its own address.
  Responder(base::bridge::mdns::Instance instance, std::uint64_t seed,
            Clock::time_point now);

  // See state_.
  [[nodiscard]] ResponderState state() const { return state_; }

  // The machine that answered a probe, once state() is kConflict. Nullopt
  // before then.
  [[nodiscard]] const std::optional<Rival>& conflict() const
      UMBRA_LIFETIMEBOUND {
    return conflict_;
  }

  // When the next message is due, for Poll to send. Clock::time_point::max()
  // when no message is due, until a query arrives.
  [[nodiscard]] Clock::time_point Deadline() const;

  // Returns the message due at `now`, if one is, and moves to the state
  // that follows from sending it. Once the probes go unanswered, the first
  // announcement is due at once. The caller calls Poll again until it
  // returns nullopt.
  [[nodiscard]] std::optional<Outgoing> Poll(Clock::time_point now);

  // Takes in `message`, heard at `now` from `source`:
  //
  // - While probing, a response with a record of the name ends in
  //   kConflict.
  // - While probing, a rival's probe that wins the tie-break restarts
  //   probing one second later.
  // - Once announced, a query for the instance or the service type
  //   schedules an answer.
  //
  // Returns a rival, for a warning, in two cases. One is the machine that
  // answered a probe, which conflict() then holds. The other is a machine
  // that announces the name after the coordinator node, the first time the
  // responder hears it.
  [[nodiscard]] std::optional<Rival> Receive(
      const base::bridge::mdns::Message& message,
      base::identity::Ipv4Address source, Clock::time_point now);

 private:
  // Takes a response. It is a conflict while probing, and a rival once
  // announced.
  std::optional<Rival> ReceiveResponse(
      const base::bridge::mdns::Message& message,
      base::identity::Ipv4Address source, Clock::time_point now);
  // Takes a query. While probing, it breaks the tie with a rival's probe.
  // Once announced, it schedules the answer that the query is owed.
  void ReceiveQuery(const base::bridge::mdns::Message& message,
                    Clock::time_point now);
  // Schedules the announcement as an answer. The answer goes no earlier
  // than `earliest`, and no earlier than `interval` after the last message
  // sent.
  void ScheduleAnswer(Clock::time_point earliest, Clock::duration interval);
  // Returns the next due message once probing is over. It is the next
  // unsolicited announcement, or an answer.
  [[nodiscard]] std::optional<Outgoing> PollAnnouncements(
      Clock::time_point now);
  // Draws a random delay, uniform between `low` and `high`.
  [[nodiscard]] Clock::duration Jitter(Clock::duration low,
                                       Clock::duration high);

  // The instance that the coordinator node claims. Its name is the cluster's.
  base::bridge::mdns::Instance instance_;
  // `<cluster>._umbra._tcp.local.`, the name of every record and question
  // of the instance.
  std::string instance_name_;
  // The draws of the random delays.
  std::mt19937_64 random_;
  // Where the coordinator node stands in claiming its name.
  ResponderState state_ = ResponderState::kProbing;
  // The probes sent since probing last started, from 0 to 3.
  ProbeCount probes_sent_;
  // The unsolicited announcements sent, from 0 to 2.
  AnnouncementCount announcements_sent_;
  // When the next probe or unsolicited announcement is due. After the third
  // probe, it is when probing ends. It is time_point::max() once announced.
  Clock::time_point next_;
  // When an answer to a query is due, if one is.
  std::optional<Clock::time_point> answer_;
  // When the coordinator node last sent its announcement, solicited or not. It
  // sets the rate of answers.
  std::optional<Clock::time_point> last_sent_;
  // See conflict().
  std::optional<Rival> conflict_;
  // The rivals already reported. Each one is reported once.
  std::vector<Rival> rivals_;
};

}  // namespace umbra::network::discovery

UMBRA_ASSUME_NONNULL_END
