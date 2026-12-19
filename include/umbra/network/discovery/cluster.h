// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a coordinator node and its render nodes share to find each other. They
// share the name of their cluster, the strings of the coordinator node's TXT
// record, and the coordinator node as a render node finds it. This file owns
// umbra's account of discovery. The mDNS and DNS-SD messages and records
// are explained in include/umbra/base/bridge/mdns/records.h.
//
// The cluster. A cluster is one coordinator node and the render nodes that
// render for it. A ClusterName names the cluster, and both take it with
// `--cluster` (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
// The name is also the label of the instance that the coordinator node
// announces by mDNS. So a ClusterName is text checked as such a label, and
// no bare string (docs/adr/0069-quantities-carry-their-unit.md, rule 9).
//
// The instance. The coordinator node owns one DNS-SD instance of umbra's
// service type, kServiceType: `<cluster>._umbra._tcp.local.`. The instance has
// two records:
//
// - The SRV record gives the port of the coordinator node's control
//   connections, and the host that serves them.
// - The TXT record holds the coordinator node's build, as `version=<version>`
//   and `commit=<commit>`. People read it, and no program does
//   (docs/adr/0070-the-txt-record-says-the-build.md).
//
// The build. A render node looks for the instance whose label is its
// cluster's. It tries every coordinator node of its cluster that it finds. A
// coordinator node of another build refuses it at the handshake
// (include/umbra/network/transport/transport.h). The handshake is where a
// cluster tells builds apart. The service type is a format that outlives a
// build: every build that browses the link reads it
// (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
//
// The two halves. Each half of discovery is a state machine. It takes the
// time and the messages it hears as arguments, and says what to send and
// when. It has no network and no clock of its own, so a test drives it
// message by message:
//
// - The coordinator node's half is Responder (responder.h). Announcer
//   (announcer.h) drives it over the network. It probes for the name,
//   announces it, answers the queries for it, and withdraws it.
// - The render node's half is Browser (browser.h). Finder (finder.h) drives
//   it. It queries for the instances, keeps the cluster's coordinator node,
//   chooses when to connect to it, and backs off when that fails.
//
// Case. Instance labels compare without regard to the case of ASCII
// letters, like every DNS name (RFC 1034, section 3.1). So the cluster
// `Render` is the cluster `render`.
//
// Sources:
// - S. Cheshire, M. Krochmal, "DNS-Based Service Discovery", RFC 6763, IETF,
//   2013, https://www.rfc-editor.org/rfc/rfc6763; instance names (section
//   4.1.1), TXT records (section 6).
// - P. Mockapetris, "Domain Names - Concepts and Facilities", RFC 1034,
//   IETF, 1987, https://www.rfc-editor.org/rfc/rfc1034; names compare
//   without regard to case (section 3.1).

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
#include "umbra/base/quantity/network.h"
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

// The name of a cluster. It is the instance label that the coordinator node
// announces. So it holds 1 to 63 bytes, no dot, and no control character
// (RFC 6763, section 4.1.1). FromText alone makes one, so every ClusterName
// is such a label.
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
  base::quantity::HostName host;
  // Where a render node connects to:
  // - the address is the source of the first announcement that the render
  //   node heard, so the coordinator node's address on the link both share;
  // - the port is that of the coordinator node's control connections, from
  //   its SRV record.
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
[[nodiscard]] std::expected<base::quantity::HostName, base::core::Error>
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
