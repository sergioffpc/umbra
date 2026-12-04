// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render node's half of discovery, as a state machine: it looks for the
// coordinator of its cluster among the instances of `_umbra._tcp` on the
// link, keeps what it learns of it for as long as its records live, and
// says when to connect to it, backing off while connecting fails. It sends
// nothing itself: it says when a query is due, and takes the messages the
// render node hears and the time, so that a test drives it without a network or
// a clock. Finder (include/umbra/discovery/finder.h) drives it over the
// sockets of include/umbra/ext/mdns/socket.h. What a cluster is, and the
// coordinator's half, are in include/umbra/discovery/cluster.h.
//
// Querying (RFC 6762, section 5.2). A render node asks the link for the PTR
// records of `_umbra._tcp.local.` 20 to 120 ms after it starts, so that
// render nodes started together do not ask in step, then again after 1 s, 2 s,
// 4 s and so on, up to once an hour: a coordinator that starts later
// announces itself unsolicited, so the render node hears it without asking.
// Every response on the link reaches every machine, whoever asked.
//
// The coordinator. A response that holds records of `<cluster>._umbra.
// _tcp.local.` describes the cluster's coordinator: its SRV record gives the
// port and the host, its TXT record the protocol version, and the
// response's source is the address to connect to. The render node keeps them
// for the SRV record's TTL, and asks again at 80%, 85%, 90% and 95% of it, as
// section 5.2 asks, so that a coordinator still there answers before its
// records expire. The coordinator's goodbye, a record of the instance at a
// TTL of 0 (section 10.1), or the TTL running out, forgets it; a goodbye
// from another machine changes nothing. A response whose SRV names another
// host or port is another coordinator: the cluster has a new one, which
// takes the place of the old. One heard from another of its addresses, on
// a second interface of the link, is the same, still reached at the first.
//
// The version. A coordinator whose `proto` differs from the render node's, or
// that has none, speaks another protocol: the render node does not connect to
// it, and says so once per coordinator, for a warning
// (ADR 0024).
//
// The build. The records do not say which build of umbra a coordinator
// is; the handshake does (include/umbra/cluster/transport.h). A coordinator
// that refuses the render node there, as one of another build, would refuse it
// on every try: the render node does not try it again while it is known, and so
// says so once per coordinator. One that withdraws or expires, or another
// that takes its place, is tried afresh.
//
// Connecting. A coordinator is ready to be connected to as soon as it is
// found. A render node that fails to connect tries the same coordinator again
// after 1 s, then 2 s, 4 s and so on up to 30 s between tries, while it
// listens for announcements: a new coordinator is tried at once, with the
// wait back at 1 s. A render node that has joined its coordinator holds it, and
// is offered no other until it leaves it or the coordinator is forgotten.
// A render node that leaves waits 1 s before it tries the coordinator again,
// time enough to hear the goodbye of one that ended its run.
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762; continuous querying and the
//   refresh of a cache (section 5.2), goodbyes (section 10.1).
// - S. Cheshire, M. Krochmal, "DNS-Based Service Discovery", RFC 6763, IETF,
//   2013, https://www.rfc-editor.org/rfc/rfc6763; browsing for the
//   instances of a service type (section 4).

#ifndef UMBRA_DISCOVERY_BROWSER_H_
#define UMBRA_DISCOVERY_BROWSER_H_

#include <chrono>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/discovery/cluster.h"
#include "umbra/ext/mdns/records.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::discovery {

// What the render node learned of its cluster's coordinator.
enum class BrowseEventKind : std::uint8_t {
  // A coordinator of the render node's protocol, which it may connect to.
  kFound,
  // A coordinator of another protocol, ignored; reported once per
  // coordinator.
  kMismatch,
  // The coordinator withdrew its announcement, with a goodbye.
  kWithdrawn,
  // The coordinator's records ran out of TTL unrefreshed.
  kExpired,
};

// One thing the render node learned, for its log.
struct BrowseEvent {
  // What it learned.
  BrowseEventKind kind = BrowseEventKind::kFound;
  // The coordinator it learned it of.
  Coordinator coordinator;
  // For kMismatch, the coordinator's `proto`, as its TXT record gives it;
  // empty when it gives none. Empty for every other kind.
  std::string protocol;
};

// The render node's search for the coordinator of its cluster. Not thread-safe;
// one thread drives it.
class Browser {
 public:
  // Looks for the coordinator of `cluster`, whose name CheckClusterName
  // accepts, speaking `protocol`, starting at `now`. `seed` draws the
  // random delays: a fixed one makes them repeat, for a test.
  Browser(std::string_view cluster, std::uint32_t protocol, std::uint64_t seed,
          Clock::time_point now);

  // When something is next due: a query, the expiry of the coordinator's
  // records, or the next try to connect to it.
  [[nodiscard]] Clock::time_point Deadline() const;

  // Whether a query is due at `now`; Queried says it was sent.
  [[nodiscard]] bool IsQueryDue(Clock::time_point now) const;

