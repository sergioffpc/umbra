// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render node's half of discovery, as a state machine. It looks for the
// coordinator node of its cluster among the instances of `_umbra._tcp` on the
// link. It keeps what it learns of the coordinator node for as long as the
// coordinator node's records live. It says when to connect to the coordinator
// node, and backs off while connecting fails. The state machine sends nothing
// itself. It says when a query is due, and takes the time and the messages that
// the render node hears. So a test drives it without a network or a clock.
// Finder (include/umbra/network/discovery/finder.h) drives it over the sockets
// of include/umbra/base/bridge/mdns/socket.h. What a cluster is, and the
// coordinator node's half, are in include/umbra/network/discovery/cluster.h.
//
// Querying (RFC 6762, section 5.2). A render node asks the link for the PTR
// records of `_umbra._tcp.local.`:
//
// 1. The first query goes 20 to 120 ms after the render node starts. The
//    random delay keeps render nodes started together from asking in step.
// 2. The next queries go after 1 s, 2 s, 4 s and so on, up to once per hour.
//
// Queries can be that rare because a coordinator node that starts later
// announces itself unsolicited. The render node hears it without asking. Every
// response on the link reaches every machine, whoever asked.
//
// The coordinator node. A response with records of
// `<cluster>._umbra._tcp.local.` describes the cluster's coordinator node:
//
// - The SRV record gives the port and the host.
// - The response's source is the address to connect to.
// - The TXT record says nothing that the render node reads.
//
// The render node keeps these for the SRV record's TTL. It asks again at 80%,
// 85%, 90% and 95% of the TTL, as section 5.2 asks. So a coordinator node that
// is still there answers before its records expire.
//
// The render node forgets the coordinator node in two cases. One is the
// coordinator node's goodbye, a record of the instance at a TTL of 0
// (section 10.1). The other is the TTL running out. A goodbye from another
// machine changes nothing.
//
// A response whose SRV record names another host or port is another
// coordinator node. The cluster has a new coordinator node, which takes the
// place of the old one. A response heard from another address of the same
// coordinator node, on a second interface of the link, changes nothing. The
// render node still reaches the coordinator node at the first address.
//
// The build. The records do not say which build of umbra a coordinator node is.
// A render node tries every coordinator node of its cluster. The handshake
// tells builds apart (include/umbra/network/transport/transport.h,
// docs/adr/0057-the-protocol-has-no-version-of-its-own.md). A coordinator node
// that refuses the render node at the handshake would refuse it on every try.
// So the render node does not try that coordinator node again while it is
// known. The render node warns of it once. The render node tries afresh a
// coordinator node that withdraws or expires, or a new one that takes its
// place.
//
// Connecting. A coordinator node is ready to be connected to as soon as the
// render node finds it. The render node's tries go as follows:
//
// - After a failed try, the render node waits before it tries the same
//   coordinator node again. The wait is 1 s, then 2 s, 4 s and so on, up to
//   30 s. The render node listens for announcements meanwhile.
// - A new coordinator node is ready at once, and the wait goes back to 1 s.
// - A render node that joins its coordinator node holds it. The browser offers
//   no other coordinator node until the render node leaves, or the coordinator
//   node is forgotten.
// - A render node that leaves waits 1 s before it tries the coordinator node
//   again. That is time enough to hear the goodbye of a coordinator node that
//   ended its run.
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762; continuous querying and the
//   refresh of a cache (section 5.2), goodbyes (section 10.1).
// - S. Cheshire, M. Krochmal, "DNS-Based Service Discovery", RFC 6763, IETF,
//   2013, https://www.rfc-editor.org/rfc/rfc6763; browsing for the
//   instances of a service type (section 4).

#pragma once

#include <chrono>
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

// What the render node learns of its cluster's coordinator node.
enum class BrowseEventKind : std::uint8_t {
  // The render node found a coordinator node, and may connect to it.
  kFound,
  // The coordinator node withdrew its announcement with a goodbye.
  kWithdrawn,
  // The coordinator node's records ran out of TTL before a refresh.
  kExpired,
};

// One thing that the render node learns, for its log.
struct BrowseEvent {
  // What the render node learns.
  BrowseEventKind kind = BrowseEventKind::kFound;
  // The coordinator node that the event is about.
  CoordinatorNode coordinator_node;
};

// The render node's search for the coordinator node of its cluster. It is not
// thread-safe: one thread drives it.
class Browser {
 public:
  // Is the tag of the queries that refresh a record before it expires.
  struct RefreshQuery {
    using Rep = std::uint32_t;
  };
  // How many refresh queries went out.
  using RefreshCount = base::quantity::Count<RefreshQuery>;

  // Looks for the coordinator node of `cluster`, starting at `now`. `seed`
  // draws the random delays. A test fixes the seed so that the delays
  // repeat.
  Browser(const ClusterName& cluster, std::uint64_t seed,
          Clock::time_point now);

  // When something is next due. It is a query, the expiry of the
  // coordinator node's records, or the next try to connect to the coordinator
  // node.
  [[nodiscard]] Clock::time_point Deadline() const;

