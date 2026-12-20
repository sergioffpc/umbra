// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests whether an address found by mDNS is this machine's own
// (include/umbra/base/bridge/mdns/socket.h). A render node that finds its
// coordinator node at one of its own addresses connects over the loopback
// instead.
//
// The loopback's address belongs to every machine. An address of
// TEST-NET-1 belongs to none, because TEST-NET-1 is kept for documentation
// (J. Arkko, M. Cotton and L. Vegoda, "IPv4 Address Blocks Reserved for
// Documentation", RFC 5737, IETF, 2010,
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
