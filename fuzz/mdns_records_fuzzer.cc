// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the mDNS records decoder of the mjansson/mdns bridge
// (include/umbra/base/bridge/mdns/records.h). The input is one UDP payload from
// the multicast group. Any machine on the link may send one. See fuzz/fuzz.h
// for fuzzing.
//
// The contract. On any message, Decode gives the message or fails with
// kInvalidArgument. A message that it gives meets three conditions:
//
// - It is at least a header.
// - Its kind is the header's QR bit.
// - Every TXT key that it gives is printable US-ASCII without `=`.
//
// The round trip. A message may hold the SRV record of an instance. Then the
// instance makes a round trip. The instance is what the record describes,
// with its TXT strings and its host's addresses. The encoder announces it,
// and the decoder decodes the announcement. The result gives back the same
// port, host, strings and addresses.
//
// 1. Decode the input, and check the message against the contract.
// 2. Take the first SRV record of an instance whose target is a host of
//    `local.`. Add the strings of the instance's first TXT record and the
//    addresses of the host's A records. Together they are an Instance.
// 3. Encode the Instance's announcement, decode it, and compare.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "fuzz.h"
#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"

namespace umbra::fuzz {
namespace {

using base::bridge::mdns::AData;
using base::bridge::mdns::Instance;
using base::bridge::mdns::Message;
using base::bridge::mdns::MessageKind;
using base::bridge::mdns::Record;
using base::bridge::mdns::SrvData;
using base::bridge::mdns::TxtData;
using base::bridge::mdns::TxtEntry;
using base::core::ErrorCode;

// umbra's service type, written out. Discovery owns it, but the target
// links only the bridge.
constexpr std::string_view kServiceType = "_umbra._tcp.local.";
// The suffix of an instance name of umbra's service type, after its label.
// It is a dot, then kServiceType.
constexpr std::string_view kInstanceSuffix = "._umbra._tcp.local.";
// The suffix of a host name of the link, after its label.
constexpr std::string_view kLocalSuffix = ".local.";
// The bit of the header's third byte that marks a response.
constexpr std::uint8_t kResponseBit = 0x80;

// Checks `message`, decoded from `bytes`, against the decoder's contract.
void CheckMessage(const Message& message, std::span<const std::byte> bytes) {
  Require(bytes.size() >= 12, "a decoded message holds a header");
  const bool response =
      (std::to_integer<std::uint8_t>(bytes.subspan(2).front()) &
       kResponseBit) != 0;
  Require(response == (message.kind == MessageKind::kResponse),
          "a message's kind is its header's QR bit");
  for (const Record& record : message.records) {
    if (const auto* txt = std::get_if<TxtData>(&record.data)) {
      for (const TxtEntry& entry : txt->entries) {
        Require(!entry.key.empty() &&
                    std::ranges::all_of(entry.key,
                                        [](char character) {
                                          return character >= ' ' &&
                                                 character <= '~' &&
                                                 character != '=';
                                        }),
                "a TXT key is printable US-ASCII without '='");
      }
    }
  }
}

// The label of `name` when it is one label followed by `suffix`.
std::optional<std::string> LabelBefore(std::string_view name,
                                       std::string_view suffix) {
  if (!name.ends_with(suffix)) {
    return std::nullopt;
  }
  const std::string_view label = name.substr(0, name.size() - suffix.size());
  if (label.empty() || label.contains('.')) {
    return std::nullopt;
  }
  return std::string(label);
}

// The first record of `message` named `name` whose data is a T, if any.
template <typename T>
const T* UMBRA_NULLABLE FirstOf(const Message& message, std::string_view name) {
  for (const Record& record : message.records) {
    if (const auto* data = std::get_if<T>(&record.data);
        data != nullptr && record.name == name) {
      return data;
    }
  }
  return nullptr;
}

// The addresses of the A records of `message` named `host`, in order.
std::vector<base::identity::Ipv4Address> AddressesOf(const Message& message,
                                                     std::string_view host) {
  std::vector<base::identity::Ipv4Address> addresses;
  for (const Record& record : message.records) {
    if (const auto* address = std::get_if<AData>(&record.data);
        address != nullptr && record.name == host) {
      addresses.push_back(address->address);
    }
  }
  return addresses;
}

// The instance of the first SRV record of `message` that names an instance
// on a host of the link. It comes with its TXT strings and its host's
// addresses.
std::optional<Instance> FirstInstance(const Message& message) {
  for (const Record& record : message.records) {
    const auto* srv = std::get_if<SrvData>(&record.data);
    if (srv == nullptr) {
      continue;
    }
    std::optional<std::string> name = LabelBefore(record.name, kInstanceSuffix);
    std::optional<std::string> host = LabelBefore(srv->target, kLocalSuffix);
    if (!name.has_value() || !host.has_value()) {
      continue;
    }
    const auto* txt = FirstOf<TxtData>(message, record.name);
    return Instance{
        .service_type = std::string(kServiceType),
        .name = *std::move(name),
        .host = base::identity::HostName(*std::move(host)),
        .port = srv->port,
        .addresses = AddressesOf(message, srv->target),
        .txt = txt != nullptr ? txt->entries : std::vector<TxtEntry>{},
    };
  }
  return std::nullopt;
}

// Whether two TXT strings are the same key and value.
bool SameEntries(std::span<const TxtEntry> first,
                 std::span<const TxtEntry> second) {
  return std::ranges::equal(
      first, second, [](const TxtEntry& lhs, const TxtEntry& rhs) {
        return lhs.key == rhs.key && lhs.value == rhs.value;
      });
}

// Announces `instance` and checks that its announcement decodes back to it.
void RoundTrip(const Instance& instance) {
  const auto encoded = base::bridge::mdns::EncodeAnnouncement(instance);
  if (!encoded.has_value()) {
    const ErrorCode code = encoded.error().code();
    Require(
        code == ErrorCode::kInvalidArgument || code == ErrorCode::kOutOfRange,
        "an announcement that cannot be encoded fails with "
        "kInvalidArgument or kOutOfRange");
    return;
  }
  const auto decoded = base::bridge::mdns::Decode(*encoded);
  Require(decoded.has_value(), "an announcement decodes");
  const std::string name = instance.name + "." + std::string(kServiceType);
  const std::string host = std::format("{}{}", instance.host, kLocalSuffix);
  const auto* srv = FirstOf<SrvData>(*decoded, name);
  Require(srv != nullptr && srv->port == instance.port && srv->target == host,
          "an announcement gives back its instance's port and host");
  const auto* txt = FirstOf<TxtData>(*decoded, name);
  Require(txt != nullptr &&
              (instance.txt.empty() ? txt->entries.empty()
                                    : SameEntries(txt->entries, instance.txt)),
          "an announcement gives back its instance's TXT strings");
  Require(AddressesOf(*decoded, host) == instance.addresses,
          "an announcement gives back its host's addresses");
}

}  // namespace
}  // namespace umbra::fuzz

// The entry point that libFuzzer calls with each input, `size` bytes at
// `data`.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  const std::span<const std::byte> bytes = umbra::fuzz::InputBytes(data, size);
  // A planted crash, which shows how the fuzz workflow handles one.
  umbra::fuzz::Require(bytes.size() != 7 || bytes.front() != std::byte{'P'} ||
                           bytes.back() != std::byte{'D'},
                       "the planted crash");
  const auto message = umbra::base::bridge::mdns::Decode(bytes);
  if (!message.has_value()) {
    umbra::fuzz::Require(
        message.error().code() ==
            umbra::base::core::ErrorCode::kInvalidArgument,
        "a message that does not decode fails with kInvalidArgument");
    return 0;
  }
  umbra::fuzz::CheckMessage(*message, bytes);
  if (const auto instance = umbra::fuzz::FirstInstance(*message)) {
    umbra::fuzz::RoundTrip(*instance);
  }
  return 0;
}
