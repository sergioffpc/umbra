// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to mjansson/mdns, the half that works on bytes: it encodes the
// messages by which a machine probes for, announces and withdraws a DNS-SD
// service instance, and the query by which a machine looks for the
// instances of a service type, and decodes any mDNS message into umbra's
// plain types. The service type is the caller's. Nothing
// here touches the network; include/umbra/ext/mdns/socket.h sends and
// receives the bytes. This file owns umbra's account of mDNS and DNS-SD.
//
// DNS, multicast. A DNS message is a header, then questions, each a name and
// a record type, then resource records in three sections, answers,
// authority and additional, each record a name, a type, a class, a TTL in
// seconds and its data. A name is a sequence of labels, each at most 63
// bytes, written here with a dot after each: `render-01.local.`. Multicast
// DNS (RFC 6762) carries these messages over UDP to the group 224.0.0.251,
// port 5353, of the local link, for names under `local.`: every machine
// that joins the group hears every query and answers for the names it owns,
// and with no server, each machine caches what it hears for the records'
// TTL. A query asks the link; a response, sent to the group too, holds
// records. Before a machine takes a name, it probes for it: it asks for the
// name, with the records it means to give it in the authority section, and
// any response that holds a record of that name means another machine
// owns it (section 8.1). Once the name is its own, it announces its records
// in an unsolicited response (section 8.3). When it gives them up, it
// withdraws them with a response of the same records at a TTL of 0, which
// every cache drops at once (section 10.1).
//
// A record is shared or unique. Many machines answer with records of a
// shared name, such as the PTR records of a service type; one alone owns a
// unique name, and sets in its records the cache-flush bit, the top bit of
// the class, which tells caches to drop what they hold of that name and
// type from anyone else (section 10.2). The SRV and TXT records of an
// instance are unique. Its host name is not the bridge's to claim: the
// machine's own responder, such as avahi-daemon, may own `<host>.local.`
// already, with more addresses than an instance gives. So the A records go
// without the cache-flush bit, which would drop that responder's other
// addresses from every cache, and a goodbye leaves them alone. The TTLs
// follow section 10: 120 s for the records of a host name, the SRV and A
// records here, and 4500 s, 75 minutes, for the rest.
//
// DNS-SD (RFC 6763) names services with these records. A service type,
// `_<service>._tcp.local.`, has a PTR record per instance, which points at
// the instance's name, `<instance>._<service>._tcp.local.`, whose first
// label names the instance among the others. The instance name has an SRV
// record, which gives the port of the service and the host that serves it,
// `<host>.local.`, and a TXT record, which holds key=value strings. The
// host name has an A record per IPv4 address. A machine that asks for the
// PTR records of the service type learns every instance on the link; the
// owner of an instance answers with all four kinds, so one response tells
// where to connect.
//
// Every name and TXT string is checked before it is encoded: a label of 1
// to 63 bytes without a dot (the library splits names at dots, so a dot in
// a label would make two labels), a service type of such labels each
// followed by a dot, a TXT key of printable US-ASCII without `=`, and a TXT
// string of at most 255 bytes (RFC 6763, section 6).
//
// Sources:
// - S. Cheshire, M. Krochmal, "Multicast DNS", RFC 6762, IETF, 2013,
//   https://www.rfc-editor.org/rfc/rfc6762; probing (section 8.1),
//   announcing (section 8.3), TTLs (section 10), goodbyes (section 10.1),
//   the cache-flush bit (section 10.2), the size of a message (section 17).
// - S. Cheshire, M. Krochmal, "DNS-Based Service Discovery", RFC 6763, IETF,
//   2013, https://www.rfc-editor.org/rfc/rfc6763; instance names (section
//   4), TXT records (section 6), the records of a response (section 12).
// - P. Mockapetris, "Domain Names - Implementation and Specification",
//   RFC 1035, IETF, 1987, https://www.rfc-editor.org/rfc/rfc1035; the
//   format of a message (section 4) and of names (section 3.1).

#ifndef UMBRA_EXT_MDNS_RECORDS_H_
#define UMBRA_EXT_MDNS_RECORDS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::mdns {

// The largest mDNS message a machine sends or receives, in bytes, UDP
// payload only (RFC 6762, section 17).
inline constexpr std::size_t kMaxMessageSize = 9000;

// An IPv4 address, its octets in network order: 192.168.1.7 is
// {192, 168, 1, 7}.
struct Ipv4Address {
  // The four octets, most significant first.
  std::array<std::uint8_t, 4> octets{};

  // Two addresses are equal when every octet is.
  friend bool operator==(const Ipv4Address&, const Ipv4Address&) = default;
};

// `address` in dotted decimal, "192.168.1.7", for messages to people.
[[nodiscard]] std::string ToString(Ipv4Address address);

// One key=value string of a TXT record (RFC 6763, section 6.3).
struct TxtEntry {
  // Printable US-ASCII without `=`, 1 byte or more; DNS-SD compares keys
  // without regard to case.
  std::string key;
  // Any bytes, possibly none; written after the `=`.
  std::string value;
};