  // Records that the query due at `now` was sent, and schedules the next.
  void Queried(Clock::time_point now);

  // Forgets the coordinator if its records have expired by `now`. Returns
  // what that changed: a kExpired event, or none.
  [[nodiscard]] std::vector<BrowseEvent> Poll(Clock::time_point now);

  // Takes in `message`, heard at `now` from `source`. Returns what it
  // changed: a coordinator found, ignored for its protocol, or withdrawn.
  // Queries, and records of other instances, change nothing.
  [[nodiscard]] std::vector<BrowseEvent> Receive(
      const ext::mdns::Message& message, ext::mdns::Ipv4Address source,
      Clock::time_point now);

  // The coordinator to connect to at `now`: one of the render node's protocol,
  // not joined, whose wait after a failed try has passed; nullopt when
  // there is none.
  [[nodiscard]] std::optional<Coordinator> Ready(Clock::time_point now) const;

  // Records that connecting to the ready coordinator failed at `now`: it is
  // ready again after the current wait, which doubles, up to 30 s.
  void Failed(Clock::time_point now);

  // Records that the ready coordinator refused the render node at the
  // handshake, as one of another build of umbra: it is not ready again
  // until it is forgotten, by a goodbye or by its records expiring, or
  // another coordinator takes its place.
  void Refused();

  // Records that the render node joined `coordinator`, the one Ready gave: it
  // is not offered again until the render node leaves it, and the wait after a
  // failure is back at 1 s.
  void Joined(const Coordinator& coordinator);

  // Records that the render node left the coordinator it joined, at `now`: it
  // is ready again 1 s later, unless it is forgotten by then.
  void Left(Clock::time_point now);

 private:
  // What the render node knows of its cluster's coordinator: the parts of its
  // records it has heard, which may come in separate responses.
  struct Known {
    // The coordinator, once its SRV record is heard.
    std::optional<Coordinator> coordinator;
    // The value of its TXT record's `proto`, once its TXT record is heard;
    // empty when the record has no such key.
    std::optional<std::string> protocol;
    // When its SRV record was last heard.
    Clock::time_point heard;
    // The SRV record's TTL: how long after `heard` it expires.
    Clock::duration ttl{};
    // How many of the refresh queries, at 80%, 85%, 90% and 95% of the TTL,
    // have been sent since it was heard: 0 to 4.
    int refreshes = 0;
    // The protocol it was last reported with, found or of another protocol;
    // nullopt until it is complete. A TXT record that changes it reports
    // it again.
    std::optional<std::string> reported;
  };

  // Folds the SRV and TXT records of the cluster's instance in `message`,
  // heard at `now` from `source`, into the coordinator known.
  void Fold(const ext::mdns::Message& message, ext::mdns::Ipv4Address source,
            Clock::time_point now);
  // Whether `message`, from `source`, comes from the coordinator known: its
  // SRV record names the known host and port, or, without one, it comes
  // from the known address.
  [[nodiscard]] bool IsFromKnown(const ext::mdns::Message& message,
                                 ext::mdns::Ipv4Address source) const;
  // The event a newly complete coordinator gives, if any: kFound, or
  // kMismatch the first time a coordinator of another protocol is heard.
  [[nodiscard]] std::optional<BrowseEvent> Complete(Clock::time_point now);
  // Forgets the coordinator known, the render node's hold on it and its
  // refusal; returns it when it was reported, found or of another
  // protocol, so that only a coordinator the log has named is said to be
  // gone.
  std::optional<Coordinator> Forget();
  // When the next refresh query of the coordinator's records is due;
  // time_point::max() when none is.
  [[nodiscard]] Clock::time_point RefreshDue() const;
  // The coordinator known, when it is complete, of the render node's protocol
  // and has not refused it; nullopt otherwise.
  [[nodiscard]] std::optional<Coordinator> UsableCoordinator() const;

  // `<cluster>._umbra._tcp.local.`, the name of every record looked for.
  std::string instance_name_;
  // The render node's protocol version, in decimal, as a TXT value.
  std::string protocol_;
  // The draws of the random delays.
  std::mt19937_64 random_;
  // When the next continuous query is due.
  Clock::time_point next_query_;
  // The time between the last continuous query and the next: 1 s, doubling
  // up to an hour.
  Clock::duration query_interval_;
  // What the render node knows of the coordinator, if it has heard of one.
  std::optional<Known> known_;
  // The coordinator the render node joined, if it holds one.
  std::optional<Coordinator> joined_;
  // The coordinator known, if it refused the render node at the handshake: it
  // is not offered again while it is known.
  std::optional<Coordinator> refused_;
  // When the known coordinator may next be tried.
  Clock::time_point next_try_;
  // The wait after the next failed try: 1 s, doubling up to 30 s.
  Clock::duration backoff_;
  // The coordinators already reported for their protocol, each once.
  std::vector<Coordinator> mismatched_;
};

}  // namespace umbra::discovery

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DISCOVERY_BROWSER_H_
