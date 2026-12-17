// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a coordinator and its render nodes share to find each other: the name of
// their cluster, which is the instance label the coordinator announces by
// mDNS, the strings of its TXT record, and the coordinator as a render node
// finds it. This file owns umbra's account of discovery; mDNS and DNS-SD
// themselves, the records and the messages, are explained in
// include/umbra/ext/mdns/records.h.
//
// A cluster is one coordinator and the render nodes that render for it, named
// by a string both take with `--cluster`
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md). The coordinator
// owns the DNS-SD instance of umbra's service type, kServiceType,
// `<cluster>._umbra._tcp.local.`: its SRV record gives the port of its
// control connections and the host that serves them, and its TXT record
// holds its build, `version=<version>` and `commit=<commit>`, for people to
// read (docs/adr/0070-the-txt-record-says-the-build.md). A render node looks
// for the instance whose label is its cluster's, and tries every
// coordinator it finds: one of another build refuses it at the handshake
// (include/umbra/cluster/transport.h), which is where a cluster tells
// builds apart. The service type is a format that outlives a build, read
// by every build that browses the link
// (docs/adr/0057-the-protocol-has-no-version-of-its-own.md); the TXT keys
// are read by people alone.
//
// Discovery has two halves, each a state machine that takes the time and
// the messages it hears as arguments and says what to send and when, with
// no network and no clock of its own, so that a test drives it message by
// message:
//
//   coordinator: Responder (responder.h), driven over the network by
//                Announcer (announcer.h): probe for the name, announce it,
//                answer the queries for it, withdraw it.
//   render node: Browser (browser.h), driven by Finder (finder.h): query
//                for the instances, keep the cluster's coordinator, choose
//                when to connect to it, back off when that fails.
//
// Instance labels, like every DNS name, compare without regard to the case
// of ASCII letters (RFC 1034, section 3.1), so the cluster `Render` is the
// cluster `render`.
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
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/ext/mdns/records.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::discovery {

// The clock every deadline of discovery is measured on: monotonic, so that
// a change of the wall clock neither fires nor delays a probe or a query.
using Clock = std::chrono::steady_clock;

// The DNS-SD service type of umbra, as a name, whose instances are the
// coordinators of clusters.
inline constexpr std::string_view kServiceType = "_umbra._tcp.local.";

// The TXT keys of the coordinator's build, for people who browse the
// network; no program reads them. `version` holds umbra's version, "0.5.0";
// `commit` the commit it was built from, as core::BuildInfo says it: a full
// hash, "-dirty" after it when tracked files had changes, or "unknown".
inline constexpr std::string_view kVersionKey = "version";
inline constexpr std::string_view kCommitKey = "commit";

// Checks `name` as the name of a cluster, which is the instance label the
// coordinator announces: 1 to 63 bytes, no dot, and no control character
// (RFC 6763, section 4.1.1). Fails with kInvalidArgument, saying why.
[[nodiscard]] std::expected<void, core::Error> CheckClusterName(
    std::string_view name);

// The strings of the TXT record a coordinator announces: this binary's
// version and commit, under kVersionKey and kCommitKey.
[[nodiscard]] std::vector<ext::mdns::TxtEntry> TxtOfThisBuild();

// The coordinator of a cluster, as a render node finds it.
struct Coordinator {
  // The label of the machine that serves it, from its SRV record:
  // "render-01" for `render-01.local.`. For messages to people.
  std::string host;
  // The address a render node connects to: the source of the first announcement
  // it heard, which is the coordinator's address on the link the render node
  // shares with it.
  ext::mdns::Ipv4Address address;
  // The TCP port of its control connections, from its SRV record.
  std::uint16_t port = 0;

  // Two coordinators are the same when their host and port are: a
  // coordinator that starts again on another port is another, but one heard
  // from two of its addresses, on two interfaces of one link, is one.
  friend bool operator==(const Coordinator& lhs, const Coordinator& rhs) {
    return lhs.host == rhs.host && lhs.port == rhs.port;
  }
};

// The machine's host name up to its first dot, "render-01" of
// "render-01.example.com": the host a coordinator's SRV record names, and
// the name a render node gives its coordinator. Fails with kUnavailable when
// the system cannot say it, and kInvalidArgument when it is no label of 1 to 63
// bytes.
[[nodiscard]] std::expected<std::string, core::Error> HostLabel();

// `coordinator` for messages to people: "render-01 (192.168.1.7:41234)".
[[nodiscard]] std::string Describe(const Coordinator& coordinator);

}  // namespace umbra::discovery

UMBRA_ASSUME_NONNULL_END
