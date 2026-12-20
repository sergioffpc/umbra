// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator node's announcement of its cluster on the network. It claims
// the cluster's name by probing. Then it announces the name, and answers the
// queries for it from a thread of its own while the coordinator node renders.
// It withdraws the name when the run ends. It drives the state machine of
// include/umbra/network/discovery/responder.h over the sockets of
// include/umbra/base/bridge/mdns/socket.h. responder.h explains probing,
// announcing and answering. include/umbra/network/discovery/cluster.h explains
// what a cluster is, and what its TXT record holds.
//
// Each socket sends the instance with its own interface's address as the A
// record. A render node on that link reaches the coordinator node at that
// address (RFC 6762, section 15).
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762; the addresses of a machine on
//   several links (section 15).

#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <stop_token>
#include <thread>
#include <vector>

#include "umbra/base/bridge/mdns/socket.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/discovery/cluster.h"
#include "umbra/network/discovery/responder.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::discovery {

// What a coordinator node announces of its cluster.
struct Service {
  // The cluster's name.
  ClusterName cluster;
  // The TCP port where the coordinator node listens for its render nodes'
  // control connections, from 1 to 65535.
  base::identity::Port port{};
};

// A coordinator node's claim to its cluster's name. A thread of its own
// announces the name while the Announcer lives. Destroying the Announcer
// withdraws the announcement.
class Announcer {
  // A pass key that only Start can make. So only Start calls the
  // constructor.
  struct Key {
    // Only Start constructs a Key.
    explicit Key() = default;
  };

 public:
  // One socket's messages, encoded once. The A record of each holds the
  // socket's own address.
  struct Encoded {
    // The probe for the instance name.
    std::vector<std::byte> probe;
    // The announcement, sent unsolicited or as an answer.
    std::vector<std::byte> announcement;
    // The goodbye that withdraws the announcement.
    std::vector<std::byte> goodbye;
  };

  // Claims `service`'s cluster on `sockets`. base::bridge::mdns::OpenSockets
  // opened the sockets, and the Announcer takes them. It works in two parts:
  //
  // 1. Start probes for the name on the caller's thread. That takes about a
  //    second. Once the name is the coordinator node's, Start sends the first
  //    announcement.
  // 2. A thread of the Announcer's own sends the second announcement, and
  //    then answers queries.
  //
  // The SRV record names the machine's host name, up to its first dot. Fails
  // with kUnavailable when another machine answers a probe, and names that
  // machine. Fails with kUnavailable too when the system fails to send or
  // receive. Fails with kInvalidArgument when the host name is not a valid
  // label.
  [[nodiscard]] static std::expected<std::unique_ptr<Announcer>,
                                     base::core::Error>
  Start(std::vector<base::bridge::mdns::Socket> sockets,
        const Service& service);

  // Takes `sockets`, and `messages` indexed alike, for `responder`.
  // `responder` claims the instance on `host`. See Start.
  Announcer(Key key, std::vector<base::bridge::mdns::Socket> sockets,
            Responder responder, std::vector<Encoded> messages,
            base::identity::HostName host);
  Announcer(const Announcer&) = delete;
  Announcer& operator=(const Announcer&) = delete;
  Announcer(Announcer&&) = delete;
  Announcer& operator=(Announcer&&) = delete;
  // Stops the thread and withdraws the announcement. It sends a goodbye on
  // every socket, which makes every cache forget the announcement at once
  // (RFC 6762, section 10.1). A goodbye that the system fails to send is
  // lost. The caches then forget the announcement when its TTL runs out.
  ~Announcer();

  // The label of the host that the SRV record names, such as "render-01".
  [[nodiscard]] const base::identity::HostName& host() const
      UMBRA_LIFETIMEBOUND {
    return host_;
  }

 private:
  // Sends every message that the responder has due, each on every socket.
  // Fails when the system fails to send one.
  [[nodiscard]] std::expected<void, base::core::Error> SendDue();
  // Sends `kind` on every socket, each in the socket's own encoding. Fails
  // when the system fails to send one.
  [[nodiscard]] std::expected<void, base::core::Error> SendOnEverySocket(
      Outgoing kind);
  // Runs one round with the responder. It sends what the responder has due,
  // and waits for the next deadline or a datagram. Then it hands the
  // responder every message heard. Returns the rivals that the responder
  // reported. Fails when the system fails to send, wait or receive.
  [[nodiscard]] std::expected<std::vector<Rival>, base::core::Error> Exchange();
  // Probes until the name is the coordinator node's or another machine's. Fails
  // when it is another machine's, and names that machine.
  [[nodiscard]] std::expected<void, base::core::Error> Probe(
      const ClusterName& cluster);
  // Runs the thread's loop. It announces and answers until `stop` is
  // requested. It warns of every rival once.
  void Run(const std::stop_token& stop, const ClusterName& cluster);

  // The sockets, one per interface. The thread uses them, and then the
  // destructor does once the thread ends.
  std::vector<base::bridge::mdns::Socket> sockets_;
  // The claim to the name. The caller's thread drives it while it probes.
  // The Announcer's thread drives it after.
  Responder responder_;
  // Each socket's messages, indexed as sockets_.
  std::vector<Encoded> messages_;
  // See host().
  base::identity::HostName host_;
  // Announces and answers while the coordinator node renders. It is declared
  // last, so it ends before the members that it uses are destroyed.
  std::jthread thread_;
};

}  // namespace umbra::network::discovery

UMBRA_ASSUME_NONNULL_END
