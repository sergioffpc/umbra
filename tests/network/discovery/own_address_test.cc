// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests whether umbra knows this machine's own addresses from those of other
// machines (include/umbra/base/bridge/mdns/socket.h). A render node may find
// its coordinator node at one of its own machine's addresses. It then connects
// over the loopback, the address 127.0.0.1 through which a machine talks to
// itself.
//
// A test cannot know the addresses of the machine that it runs on. So the tests
// take one address that every machine has, the loopback's, and one that none
// has. TEST-NET-1, the addresses that start with 192.0.2, is kept for documents
// to use in examples (J. Arkko, M. Cotton and L. Vegoda, "IPv4 Address Blocks
// Reserved for Documentation", RFC 5737, IETF, 2010,
// https://www.rfc-editor.org/rfc/rfc5737).

#include <gtest/gtest.h>

#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/bridge/mdns/socket.h"

namespace umbra::network::discovery {
namespace {

// The loopback's address is this machine's own. The address 127.0.0.1
// counts as own.
TEST(OwnAddressTest, TheLoopbacksIsThisMachines) {
  const auto own = base::bridge::mdns::IsOwnAddress({.octets = {127, 0, 0, 1}});
  ASSERT_TRUE(own.has_value()) << own.error().message();
  EXPECT_TRUE(*own);
}

// An address of no machine is not this machine's own. The TEST-NET-1
// address 192.0.2.1 does not count as own.
TEST(OwnAddressTest, AnAddressOfNoMachineIsNotThisMachines) {
  const auto own = base::bridge::mdns::IsOwnAddress({.octets = {192, 0, 2, 1}});
  ASSERT_TRUE(own.has_value()) << own.error().message();
  EXPECT_FALSE(*own);
}

}  // namespace
}  // namespace umbra::network::discovery
