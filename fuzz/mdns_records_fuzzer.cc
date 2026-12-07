// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the mDNS records decoder of the mjansson/mdns bridge
// (include/umbra/ext/mdns/records.h). Its input is one UDP payload from the
// multicast group, which any machine on the link may send. See
// fuzz/fuzz.h for fuzzing.
//
// On any message, Decode gives the message or fails with kInvalidArgument;
// a message it gives is at least a header, its kind is the header's QR bit,
// every TXT key it gives is printable US-ASCII without `=`, and every name
// that InstanceLabel takes for an instance of umbra's service type is one
// label, a dot and the service type. A message that holds the SRV record of an
// instance makes a round trip: the instance it describes, its TXT strings
// and its host's addresses, announced with the encoder and decoded again,
// gives back the same port, host, strings and addresses.
//
// 1. Decode the input, and check the message against the contract.
// 2. Take the first SRV record of an instance whose target is a host of
//    `local.`, with the strings of the instance's first TXT record and the
//    addresses of the host's A records, as an Instance.
// 3. Encode its announcement, decode it, and compare.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "fuzz.h"
#include "umbra/core/error.h"
#include "umbra/ext/mdns/records.h"

namespace umbra::fuzz {
namespace {

using core::ErrorCode;
using ext::mdns::AData;
using ext::mdns::Instance;
using ext::mdns::Ipv4Address;
using ext::mdns::Message;
using ext::mdns::MessageKind;
using ext::mdns::Record;
using ext::mdns::SrvData;
using ext::mdns::TxtData;
using ext::mdns::TxtEntry;

// umbra's service type, which discovery owns, written out: the target
// links only the bridge.
constexpr std::string_view kServiceType = "_umbra._tcp.local.";
// The suffix of a host name of the link, after its label.
constexpr std::string_view kLocalSuffix = ".local.";
// The bit of the header's third byte that marks a response.
constexpr std::uint8_t kResponseBit = 0x80;

// Checks the instance label InstanceLabel takes from `name`, if any.
void CheckInstanceName(std::string_view name) {
  const std::optional<std::string> label =
      ext::mdns::InstanceLabel(name, kServiceType);
  if (!label.has_value()) {
    return;
  }
  Require(!label->empty() && !label->contains('.') &&
              name.size() == label->size() + 1 + kServiceType.size(),
          "an instance name is one label, a dot and the service type");
}

// Checks `message`, decoded from `bytes`, against the decoder's contract.
void CheckMessage(const Message& message, std::span<const std::byte> bytes) {
  Require(bytes.size() >= 12, "a decoded message holds a header");
  const bool response =
      (std::to_integer<std::uint8_t>(bytes.subspan(2).front()) &
       kResponseBit) != 0;
  Require(response == (message.kind == MessageKind::kResponse),
          "a message's kind is its header's QR bit");
  for (const auto& question : message.questions) {
    CheckInstanceName(question.name);
  }
  for (const Record& record : message.records) {
    CheckInstanceName(record.name);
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

// The label of `target` when it is a host of the link, `<label>.local.`.
std::optional<std::string> HostLabel(std::string_view target) {
  if (!target.ends_with(kLocalSuffix)) {
    return std::nullopt;
  }
  const std::string_view label =
      target.substr(0, target.size() - kLocalSuffix.size());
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
std::vector<Ipv4Address> AddressesOf(const Message& message,
                                     std::string_view host) {
  std::vector<Ipv4Address> addresses;
  for (const Record& record : message.records) {
    if (const auto* address = std::get_if<AData>(&record.data);
        address != nullptr && record.name == host) {
      addresses.push_back(address->address);
    }
  }
  return addresses;
}

// The instance of the first SRV record of `message` that names an instance
// on a host of the link, with its TXT strings and its host's addresses.
std::optional<Instance> FirstInstance(const Message& message) {
  for (const Record& record : message.records) {
    const auto* srv = std::get_if<SrvData>(&record.data);
    if (srv == nullptr) {
      continue;
    }
    std::optional<std::string> name =
        ext::mdns::InstanceLabel(record.name, kServiceType);
    std::optional<std::string> host = HostLabel(srv->target);
    if (!name.has_value() || !host.has_value()) {
      continue;
    }
    const auto* txt = FirstOf<TxtData>(message, record.name);
    return Instance{
        .service_type = std::string(kServiceType),
        .name = *std::move(name),
        .host = *std::move(host),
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
  const auto encoded = ext::mdns::EncodeAnnouncement(instance);
  if (!encoded.has_value()) {
    const ErrorCode code = encoded.error().code();
    Require(
        code == ErrorCode::kInvalidArgument || code == ErrorCode::kOutOfRange,
        "an announcement that cannot be encoded fails with "
        "kInvalidArgument or kOutOfRange");
    return;
  }
  const auto decoded = ext::mdns::Decode(*encoded);
  Require(decoded.has_value(), "an announcement decodes");
  const std::string name =
      instance.name + "." + std::string(ext::mdns::kServiceType);
  const std::string host = instance.host + std::string(kLocalSuffix);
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

// The entry point libFuzzer calls with each input, `size` bytes at `data`.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  const std::span<const std::byte> bytes = umbra::fuzz::InputBytes(data, size);
  const auto message = umbra::ext::mdns::Decode(bytes);
  if (!message.has_value()) {
    umbra::fuzz::Require(
        message.error().code() == umbra::core::ErrorCode::kInvalidArgument,
        "a message that does not decode fails with kInvalidArgument");
    return 0;
  }
  umbra::fuzz::CheckMessage(*message, bytes);
  if (const auto instance = umbra::fuzz::FirstInstance(*message)) {
    umbra::fuzz::RoundTrip(*instance);
  }
  return 0;
}
