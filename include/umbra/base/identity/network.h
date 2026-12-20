// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What names a machine on a network: an IPv4 address, a port and a host's
// name (docs/adr/0069-quantities-carry-their-unit.md, rule 9). This file
// owns the three types, and how each is written for a person.
//
// A port is a 16-bit number, and a host's name is a string. As raw values,
// a port passes for any other small number, and a host's name for any
// other text. An address as four loose bytes has no type to tell it from
// another array.
//
// - Ipv4Address is the one IPv4 address of umbra. A dependency's own
//   address, such as a socket's sockaddr_in, is converted at its call.
// - Port is an identity: it only compares. So it is an enum class
//   (include/umbra/base/identity/identity.h). Port{7300} makes one from a raw
//   number at a boundary, and std::to_underlying reads the number back.
// - HostName is the name of a machine. The explicit constructor makes one
//   from text at a boundary, and Text() reads the text back.
//
// The file is host-only: it holds a string, and std::format is not on a
// GPU. Each type has a std::formatter, so a log line writes it as people
// do:
//
//   std::format("{}:{}", address, port)   // "10.0.0.5:7300"
//   std::format("{}", host)               // "render-01"
//
// What programs read keeps raw values: the wire, the files and JSON.

#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::identity {

// An IPv4 address. A default address is 0.0.0.0, which names no machine.
struct Ipv4Address {
  // The four octets in the order they are written, which is network order:
  // 192.168.1.7 is {192, 168, 1, 7}.
  std::array<std::uint8_t, 4> octets{};

  // Two addresses are equal when every octet is.
  [[nodiscard]] friend constexpr bool operator==(const Ipv4Address&,
                                                 const Ipv4Address&) = default;
};

// A TCP or UDP port, from 0 to 65535. It is an identity: two ports compare,
// and nothing else. What port 0 means is its user's to say.
enum class Port : std::uint16_t {};

// The name of a machine, such as "render-01". It is a DNS label, a longer
// DNS name, or an address a person typed in place of a name. A default
// name is empty: the name of a machine not yet known.
class HostName {
 public:
  HostName() = default;

  // The name `text`. Text at a boundary becomes a name here, and nowhere
  // implicitly.
  explicit HostName(std::string text) : text_(std::move(text)) {}

  // The name's text, for a boundary to hand over.
  [[nodiscard]] std::string_view Text() const UMBRA_LIFETIMEBOUND {
    return text_;
  }

  // Whether the name is empty: the machine is not yet known.
  [[nodiscard]] bool IsEmpty() const { return text_.empty(); }

  // Two names are equal when their bytes are. DNS compares names without
  // regard to case, which is the caller's to do where it matters.
  [[nodiscard]] friend bool operator==(const HostName&,
                                       const HostName&) = default;

  // Names order as their bytes do, for a sorted table.
  [[nodiscard]] friend auto operator<=>(const HostName&,
                                        const HostName&) = default;

 private:
  // The name, as it was given.
  std::string text_;
};

}  // namespace umbra::base::identity

// Writes an address in dotted decimal: "192.168.1.7".
template <>
struct std::formatter<umbra::base::identity::Ipv4Address, char> {
  // Takes no option.
  static constexpr std::format_parse_context::iterator parse(
      std::format_parse_context& context) {
    return context.begin();
  }

  // Writes `address` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::base::identity::Ipv4Address address,
                           Context& context) const {
    const auto [first, second, third, fourth] = address.octets;
    return std::format_to(context.out(), "{}.{}.{}.{}", first, second, third,
                          fourth);
  }
};

// Writes a port as its number, with the options of an integer.
template <>
struct std::formatter<umbra::base::identity::Port, char>
    : std::formatter<std::uint16_t, char> {
  // Writes `port` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::base::identity::Port port,
                           Context& context) const {
    return std::formatter<std::uint16_t, char>::format(std::to_underlying(port),
                                                       context);
  }
};

// Writes a host's name as its text, with the options of a string.
template <>
struct std::formatter<umbra::base::identity::HostName, char>
    : std::formatter<std::string_view, char> {
  // Writes `host` into the context's output.
  template <typename Context>
  Context::iterator format(const umbra::base::identity::HostName& host,
                           Context& context) const {
    return std::formatter<std::string_view, char>::format(host.Text(), context);
  }
};

UMBRA_ASSUME_NONNULL_END
