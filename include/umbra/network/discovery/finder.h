// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render node's search for its coordinator node on the network. It queries
// the link and listens to the announcements on it, until its cluster's
// coordinator node is ready to be connected to. It says what it learns on
// stderr. It drives the state machine of
// include/umbra/network/discovery/browser.h over the sockets of
// include/umbra/base/bridge/mdns/socket.h. browser.h explains querying, the
// coordinator node's records, the build and the backoff.
// include/umbra/network/discovery/cluster.h explains what a cluster is.
//
// A render node's life is a loop around Next
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md):
//
// 1. Next finds a coordinator node.
// 2. The render node connects to the coordinator node and joins it. Or the
//    connection fails, and the render node backs off. Or the coordinator node
//    refuses it, for another build, and the render node ignores that
//    coordinator node.
// 3. When the render node leaves, it searches again, for the next
//    coordinator node of its cluster.

#pragma once

#include <cstddef>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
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
  // CheckClusterName accepts the name `cluster`.
  // base::bridge::mdns::OpenSockets opened the sockets, and the Finder takes
  // them. Fails when the query cannot be encoded.
  [[nodiscard]] static std::expected<Finder, base::core::Error> Create(
      std::vector<base::bridge::mdns::Socket> sockets,
      std::string_view cluster);

  // Queries and listens until a coordinator node is ready to be connected to,
  // and returns that coordinator node. Returns nullopt once `should_stop`
  // returns true. Next calls `should_stop` at least every 100 ms, and after
  // every signal. Next logs what it learns at info: a coordinator node found or
  // gone. Fails with kUnavailable when the system fails to wait or receive. A
  // query that the system fails to send is only logged at debug, since the link
  // may come back.
  [[nodiscard]] std::expected<std::optional<CoordinatorNode>, base::core::Error>
  Next(const std::function<bool()>& should_stop);

  // Records that connecting to the coordinator node that Next returned failed.
  // The next call of Next returns it again after a wait. The wait starts at
  // 1 s and doubles up to 30 s. A new coordinator node announced meanwhile
  // comes first.
  void Failed();

  // Records that the coordinator node that Next returned refused the render
  // node. The refusal comes at the handshake, for another build or cluster
  // token, or at the join. Next does not return that coordinator node again
  // until one of three things happens:
  //
  // - The coordinator node withdraws its announcement.
  // - Its records expire.
  // - Another coordinator node of the cluster announces itself.
  void Refused();

  // Records that the render node joined `coordinator_node`, which Next
  // returned. Next does not return it again until the render node leaves it.
  void Joined(const CoordinatorNode& coordinator_node);

  // Records that the render node left the coordinator node that it joined. Next
  // may return that coordinator node again 1 s later, unless the coordinator
  // node withdraws its announcement first.
  void Left();

 private:
  // Takes the sockets, the cluster's name and the encoded query from
  // Create.
  Finder(std::vector<base::bridge::mdns::Socket> sockets,
         std::string_view cluster, std::vector<std::byte> query);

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
  std::string cluster_;
  // The query for the instances of `_umbra._tcp`, encoded once.
  std::vector<std::byte> query_;
  // The state machine of the search, which the Finder drives.
  Browser browser_;
};

}  // namespace umbra::network::discovery

UMBRA_ASSUME_NONNULL_END
