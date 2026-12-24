// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the mjansson/mdns bridge encodes and decodes messages.
// include/umbra/base/bridge/mdns/records.h explains the messages and their
// records. The library writes and reads the names and the records, and the
// bridge checks them and puts the message together.
//
// How a message is encoded:
//
// 1. Check every label and TXT string. The library checks neither, so the
//    bridge checks them first, and the library never writes a malformed name.
// 2. Write the header: a query id of 0, the flags, and the count of each
//    section. RFC 6762 (section 18.1) asks for an id of 0 in multicast.
// 3. Write the questions, then the records, in order. Many of the names end
//    alike, so DNS compresses them (RFC 1035, section 4.1.4). The library
//    remembers where it wrote each name. When a later name ends with labels
//    already written, it writes a pointer of 2 bytes to them instead.
// 4. Write the TXT strings of an instance as one record, since the library
//    joins every TXT entry it is handed into one record. The library writes
//    every entry as key=value. So the bridge itself writes the TXT record of
//    one empty string, for an instance with no strings.
//
// A null position from the library means the message outgrew its buffer of
// kMaxMessageSize bytes. The encoding then ends with an error.
//
// How a message is decoded:
//
// 1. Read the header's flags and counts. Every number in a message is
//    big-endian: its most significant byte comes first.
// 2. Read each question's name with the library, which follows the compression
//    pointers. Then read the question's type, and skip its class.
// 3. Read each record's name, then its type, TTL and data length, and skip its
//    class. Read the data with the library's parser of that type. Skip a record
//    of another type by its length.
//
// The library reads a malformed name as far as it can. So the bridge first
// checks, with the library's skip, that the name ends inside the message.

#include "umbra/base/bridge/mdns/records.h"

#include <mdns.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::mdns {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::identity::Ipv4Address;
using ::umbra::base::identity::Port;

// The size of a message's header, in bytes: an id, the flags and four
// counts, 16 bits each (RFC 1035, section 4.1.1).
constexpr std::size_t kHeaderSize = 12;
// The size in bytes of what follows a record's name: its type, class, TTL
// and data length.
constexpr std::size_t kRecordFixedSize = 10;
// The size in bytes of what follows a question's name: its type and class.
constexpr std::size_t kQuestionFixedSize = 4;
// The flags of a response: QR, which marks a response, and AA, which says
// the sender owns the records (RFC 6762, sections 18.2 and 18.4).
constexpr std::uint16_t kResponseFlags = 0x8400;
// The QR bit of the flags, set in a response.
constexpr std::uint16_t kResponseBit = 0x8000;
// The longest label, in bytes (RFC 1035, section 2.3.4).
constexpr std::size_t kMaxLabel = 63;
// The longest TXT string, in bytes, key, `=` and value together. One byte
// holds the string's length.
constexpr std::size_t kMaxTxtString = 255;
// The longest name the library writes out as text, labels and dots. A name
// has at most 64 labels (MDNS_MAX_SUBSTRINGS), each 63 bytes and a dot.
constexpr std::size_t kMaxNameText = 4096;
// The most TXT strings Decode reads from one record. It drops the rest.
constexpr std::size_t kMaxTxtEntries = 64;
// The TTL of the records that name a host, SRV and A (RFC 6762, section
// 10).
constexpr std::chrono::seconds kHostTtl{120};
// The TTL of the other records, PTR and TXT: 75 minutes.
constexpr std::chrono::seconds kOtherTtl{4500};
// The class of every record: Internet.
constexpr std::uint16_t kClassIn = MDNS_CLASS_IN;
// The class of a unique record: Internet, with the cache-flush bit.
constexpr std::uint16_t kClassInFlush = MDNS_CLASS_IN | MDNS_CACHE_FLUSH;

// `ttl` as the library takes a TTL: a count of seconds in 32 bits.
std::uint32_t SecondsOf(std::chrono::seconds ttl) {
  UMBRA_EXPECTS(std::in_range<std::uint32_t>(ttl.count()),
                "a TTL fits the 32 bits of a record");
  return static_cast<std::uint32_t>(ttl.count());
}

