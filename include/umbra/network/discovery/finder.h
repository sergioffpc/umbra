// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The search of a render node for its coordinator node on the network. Next
// asks, listens and waits until there is a coordinator node to connect to, and
// logs what it learns meanwhile.
//
// The Finder decides nothing about the search. It drives the state machine of
// include/umbra/network/discovery/browser.h, which explains when the render
// node asks, how long it believes an answer, and the backoff between tries. It
// sends the query when the state machine says so, and hands it what the sockets
// hear (include/umbra/base/bridge/mdns/socket.h). What a cluster is, is in
// include/umbra/network/discovery/cluster.h.
//
// The life of a render node. A render node that `umbra join` starts serves one
// coordinator node after another, until it is stopped. Its life is a loop
// around Next (docs/adr/0024-workers-find-their-coordinator-by-mdns.md):
//
// 1. Next returns a coordinator node.
// 2. The render node tries to join it, and tells the Finder how that went:
//    - Failed: no connection. Next returns it again after a wait, longer after
//      each failure.
//    - Refused: the coordinator node does not want this render node. Next does
//      not return it again while it is known.
//    - Joined: the render node renders for it. Once its run is over, it calls
//      Failed if it was unable to go on, Refused if the coordinator node
//      refused its stage, and Left otherwise.
// 3. The render node calls Next again.
//
// The Finder has no thread. Between two calls of Next, such as during a render,
// nothing reads the sockets. The messages that arrive wait in the system, as
// far as they fit, and the next call reads them.

#pragma once

#include <cstddef>
#include <expected>
#include <functional>
#include <optional>
#include <vector>

#include "umbra/base/bridge/mdns/socket.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/network/discovery/browser.h"
#include "umbra/network/discovery/cluster.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::discovery {

// A render node's search for the coordinator node of its cluster. It is not
// thread-safe: the render node's main thread drives it.
class Finder {
 public:
  // Searches for the coordinator node of `cluster` on `sockets`.
  // base::bridge::mdns::OpenSockets opened the sockets, and the Finder takes
  // them. Fails when the query cannot be encoded.
  [[nodiscard]] static std::expected<Finder, base::core::Error> Create(
      std::vector<base::bridge::mdns::Socket> sockets, ClusterName cluster);

  // Queries and listens until a coordinator node is ready to be connected to,
  // and returns that coordinator node. Returns nullopt once `should_stop`
  // returns true. Next calls `should_stop` at least every 100 ms, and after
  // every signal. Next logs what it learns at info: a coordinator node found or
  // gone. Fails with kUnavailable when the system fails to wait or receive. A
  // query that the system fails to send is only logged at debug, since the link
  // may come back.
  [[nodiscard]] std::expected<std::optional<CoordinatorNode>, base::core::Error>
  Next(const std::function<bool()>& should_stop);

  // Records that the try of the coordinator node that Next returned failed.
  // Either the connection failed, or the render node joined and was then unable
  // to go on with the run. The next call of Next returns it again after a wait.
  // The wait starts at 1 s and doubles up to 30 s. A new coordinator node
  // announced meanwhile comes first.
  void Failed();

  // Records that the coordinator node that Next returned and the render node do
  // not go together. Either the coordinator node refused the render node, at
  // the handshake, for another build or cluster token, or at the join. Or the
  // render node took no part, since the run is for the other kind of device.
  // Next does not return that coordinator node again
  // until one of three things happens:
  //
  // - The coordinator node withdraws its announcement.
  // - Its records expire.
  // - Another coordinator node of the cluster announces itself.
  void Refused();

  // Records that the render node joined `coordinator_node`, which Next
  // returned. Next does not return it again until Left, Failed or Refused says
  // how its run ended.
  void Joined(const CoordinatorNode& coordinator_node);

  // Records that the render node left the coordinator node that it joined, for
  // any reason but a run that it was unable to go on with, which Failed
  // records. Next may return that coordinator node again 1 s later, unless it
  // withdraws its announcement or its records expire first. The wait after a
  // failure starts again.
  void Left();

 private:
  // Takes the sockets, the cluster's name and the encoded query from
  // Create.
  Finder(std::vector<base::bridge::mdns::Socket> sockets, ClusterName cluster,
         std::vector<std::byte> query);

  // Sends the query on every socket when a query is due.
  void QueryIfDue();
  // Logs each event of `events`, as the overload for one event does.
  void Report(const std::vector<BrowseEvent>& events) const;
  // Logs one thing that the browser learned at info: a coordinator node found
  // or gone.
  void Report(const BrowseEvent& event) const;

  // The sockets, one per interface.
  std::vector<base::bridge::mdns::Socket> sockets_;
  // The cluster's name, for the log.
  ClusterName cluster_;
  // The query for the instances of `_umbra._tcp`, encoded once.
  std::vector<std::byte> query_;
  // The state machine of the search, which the Finder drives.
  Browser browser_;
};

}  // namespace umbra::network::discovery

UMBRA_ASSUME_NONNULL_END
