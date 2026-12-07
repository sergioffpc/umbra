// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator's announcement of its cluster on the network: it claims
// the cluster's name by probing, then announces it and answers the queries
// for it from a thread of its own while the coordinator renders, and
// withdraws it when the run ends. It drives the state machine of
// include/umbra/discovery/responder.h, which explains probing, announcing
// and answering, over the sockets of include/umbra/ext/mdns/socket.h.
// What a cluster is, and what its TXT record holds, is in
// include/umbra/discovery/cluster.h.
//
// Each socket sends the instance with its own interface's address as the A
// record, the address a render node on that link reaches the coordinator at
// (RFC 6762, section 15).
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762; the addresses of a machine on
//   several links (section 15).

#ifndef UMBRA_DISCOVERY_ANNOUNCER_H_
#define UMBRA_DISCOVERY_ANNOUNCER_H_

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/discovery/responder.h"
#include "umbra/ext/mdns/socket.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::discovery {

// What a coordinator announces of its cluster.
struct Service {
  // The cluster's name, which CheckClusterName accepts.
  std::string_view cluster;
  // The TCP port the coordinator listens on for its render nodes' control
  // connections, from 1 to 65535.
  std::uint16_t port = 0;
  // The version of the protocol of
  // docs/adr/0022-remote-devices-are-reached-over-tcp.md the coordinator
  // speaks, which the TXT record's `proto` gives.
  std::uint32_t protocol = 0;
};

// A coordinator's claim to its cluster's name, announced from a thread of
// its own while it lives; destroying it withdraws the announcement.
class Announcer {
  // What only Start can make, so that only Start calls the constructor.
  struct Key {
    // Only Start constructs it.
    explicit Key() = default;
  };

 public:
  // One socket's messages, encoded once, with the socket's own address as
  // the A record.
  struct Encoded {
    // The probe for the instance name.
    std::vector<std::byte> probe;
    // The announcement, unsolicited or as an answer.
    std::vector<std::byte> announcement;
    // The goodbye that withdraws it.
    std::vector<std::byte> goodbye;
  };

  // Claims `service`'s cluster on `sockets`, which it takes and which
  // ext::mdns::OpenSockets opened: it probes for the name, on the caller's
  // thread, which takes about a second, and once the name is the
  // coordinator's, announces it and answers queries from a thread of its
  // own. The host the SRV record names is the machine's host name, up to
  // its first dot. Fails with kUnavailable when another machine answers a
  // probe, naming it, or when the system fails to send or receive, and with
  // kInvalidArgument when the host name is no valid label.
  [[nodiscard]] static std::expected<std::unique_ptr<Announcer>, core::Error>
  Start(std::vector<ext::mdns::Socket> sockets, const Service& service);

  // Takes `sockets`, and each one's messages, indexed alike, for
  // `responder`, which claims the instance on `host`; see Start.
  Announcer(Key key, std::vector<ext::mdns::Socket> sockets,
            Responder responder, std::vector<Encoded> messages,
            std::string host);
  Announcer(const Announcer&) = delete;
  Announcer& operator=(const Announcer&) = delete;
  Announcer(Announcer&&) = delete;
  Announcer& operator=(Announcer&&) = delete;
  // Stops the thread and withdraws the announcement: a goodbye on every
  // socket, which makes every cache forget it at once (RFC 6762, section
  // 10.1). A goodbye the system fails to send is lost, and the caches
  // forget the announcement when its TTL runs out.
  ~Announcer();

  // The label of the host the SRV record names, "render-01".
  [[nodiscard]] std::string_view host() const UMBRA_LIFETIMEBOUND {
    return host_;
  }

 private:
  // Sends every message the responder has due, each on every socket. Fails
  // when the system fails to send one.
  [[nodiscard]] std::expected<void, core::Error> SendDue();
  // Sends `kind`, each socket its own encoding of it. Fails when the
  // system fails to send one.
  [[nodiscard]] std::expected<void, core::Error> SendOnEverySocket(
      Outgoing kind);
  // Sends what the responder has due, waits for its next deadline or a
  // datagram, and hands it every message heard. Returns the rivals the
  // responder reported. Fails when the system fails to send, wait or
  // receive.
  [[nodiscard]] std::expected<std::vector<Rival>, core::Error> Exchange();
  // Probes until the name is the coordinator's or another machine's; fails
  // naming that machine.
  [[nodiscard]] std::expected<void, core::Error> Probe(
      std::string_view cluster);
  // The thread's loop: announces and answers until `stop` is requested,
  // warning of every rival once.
  void Run(const std::stop_token& stop, const std::string& cluster);

  // The sockets, one per interface; the thread uses them, and the
  // destructor once the thread has ended.
  std::vector<ext::mdns::Socket> sockets_;
  // The claim to the name; the caller's thread drives it while it probes,
  // the announcer's thread after.
  Responder responder_;
  // Each socket's messages; indexed as sockets_.
  std::vector<Encoded> messages_;
  // See host().
  std::string host_;
  // Announces and answers while the coordinator renders; declared last, so
  // that it ends before the members it uses are destroyed.
  std::jthread thread_;
};

}  // namespace umbra::discovery

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DISCOVERY_ANNOUNCER_H_