// A DNS-SD service instance, and everything a machine needs to reach it:
// what the probe, the announcement and the goodbye carry.
struct Instance {
  // The service type it is an instance of, as a name with a dot after each
  // label: `_<service>._tcp.local.`.
  std::string service_type;
  // The instance label, unique on the link: 1 to 63 bytes, no dot. The
  // instance's name is `<name>.<service_type>`.
  std::string name;
  // The label of the machine that serves the instance, as its SRV record
  // names it and its A records resolve it: 1 to 63 bytes, no dot. The host
  // name is `<host>.local.`.
  std::string host;
  // The TCP port of the service, which the SRV record gives.
  std::uint16_t port = 0;
  // The IPv4 addresses of the host, one A record each in an announcement;
  // none sends no A record.
  std::vector<Ipv4Address> addresses;
  // The strings of the TXT record, in order. None sends a TXT record of one
  // empty string, as RFC 6763 (section 6.1) requires of an instance with
  // nothing to say.
  std::vector<TxtEntry> txt;
};

// The query a machine sends to learn the instances of `service_type`, a
// name such as Instance::service_type: one question for its PTR records.
// It asks for multicast answers, which every socket on port 5353 of the
// machine hears. Fails with kInvalidArgument when `service_type` is
// malformed (see the file's description).
[[nodiscard]] std::expected<std::vector<std::byte>, core::Error> EncodeQuery(
    std::string_view service_type);

// The probe for `instance`'s name (RFC 6762, section 8.1): a question for
// every record of the name, with the SRV and TXT records the machine
// means to own in the authority section. It asks for multicast answers, not
// the unicast ones that section 8.1 recommends for a first probe: port 5353
// is shared with SO_REUSEPORT, and the kernel hands a unicast datagram to
// one of the sockets that share it, which may be another program's. Fails
// with kInvalidArgument when a name or a TXT string is malformed (see the
// file's description).
[[nodiscard]] std::expected<std::vector<std::byte>, core::Error> EncodeProbe(
    const Instance& instance);

// The response that announces `instance` (RFC 6762, section 8.3), and that
// answers a query for it: in the answer section, the PTR record of its
// service type, then the SRV, TXT and A records of the instance, the SRV
// and TXT with the cache-flush bit, with the TTLs of section 10. Fails as
// EncodeProbe does.
[[nodiscard]] std::expected<std::vector<std::byte>, core::Error>
EncodeAnnouncement(const Instance& instance);

// The response that withdraws `instance` (RFC 6762, section 10.1): its
// PTR, SRV and TXT records with a TTL of 0, but not the A records of its
// host name (see the file's description). Fails as EncodeProbe does.
[[nodiscard]] std::expected<std::vector<std::byte>, core::Error> EncodeGoodbye(
    const Instance& instance);

// Whether a message asks or answers: the QR bit of its header.
enum class MessageKind : std::uint8_t {
  // A query: questions, and in a probe, the records it proposes.
  kQuery,
  // A response: records, answering a query or unsolicited.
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

// A question of a message.
struct Question {
  // The name asked for, with a dot after each label, in the case it was
  // sent in; DNS compares names without regard to case.
  std::string name;
  // The type asked for; kAny asks for every record of the name.
  RecordType type = RecordType::kAny;
};

// The section of a message a record was in.
enum class Section : std::uint8_t {
  // Answers: the records of a response, or the known answers of a query.
  kAnswer,
  // Authority: in a probe, the records it proposes for the name.
  kAuthority,
  // Additional: records the sender expects the receiver to want next.
  kAdditional,
};

// The data of a PTR record.
struct PtrData {
  // The name it points to: for a service type, an instance's name.
  std::string target;
};

// The data of an SRV record; its priority and weight, which choose among
// several servers of one name, are dropped, since an instance has one.
struct SrvData {
  // The TCP port of the service.
  std::uint16_t port = 0;
  // The host name that serves it, `<host>.local.`.
  std::string target;
};

// The data of an A record.
struct AData {
  // The address of the record's host name.
  Ipv4Address address;
};

// The data of a TXT record.
struct TxtData {
  // Its strings in order; a string without `=` has an empty value, and an
  // empty string or one whose key is not printable US-ASCII is skipped, as
  // RFC 6763 (section 6.4) asks.
  std::vector<TxtEntry> entries;
};

// A resource record of a message, of a type umbra reads.
struct Record {
  // Where in the message it was.
  Section section = Section::kAnswer;
  // The name it belongs to, as Question::name is written.
  std::string name;
  // How long a cache may keep it, in seconds; 0 withdraws it.
  std::uint32_t ttl = 0;
  // Its type and data.
  std::variant<PtrData, SrvData, AData, TxtData> data;
};

// An mDNS message, as Decode reads it.
struct Message {
  // Query or response.
  MessageKind kind = MessageKind::kQuery;
  // Its questions, in order.
  std::vector<Question> questions;
  // Its PTR, SRV, A and TXT records, in the order of the message; records
  // of other types are left out.
  std::vector<Record> records;
};

// `bytes`, one UDP payload, as a message. Fails with kInvalidArgument when
// the header, a question or a record runs past the end, or a name is
// malformed.
[[nodiscard]] std::expected<Message, core::Error> Decode(
    std::span<const std::byte> bytes);

// The instance label of `name` when it is an instance of `service_type`,
// `<label>.<service_type>` in any case; nullopt otherwise.
[[nodiscard]] std::optional<std::string> InstanceLabel(
    std::string_view name, std::string_view service_type);

}  // namespace umbra::ext::mdns

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_MDNS_RECORDS_H_
