// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/base/identity/network.h. An address, a port and a
// host's name are each a type of its own. No raw value converts to one
// implicitly, and none converts to another. Each is written as people write
// it.

#include "umbra/base/identity/network.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace umbra::base::identity {
namespace {

// A raw number is not a port, and a port is not a raw number. So a port
// cannot pass for a count, nor a count for a port.
static_assert(!std::is_convertible_v<std::uint16_t, Port>);
static_assert(!std::is_convertible_v<Port, std::uint16_t>);
static_assert(!std::is_convertible_v<int, Port>);

// Text is not a host's name, and a host's name is not text.
static_assert(!std::is_convertible_v<std::string, HostName>);
static_assert(!std::is_convertible_v<std::string_view, HostName>);
static_assert(!std::is_convertible_v<HostName, std::string>);
static_assert(!std::is_convertible_v<HostName, std::string_view>);

// Four loose bytes are not an address.
static_assert(!std::is_convertible_v<std::array<std::uint8_t, 4>, Ipv4Address>);

// A port holds the number it is made from: 7300 reads back as 7300. Two
// ports compare by their numbers.
TEST(PortTest, HoldsItsNumber) {
  EXPECT_EQ(std::to_underlying(Port{7300}), 7300);
  EXPECT_EQ(Port{7300}, Port{7300});
  EXPECT_NE(Port{7300}, Port{7301});
}

// A port is written as its number, 41234, and takes an integer's options:
// width 6 pads it to " 41234".
TEST(PortTest, IsWrittenAsItsNumber) {
  EXPECT_EQ(std::format("{}", Port{41234}), "41234");
  EXPECT_EQ(std::format("{:6}", Port{41234}), " 41234");
}

// An address is written in dotted decimal, its octets in the order given.
// A default address is 0.0.0.0.
TEST(Ipv4AddressTest, IsWrittenInDottedDecimal) {
  constexpr Ipv4Address kAddress{.octets = {192, 168, 1, 7}};
  EXPECT_EQ(std::format("{}", kAddress), "192.168.1.7");
  EXPECT_EQ(std::format("{}", Ipv4Address()), "0.0.0.0");
}

// Two addresses are equal when every octet is: 10.0.0.5 differs from
// 10.0.0.6 in its last.
TEST(Ipv4AddressTest, ComparesByItsOctets) {
  constexpr Ipv4Address kFive{.octets = {10, 0, 0, 5}};
  constexpr Ipv4Address kSix{.octets = {10, 0, 0, 6}};
  EXPECT_EQ(kFive, (Ipv4Address{.octets = {10, 0, 0, 5}}));
  EXPECT_NE(kFive, kSix);
}

// A host's name holds the text it is made from. A default name is empty.
TEST(HostNameTest, HoldsItsText) {
  const HostName host("render-01");
  EXPECT_EQ(host.Text(), "render-01");
  EXPECT_FALSE(host.IsEmpty());
  EXPECT_TRUE(HostName().IsEmpty());
}

// Names compare by their bytes: a capital letter makes another name.
TEST(HostNameTest, ComparesByItsBytes) {
  EXPECT_EQ(HostName("render-01"), HostName("render-01"));
  EXPECT_NE(HostName("render-01"), HostName("Render-01"));
  EXPECT_LT(HostName("render-01"), HostName("render-02"));
}

// A host's name is written as its text, and takes a string's options:
// width 11 pads "render-01" with two spaces.
TEST(HostNameTest, IsWrittenAsItsText) {
  EXPECT_EQ(std::format("{}", HostName("render-01")), "render-01");
  EXPECT_EQ(std::format("{:11}|", HostName("render-01")), "render-01  |");
}

}  // namespace
}  // namespace umbra::base::identity
