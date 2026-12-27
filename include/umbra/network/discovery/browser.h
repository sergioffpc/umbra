// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render node's half of discovery: how it looks for the coordinator node of
// its cluster, how long it believes what it hears, and when it tries to
// connect. This file owns the search and the backoff. What a cluster is, and
// discovery as a whole, is in include/umbra/network/discovery/cluster.h. What
// mDNS, its records and their TTL are is in
// include/umbra/base/bridge/mdns/records.h.
//
// The problem. A render node starts with the name of its cluster, and no
// address. Its coordinator node may not run yet. It may end its run, crash, or
// come back on another port. The render node serves one coordinator node after
// another, so it has to notice each of these. It also must not flood the
// network with questions, nor a machine with connections.
//
// The solution. Browser is a state machine that keeps what the render node
// knows of one coordinator node, its cluster's. It sends nothing itself. It
// says when a query is due and when to connect, and takes the time and the
// messages heard. So a test drives it without a network or a clock. Finder
// (include/umbra/network/discovery/finder.h) drives it over the sockets.
//
// Asking (RFC 6762, section 5.2). The query asks everyone on the link, the
// local network, for the coordinator nodes of every cluster: the PTR records of
// `_umbra._tcp.local.`.
//
// 1. The first query goes 20 to 120 ms after the render node starts. The wait
//    is random, so render nodes started together do not all ask at the same
//    moment.
// 2. The next queries go 1 s later, then 2 s, 4 s and so on after that. Each
//    wait is twice the one before, up to one hour.
//
// Queries can be that rare because a coordinator node that starts later
// announces itself, though nobody asked. Every answer goes to the whole link
// too. So the render node also learns from the answers to other machines.
//
// Finding. The render node reads the records of one instance,
// `<cluster>._umbra._tcp.local.`, and ignores those of other clusters:
//
// - The SRV record gives the coordinator node's port and host.
// - The address to connect to is the one that the message came from. It is the
//   coordinator node's address on the network that both machines share.
// - The TXT record is for people. The render node does not read it.
//
// Host and port together say which coordinator node it is:
//
// - The same host and port, from any address, is the coordinator node that the
//   render node knows. A machine with two network interfaces may be heard from
//   two addresses. The render node keeps the first.
// - Another host or port is a new coordinator node, which takes the place of
//   the old one.
//
// Forgetting. A coordinator node that ends its run sends a goodbye, its records
// with a TTL of 0 (section 10.1). The render node then forgets it at once. A
// goodbye that names another host or port changes nothing.
//
// One that crashes sends no goodbye. So the render node believes an SRV record
// only for its TTL, 120 s, counted from when it last heard one. It asks again
// at 80%, 85%, 90% and 95% of that time (section 5.2). A coordinator node that
// still runs answers, and the count starts again (not drawn to scale):
//
//   0 s                              96   102  108  114  120 s
//   ├────────────────────────────────┼────┼────┼────┼────┤
//   record heard                     ask  ask  ask  ask  forget
//
// Backoff. Finding a coordinator node does not mean that it answers. It may
// have crashed within the last 120 s, or be slow. A render node that tried
// again without a pause would load it for nothing. One that always waited long
// would join late. With backoff, the first waits are short, and each is twice
// the one before. The render node waits 1 s after the first failed try, then
// 2 s, 4 s, 8 s and 16 s, and 30 s from then on:
//
//   0 1   3       7               15                              31 s
//   ┼─┼───┼───────┼───────────────┼───────────────────────────────┼─────►
//   try again at each mark, and then every 30 s
//
// The drawing leaves out the time that each try itself takes. A new coordinator
// node is tried at once, and its waits start from 1 s.
//
// A try also fails when the render node joins, but is then unable to go on with
// the run. Its machine may lack the disk that holds the scene, for example. The
// disk may come back during the run, so the render node goes on trying. But
// each try takes work on both machines, so the waits grow in the same way. A
// connection that succeeds does not take the wait back to 1 s, because the run
// that follows may fail again.
//
// Refusal. A failed try may go well the next time. A refusal does not: a
// coordinator node of another build, or with another cluster token, refuses
// every time (include/umbra/network/transport/transport.h,
// docs/adr/0057-the-protocol-has-no-version-of-its-own.md). So the browser does
// not offer it again while the render node knows it. Once the browser forgets
// it, or another takes its place, the next one found is tried afresh.
//
// Joining and leaving. The browser does not offer a coordinator node that the
// render node has joined. When the run ends, the render node is asked to leave
// it, or the coordinator node is lost, the browser waits 1 s before it offers
// the coordinator node again. A coordinator node that ended its run says
// goodbye in that time, and the render node does not try it in vain. This 1 s
// is the first wait of the backoff, which starts again there. A run that the
// render node is unable to go on with is a failed try instead.
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762; continuous querying and the
//   refresh of a record (section 5.2), goodbyes (section 10.1). The section
//   delays each refresh by a random share of the TTL, up to 2%. The browser
//   adds none.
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
  // starts the random wait before the first query, so a test that fixes it
  // gets the same wait each time.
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

  // Records that the try of the ready coordinator node failed at `now`. Either
  // the connection failed, or the render node joined and was then unable to go
  // on with the run. The coordinator node is ready again after the current
  // wait. The wait then doubles, up to 30 s.
  void Failed(Clock::time_point now);

  // Records that the ready coordinator node and the render node do not go
  // together. Either the coordinator node refused the render node, at the
  // handshake, for another build or cluster token, or at the join. Or the
  // render node took no part, since the run is for the other kind of device.
  // The coordinator node is not ready again until the browser forgets
  // it. A goodbye, the expiry of its records, or a new coordinator node in its
  // place makes the browser forget it.
  void Refused();

  // Records that the render node joined `coordinator_node`, the one that Ready
  // gave. Ready does not offer it again until Left, Failed or Refused says how
  // its run ended. The wait after a failure stays as it is, since the run may
  // fail.
  void Joined(const CoordinatorNode& coordinator_node);

  // Records that the render node left the coordinator node that it joined, at
  // `now`, for any reason but a run that it was unable to go on with, which
  // Failed records. The coordinator node is ready again 1 s later, unless the
  // browser forgets it by then. A failed try after that waits 2 s.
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
  // was known.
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
  // Draws the random wait before the first query.
  std::mt19937_64 random_;
  // When the next query is due, of those that look for new coordinator nodes.
  // The refresh queries of a known one are apart: see RefreshDue.
  Clock::time_point next_query_;
  // The wait after the query due at next_query_. It starts at 1 s and doubles
  // up to an hour.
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
