// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator's half of discovery, as a state machine: it claims the
// name of its cluster on the link, announces it, and answers the queries
// for it, so that every worker of the cluster finds it. It sends nothing
// itself: it says which message is due and when, and takes the messages
// the coordinator hears, so that a test drives it without a network or a
// clock. Announcer (include/umbra/discovery/announcer.h) drives it over the
// sockets of include/umbra/ext/mdns/socket.h. What a cluster is, and how
// the worker's half finds it, is in include/umbra/discovery/cluster.h.
//
// Probing (RFC 6762, section 8.1). Before it announces a name, a machine
// asks the link whether anyone owns it: it waits a random 0 to 250 ms, so
// that machines powered on together do not probe in step, then sends three
// probes 250 ms apart, each a query for the name with the records it
// proposes in its authority section, and waits 250 ms after the last. A
// response that holds a record of the name, from anyone, means the name is
// taken: the coordinator then refuses to start, naming the machine that
// answered, rather than take another name (docs/adr/0024-workers-find-
// their-coordinator-by-mdns.md). A failed coordinator answers no probe, so
// a new one takes the name at once, whatever caches still hold.
//
// Two machines that probe for one name at the same time each hear the
// other's probe, a query and not a response. They break the tie (section
// 8.2) by comparing the records each proposes, sorted by class, type and
// data, as sequences of unsigned bytes: the machine whose records are
// lexicographically later wins and goes on; the other waits one second and
// probes again, and by then the winner has announced, so its second probe
// draws an answer and it refuses to start. A probe whose records are equal
// to the coordinator's own is its own, looped back by the system
// (IP_MULTICAST_LOOP), and is ignored.
//
// Announcing (section 8.3). Once the name is its own, the coordinator sends
// its records unsolicited twice, one second apart, so that every cache on
// the link learns them even if one message is lost. It then answers every
// query for its records with them (section 6): at once to a question for
// its instance name, whose SRV and TXT records it alone owns, and after a
// random 20 to 120 ms to a question for the PTR records of the service
// type, which many machines answer, so that their answers do not collide.
// It answers no more than once a second, or every 250 ms to a probe, which
// it must answer quickly to defend its name (section 6.2), and not at all
// when the query already lists its PTR record with at least half its TTL
// left, since the asker knows it (known-answer suppression, section 7.1).
//
// A conflict after the name was announced (section 9), another machine's
// response with records of the name that differ from the coordinator's, is
// reported once per machine, for a warning, and the coordinator announces
// again, at once, so that the cache-flush bit of its SRV and TXT records
// makes every cache keep its own.
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762; responding (section 6), its
//   rate (section 6.2), known-answer suppression (section 7.1), probing
//   (section 8.1), the tie-break of simultaneous probes (section 8.2),
//   announcing (section 8.3), conflicts after announcing (section 9).

#ifndef UMBRA_DISCOVERY_RESPONDER_H_
#define UMBRA_DISCOVERY_RESPONDER_H_

#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/discovery/cluster.h"
#include "umbra/ext/mdns/records.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::discovery {

// Where the coordinator is in claiming its name.
enum class ResponderState : std::uint8_t {
  // Sending its probes, or waiting for answers to them.
  kProbing,
  // The name is its own; sending its two unsolicited announcements, and
  // answering queries.
  kAnnouncing,
  // Both announcements sent; answering queries until it is withdrawn.
  kAnnounced,
  // Another machine owns the name; nothing more is sent.
  kConflict,
};

// What the responder sends when Poll says one is due. The bytes are the
// bridge's: ext::mdns::EncodeProbe and EncodeAnnouncement of the instance.
enum class Outgoing : std::uint8_t {
  // A probe for the instance name.
  kProbe,
  // The announcement of the instance, unsolicited or as an answer.
  kAnnouncement,
};

// A machine that announces the cluster's name besides the coordinator.
struct Rival {
  // The label of the host its SRV record names, "render-02"; empty when its
  // response held no SRV record of the name.
  std::string host;
  // The address its response came from.
  ext::mdns::Ipv4Address address;

  // Two rivals are the same machine when their host and address are.
  friend bool operator==(const Rival&, const Rival&) = default;
};