// Whether a message announces its records or withdraws them.
enum class Lifetime : std::uint8_t {
  // The TTLs of section 10, with the cache-flush bit on the SRV and TXT
  // records.
  kAnnounce,
  // A TTL of 0, the goodbye of section 10.1. The message has no cache-flush
  // bit and no A records.
  kWithdraw,
};

// The names of an instance's records, as text for the library to write,
// with a dot after each label.
struct Names {
  // `<name>.<service type>`, the name of the SRV and TXT records.
  std::string instance;
  // `<host>.local.`, the name of the A records and the target of the SRV
  // record.
  std::string host;
};

// A kInvalidArgument error for `message`.
Error Invalid(std::string message) {
  return {ErrorCode::kInvalidArgument, std::move(message)};
}

// Fails unless `label` is one DNS label the library can write: 1 to 63
// bytes, no dot. `what` names the label in the error message.
std::expected<void, Error> CheckLabel(std::string_view label,
                                      std::string_view what) {
  if (label.empty() || label.size() > kMaxLabel) {
    return std::unexpected(
        Invalid(std::format("mdns: the {} '{}' is {} bytes, not 1 to {}", what,
                            label, label.size(), kMaxLabel)));
  }
  if (label.contains('.')) {
    return std::unexpected(
        Invalid(std::format("mdns: the {} '{}' holds a dot", what, label)));
  }
  return {};
}

// Fails unless `name` is a name the library can write: labels of 1 to 63
// bytes, each followed by a dot. `what` names the name in the error
// message.
std::expected<void, Error> CheckName(std::string_view name,
                                     std::string_view what) {
  if (!name.ends_with('.')) {
    return std::unexpected(Invalid(
        std::format("mdns: the {} '{}' does not end with a dot", what, name)));
  }
  for (std::string_view rest = name; !rest.empty();) {
    const std::size_t dot = rest.find('.');
    if (!CheckLabel(rest.substr(0, dot), what).has_value()) {
      return std::unexpected(
          Invalid(std::format("mdns: the {} '{}' has a label not 1 to {} bytes",
                              what, name, kMaxLabel)));
    }
    rest.remove_prefix(dot + 1);
  }
  return {};
}

// Whether `key` is a TXT key of RFC 6763 (section 6.4): printable US-ASCII,
// 0x20 to 0x7E, without `=`, at least 1 byte.
bool IsTxtKey(std::string_view key) {
  return !key.empty() && std::ranges::all_of(key, [](char character) {
    return character >= ' ' && character <= '~' && character != '=';
  });
}

// Fails unless every entry of `txt` is a TXT string the library can write.
std::expected<void, Error> CheckTxt(std::span<const TxtEntry> txt) {
  for (const TxtEntry& entry : txt) {
    if (!IsTxtKey(entry.key)) {
      return std::unexpected(Invalid(std::format(
          "mdns: the TXT key '{}' is not printable US-ASCII without '='",
          entry.key)));
    }
    if (entry.key.size() + 1 + entry.value.size() > kMaxTxtString) {
      return std::unexpected(Invalid(
          std::format("mdns: the TXT string of '{}' is longer than {} bytes",
                      entry.key, kMaxTxtString)));
    }
  }
  return {};
}

// Checks the labels and TXT strings of `instance`, then returns its names.
std::expected<Names, Error> NamesOf(const Instance& instance) {
  if (auto checked = CheckName(instance.service_type, "service type");
      !checked) {
    return std::unexpected(std::move(checked).error());
  }
  if (auto checked = CheckLabel(instance.name, "instance name"); !checked) {
    return std::unexpected(std::move(checked).error());
  }
  if (auto checked = CheckLabel(instance.host.Text(), "host name"); !checked) {
    return std::unexpected(std::move(checked).error());
  }
  if (auto checked = CheckTxt(instance.txt); !checked) {
    return std::unexpected(std::move(checked).error());
  }
  return Names{
      .instance = std::format("{}.{}", instance.name, instance.service_type),
      .host = std::format("{}.local.", instance.host),
  };
}

