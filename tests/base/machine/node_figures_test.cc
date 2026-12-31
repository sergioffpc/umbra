// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks a NUMA node's live figures
// (include/umbra/base/machine/node_figures.h):
// - the memory, from the node's meminfo, in kB: the page cache and the
//   reclaimable slab left out, the shared memory kept;
// - the slowdown, from the growth of its cores' throttle counts between two
//   reads;
// - each figure absent when its files are.
// The meter reads a sysfs tree of the test's own.

#include "umbra/base/machine/node_figures.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::machine {
namespace {

// A node's meminfo as the kernel writes it, shortened. Of its 12288 kB
// used, 6144 kB is the page cache, and 2048 kB is the reclaimable slab, memory
// of the kernel's own that it can drop. The page cache holds 512 kB of shared
// memory, which the kernel cannot drop.
constexpr std::string_view kMeminfo =
    "Node 0 MemTotal:       16384 kB\n"
    "Node 0 MemFree:         4096 kB\n"
    "Node 0 MemUsed:        12288 kB\n"
    "Node 0 FilePages:       6144 kB\n"
    "Node 0 Shmem:            512 kB\n"
    "Node 0 KReclaimable:    2048 kB\n"
    "Node 0 SReclaimable:    2048 kB\n"
    "Node 0 ShmemHugePages:     0 kB\n";

// 16384 - 4096 - (6144 - 512) - 2048 = 4608 kB.
TEST(ParseNodeMeminfoTest, LeavesOutThePageCacheAndTheReclaimableSlab) {
  const NodeMemory memory = ParseNodeMeminfo(kMeminfo);

  EXPECT_EQ(memory.used, quantity::kKiB * 4608);
  EXPECT_EQ(memory.total, quantity::kKiB * 16384);
}

// Each field the figure needs, left out in turn, takes the figure with it.
TEST(ParseNodeMeminfoTest, HasNoUsedMemoryWithoutEveryField) {
  for (const std::string_view field :
       {"MemFree:", "FilePages:", "Shmem:", "SReclaimable:"}) {
    std::string text(kMeminfo);
    text.replace(text.find(field), field.size(), "Missing:");

    const NodeMemory memory = ParseNodeMeminfo(text);

    EXPECT_EQ(memory.used, std::nullopt) << field;
    EXPECT_EQ(memory.total, quantity::kKiB * 16384) << field;
  }
}

// A text with the total alone gives the total, and no used memory.
TEST(ParseNodeMeminfoTest, LeavesOutWhatTheTextLacks) {
  const NodeMemory memory = ParseNodeMeminfo("Node 0 MemTotal: 8 kB\n");

  EXPECT_EQ(memory.used, std::nullopt);
  EXPECT_EQ(memory.total, quantity::kKiB * 8);
}

// The kernel updates each field on its own, so the fields of one read may
// disagree. A sum past the total gives 0 used, never a wrapped size.
TEST(ParseNodeMeminfoTest, IsZeroWhenTheFreeAndReclaimablePassTheTotal) {
  const NodeMemory memory = ParseNodeMeminfo(
      "Node 0 MemTotal:  1000 kB\n"
      "Node 0 MemFree:    600 kB\n"
      "Node 0 FilePages:  500 kB\n"
      "Node 0 Shmem:        0 kB\n"
      "Node 0 SReclaimable: 0 kB\n");

  EXPECT_EQ(memory.used, quantity::kKiB * 0);
}

// The slowdown is thermal only when the count grew since the read before.
TEST(SlowdownSinceTest, IsThermalWhenTheCountGrew) {
  EXPECT_EQ(SlowdownSince(std::nullopt, 5), Slowdown::kNone);
  EXPECT_EQ(SlowdownSince(5, 5), Slowdown::kNone);
  EXPECT_EQ(SlowdownSince(5, 7), Slowdown::kThermal);
  EXPECT_EQ(SlowdownSince(5, std::nullopt), std::nullopt);
}

// A sysfs tree under a directory of its own, removed with the object.
class FakeSysfs {
 public:
  explicit FakeSysfs(std::string_view name)
      : root_(std::filesystem::path(::testing::TempDir()) /
              ("node_figures_" + std::string(name))) {
    std::filesystem::remove_all(root_);
  }
  FakeSysfs(const FakeSysfs&) = delete;
  FakeSysfs& operator=(const FakeSysfs&) = delete;
  ~FakeSysfs() { std::filesystem::remove_all(root_); }

  // Writes `text` into the file `path` under the root.
  void Write(const std::string& path, std::string_view text) const {
    const std::filesystem::path file = root_ / path;
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file) << text;
  }

  // Writes the throttle count of CPU `cpu`.
  void Throttles(int cpu, std::uint64_t count) const {
    Write("sys/devices/system/cpu/cpu" + std::to_string(cpu) +
              "/thermal_throttle/core_throttle_count",
          std::to_string(count) + "\n");
  }

  [[nodiscard]] const std::filesystem::path& root() const { return root_; }

 private:
  std::filesystem::path root_;
};

// Node 1 has CPUs 2 and 3. Its count sums theirs; CPU 0, of node 0, does
// not count.
TEST(NodeMeterTest, ReadsTheNodesMemoryAndItsCoresSlowdown) {
  const FakeSysfs sysfs("figures");
  sysfs.Write("sys/devices/system/node/node1/meminfo", kMeminfo);
  sysfs.Write("sys/devices/system/node/node1/cpulist", "2-3\n");
  sysfs.Throttles(0, 0);
  sysfs.Throttles(2, 10);
  sysfs.Throttles(3, 20);
  const NodeMeter meter(identity::NumaNode{1}, sysfs.root());

  const LiveFigures first = meter.Read();
  EXPECT_EQ(first.waited, std::nullopt);
  EXPECT_EQ(first.memory_used, quantity::kKiB * 4608);
  EXPECT_EQ(first.memory_total, quantity::kKiB * 16384);
  EXPECT_EQ(first.slowdown, Slowdown::kNone);

  sysfs.Throttles(0, 50);
  EXPECT_EQ(meter.Read().slowdown, Slowdown::kNone);

  sysfs.Throttles(3, 21);
  EXPECT_EQ(meter.Read().slowdown, Slowdown::kThermal);
  EXPECT_EQ(meter.Read().slowdown, Slowdown::kNone);
}

// Without meminfo and throttle counts, as on arm64, the node has no figure.
TEST(NodeMeterTest, HasNoFigureWithoutItsFiles) {
  const FakeSysfs sysfs("bare");
  sysfs.Write("sys/devices/system/node/node0/cpulist", "0\n");
  const NodeMeter meter(identity::NumaNode{0}, sysfs.root());

  const LiveFigures figures = meter.Read();
  EXPECT_EQ(figures.memory_used, std::nullopt);
  EXPECT_EQ(figures.memory_total, std::nullopt);
  EXPECT_EQ(figures.slowdown, std::nullopt);
}

}  // namespace
}  // namespace umbra::base::machine
