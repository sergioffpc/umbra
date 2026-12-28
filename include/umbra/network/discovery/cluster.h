// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a coordinator node and its render nodes share to find each other on the
// network: the name of their cluster, what the coordinator node announces under
// that name, and the coordinator node as a render node finds it. This file owns
// what a cluster is, and how discovery works as a whole. What mDNS and DNS-SD
// are is in include/umbra/base/bridge/mdns/records.h.
//
// The cluster. A frame can take a machine hours. Several machines finish it
// sooner when they share its sample passes
// (include/umbra/contract/pass/image_tile_counter.h). Such a group is a
// cluster. It has one coordinator node, the process that hands out the work and
// writes the images. The others are its render nodes, the processes that
// render.
//
// Several clusters can share one network, so each has a name, such as "render".
// A person gives the same name on every machine:
//
//   umbra render scene.usda --cluster=render     the coordinator node
//   umbra join --cluster=render                  each render node
//
// Discovery. To connect, a render node needs the coordinator node's address and
// port (include/umbra/base/identity/network.h). Nobody wants to type them on
// every machine, and the port may change from run to run. Discovery finds them
// from the cluster's name alone:
//
//   coordinator node, on render-01             render node
//
//   "the cluster render is on render-01,
//    port 41234", to the whole network  ────►  hears it if it already runs
//
//                                       ◄────  "which coordinator nodes are
//                                               there?", when it starts later
//   the same announcement again         ────►  picks the one named "render"
//
//                                       ◄────  connects to 192.168.1.7:41234
//
// So the two may start in either order. No machine holds a list of the others,
// and no server stands between them. The messages are those of mDNS, which
// reach every machine of the link, the local network. They do not cross a
// router to another network.
//
// The instance. In the terms of DNS-SD, umbra has a service type, kServiceType,
// and each coordinator node is one instance of it. The name of the instance
// starts with the cluster's: `render._umbra._tcp.local.`. Two of its records
// carry what umbra has to say:
//
// - The SRV record gives the port where the coordinator node listens for its
//   render nodes, and the host that it runs on.
// - The TXT record gives the coordinator node's build, as `version=<version>`
//   and `commit=<commit>`. People who browse the network read it, and no
//   program does (docs/adr/0070-the-txt-record-says-the-build.md).
//
// The name of a cluster becomes one label of a DNS name, so not every text will
// do. A ClusterName is text checked as such a label, and not a bare string
// (docs/adr/0069-quantities-carry-their-unit.md, rule 9). DNS compares names
// without regard to the case of ASCII letters (RFC 1034, section 3.1). So the
// cluster `Render` is the cluster `render`.
//
// One coordinator node per cluster. Two coordinator nodes of one name would
// split the render nodes between them. So a coordinator node first asks the
// network whether its name is taken, and refuses to start if it is
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
//
// What discovery does not decide. Finding a coordinator node is not joining it.
// Two checks come after, as the connection opens:
//
// - The build. All machines of a cluster run one build of umbra. A render node
//   tries every coordinator node of its cluster that it finds, and the
//   handshake refuses another build
//   (include/umbra/network/transport/transport.h). So the service type and the
//   records have to be readable by every build
//   (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
// - The cluster token. Discovery itself checks no secret. Any machine of the
//   link can read an announcement, or send one under a cluster's name, and so
//   keep the real coordinator node from claiming it. A cluster that has a token
//   checks it before any run crosses the connection
//   (include/umbra/network/transport/token.h,
//   docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md).
//
// The two halves. Each side of discovery is split in two. A state machine
// decides what to send and when. It has no network and no clock: its caller
// hands it the time and the messages heard. So a test can play a run of hours
// in an instant. A driver runs the state machine over real sockets and the real
// clock:
//
//                      state machine              driver
//   coordinator node   Responder (responder.h)    Announcer (announcer.h)
//   render node        Browser (browser.h)        Finder (finder.h)
//
// Responder claims the cluster's name, announces it and answers the queries for
// it. Browser asks for coordinator nodes, remembers the one of its cluster, and
// says when to connect to it.
//
// Sources:
// - P. Mockapetris, "Domain Names - Concepts and Facilities", RFC 1034,
//   IETF, 1987, https://www.rfc-editor.org/rfc/rfc1034; names compare
//   without regard to case (section 3.1).
// - S. Cheshire, M. Krochmal, "DNS-Based Service Discovery", RFC 6763, IETF,
//   2013, https://www.rfc-editor.org/rfc/rfc6763; instance names (section
//   4.1.1), TXT records (section 6).