// `text` as the library's string, a view that does not own the text.
mdns_string_t StringOf(std::string_view text) {
  return {.str = text.data(), .length = text.size()};
}

// A message being written into a buffer of kMaxMessageSize bytes, through
// the library's writers.
class Writer {
 public:
  // Starts an empty message, with room left for its header.
  Writer() : buffer_(kMaxMessageSize), position_(At(kHeaderSize)) {}

  // Writes the header: query id 0, `flags`, and the counts of questions,
  // answers and authority records. The count of additional records is 0.
  void Header(std::uint16_t flags, std::uint16_t questions,
              std::uint16_t answers, std::uint16_t authorities) {
    void* field = buffer_.data();
    for (const std::uint16_t value : {
             std::uint16_t{0},
             flags,
             questions,
             answers,
             authorities,
             std::uint16_t{0},
         }) {
      field = mdns_htons(field, value);
    }
  }

  // Writes a question for the records of `type` of `name`, in class IN.
  // The QU bit stays clear, so the question asks for multicast answers.
  void Question(std::string_view name, mdns_record_type_t type) {
    if (position_ == nullptr) {
      return;
    }
    position_ = mdns_string_make(buffer_.data(), buffer_.size(), position_,
                                 name.data(), name.size(), &names_);
    if (position_ == nullptr || Remaining() < kQuestionFixedSize) {
      position_ = nullptr;
      return;
    }
    position_ = mdns_htons(position_, static_cast<std::uint16_t>(type));
    position_ = mdns_htons(position_, kClassIn);
  }

  // Writes `record`, a PTR, SRV or A record, with its own class and TTL.
  void Record(const mdns_record_t& record) {
    position_ = mdns_answer_add_record(buffer_.data(), buffer_.size(),
                                       position_, record, &names_);
  }

  // Writes the TXT record of `name` with the strings of `txt`, in class
  // `rclass` with TTL `ttl`. When `txt` is empty, the record holds one
  // empty string.
  void Txt(std::string_view name, std::span<const TxtEntry> txt,
           std::uint16_t rclass, std::chrono::seconds ttl);

  // Returns the message written, or an error when it outgrew the buffer.
  std::expected<std::vector<std::byte>, Error> Finish() && {
    if (position_ == nullptr) {
      return std::unexpected(
          Error(ErrorCode::kOutOfRange,
                std::format("mdns: the message is longer than {} bytes",
                            kMaxMessageSize)));
    }
    buffer_.resize(Offset());
    return std::move(buffer_);
  }

 private:
  // The position `offset` bytes into the buffer.
  void* At(std::size_t offset) {
    return std::span(buffer_).subspan(offset).data();
  }

  // How far into the buffer the next byte goes, in bytes. position_ must
  // not be null.
  [[nodiscard]] std::size_t Offset() const {
    return static_cast<std::size_t>(
        std::bit_cast<std::uintptr_t>(position_) -
        std::bit_cast<std::uintptr_t>(buffer_.data()));
  }

  // How many bytes the buffer has from position_ to its end. position_ must
  // not be null.
  [[nodiscard]] std::size_t Remaining() const {
    return buffer_.size() - Offset();
  }

  // Writes the TXT record of `name` holding one empty string.
  void EmptyTxt(std::string_view name, std::uint16_t rclass,
                std::chrono::seconds ttl);

  // The message: kMaxMessageSize bytes, until Finish trims it.
  std::vector<std::byte> buffer_;
  // Where the next byte goes. It is null once a write did not fit.
  void* UMBRA_NULLABLE position_;
  // The offsets of the names written so far, which later names point at.
  mdns_string_table_t names_{};
};

