// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of whether an address found by mDNS is this machine's
// (include/umbra/ext/mdns/socket.h): a render node that finds its
// coordinator at one of its own addresses connects over the loopback
// instead. The loopback's address is every machine's; an address of
// TEST-NET-1, kept for documentation, is none's (J. Arkko, M. Cotton and
// L. Vegoda, "IPv4 Address Blocks Reserved for Documentation", RFC 5737,
// IETF, 2010, https://www.rfc-editor.org/rfc/rfc5737).

#include <gtest/gtest.h>

#include "umbra/ext/mdns/records.h"
#include "umbra/ext/mdns/socket.h"

namespace umbra::discovery {
namespace {

TEST(OwnAddressTest, TheLoopbacksIsThisMachines) {
  const auto own = ext::mdns::IsOwnAddress({.octets = {127, 0, 0, 1}});
  ASSERT_TRUE(own.has_value()) << own.error().message();
  EXPECT_TRUE(*own);
}

TEST(OwnAddressTest, AnAddressOfNoMachineIsNotThisMachines) {
  const auto own = ext::mdns::IsOwnAddress({.octets = {192, 0, 2, 1}});
  ASSERT_TRUE(own.has_value()) << own.error().message();
  EXPECT_FALSE(*own);
}

}  // namespace
}  // namespace umbra::discovery
