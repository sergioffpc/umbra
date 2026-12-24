// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator node's half of discovery: how it claims the name of its
// cluster on the network, announces it, and answers the render nodes that ask
// for it. This file owns the claim. What a cluster is, and discovery as a
// whole, is in include/umbra/network/discovery/cluster.h. What mDNS, its
// records and its probes are is in include/umbra/base/bridge/mdns/records.h.
//
// The problem. A cluster has one coordinator node. Two that announced one name
// would split its render nodes between them. But no server keeps a list of the
// names in use, so a coordinator node has to find out by itself.
//
// The solution. The coordinator node asks everyone on the link, the local
// network, whether the name is in use. Only when nobody answers does it
// announce the name as its own. From then on it answers whoever asks for the
// name. So the next machine that wants the name learns that it is taken.
//
// Responder is the state machine that does so. It sends nothing itself. Poll
// says which message is due, and Receive takes each message heard. So a test
// drives it without a network or a clock. Announcer
// (include/umbra/network/discovery/announcer.h) drives it over the sockets.
//
// The claim moves through four states:
//
//   kProbing ──► kAnnouncing ──► kAnnounced
//      │
//      └──► kConflict: someone else has the name
//
// With nobody else on the link, the messages go out at these times, where t is
// a random time from 0 to 250 ms:
//
//   0      t       t+250    t+500    t+750 ms            t+1750 ms
//   ├──────┼─────────┼────────┼────────┼───────────────────┼─────►
//   start  probe     probe    probe    announcement        announcement
//   └─────────── kProbing ────────────┘└─ kAnnouncing ─────┘└ kAnnounced
//
// Probing (RFC 6762, section 8.1). A probe is a query for the name. It also
// holds the records that the machine means to give the name:
//
// 1. The coordinator node waits the random time t. So machines powered on
//    together do not all probe at the same moment.
// 2. It sends three probes, 250 ms apart, since the network may lose one.
// 3. It waits 250 ms more, for an answer to the last one.
//
// The name is taken when, in all that time, any machine sends a response that
// holds a record of the name. A goodbye does not count: its records have a TTL
// of 0, and give the name up. When the name is taken, the coordinator node
// refuses to start, and says which machine has it. It takes no other name,
// since the render nodes look for this one
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
//
// A coordinator node that crashed answers no probe. So a new one can take the
// name at once, even while other machines still remember the old announcement.
//
// Simultaneous probes (section 8.2). Two machines may probe for one name at the
// same moment. Each hears the other's probe, but a probe is a question and not
// an answer. So neither would see that the name is wanted twice. They break the
// tie by comparing the records in the two probes, which both machines can see:
//
// 1. Each machine sorts the records of each probe by type. TXT, type 16, comes
//    before SRV, type 33.
// 2. It compares the two lists byte by byte, up to the first byte that differs.
//    The larger byte wins. Both machines compare the same bytes, so they agree
//    on the winner without another message.
// 3. The winner goes on probing. The loser waits one second, then starts its
//    three probes again. By then the winner has the name, and answers them. So
//    the loser refuses to start.
//
// For example, two machines both called render-01, of one build, probe with
// ports 41234 and 41235. The TXT records are equal. The SRV data starts with
// four zero bytes, the record's priority and weight, and then has the port in
// two bytes. 41234 is 161 · 256 + 18:
//
//   port 41234:   0 0 0 0   161 18   render-01.local.
//   port 41235:   0 0 0 0   161 19   render-01.local.
//                                ▲
//                                the first byte that differs: 41235 wins
//
// A probe whose records all equal the coordinator node's own is no tie. The
// coordinator node hears its own messages, since the system hands them back to
// it (include/umbra/base/bridge/mdns/socket.h). The responder ignores them.
//
// Announcing (section 8.3). Once the name is its own, the coordinator node
// sends its records to everyone, though nobody asked. It does so twice, one
// second apart, in case the network loses one. The render nodes that already
// run learn of the coordinator node this way.
//
// Answering (section 6). A render node that starts later asks. The coordinator
// node answers with the same announcement:
//
// - Most questions ask for the service type, `_umbra._tcp.local.`: which
//   coordinator nodes are there? Those of several clusters may all answer. So
//   each waits a random 20 to 120 ms first, to keep the answers apart.
// - A question may ask for the instance, `render._umbra._tcp.local.`. Only one
//   machine owns that name, so it answers at once.
// - A question may list the answers that the asker already knows, each with the
//   TTL that it has left. When the coordinator node's PTR record is among them,
//   with at least half of its TTL left, no answer is due. This is known-answer
//   suppression (section 7.1).
//
// One announcement answers everyone, since the whole link hears it. So the
// coordinator node answers at most once per second, however many ask. A probe
// is the exception: it is answered up to every 250 ms. The machine that probes
// has to hear the answer before its own probing ends, or it would take the name
// too.
//
// Conflicts after announcing (section 9). Two machines may still end up with
// one name, when neither could hear the other as it probed. Each then hears the
// other announce the name with other records. RFC 6762 has a machine go back to
// probing then, and give the name up if it loses. The responder departs from
// that, and keeps the name:
//
// 1. It reports the other machine, a Rival, for a warning.
// 2. It announces its own records once more, as soon as 250 ms have passed
//    since its last announcement. A render node goes by the announcement that
//    it heard last (include/umbra/network/discovery/browser.h).
// 3. It leaves later announcements of the same rival alone. Otherwise two
//    coordinator nodes would answer each other without end.
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762. The sections used: probing (8.1),
//   the tie-break of simultaneous probes (8.2), announcing (8.3), responding
//   and its rate (6), known-answer suppression (7.1), and conflicts after
//   announcing (9).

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
  // `seed` starts the random delays, so a test that fixes it gets the same
  // delays each time. `instance`'s addresses may be empty: the responder does
  // not read them, since each socket announces its own.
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
  // - Once the name is the coordinator node's, a query for the instance or
  //   the service type schedules an answer.
  //
  // Returns a rival, for a warning, in two cases:
  //
  // - a machine holds the name that the coordinator node probes for.
  //   conflict() then holds that machine too;
  // - a machine announces the name although the coordinator node has it. The
  //   responder returns each such machine once, the first time it hears it.
  [[nodiscard]] std::optional<Rival> Receive(
      const base::bridge::mdns::Message& message,
      base::identity::Ipv4Address source, Clock::time_point now);

 private:
  // Takes a response. One that holds a record of the name is a conflict while
  // probing. Later, it is a rival's when its records are not the coordinator
  // node's own.
  std::optional<Rival> ReceiveResponse(
      const base::bridge::mdns::Message& message,
      base::identity::Ipv4Address source, Clock::time_point now);
  // Takes a query. While probing, it breaks the tie with a rival's probe.
  // Later, it schedules the answer, if the query asks for one.
  void ReceiveQuery(const base::bridge::mdns::Message& message,
                    Clock::time_point now);
  // Schedules the announcement as an answer. The answer goes no earlier
  // than `earliest`, and no earlier than `interval` after the last
  // announcement. When an answer is already scheduled, the earlier of the two
  // times counts, and one announcement serves both.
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
  // Draws the random delays.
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