void Writer::Txt(std::string_view name, std::span<const TxtEntry> txt,
                 std::uint16_t rclass, std::chrono::seconds ttl) {
  if (position_ == nullptr) {
    return;
  }
  if (txt.empty()) {
    EmptyTxt(name, rclass, ttl);
    return;
  }
  std::vector<mdns_record_t> records;
  records.reserve(txt.size());
  for (const TxtEntry& entry : txt) {
    records.push_back({
        .name = StringOf(name),
        .type = MDNS_RECORDTYPE_TXT,
        .data =
            {
                .txt =
                    {
                        .key = StringOf(entry.key),
                        .value = StringOf(entry.value),
                    },
            },
        .rclass = rclass,
        .ttl = SecondsOf(ttl),
    });
  }
  position_ = mdns_answer_add_txt_record(
      buffer_.data(), buffer_.size(), position_, records.data(), records.size(),
      rclass, SecondsOf(ttl), &names_);
}

void Writer::EmptyTxt(std::string_view name, std::uint16_t rclass,
                      std::chrono::seconds ttl) {
  const mdns_record_t record{
      .name = StringOf(name),
      .type = MDNS_RECORDTYPE_TXT,
      .data = {},
      .rclass = rclass,
      .ttl = SecondsOf(ttl),
  };
  position_ = mdns_answer_add_record_header(buffer_.data(), buffer_.size(),
                                            position_, record, &names_);
  if (position_ == nullptr || Remaining() < 1) {
    position_ = nullptr;
    return;
  }
  // The header wrote a data length of 0 in its last two bytes. The data is
  // one byte, the length 0 of the empty string, so the data length is 1.
  const std::size_t data = Offset();
  buffer_.at(data - 1) = std::byte{1};
  buffer_.at(data) = std::byte{0};
  position_ = At(data + 1);
}

// The PTR record of `service_type` that points at `names.instance`. The
// record is shared, so it never has the cache-flush bit.
mdns_record_t PtrRecord(std::string_view service_type, const Names& names,
                        std::chrono::seconds ttl) {
  return {
      .name = StringOf(service_type),
      .type = MDNS_RECORDTYPE_PTR,
      .data = {.ptr = {.name = StringOf(names.instance)}},
      .rclass = kClassIn,
      .ttl = SecondsOf(ttl),
  };
}

// The SRV record of `names.instance`: `port` on `names.host`. Its priority
// and weight are 0, since it is the only server of the name.
mdns_record_t SrvRecord(const Names& names, Port port, std::uint16_t rclass,
                        std::chrono::seconds ttl) {
  return {
      .name = StringOf(names.instance),
      .type = MDNS_RECORDTYPE_SRV,
      .data =
          {
              .srv =
                  {
                      .priority = 0,
                      .weight = 0,
                      .port = std::to_underlying(port),
                      .name = StringOf(names.host),
                  },
          },
      .rclass = rclass,
      .ttl = SecondsOf(ttl),
  };
}

// The A record of `names.host` for `address`.
mdns_record_t ARecord(const Names& names, Ipv4Address address,
                      std::uint16_t rclass, std::chrono::seconds ttl) {
  sockaddr_in socket_address{};
  socket_address.sin_family = AF_INET;
  socket_address.sin_addr.s_addr = std::bit_cast<in_addr_t>(address.octets);
  return {
      .name = StringOf(names.host),
      .type = MDNS_RECORDTYPE_A,
      .data = {.a = {.addr = socket_address}},
      .rclass = rclass,
      .ttl = SecondsOf(ttl),
  };
}

// `count` as a header's count. The size of a message bounds a count well
// below 2¹⁶.
std::uint16_t CountOf(std::size_t count) {
  return static_cast<std::uint16_t>(count);
}

