// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks ParseNumaNode, which reads the NUMA node of a GPU from its sysfs
// numa_node text: a node number comes back as that node, and the kernel's
// "-1" and any other text that names no node come back as none. A GPU then
// shows its node, or none, and never a wrong one; NUMA and why a device's
// node matters: see include/umbra/core/cpu_topology.h.
//
// Checks ReadCpuNodes on a sysfs and procfs tree of the test's own: the
// model comes from the model name line, or on arm64 from the implementer and
// part numbers, and a cache whose size sysfs omits has size 0, unknown;
// and a node directory that cannot be read fails the read, rather than
// ending in an exception or a machine of fewer nodes than it has.

#include "umbra/core/cpu_topology.h"

#include <gtest/gtest.h>

#include <expected>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"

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

// A machine of one CPU with no NUMA in sysfs, under a directory of its own,
// whose /proc/cpuinfo is `cpuinfo` and whose one cache, an L1d, has the
// sysfs size `cache_size`, or none when empty.
class FakeMachine {
 public:
  FakeMachine(std::string_view name, std::string_view cpuinfo,
              std::string_view cache_size)
      : root_(std::filesystem::path(::testing::TempDir()) /
              ("cpu_topology_" + std::string(name))) {
    std::filesystem::remove_all(root_);
    Write("proc/cpuinfo", cpuinfo);
    Write("sys/devices/system/cpu/online", "0\n");
    const std::string cache = "sys/devices/system/cpu/cpu0/cache/index0/";
    Write(cache + "level", "1\n");
    Write(cache + "type", "Data\n");
    Write(cache + "shared_cpu_list", "0\n");
    if (!cache_size.empty()) {
      Write(cache + "size", std::string(cache_size) + "\n");
    }
  }
  FakeMachine(const FakeMachine&) = delete;
  FakeMachine& operator=(const FakeMachine&) = delete;
  ~FakeMachine() { std::filesystem::remove_all(root_); }

  // Its only node, as ReadCpuNodes reads it.
  [[nodiscard]] CpuNode Node() const {
    const auto nodes = ReadCpuNodes(root_);
    EXPECT_TRUE(nodes.has_value());
    EXPECT_EQ(nodes.value_or(std::vector<CpuNode>{}).size(), 1U);
    return nodes.value_or(std::vector<CpuNode>{CpuNode{}}).front();
  }

  // Its nodes, as ReadCpuNodes reads them, or its error.
  [[nodiscard]] std::expected<std::vector<CpuNode>, Error> Nodes() const {
    return ReadCpuNodes(root_);
  }

  // Writes `text` to the file `path` under the root, making its directories.
  void Write(const std::string& path, std::string_view text) const {
    const std::filesystem::path file = root_ / path;
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file) << text;
  }

 private:
  // The directory standing for "/".
  std::filesystem::path root_;
};

// An x86-64 CPU names its model.
TEST(ReadCpuNodesTest, ModelIsTheModelNameLine) {
  const FakeMachine machine(
      "x86", "processor\t: 0\nmodel name\t: AMD EPYC 9654 96-Core\n", "32K");
  EXPECT_EQ(machine.Node().model, "AMD EPYC 9654 96-Core");
}

// An arm64 CPU gives only MIDR_EL1's numbers; a known core is named.
TEST(ReadCpuNodesTest, ModelOfAKnownArmCoreIsItsName) {
  const FakeMachine machine(
      "neoverse",
      "processor\t: 0\nCPU implementer\t: 0x41\nCPU part\t: 0xd4f\n", "64K");
  EXPECT_EQ(machine.Node().model, "ARM Neoverse-V2");
}

// A virtual machine on Apple silicon gives Apple's implementer and part 0.
TEST(ReadCpuNodesTest, ModelOfAnUnknownArmPartIsItsVendorAndPart) {
  const FakeMachine machine(
      "apple", "processor\t: 0\nCPU implementer\t: 0x61\nCPU part\t: 0x000\n",
      "");
  EXPECT_EQ(machine.Node().model, "Apple CPU, part 0x000");
}

// An implementer Arm has not assigned to a known vendor keeps its numbers.
TEST(ReadCpuNodesTest, ModelOfAnUnknownArmImplementerIsItsNumbers) {
  const FakeMachine machine(
      "unknown_arm",
      "processor\t: 0\nCPU implementer\t: 0x7f\nCPU part\t: 0x123\n", "64K");
  EXPECT_EQ(machine.Node().model, "unknown CPU, implementer 0x7f, part 0x123");
}

// Neither a model name nor MIDR_EL1's numbers.
TEST(ReadCpuNodesTest, ModelIsUnknownWithoutCpuinfo) {
  const FakeMachine machine("bare", "processor\t: 0\n", "32K");
  EXPECT_EQ(machine.Node().model, "unknown CPU");
}

// The sysfs size of a cache, in binary units.
TEST(ReadCpuNodesTest, CacheSizeIsItsSysfsSize) {
  const FakeMachine machine("sized", "processor\t: 0\n", "48K");
  const CpuNode node = machine.Node();
  ASSERT_EQ(node.core_groups.size(), 1U);
  ASSERT_EQ(node.core_groups.front().caches.size(), 1U);
  EXPECT_EQ(node.core_groups.front().caches.front().size_bytes, 48U * 1024U);
}

// Apple's Virtualization framework describes the caches without a size.
TEST(ReadCpuNodesTest, CacheSizeIsUnknownWhenSysfsOmitsIt) {
  const FakeMachine machine("unsized", "processor\t: 0\n", "");
  const CpuNode node = machine.Node();
  ASSERT_EQ(node.core_groups.size(), 1U);
  ASSERT_EQ(node.core_groups.front().caches.size(), 1U);
  EXPECT_EQ(node.core_groups.front().caches.front().level, 1);
  EXPECT_EQ(node.core_groups.front().caches.front().size_bytes, 0U);
}

// sysfs's node directory is there but is not a directory, so it cannot be
// listed: the read fails, naming it, instead of taking the machine for
// one without NUMA.
TEST(ReadCpuNodesTest, ANodeDirectoryThatCannotBeReadFailsTheRead) {
  const FakeMachine machine("unreadable_nodes", "processor\t: 0\n", "32K");
  machine.Write("sys/devices/system/node", "");
  const auto nodes = machine.Nodes();
  ASSERT_FALSE(nodes.has_value());
  EXPECT_EQ(nodes.error().code(), ErrorCode::kUnavailable);
  EXPECT_TRUE(nodes.error().message().contains("sys/devices/system/node"))
      << nodes.error().message();
}

}  // namespace
}  // namespace umbra::core
