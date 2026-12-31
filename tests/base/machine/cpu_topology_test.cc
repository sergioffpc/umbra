// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests ParseNumaNode, which reads a GPU's NUMA node from its sysfs
// numa_node text. A node number comes back as that node. The kernel's "-1",
// and any other text that names no node, come back as none. So a GPU shows
// its node, or none, and never a wrong one. NUMA, and why a device's node
// matters, are in include/umbra/base/machine/cpu_topology.h.
//
// Tests ReadCpuNodes on a sysfs and procfs tree of the test's own:
// - the model comes from the model name line. An arm64 processor has none, and
//   its model comes from two numbers of its ID register, MIDR_EL1: the
//   implementer, who made the core, and the part, which core it is;
// - a cache whose size sysfs omits has size 0, unknown;
// - a node directory that cannot be read fails the read. The read neither
//   throws nor reports fewer nodes than the machine has.
//
// Tests CpusOfNodes on such a tree: it gives the CPUs of the nodes asked for,
// each once and in order, every online CPU on a machine without NUMA, and
// refuses a node that the machine lacks.

#include "umbra/base/machine/cpu_topology.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::machine {
namespace {

// A non-negative decimal is that node. The case gives "0", and "1" with the
// newline the kernel ends the file with.
TEST(ParseNumaNodeTest, IsTheNodeOfANonNegativeDecimal) {
  EXPECT_EQ(ParseNumaNode("0"), std::optional(base::identity::NumaNode{0}));
  EXPECT_EQ(ParseNumaNode("1\n"), std::optional(base::identity::NumaNode{1}));
}

// A negative value is no node. The kernel writes -1 for a device attached
// to no node, as on a machine with one node. The case gives "-1" with and
// without the newline.
TEST(ParseNumaNodeTest, IsNoNodeForANegativeValue) {
  EXPECT_EQ(ParseNumaNode("-1"), std::nullopt);
  EXPECT_EQ(ParseNumaNode("-1\n"), std::nullopt);
}

// Text that names no node is rejected, not truncated to some other node.
// The case gives empty text, letters, and a decimal past int's range.
TEST(ParseNumaNodeTest, IsNoNodeForTextThatIsNotANode) {
  EXPECT_EQ(ParseNumaNode(""), std::nullopt);
  EXPECT_EQ(ParseNumaNode("abc"), std::nullopt);
  // One past the largest int.
  EXPECT_EQ(ParseNumaNode("2147483648"), std::nullopt);
}

// A machine of one CPU with no NUMA in sysfs, under a directory of its own.
// Its /proc/cpuinfo is `cpuinfo`. Its one cache, an L1d, has the sysfs size
// `cache_size`, or none when `cache_size` is empty.
class FakeMachine {
 public:
  FakeMachine(std::string_view name, std::string_view cpuinfo,
              std::string_view cache_size)
      : root_(std::filesystem::path(::testing::TempDir()) /
              std::format("cpu_topology_{}_{}", ::getpid(), name)) {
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

  // Returns the machine's only node, as ReadCpuNodes reads it.
  [[nodiscard]] CpuNode Node() const {
    const auto nodes = ReadCpuNodes(root_);
    EXPECT_TRUE(nodes.has_value());
    EXPECT_EQ(nodes.value_or(std::vector<CpuNode>{}).size(), 1U);
    return nodes.value_or(std::vector<CpuNode>{CpuNode{}}).front();
  }

  // Returns the machine's nodes as ReadCpuNodes reads them, or its error.
  [[nodiscard]] std::expected<std::vector<CpuNode>, core::Error> Nodes() const {
    return ReadCpuNodes(root_);
  }

  // Returns the CPUs of `nodes`, as CpusOfNodes reads them, or its error.
  [[nodiscard]] std::expected<std::vector<int>, core::Error> CpusOf(
      std::span<const identity::NumaNode> nodes) const {
    return CpusOfNodes(nodes, root_);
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

// The model is the model name line of procfs. The case is an x86-64 CPU,
// which names its model.
TEST(ReadCpuNodesTest, ModelIsTheModelNameLine) {
  const FakeMachine machine(
      "x86", "processor\t: 0\nmodel name\t: AMD EPYC 9654 96-Core\n", "32K");
  EXPECT_EQ(machine.Node().model, "AMD EPYC 9654 96-Core");
}

// A known arm64 core is named from MIDR_EL1's numbers, the only model an
// arm64 CPU gives. The case is ARM's part 0xd4f, a Neoverse-V2.
TEST(ReadCpuNodesTest, ModelOfAKnownArmCoreIsItsName) {
  const FakeMachine machine(
      "neoverse",
      "processor\t: 0\nCPU implementer\t: 0x41\nCPU part\t: 0xd4f\n", "64K");
  EXPECT_EQ(machine.Node().model, "ARM Neoverse-V2");
}

// An unknown arm64 part of a known vendor names the vendor and the part.
// The case is a virtual machine on Apple silicon: Apple's implementer and
// part 0.
TEST(ReadCpuNodesTest, ModelOfAnUnknownArmPartIsItsVendorAndPart) {
  const FakeMachine machine(
      "apple", "processor\t: 0\nCPU implementer\t: 0x61\nCPU part\t: 0x000\n",
      "");
  EXPECT_EQ(machine.Node().model, "Apple CPU, part 0x000");
}

// An unknown arm64 implementer keeps its numbers. The case is 0x7f, which
// Arm has not assigned to a known vendor.
TEST(ReadCpuNodesTest, ModelOfAnUnknownArmImplementerIsItsNumbers) {
  const FakeMachine machine(
      "unknown_arm",
      "processor\t: 0\nCPU implementer\t: 0x7f\nCPU part\t: 0x123\n", "64K");
  EXPECT_EQ(machine.Node().model, "unknown CPU, implementer 0x7f, part 0x123");
}

// The model is "unknown CPU" without a name or numbers. The case gives
// procfs neither a model name nor MIDR_EL1's numbers.
TEST(ReadCpuNodesTest, ModelIsUnknownWithoutCpuinfo) {
  const FakeMachine machine("bare", "processor\t: 0\n", "32K");
  EXPECT_EQ(machine.Node().model, "unknown CPU");
}

// A cache's size is its sysfs size, in binary units. The case is "48K",
// which is 48 KiB.
TEST(ReadCpuNodesTest, CacheSizeIsItsSysfsSize) {
  const FakeMachine machine("sized", "processor\t: 0\n", "48K");
  const CpuNode node = machine.Node();
  ASSERT_EQ(node.core_groups.size(), 1U);
  ASSERT_EQ(node.core_groups.front().caches.size(), 1U);
  EXPECT_EQ(node.core_groups.front().caches.front().size_bytes,
            48U * quantity::kKiB);
}

// A cache whose size sysfs omits has size 0, unknown, and keeps its level.
// The case is Apple's Virtualization framework, which gives no sizes.
TEST(ReadCpuNodesTest, CacheSizeIsUnknownWhenSysfsOmitsIt) {
  const FakeMachine machine("unsized", "processor\t: 0\n", "");
  const CpuNode node = machine.Node();
  ASSERT_EQ(node.core_groups.size(), 1U);
  ASSERT_EQ(node.core_groups.front().caches.size(), 1U);
  EXPECT_EQ(node.core_groups.front().caches.front().level, CacheDepth{1});
  EXPECT_EQ(node.core_groups.front().caches.front().size_bytes,
            quantity::Bytes());
}

// A node directory that cannot be read fails the read and names the
// directory. The read does not take the machine for one without NUMA. In
// the case, sysfs's node directory is a file, so it cannot be listed.
TEST(ReadCpuNodesTest, ANodeDirectoryThatCannotBeReadFailsTheRead) {
  const FakeMachine machine("unreadable_nodes", "processor\t: 0\n", "32K");
  machine.Write("sys/devices/system/node", "");
  const auto nodes = machine.Nodes();
  ASSERT_FALSE(nodes.has_value());
  EXPECT_EQ(nodes.error().code(), core::ErrorCode::kUnavailable);
  EXPECT_TRUE(nodes.error().message().contains("sys/devices/system/node"))
      << nodes.error().message();
}

// Nodes 0 and 1 have CPUs 0-1 and 2-3. Node 1 and node 0 give all four, in
// order; node 1 alone gives its two; node 2, which the machine lacks, is
// refused.
TEST(CpusOfNodesTest, GivesTheCpusOfTheNodesAskedFor) {
  const FakeMachine machine("two_nodes", "processor\t: 0\n", "32K");
  machine.Write("sys/devices/system/node/node0/cpulist", "0-1\n");
  machine.Write("sys/devices/system/node/node1/cpulist", "2-3\n");
  const std::array both{identity::NumaNode{1}, identity::NumaNode{0}};
  const std::array second{identity::NumaNode{1}};
  const std::array missing{identity::NumaNode{2}};

  const auto all = machine.CpusOf(both);
  const auto one = machine.CpusOf(second);
  const auto none = machine.CpusOf(missing);

  ASSERT_TRUE(all.has_value()) << all.error().message();
  EXPECT_EQ(*all, (std::vector<int>{0, 1, 2, 3}));
  ASSERT_TRUE(one.has_value()) << one.error().message();
  EXPECT_EQ(*one, (std::vector<int>{2, 3}));
  ASSERT_FALSE(none.has_value());
  EXPECT_EQ(none.error().code(), core::ErrorCode::kInvalidArgument);
}

// A machine without NUMA in sysfs is node 0, with every online CPU.
TEST(CpusOfNodesTest, NodeZeroOfAMachineWithoutNumaHasEveryOnlineCpu) {
  const FakeMachine machine("no_numa", "processor\t: 0\n", "32K");
  machine.Write("sys/devices/system/cpu/online", "0-2\n");
  const std::array first{identity::NumaNode{0}};

  const auto cpus = machine.CpusOf(first);

  ASSERT_TRUE(cpus.has_value()) << cpus.error().message();
  EXPECT_EQ(*cpus, (std::vector<int>{0, 1, 2}));
}

}  // namespace
}  // namespace umbra::base::machine
