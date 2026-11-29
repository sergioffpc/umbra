// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks ParseNumaNode, which reads the NUMA node of a GPU from its sysfs
// numa_node text: a node number comes back as that node, and the kernel's
// "-1" and any other text that names no node come back as none. A GPU then
// shows its node, or none, and never a wrong one; NUMA and why a device's
// node matters: see include/umbra/core/cpu_topology.h.

#include "umbra/core/cpu_topology.h"

#include <gtest/gtest.h>

#include <optional>

namespace umbra::core {
namespace {

// With or without the newline the kernel ends the file with.
TEST(ParseNumaNodeTest, IsTheNodeOfANonNegativeDecimal) {
  EXPECT_EQ(ParseNumaNode("0"), std::optional<int>(0));
  EXPECT_EQ(ParseNumaNode("1\n"), std::optional<int>(1));
}

// The kernel writes -1 for a device attached to no node, as on a machine
// with one node.
TEST(ParseNumaNodeTest, IsNoNodeForANegativeValue) {
  EXPECT_EQ(ParseNumaNode("-1"), std::nullopt);
  EXPECT_EQ(ParseNumaNode("-1\n"), std::nullopt);
}

// Text that is not a decimal, or is one past int's range, is rejected
// rather than truncated to some other node.
TEST(ParseNumaNodeTest, IsNoNodeForTextThatIsNotANode) {
  EXPECT_EQ(ParseNumaNode(""), std::nullopt);
  EXPECT_EQ(ParseNumaNode("abc"), std::nullopt);
  // One past the largest int.
  EXPECT_EQ(ParseNumaNode("2147483648"), std::nullopt);
}

}  // namespace
}  // namespace umbra::core