// Encodes the response that announces or withdraws `instance`, by
// `lifetime`.
std::expected<std::vector<std::byte>, Error> EncodeResponse(
    const Instance& instance, Lifetime lifetime) {
  auto names = NamesOf(instance);
  if (!names) {
    return std::unexpected(std::move(names).error());
  }
  const bool announce = lifetime == Lifetime::kAnnounce;
  const std::uint16_t unique = announce ? kClassInFlush : kClassIn;
  const std::chrono::seconds host_ttl =
      announce ? kHostTtl : std::chrono::seconds::zero();
  const std::chrono::seconds other_ttl =
      announce ? kOtherTtl : std::chrono::seconds::zero();
  // The A records belong to the host name, which the machine may own
  // through another responder. So they go without the cache-flush bit, and
  // a goodbye never withdraws them.
  const std::size_t addresses = announce ? instance.addresses.size() : 0;
  Writer writer;
  // The answers: PTR, SRV, TXT, and one A record per address.
  writer.Header(kResponseFlags, 0, CountOf(3 + addresses), 0);
  writer.Record(PtrRecord(instance.service_type, *names, other_ttl));
  writer.Record(SrvRecord(*names, instance.port, unique, host_ttl));
  writer.Txt(names->instance, instance.txt, unique, other_ttl);
  for (const Ipv4Address address :
       std::span(instance.addresses).first(addresses)) {
    writer.Record(ARecord(*names, address, kClassIn, kHostTtl));
  }
  return std::move(writer).Finish();
}

// Reads the big-endian 16-bit integer `offset` bytes into `bytes`, which
// holds all of it.
std::uint16_t ReadU16(std::span<const std::byte> bytes, std::size_t offset) {
  const std::span<const std::byte> field = bytes.subspan(offset, 2);
  return static_cast<std::uint16_t>(
      (std::to_integer<unsigned>(field.front()) << 8U) |
      std::to_integer<unsigned>(field.back()));
}

// Reads the big-endian 32-bit integer `offset` bytes into `bytes`, which
// holds all of it.
std::uint32_t ReadU32(std::span<const std::byte> bytes, std::size_t offset) {
  return (std::uint32_t{ReadU16(bytes, offset)} << 16U) |
         ReadU16(bytes, offset + 2);
}

// A message being read, and where the next name, question or record
// starts.
struct Reader {
  // The whole message.
  std::span<const std::byte> bytes;
  // How far into the message the reading is, in bytes.
  std::size_t offset = kHeaderSize;
};

// The error of a malformed message. `what` says where the message is
// malformed.
Error Malformed(std::string_view what) {
  return Invalid(std::format("mdns: malformed message: {}", what));
}

// Reads the name at `reader.offset`, and moves the offset past it. Fails
// when the name does not end inside the message, or points at a malformed
// label.
std::expected<std::string, Error> ReadName(Reader& reader) {
  std::size_t end = reader.offset;
  if (mdns_string_skip(reader.bytes.data(), reader.bytes.size(), &end) == 0) {
    return std::unexpected(Malformed("a name runs past the end"));
  }
  std::array<char, kMaxNameText> text{};
  const mdns_string_t name =
      mdns_string_extract(reader.bytes.data(), reader.bytes.size(),
                          &reader.offset, text.data(), text.size());
  // The skip does not check the labels a pointer leads to. When such a
  // label is malformed, the library leaves the offset where it was.
  if (reader.offset != end) {
    return std::unexpected(Malformed("a name points at a malformed label"));
  }
  return std::string(text.data(), name.length);
}

// Reads the question at `reader.offset`, and moves the offset past it.
std::expected<Question, Error> ReadQuestion(Reader& reader) {
  auto name = ReadName(reader);
  if (!name) {
    return std::unexpected(std::move(name).error());
  }
  if (reader.bytes.size() - reader.offset < kQuestionFixedSize) {
    return std::unexpected(Malformed("a question runs past the end"));
  }
  const auto type =
      static_cast<RecordType>(ReadU16(reader.bytes, reader.offset));
  reader.offset += kQuestionFixedSize;
  return Question{.name = *std::move(name), .type = type};
}

