// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to mjansson/mdns, the library with which the machines of a cluster
// find each other on a local network. This file works on the bytes of the
// messages. include/umbra/base/bridge/mdns/socket.h sends and receives them.
// This file owns what multicast DNS and DNS-SD are.
//
// What umbra uses it for. A render node has to connect to its coordinator node,
// and nobody wants to type an address on every machine. So the coordinator node
// announces itself on the network, and the render nodes ask for it
// (include/umbra/network/discovery/cluster.h). The bridge knows nothing of
// clusters. The caller names the kind of service, and gives what it announces.
//
// What the bridge adds. The library writes and reads names and records through
// raw pointers, and checks little of what it is given. The bridge encodes whole
// messages from umbra's plain types, and decodes any message into them. It
// checks both ways, and returns an error when something is malformed. An
// address, a port and the name of a host are umbra's own types
// (include/umbra/base/identity/network.h).
//
// DNS. A computer is reached at an address, a number. People use names. DNS is
// the system that turns a name into an address, or into something else that the
// name stands for. Usually a program asks a server, which holds the names. The
// question and the answer are messages of the same form:
// - a question is a name and the type of what is asked for;
// - an answer is a resource record: a name, a type, and the data that the name
//   has. The type says what the data is. A record also carries its TTL, the
//   seconds for which others may keep it before they ask again.
//
// A message has a header, its questions, and then records in three sections
// (answers, authority and additional).
//
// A name is a row of labels, each at most 63 bytes. This file writes a dot
// after each label: `render-01.local.`.
//
// Multicast DNS. A small network often has no such server. Multicast DNS (mDNS,
// RFC 6762) does without one: it asks everybody. It uses multicast, a way to
// send one message to a whole group of machines. Every machine that takes part
// joins the group of address 224.0.0.251, port 5353, and the messages travel as
// UDP datagrams (section 3). A message to the group reaches all of them, but
// does not leave the local network, the link:
//
//                                        ┌──▶ machine B
//   machine A ──▶ group 224.0.0.251 ─────┼──▶ machine C
//      "who has render-01.local.?"       └──▶ render-01, which answers,
//                                             to the whole group too
//
// Each machine answers for the names that it owns, all under `local.`. The
// answer goes to the group too, so everyone hears it, and keeps it until its
// TTL ends.
//
// Owning a name. No server says who owns a name, so a machine claims it in
// three steps:
// 1. Probe (section 8.1). The machine asks the group for the name. It adds the
//    records it means to give the name, in the authority section. If a machine
//    answers with a record of that name, the name is taken.
// 2. Announce (section 8.3). If nobody answers, the name is its own. It sends
//    its records to the group, though nobody asked.
// 3. Withdraw (section 10.1). When it stops, it sends the same records once
//    more, with a TTL of 0. That is a goodbye. The others then forget the
//    records, and do not keep them until the old TTL ends.
//
// DNS-SD. A render node does not know the name of its coordinator node's
// machine. It knows only what it looks for. DNS-Based Service Discovery
// (DNS-SD, RFC 6763) finds a service by its kind. Each running service is an
// instance of a service type, such as `_umbra._tcp.local.`. Four types of
// record lead from the type to an address:
//
//   _umbra._tcp.local.                       the service type
//       │ PTR: an instance of it
//       ▼
//   render._umbra._tcp.local.                the instance named "render"
//       │ SRV: its port and its host    TXT: its details
//       ▼
//   render-01.local.                         the host
//       │ A: its IPv4 address
//       ▼
//   192.168.1.20
//
// - PTR lists the instances of a type, with one record per instance. The name
//   of an instance is `<instance>._<service>._tcp.local.`, and its first label
//   tells it from the others of its type.
// - SRV gives the port of an instance, and the host that serves it.
// - TXT gives details of an instance, as key=value strings.
// - A gives an IPv4 address of a host.
//
// A machine that asks for the PTR records of a type learns every instance on
// the link. The owner of an instance answers with all four types of record, so
// one answer says where to connect.
//
// Shared and unique records. Many machines may each have a PTR record of one
// service type, so that name is shared. The name of an instance is unique,
// since one machine owns it. When the owner sends a new SRV or TXT record, it
// replaces whatever others remember. The record says so with one bit, the
// cache-flush bit, the top bit of the record's class (section 10.2). The class
// is a field that otherwise always says Internet.
//
// The host's name is not the bridge's to claim. Another program of the machine,
// such as avahi-daemon, may already own `<host>.local.`, with more addresses
// than the instance gives. So the bridge sends A records without the
// cache-flush bit, which would make every machine forget the other addresses. A
// goodbye leaves the A records out.
//
// How long records live (section 10). A record that names a host, SRV or A,
// lives 120 seconds, since a host may change its address. PTR and TXT records
// live 4500 seconds, or 75 minutes.
//
// Checks. The bridge checks every name and every TXT string before it encodes
// them:
// - a label has 1 to 63 bytes and no dot, since the library splits names at
//   dots, and a dot in a label would make two labels;
// - a service type is such labels, each followed by a dot;
// - a TXT key is printable US-ASCII without `=`;
// - a TXT string has at most 255 bytes (RFC 6763, section 6).
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762. Used: probing (section 8.1),
//   announcing (section 8.3) and TTLs (section 10). Also used: the group and
//   the port (section 3), goodbyes (section 10.1), the cache-flush bit (section
//   10.2) and the size of a message (section 17). The sections above are its
//   own.
// - S. Cheshire, M. Krochmal, "DNS-Based Service Discovery", RFC 6763, IETF,
//   2013, https://www.rfc-editor.org/rfc/rfc6763. Used: instance names (section
//   4), TXT records (section 6), the records of a response (section 12).
// - P. Mockapetris, "Domain Names - Implementation and Specification", RFC
//   1035, IETF, 1987, https://www.rfc-editor.org/rfc/rfc1035. Used: the format
//   of a message (section 4) and of names (section 3.1).

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::mdns {

// The largest mDNS message a machine sends or receives, in bytes of UDP
// payload (RFC 6762, section 17).
inline constexpr std::size_t kMaxMessageSize = 9000;

// One key=value string of a TXT record (RFC 6763, section 6.3).
struct TxtEntry {
  // Printable US-ASCII without `=`, at least 1 byte. DNS-SD compares keys
  // without regard to case.
  std::string key;
  // Any bytes, possibly none. The value follows the `=`.
  std::string value;
};

// A DNS-SD service instance, with everything a machine needs to reach it.
// The probe, the announcement and the goodbye carry it.
struct Instance {
  // The service type of the instance, a name with a dot after each label:
  // `_<service>._tcp.local.`.
  std::string service_type;
  // The instance label, unique on the link: 1 to 63 bytes, no dot. The
  // instance's name is `<name>.<service_type>`.
  std::string name;
  // The label of the machine that serves the instance: 1 to 63 bytes, no
  // dot. The host name is `<host>.local.`. The SRV record names it, and the
  // A records resolve it.
  identity::HostName host;
  // The TCP port of the service, which the SRV record gives.
  identity::Port port{};
  // The IPv4 addresses of the host, one A record each in an announcement.
  // With none, the announcement holds no A record.
  std::vector<identity::Ipv4Address> addresses;
  // The strings of the TXT record, in order. With none, the TXT record
  // holds one empty string. RFC 6763 (section 6.1) requires that of an
  // instance with nothing to say.
  std::vector<TxtEntry> txt;
};

// Encodes the query that learns the instances of `service_type`, a name
// such as Instance::service_type. The query asks one question, for the PTR
// records of the service type. It asks for multicast answers, which every
// socket on port 5353 of the machine hears. Fails with kInvalidArgument
// when `service_type` is malformed (see the file's description).
[[nodiscard]] std::expected<std::vector<std::byte>, core::Error> EncodeQuery(
    std::string_view service_type);

// Encodes the probe for `instance`'s name (RFC 6762, section 8.1). The
// probe asks one question, for every record of the name. Its authority
// section holds the SRV and TXT records the machine means to own.
//
// The probe asks for multicast answers. Section 8.1 recommends unicast
// answers for a first probe, but port 5353 is shared with SO_REUSEPORT.
// The kernel hands a unicast datagram to one of the sockets that share the
// port, which may be another program's.
//
// Fails with kInvalidArgument when a name or a TXT string is malformed (see
// the file's description).
[[nodiscard]] std::expected<std::vector<std::byte>, core::Error> EncodeProbe(
    const Instance& instance);

// Encodes the response that announces `instance` (RFC 6762, section 8.3).
// The same response answers a query for the instance. Its answer section
// holds, in order:
//
// - the PTR record of the service type;
// - the SRV and TXT records of the instance, with the cache-flush bit;
// - an A record per address, without the cache-flush bit.
//
// The records carry the TTLs of section 10. Fails as EncodeProbe does.
[[nodiscard]] std::expected<std::vector<std::byte>, core::Error>
EncodeAnnouncement(const Instance& instance);

// Encodes the response that withdraws `instance` (RFC 6762, section 10.1).
// The response holds the PTR, SRV and TXT records at a TTL of 0. It leaves
// out the A records of the host name (see the file's description). Fails
// as EncodeProbe does.
[[nodiscard]] std::expected<std::vector<std::byte>, core::Error> EncodeGoodbye(
    const Instance& instance);

// Whether a message asks or answers, by the QR bit of its header.
enum class MessageKind : std::uint8_t {
  // A query: questions, and in a probe, the records the probe proposes.
  kQuery,
  // A response: records that answer a query, or unsolicited records.
  kResponse,
};

// The record types umbra reads and writes, by their number on the wire. A
// question may carry any other number, which keeps its value.
// NOLINTNEXTLINE(performance-enum-size): a type is 16 bits on the wire.
enum class RecordType : std::uint16_t {
  // An IPv4 address of a host name.
  kA = 1,
  // A pointer from a service type to an instance name.
  kPtr = 12,
  // The key=value strings of an instance name.
  kTxt = 16,
  // The port and host of an instance name (RFC 2782).
  kSrv = 33,
  // In a question only: every record of the name.
  kAny = 255,
};

// One question of a message: a name, and the type of record it asks for.
struct Question {
  // The name asked for, with a dot after each label, in the case the sender
  // wrote. DNS compares names without regard to case.
  std::string name;
  // The type asked for; kAny asks for every record of the name.
  RecordType type = RecordType::kAny;
};

// The section of a message that holds a record.
enum class Section : std::uint8_t {
  // Answers: the records of a response, or the known answers of a query.
  kAnswer,
  // Authority: in a probe, the records the probe proposes for the name.
  kAuthority,
  // Additional: records the sender expects the receiver to want next.
  kAdditional,
};

// The data of a PTR record.
struct PtrData {
  // The name the record points to. For a service type, it is an instance's
  // name.
  std::string target;
};

// The data of an SRV record. Decode drops its priority and weight, which
// choose among several servers of one name, since an instance has one.
struct SrvData {
  // The TCP port of the service.
  identity::Port port{};
  // The DNS name of the host that serves the instance, `<host>.local.`,
  // as the message spells it.
  std::string target;
};

// The data of an A record.
struct AData {
  // The address of the record's host name.
  identity::Ipv4Address address;
};

// The data of a TXT record.
struct TxtData {
  // The strings of the record, in order, the first 64 at most. A string
  // without `=` has an empty value. Decode skips an empty string, and one
  // whose key is not printable US-ASCII, as RFC 6763 (section 6.4) asks.
  std::vector<TxtEntry> entries;
};

// A resource record of a message, of a type umbra reads.
struct Record {
  // The section of the message that held the record.
  Section section = Section::kAnswer;
  // The name the record belongs to, written as Question::name is.
  std::string name;
  // How long a cache may keep the record: its TTL, which the message holds
  // in whole seconds. A TTL of 0 withdraws it.
  std::chrono::seconds ttl{};
  // The record's type and data.
  std::variant<PtrData, SrvData, AData, TxtData> data;
};

// An mDNS message, as Decode reads it.
struct Message {
  // Query or response.
  MessageKind kind = MessageKind::kQuery;
  // The questions, in order.
  std::vector<Question> questions;
  // The PTR, SRV, A and TXT records, in the order of the message. Records
  // of other types are left out.
  std::vector<Record> records;
};

// Decodes `bytes`, one UDP payload, as a message. Fails with
// kInvalidArgument when the header, a question or a record runs past the
// end. Fails the same way when a name is malformed, or when a record's
// data does not fit its type.
[[nodiscard]] std::expected<Message, core::Error> Decode(
    std::span<const std::byte> bytes);

}  // namespace umbra::base::bridge::mdns

UMBRA_ASSUME_NONNULL_END
