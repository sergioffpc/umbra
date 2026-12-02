// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The worker's search for its coordinator on the network: it queries the
// link and listens to the announcements on it until its cluster's
// coordinator is ready to be connected to, and says what it learns on
// stderr. It drives the state machine of include/umbra/discovery/browser.h,
// which explains querying, the coordinator's records, the version check
// and the backoff, over the sockets of include/umbra/ext/mdns/socket.h.
// What a cluster is is in include/umbra/discovery/cluster.h.
//
// A worker's life is a loop around Next: it finds a coordinator, connects
// to it and joins it, or fails and backs off, or is refused, as of another
// build, and ignores it; when it leaves, it searches again, for the next
// coordinator of its cluster
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).

#ifndef UMBRA_DISCOVERY_FINDER_H_
#define UMBRA_DISCOVERY_FINDER_H_

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/discovery/browser.h"
#include "umbra/discovery/cluster.h"
#include "umbra/ext/mdns/socket.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::discovery {

// A worker's search for the coordinator of its cluster. Not thread-safe;
// the worker's main thread drives it.
class Finder {
 public:
  // Searches for the coordinator of `cluster`, whose name CheckClusterName
  // accepts, speaking `protocol`, on `sockets`, which it takes and which
  // ext::mdns::OpenSockets opened. Fails when the query cannot be encoded.
  [[nodiscard]] static std::expected<Finder, core::Error> Create(
      std::vector<ext::mdns::Socket> sockets, std::string_view cluster,
      std::uint32_t protocol);

  // Queries and listens until a coordinator is ready to be connected to,
  // and returns it; or returns nullopt once `should_stop` returns true,
  // which it asks at least every 100 ms and after every signal. What it
  // learns goes to the log: a coordinator found or gone at info, one of
  // another protocol as a warning, once. Fails with kUnavailable when the
  // system fails to wait or receive; a query the system fails to send is
  // only logged at debug, since the link may come back.
  [[nodiscard]] std::expected<std::optional<Coordinator>, core::Error> Next(
      const std::function<bool()>& should_stop);

  // Records that connecting to the coordinator Next returned failed: the
  // next Next returns it again after a wait of 1 s, doubling to 30 s, unless
  // a new coordinator is announced first.
  void Failed();

  // Records that the coordinator Next returned refused the worker at the
  // handshake, as one of another build of umbra: Next does not return it
  // again until it withdraws its announcement or its records expire, or
  // another coordinator of the cluster is announced.
  void Refused();

  // Records that the worker joined `coordinator`, which Next returned:
  // Next returns it no more until the worker leaves it.
  void Joined(const Coordinator& coordinator);

  // Records that the worker left the coordinator it joined: Next may
  // return it again a second later, unless it withdraws its announcement
  // first.
  void Left();

 private:
  // Takes what Create made.
  Finder(std::vector<ext::mdns::Socket> sockets, std::string_view cluster,
         std::uint32_t protocol, std::vector<std::byte> query);

  // Sends the query on every socket when one is due.
  void QueryIfDue();
  // Logs what the browser learned.
  void Report(const std::vector<BrowseEvent>& events) const;
  // Logs one thing the browser learned: a coordinator found or gone at
  // info, one of another protocol as a warning.
  void Report(const BrowseEvent& event) const;

  // The sockets, one per interface.
  std::vector<ext::mdns::Socket> sockets_;
  // The cluster's name, for the log.
  std::string cluster_;
  // The worker's protocol version, for the log.
  std::uint32_t protocol_;
  // The query for the instances of `_umbra._tcp`, encoded once.
  std::vector<std::byte> query_;
  // The search itself.
  Browser browser_;
};

}  // namespace umbra::discovery

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DISCOVERY_FINDER_H_
