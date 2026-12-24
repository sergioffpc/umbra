// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What names a machine on a network, and a program on that machine: an IPv4
// address, a port and a host's name
// (docs/adr/0069-quantities-carry-their-unit.md, rule 9). This file owns the
// three types, and how each is written for a person.
//
// The three names. The machines of a render reach each other over a network:
//
// - An address says which machine a message goes to. An IPv4 address is four
//   numbers from 0 to 255, such as 10.0.0.5. Routers read it to pass the
//   message on.
// - A port says which connection point on that machine it goes to, since many
//   programs share one address. It is a number from 0 to 65535, such as 7300.
// - A host's name is what people call the machine, such as "render-01". It is
//   easier to recognize in a log than an address.
//
// The problem. As plain values, a port passes for any other small number, and a
// host's name for any other text. An address as four loose bytes looks like any
// other array of four.
//
// The solution. Each has a type of its own:
//
// - Ipv4Address is the one IPv4 address of umbra. A library's own address, such
//   as a socket's sockaddr_in, is converted where the library is called.
// - Port is an identity, a number that only names and compares, so it is an
//   enum class (include/umbra/base/identity/identity.h). Port{7300} makes one
//   from a raw number at a boundary, and std::to_underlying reads the number
//   back.
// - HostName is the name of a machine. The explicit constructor makes one from
//   text at a boundary, and Text() reads the text back.
//
// For people. Each type has a std::formatter, so a log line writes it as people
// do:
//
//   std::format("{}:{}", address, port)   // "10.0.0.5:7300"
//   std::format("{}", host)               // "render-01"
//
// What programs read keeps raw values: the messages between machines, the files
// and JSON. The file is host-only: it holds a string, and std::format is not on
// a GPU.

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
  // The four octets, or bytes, in the order they are written: 192.168.1.7 is
  // {192, 168, 1, 7}. The network sends them in this order too, called network
  // order.
  std::array<std::uint8_t, 4> octets{};

  // Two addresses are equal when every octet is.
  [[nodiscard]] friend constexpr bool operator==(const Ipv4Address&,
                                                 const Ipv4Address&) = default;
};

// A port, from 0 to 65535, of TCP or UDP, the two ways that programs send data
// over a network. It is an identity: two ports compare, and nothing else. What
// port 0 means is its user's to say.
enum class Port : std::uint16_t {};

// The name of a machine. DNS, the network's directory of names, builds a name
// of labels with dots between them. A HostName is one label, such as
// "render-01", or a longer name, such as "render-01.example.com". It may also
// be an address that a person typed in place of a name. A default name is
// empty: the name of a machine not yet known.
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