// `rival` for messages to people: "render-02 (192.168.1.8)", or the address
// alone when its host is unknown.
[[nodiscard]] std::string Describe(const Rival& rival);

// The coordinator's claim to the name of its cluster, from its first probe
// to its last answer. Not thread-safe; one thread drives it.
class Responder {
 public:
  // Claims `instance`, whose name is the cluster's, starting at `now`.
  // `seed` draws the random delays: a fixed one makes them repeat, for a
  // test. `instance`'s addresses are not compared and may be empty: each
  // socket announces its own.
  Responder(ext::mdns::Instance instance, std::uint64_t seed,
            Clock::time_point now);

  // See state_.
  [[nodiscard]] ResponderState state() const { return state_; }

  // The machine that answered a probe, once state() is kConflict; nullopt
  // before.
  [[nodiscard]] const std::optional<Rival>& conflict() const
      UMBRA_LIFETIMEBOUND {
    return conflict_;
  }

  // When the next message is due, which Poll sends then;
  // Clock::time_point::max() when none is, until a query arrives.
  [[nodiscard]] Clock::time_point Deadline() const;

  // The message due at `now`, if one is, and the state that follows from
  // sending it: once the probes have gone unanswered, the first
  // announcement is due at once. Call it again until it returns nullopt.
  [[nodiscard]] std::optional<Outgoing> Poll(Clock::time_point now);

  // Takes in `message`, heard at `now` from `source`. While probing, a
  // response with a record of the name ends in kConflict, and a rival's
  // probe that wins the tie-break restarts probing one second later. Once
  // announced, a query for the instance or the service type schedules an
  // answer. Returns a rival that announces the name after the coordinator
  // has, the first time that machine is heard, for a warning; and the
  // machine that answered a probe, the one conflict() then holds.
  [[nodiscard]] std::optional<Rival> Receive(const ext::mdns::Message& message,
                                             ext::mdns::Ipv4Address source,
                                             Clock::time_point now);

 private:
  // Takes a response: a conflict while probing, a rival once announced.
  std::optional<Rival> ReceiveResponse(const ext::mdns::Message& message,
                                       ext::mdns::Ipv4Address source,
                                       Clock::time_point now);
  // Takes a query: the tie-break of a rival's probe while probing, the
  // answer it is owed once announced.
  void ReceiveQuery(const ext::mdns::Message& message, Clock::time_point now);
  // Schedules the announcement as an answer, no earlier than `earliest` and
  // than `interval` after the last message sent.
  void ScheduleAnswer(Clock::time_point earliest, Clock::duration interval);
  // The next due message once probing is over: the next unsolicited
  // announcement, or an answer.
  [[nodiscard]] std::optional<Outgoing> PollAnnouncements(
      Clock::time_point now);
  // A random delay, uniform between `low` and `high`.
  [[nodiscard]] Clock::duration Jitter(Clock::duration low,
                                       Clock::duration high);

  // The instance it claims; its name is the cluster's.
  ext::mdns::Instance instance_;
  // `<cluster>._umbra._tcp.local.`, which every record and question of the
  // instance is named.
  std::string instance_name_;
  // The draws of the random delays.
  std::mt19937_64 random_;
  // Where it is in claiming its name.
  ResponderState state_ = ResponderState::kProbing;
  // How many probes it has sent since probing last started: 0 to 3.
  int probes_sent_ = 0;
  // How many unsolicited announcements it has sent: 0 to 2.
  int announcements_sent_ = 0;
  // When the next probe or unsolicited announcement is due, or, after the
  // third probe, when probing ends; time_point::max() once announced.
  Clock::time_point next_;
  // When an answer to a query is due, if one is.
  std::optional<Clock::time_point> answer_;
  // When it last sent its announcement, solicited or not; for the rate
  // of answers.
  std::optional<Clock::time_point> last_sent_;
  // See conflict().
  std::optional<Rival> conflict_;
  // The rivals already reported, each once.
  std::vector<Rival> rivals_;
};

}  // namespace umbra::discovery

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DISCOVERY_RESPONDER_H_
