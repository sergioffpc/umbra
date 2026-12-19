// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to mjansson/mdns that works on bytes. It encodes the messages
// that probe for, announce and withdraw a DNS-SD service instance. It
// encodes the query that looks for the instances of a service type. It
// decodes any mDNS message into umbra's plain types. The caller chooses the
// service type. Nothing here touches the network:
// include/umbra/base/bridge/mdns/socket.h sends and receives the bytes. This
// file owns umbra's account of mDNS and DNS-SD.
//
// DNS messages. A DNS message is a header, then questions, then resource
// records in three sections:
//
// - a question is a name and a record type;
// - the three sections are answers, authority and additional;
// - a record is a name, a type, a class, a TTL in seconds and its data.
//
// A name is a sequence of labels, each at most 63 bytes. This file writes a
// name with a dot after each label: `render-01.local.`.
//
// Multicast DNS. Multicast DNS (RFC 6762) serves the names under `local.`
// without a server. It carries DNS messages over UDP to the group
// 224.0.0.251, port 5353, of the local link. Every machine that joins the
// group hears every query. Each machine answers for the names it owns. Each
// machine caches the records it hears, for their TTL. A query asks the
// link. A response holds records, and goes to the group too.
//
// A machine claims, announces and gives up a name in three steps:
//
// 1. Probe (section 8.1). The machine asks for the name. It puts the
//    records it means to give the name in the authority section. Any
//    response with a record of that name means another machine owns it.
// 2. Announce (section 8.3). Once the name is its own, the machine sends
//    the records in an unsolicited response.
// 3. Withdraw (section 10.1). The machine sends the same records at a TTL
//    of 0, a goodbye. Every cache drops them at once.
//
// Shared and unique records. Many machines answer with the records of a
// shared name, such as the PTR records of a service type. One machine alone
// owns a unique name. Its records set the cache-flush bit, the top bit of
// the class. That bit tells caches to drop what other machines sent of the
// name and type (section 10.2). The SRV and TXT records of an instance are
// unique.
//
// The host name is not the bridge's to claim. The machine's own responder,
// such as avahi-daemon, may already own `<host>.local.`, with more
// addresses than an instance gives. So the A records go without the
// cache-flush bit, which would drop the responder's other addresses from
// every cache. A goodbye leaves the A records alone.
//
// The TTLs follow section 10. The records that name a host, here the SRV
// and A records, live 120 s. The PTR and TXT records live 4500 s, or 75
// minutes.
//
// DNS-SD. DNS-Based Service Discovery (RFC 6763) names services with these
// records:
//
// - a service type, `_<service>._tcp.local.`, has a PTR record per
//   instance, which points at the instance's name;
// - an instance's name is `<instance>._<service>._tcp.local.`, and its
//   first label tells the instance from the others of its type;
// - an instance's name has an SRV record, which gives the service's port
//   and the host that serves it, `<host>.local.`;
// - an instance's name has a TXT record, which holds key=value strings;
// - a host name has an A record per IPv4 address.
//
// A machine that asks for the PTR records of a service type learns every
// instance on the link. The owner of an instance answers with all four
// kinds of record. So one response tells where to connect.
//
// Checks. Every name and TXT string is checked before it is encoded:
//
// - a label has 1 to 63 bytes and no dot, since the library splits names
//   at dots, and a dot in a label would make two labels;
// - a service type is such labels, each followed by a dot;
// - a TXT key is printable US-ASCII without `=`;
// - a TXT string has at most 255 bytes (RFC 6763, section 6).
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762. Used: probing (section 8.1),
//   announcing (section 8.3) and TTLs (section 10). Also used: goodbyes
//   (section 10.1), the cache-flush bit (section 10.2) and the size of a
//   message (section 17).
// - S. Cheshire, M. Krochmal, "DNS-Based Service Discovery", RFC 6763, IETF,
//   2013, https://www.rfc-editor.org/rfc/rfc6763. Used: instance names
//   (section 4), TXT records (section 6), the records of a response
//   (section 12).
// - P. Mockapetris, "Domain Names - Implementation and Specification",
//   RFC 1035, IETF, 1987, https://www.rfc-editor.org/rfc/rfc1035. Used: the
//   format of a message (section 4) and of names (section 3.1).

#pragma once

#include <array>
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

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::mdns {

// The largest mDNS message a machine sends or receives, in bytes of UDP
// payload (RFC 6762, section 17).
inline constexpr std::size_t kMaxMessageSize = 9000;

// An IPv4 address, its octets in network order: 192.168.1.7 is
// {192, 168, 1, 7}.
struct Ipv4Address {
  // The four octets, most significant first.
  std::array<std::uint8_t, 4> octets{};

  // Two addresses are equal when every octet is.
  friend bool operator==(const Ipv4Address&, const Ipv4Address&) = default;
};

// Returns `address` in dotted decimal, such as "192.168.1.7", for messages
// to people.
[[nodiscard]] std::string ToString(Ipv4Address address);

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
  std::string host;
  // The TCP port of the service, which the SRV record gives.
  std::uint16_t port = 0;
  // The IPv4 addresses of the host, one A record each in an announcement.
  // With none, the announcement holds no A record.
  std::vector<Ipv4Address> addresses;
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
  std::uint16_t port = 0;
  // The host name that serves the instance, `<host>.local.`.
  std::string target;
};

// The data of an A record.
struct AData {
  // The address of the record's host name.
  Ipv4Address address;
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