// Reads the strings of a TXT record of `length` bytes at `offset` of
// `bytes`, the first kMaxTxtEntries at most.
TxtData ReadTxt(std::span<const std::byte> bytes, std::size_t offset,
                std::size_t length) {
  std::array<mdns_record_txt_t, kMaxTxtEntries> parsed{};
  const std::size_t count = mdns_record_parse_txt(
      bytes.data(), bytes.size(), offset, length, parsed.data(), parsed.size());
  TxtData txt;
  for (const mdns_record_txt_t& entry : std::span(parsed).first(count)) {
    const auto text = [](mdns_string_t string) {
      // SAFETY: the library points into the message, at bytes it checked
      // lie inside the record's `length` bytes. A missing value is null,
      // with length 0.
      UMBRA_UNSAFE_BUFFER_BEGIN
      return string.length == 0 ? std::string()
                                : std::string(string.str, string.length);
      UMBRA_UNSAFE_BUFFER_END
    };
    txt.entries.push_back({.key = text(entry.key), .value = text(entry.value)});
  }
  return txt;
}

// Fails unless the data of a record of `type`, `length` bytes at `offset`
// of `bytes`, has the size its type needs:
//
// - an A record has 4 bytes;
// - a PTR or SRV record has its fixed fields, and a name that ends inside
//   the data.
//
// The library's parsers return zeros for data too short. Those zeros would
// read as the address 0.0.0.0 or the port 0.
std::expected<void, Error> CheckData(std::span<const std::byte> bytes,
                                     std::uint16_t type, std::size_t offset,
                                     std::size_t length) {
  // The bytes before the name. A PTR record has none. An SRV record has its
  // priority, weight and port.
  std::size_t fixed = 0;
  switch (type) {
    case MDNS_RECORDTYPE_A:
      if (length != 4) {
        return std::unexpected(Malformed("an A record is not 4 bytes"));
      }
      return {};
    case MDNS_RECORDTYPE_SRV:
      fixed = 6;
      break;
    case MDNS_RECORDTYPE_PTR:
      break;
    default:
      return {};
  }
  std::size_t end = offset + fixed;
  if (length < fixed + 2 ||
      mdns_string_skip(bytes.data(), offset + length, &end) == 0) {
    return std::unexpected(Malformed("a record's name runs past its data"));
  }
  return {};
}

// Reads the data of a record of `type`, `length` bytes at `offset` of
// `bytes`, which CheckData accepted. Returns nullopt for a type umbra does
// not read.
std::optional<decltype(Record::data)> ReadData(std::span<const std::byte> bytes,
                                               std::uint16_t type,
                                               std::size_t offset,
                                               std::size_t length) {
  std::array<char, kMaxNameText> text{};
  switch (type) {
    case MDNS_RECORDTYPE_PTR: {
      const mdns_string_t target = mdns_record_parse_ptr(
          bytes.data(), bytes.size(), offset, length, text.data(), text.size());
      return PtrData{.target = std::string(text.data(), target.length)};
    }
    case MDNS_RECORDTYPE_SRV: {
      const mdns_record_srv_t srv = mdns_record_parse_srv(
          bytes.data(), bytes.size(), offset, length, text.data(), text.size());
      return SrvData{
          .port = Port{srv.port},
          .target = std::string(text.data(), srv.name.length),
      };
    }
    case MDNS_RECORDTYPE_A: {
      sockaddr_in address{};
      mdns_record_parse_a(bytes.data(), bytes.size(), offset, length, &address);
      return AData{
          .address =
              {
                  .octets = std::bit_cast<std::array<std::uint8_t, 4>>(
                      address.sin_addr.s_addr),
              },
      };
    }
    case MDNS_RECORDTYPE_TXT:
      return ReadTxt(bytes, offset, length);
    default:
      return std::nullopt;
  }
}