#pragma once

#include <chrono>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::discovery {

// The clock that measures every deadline of discovery. It is monotonic, so
// a change of the wall clock neither fires nor delays a probe or a query.
using Clock = std::chrono::steady_clock;

// umbra's DNS-SD service type, as a DNS name. Each instance of it is the
// coordinator node of one cluster.
inline constexpr std::string_view kServiceType = "_umbra._tcp.local.";

// The TXT keys of the coordinator node's build. They are for people who browse
// the network, and no program reads them:
//
// - `version` holds umbra's version, such as "0.5.0".
// - `commit` holds the commit of the build, as base::core::Build holds it.
//   It is a full hash, then "-dirty" when tracked files had changes. It is
//   "unknown" when the binary was built outside a git checkout.
inline constexpr std::string_view kVersionKey = "version";
inline constexpr std::string_view kCommitKey = "commit";

// The name of a cluster. It is the first label of the instance that the
// coordinator node announces. So it holds 1 to 63 bytes, and no control
// character (RFC 6763, section 4.1.1). It holds no dot either, since the bridge
// splits names into labels at dots. FromText alone makes a ClusterName, so
// every one is such a label.
class ClusterName {
 public:
  // Checks `text` as the name of a cluster, and gives the name. Text at a
  // boundary, such as `--cluster`, becomes a name here. Fails with
  // kInvalidArgument, saying why.
  [[nodiscard]] static std::expected<ClusterName, base::core::Error> FromText(
      std::string_view text);

  // The name's text, for a boundary to hand over.
  [[nodiscard]] std::string_view Text() const UMBRA_LIFETIMEBOUND {
    return text_;
  }

  // Two names are equal when their bytes are. DNS compares the instance
  // labels without regard to case (see the file's description).
  [[nodiscard]] friend bool operator==(const ClusterName&,
                                       const ClusterName&) = default;

 private:
  // The name `text`, which FromText checked.
  explicit ClusterName(std::string_view text) : text_(text) {}

  // The name, a valid instance label.
  std::string text_;
};

// The strings of the TXT record that a coordinator node of `build`
// announces. They hold the build's version and commit, under kVersionKey
// and kCommitKey. The commit is in full
// (docs/adr/0070-the-txt-record-says-the-build.md).
[[nodiscard]] std::vector<base::bridge::mdns::TxtEntry> TxtOf(
    const base::core::Build& build);

// The coordinator node of a cluster, as a render node finds it.
struct CoordinatorNode {
  // The label of the machine that serves the coordinator node, from its SRV
  // record, such as "render-01" for `render-01.local.`. Only messages to
  // people use it.
  base::identity::HostName host;
  // Where a render node connects to:
  // - the address is the source of the first announcement that the render
  //   node heard, so the coordinator node's address on the link both share;
  // - the port is the one where the coordinator node listens for its render
  //   nodes, from its SRV record.
  transport::Endpoint endpoint;

  // Two coordinator nodes are the same when their host and port are the same.
  // The address does not count. A coordinator node that starts again on another
  // port is another coordinator node. One heard from two of its addresses, on
  // two interfaces of one link, is one coordinator node.
  friend bool operator==(const CoordinatorNode& lhs,
                         const CoordinatorNode& rhs) {
    return lhs.host == rhs.host && lhs.endpoint.port == rhs.endpoint.port;
  }
};

// The machine's host name up to its first dot, such as "render-01" of
// "render-01.example.com". A coordinator node's SRV record names this host. A
// render node gives this name to its coordinator node. Fails with kUnavailable
// when the system cannot read the host name. Fails with kInvalidArgument
// when the label is not 1 to 63 bytes.
[[nodiscard]] std::expected<base::identity::HostName, base::core::Error>
HostLabel();

// Describes `coordinator_node` for messages to people, such as
// "render-01 (192.168.1.7:41234)".
[[nodiscard]] std::string Describe(const CoordinatorNode& coordinator_node);

}  // namespace umbra::network::discovery

// Writes a cluster's name as its text, with the options of a string.
template <>
struct std::formatter<umbra::network::discovery::ClusterName, char>
    : std::formatter<std::string_view, char> {
  // Writes `cluster` into the context's output.
  template <typename Context>
  Context::iterator format(
      const umbra::network::discovery::ClusterName& cluster,
      Context& context) const {
    return std::formatter<std::string_view, char>::format(cluster.Text(),
                                                          context);
  }
};

UMBRA_ASSUME_NONNULL_END