  // Whether a query is due at `now`. Queried records that it was sent.
  [[nodiscard]] bool IsQueryDue(Clock::time_point now) const;

  // Records that the query due at `now` was sent, and schedules the next
  // query.
  void Queried(Clock::time_point now);

  // Forgets the coordinator node if its records expire by `now`. Returns what
  // that changes: a kExpired event, or none.
  [[nodiscard]] std::vector<BrowseEvent> Poll(Clock::time_point now);

  // Takes in `message`, heard at `now` from `source`. Returns what the
  // message changes: a coordinator node found or withdrawn. Queries, and
  // records of other instances, change nothing.
  [[nodiscard]] std::vector<BrowseEvent> Receive(
      const base::bridge::mdns::Message& message,
      base::identity::Ipv4Address source, Clock::time_point now);

  // The coordinator node to connect to at `now`, or nullopt when there is none.
  // That coordinator node has three properties:
  //
  // - It has not refused the render node.
  // - The render node has not joined it.
  // - Its wait after a failed try is over.
  [[nodiscard]] std::optional<CoordinatorNode> Ready(
      Clock::time_point now) const;

  // Records that connecting to the ready coordinator node failed at `now`. The
  // coordinator node is ready again after the current wait. The wait then
  // doubles, up to 30 s.
  void Failed(Clock::time_point now);

  // Records that the ready coordinator node refused the render node. The
  // refusal comes at the handshake, for another build or cluster token, or at
  // the join. The coordinator node is not ready again until the browser forgets
  // it. A goodbye, the expiry of its records, or a new coordinator node in its
  // place makes the browser forget it.
  void Refused();

  // Records that the render node joined `coordinator_node`, the one that Ready
  // gave. Ready does not offer it again until the render node leaves it. The
  // wait after a failure goes back to 1 s.
  void Joined(const CoordinatorNode& coordinator_node);

  // Records that the render node left the coordinator node that it joined, at
  // `now`. The coordinator node is ready again 1 s later, unless the browser
  // forgets it by then. A failed try after that waits 2 s.
  void Left(Clock::time_point now);

 private:
  // What the render node knows of its cluster's coordinator node, from the
  // coordinator node's SRV record.
  struct Known {
    // The coordinator node, from its SRV record and the response's source.
    CoordinatorNode coordinator_node;
    // When the render node last heard the SRV record.
    Clock::time_point heard;
    // The SRV record's TTL: how long after `heard` the record expires.
    Clock::duration ttl{};
    // How many refresh queries went out since `heard`, from 0 to 4. They go
    // at 80%, 85%, 90% and 95% of the TTL.
    RefreshCount refreshes;
  };

  // Folds the SRV record of the cluster's instance in `message` into the
  // coordinator node known. The browser heard `message` at `now` from `source`.
  // Returns kFound when the record is of a coordinator node not known until
  // then. That coordinator node is ready at once. Returns none otherwise.
  [[nodiscard]] std::optional<BrowseEvent> Fold(
      const base::bridge::mdns::Message& message,
      base::identity::Ipv4Address source, Clock::time_point now);
  // Whether `message`, from `source`, comes from the coordinator node known. A
  // message with an SRV record must name the known host and port. A message
  // without one must come from the known address.
  [[nodiscard]] bool IsFromKnown(const base::bridge::mdns::Message& message,
                                 base::identity::Ipv4Address source) const;
  // Forgets the coordinator node known, the render node's hold on it, and its
  // refusal. Returns that coordinator node, or none when no coordinator node
  // was known. The browser reported every known coordinator node as found when
  // it became known.
  std::optional<CoordinatorNode> Forget();
  // When the next refresh query of the coordinator node's records is due.
  // time_point::max() when none is due.
  [[nodiscard]] Clock::time_point RefreshDue() const;
  // The coordinator node known, when it has not refused the render node.
  // Nullopt otherwise.
  [[nodiscard]] std::optional<CoordinatorNode> UsableCoordinatorNode() const;

  // `<cluster>._umbra._tcp.local.`, the name of every record that the
  // browser looks for.
  std::string instance_name_;
  // The draws of the random delays.
  std::mt19937_64 random_;
  // When the next continuous query is due.
  Clock::time_point next_query_;
  // The time between the last continuous query and the next. It starts at
  // 1 s and doubles up to an hour.
  Clock::duration query_interval_;
  // What the render node knows of the coordinator node, once it hears of one.
  std::optional<Known> known_;
  // The coordinator node that the render node joined, while it holds one.
  std::optional<CoordinatorNode> joined_;
  // The coordinator node known, if it refused the render node. Ready does not
  // offer it again while it is known.
  std::optional<CoordinatorNode> refused_;
  // The earliest time for the next try of the known coordinator node.
  Clock::time_point next_try_;
  // The wait after the next failed try. It starts at 1 s and doubles up to
  // 30 s.
  Clock::duration backoff_;
};

}  // namespace umbra::network::discovery

UMBRA_ASSUME_NONNULL_END