// Reads the record at `reader.offset`, in `section`, and moves the offset
// past it. Returns nullopt for a record of a type umbra does not read.
std::expected<std::optional<Record>, Error> ReadRecord(Reader& reader,
                                                       Section section) {
  auto name = ReadName(reader);
  if (!name) {
    return std::unexpected(std::move(name).error());
  }
  if (reader.bytes.size() - reader.offset < kRecordFixedSize) {
    return std::unexpected(Malformed("a record runs past the end"));
  }
  const std::uint16_t type = ReadU16(reader.bytes, reader.offset);
  // A message holds a TTL as 32 bits of seconds.
  const std::chrono::seconds ttl(ReadU32(reader.bytes, reader.offset + 4));
  const std::size_t length = ReadU16(reader.bytes, reader.offset + 8);
  reader.offset += kRecordFixedSize;
  if (reader.bytes.size() - reader.offset < length) {
    return std::unexpected(Malformed("a record's data runs past the end"));
  }
  if (auto checked = CheckData(reader.bytes, type, reader.offset, length);
      !checked) {
    return std::unexpected(std::move(checked).error());
  }
  auto data = ReadData(reader.bytes, type, reader.offset, length);
  reader.offset += length;
  if (!data) {
    return std::nullopt;
  }
  return Record{
      .section = section,
      .name = *std::move(name),
      .ttl = ttl,
      .data = *std::move(data),
  };
}

// Reads `count` records of `section` into `message`.
std::expected<void, Error> ReadRecords(Reader& reader, Section section,
                                       std::uint16_t count, Message& message) {
  for (std::uint16_t index = 0; index < count; ++index) {
    auto record = ReadRecord(reader, section);
    if (!record) {
      return std::unexpected(std::move(record).error());
    }
    if (record->has_value()) {
      message.records.push_back(**std::move(record));
    }
  }
  return {};
}

}  // namespace

std::expected<std::vector<std::byte>, Error> EncodeQuery(
    std::string_view service_type) {
  if (auto checked = CheckName(service_type, "service type"); !checked) {
    return std::unexpected(std::move(checked).error());
  }
  Writer writer;
  writer.Header(0, 1, 0, 0);
  writer.Question(service_type, MDNS_RECORDTYPE_PTR);
  return std::move(writer).Finish();
}

std::expected<std::vector<std::byte>, Error> EncodeProbe(
    const Instance& instance) {
  auto names = NamesOf(instance);
  if (!names) {
    return std::unexpected(std::move(names).error());
  }
  Writer writer;
  // One question, and the SRV and TXT records proposed for the name.
  writer.Header(0, 1, 0, 2);
  writer.Question(names->instance, MDNS_RECORDTYPE_ANY);
  writer.Record(SrvRecord(*names, instance.port, kClassIn, kHostTtl));
  writer.Txt(names->instance, instance.txt, kClassIn, kOtherTtl);
  return std::move(writer).Finish();
}

std::expected<std::vector<std::byte>, Error> EncodeAnnouncement(
    const Instance& instance) {
  return EncodeResponse(instance, Lifetime::kAnnounce);
}

std::expected<std::vector<std::byte>, Error> EncodeGoodbye(
    const Instance& instance) {
  return EncodeResponse(instance, Lifetime::kWithdraw);
}

std::expected<Message, Error> Decode(std::span<const std::byte> bytes) {
  if (bytes.size() < kHeaderSize) {
    return std::unexpected(Malformed("shorter than its header"));
  }
  Message message;
  message.kind = (ReadU16(bytes, 2) & kResponseBit) != 0
                     ? MessageKind::kResponse
                     : MessageKind::kQuery;
  Reader reader{.bytes = bytes};
  for (std::uint16_t index = 0; index < ReadU16(bytes, 4); ++index) {
    auto question = ReadQuestion(reader);
    if (!question) {
      return std::unexpected(std::move(question).error());
    }
    message.questions.push_back(*std::move(question));
  }
  for (const auto [section, field] : {
           std::pair{Section::kAnswer, std::size_t{6}},
           std::pair{Section::kAuthority, std::size_t{8}},
           std::pair{Section::kAdditional, std::size_t{10}},
       }) {
    auto read = ReadRecords(reader, section, ReadU16(bytes, field), message);
    if (!read) {
      return std::unexpected(std::move(read).error());
    }
  }
  return message;
}

}  // namespace umbra::base::bridge::mdns

UMBRA_ASSUME_NONNULL_END
