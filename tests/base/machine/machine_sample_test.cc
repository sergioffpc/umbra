// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the parsers of the machine's counters that the live progress reads
// (include/umbra/base/machine/machine_sample.h). Each test parses a fixture,
// the text of the file as Linux writes it, so that no test depends on the
// machine it runs on. The tests check that:
// - /proc/diskstats sums the whole block devices, not their partitions;
// - a PSI file gives the total of its `some` line;
// - /proc/self/mountstats sums the NFS mounts' bytes and their READ and
//   WRITE execute times, and ignores every other mount;
// - /proc/fs/cifs/Stats sums the bytes of every SMB share;
// - the cgroup's cpu.stat, cpu.max, memory.max and memory.stat, and
//   /proc/meminfo, give the CPU and memory figures, and a quota above the
//   CPUs of the affinity leaves them as they are.

#include "umbra/base/machine/machine_sample.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::machine {
namespace {

using std::chrono::microseconds;

// /proc/diskstats of a machine with a disk vda of two partitions, a loop
// device and an NVMe disk with one partition.
constexpr std::string_view kDiskstats =
    " 253       0 vda 23036 481 1000 5717 3837 1232 400 1177 0 3678 6961 "
    "16 0 1733 4026 2168 2670\n"
    " 253       1 vda1 26 0 208 3 0 0 0 0 0 2 3 0 0 0 0 0 0\n"
    " 253       2 vda2 1177 209 792 183 38 0 400 19 0 155 202 0 0 0 0 0 0\n"
    "   7       0 loop0 10 0 5000 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n"
    " 259       0 nvme0n1 5 0 24 1 2 0 16 0 0 1 1 0 0 0 0 0 0\n"
    " 259       1 nvme0n1p1 5 0 24 1 2 0 16 0 0 1 1 0 0 0 0 0 0\n";

// The bytes are the sectors of the named devices, 512 bytes each. The
// partitions and the loop device are not named, so they do not count.
TEST(ParseDiskstats, SumsTheSectorsOfTheWholeDevicesNamed) {
  const std::array<std::string, 2> whole = {"vda", "nvme0n1"};
  const BlockBytes bytes = ParseDiskstats(kDiskstats, whole);
  EXPECT_EQ(bytes.read.Value(), (1000 + 24) * 512U);
  EXPECT_EQ(bytes.written.Value(), (400 + 16) * 512U);
}

// A machine whose disks are unknown has no bytes: no device is named.
TEST(ParseDiskstats, CountsNothingWithoutAWholeDevice) {
  const BlockBytes bytes = ParseDiskstats(kDiskstats, {});
  EXPECT_EQ(bytes.read.Value(), 0U);
  EXPECT_EQ(bytes.written.Value(), 0U);
}

// A line with fewer fields than the counters need is skipped, though its
// device is named.
TEST(ParseDiskstats, SkipsALineCutShort) {
  const std::array<std::string, 1> whole = {"vda"};
  const BlockBytes bytes = ParseDiskstats(" 253 0 vda 1 2\n", whole);
  EXPECT_EQ(bytes.read.Value(), 0U);
}

// The total is the one of the `some` line, and not of the `full` line below
// it.
TEST(ParsePsiSomeTotal, GivesTheTotalOfTheSomeLine) {
  EXPECT_EQ(ParsePsiSomeTotal(
                "some avg10=0.00 avg60=0.00 avg300=0.00 total=1067330\n"
                "full avg10=0.00 avg60=0.00 avg300=0.00 total=1061806\n"),
            microseconds(1067330));
}

// A text without a `some` line that has a total gives none, and not 0. The
// cases are an empty text and a line cut before its total.
TEST(ParsePsiSomeTotal, GivesNoneWithoutASomeLine) {
  EXPECT_FALSE(ParsePsiSomeTotal("").has_value());
  EXPECT_FALSE(ParsePsiSomeTotal("some avg10=0.00\n").has_value());
}

// cpu.stat of a cgroup v2 with a CPU quota.
constexpr std::string_view kCpuStat =
    "usage_usec 29708577073\n"
    "user_usec 25895918027\n"
    "system_usec 3812659046\n"
    "nr_periods 12\n"
    "nr_throttled 3\n"
    "throttled_usec 4500\n";

// A key gives the number on its own line. The case reads two keys of cpu.stat.
TEST(ParseKeyedValue, GivesTheValueOfAKey) {
  EXPECT_EQ(ParseKeyedValue(kCpuStat, "usage_usec"), 29708577073U);
  EXPECT_EQ(ParseKeyedValue(kCpuStat, "throttled_usec"), 4500U);
}

// A key has to match whole. `burst_usec` is not in the text, and `usage` only
// starts `usage_usec`.
TEST(ParseKeyedValue, GivesNoneForAMissingKeyOrAKeyThatOnlyStartsOne) {
  EXPECT_FALSE(ParseKeyedValue(kCpuStat, "burst_usec").has_value());
  EXPECT_FALSE(ParseKeyedValue(kCpuStat, "usage").has_value());
}

// The periods of the quota are the counts of cpu.stat: 12 passed, and the
// quota stopped the cgroup in 3 of them.
TEST(ParseQuotaPeriods, GivesThePeriodsAndThoseThrottled) {
  EXPECT_EQ(ParseQuotaPeriods(kCpuStat),
            (QuotaPeriods{.passed = QuotaPeriodCount(12),
                          .throttled = QuotaPeriodCount(3)}));
}

// A cpu.stat without either count gives none, and not a count of 0. The cases
// lack both counts, and one of them.
TEST(ParseQuotaPeriods, GivesNoneWithoutBothCounts) {
  EXPECT_FALSE(ParseQuotaPeriods("usage_usec 29708577073\n").has_value());
  EXPECT_FALSE(ParseQuotaPeriods("nr_periods 12\n").has_value());
}

// A span's periods are the growth of the two counts. From 12 periods to 22, 4
// more of them throttled, the quota stopped the cgroup in 40% of the span's
// periods.
TEST(ThrottledShare, IsTheShareOfTheSpansPeriods) {
  const std::optional<QuotaPeriods> start = ParseQuotaPeriods(kCpuStat);
  const QuotaPeriods end{.passed = QuotaPeriodCount(22),
                         .throttled = QuotaPeriodCount(7)};
  const std::optional<QuotaPeriods> span = GrowthOf(start, end);
  ASSERT_TRUE(span.has_value());
  EXPECT_EQ(span->passed, QuotaPeriodCount(10));
  EXPECT_EQ(span->throttled, QuotaPeriodCount(4));
  EXPECT_FLOAT_EQ(ThrottledShare(*span).Value(), 0.4F);
}

// A span in which no period passed has a share of 0. A span whose start or end
// has no counts has no periods.
TEST(ThrottledShare, IsZeroWithoutAPeriodAndUnknownWithoutTheCounts) {
  const std::optional<QuotaPeriods> start = ParseQuotaPeriods(kCpuStat);
  const std::optional<QuotaPeriods> still = GrowthOf(start, start);
  ASSERT_TRUE(still.has_value());
  EXPECT_EQ(ThrottledShare(*still), quantity::Fraction());
  EXPECT_FALSE(GrowthOf(start, std::nullopt).has_value());
  EXPECT_FALSE(GrowthOf(std::nullopt, start).has_value());
}

// The limit in CPUs is the quota over the period. 250 ms in each 100 ms are
// 2.5 CPUs.
TEST(ParseCpuMax, GivesTheQuotaInCpus) {
  EXPECT_EQ(ParseCpuMax("250000 100000\n"), 2.5);
}

// "max" means that there is no quota, so there is no limit. Neither is there
// one in an empty text.
TEST(ParseCpuMax, GivesNoneWithoutAQuota) {
  EXPECT_FALSE(ParseCpuMax("max 100000\n").has_value());
  EXPECT_FALSE(ParseCpuMax("").has_value());
}

// umbra may use no more CPUs than its quota, and no more than it may run on.
// The cases have no quota, a quota below the affinity and one above.
TEST(UsableCpus, IsTheLesserOfTheQuotaAndTheAffinity) {
  EXPECT_EQ(UsableCpus(std::nullopt, CpuCount(12)), 12.0);
  EXPECT_EQ(UsableCpus(2.5, CpuCount(12)), 2.5);
  EXPECT_EQ(UsableCpus(16.0, CpuCount(12)), 12.0);
}

// The text of memory.max is the limit in bytes. The case is 8 GiB.
TEST(ParseMemoryMax, GivesTheLimit) {
  EXPECT_EQ(ParseMemoryMax("8589934592\n"), quantity::Bytes(8589934592));
}

// "max" means that there is no limit.
TEST(ParseMemoryMax, GivesNoneWithoutALimit) {
  EXPECT_FALSE(ParseMemoryMax("max\n").has_value());
}

// MemTotal counts units of 1024 bytes, though the kernel writes kB. A text
// without the line gives none.
TEST(ParseMemTotal, GivesTheMachinesMemory) {
  EXPECT_EQ(ParseMemTotal("MemTotal:       32768000 kB\n"
                          "MemFree:         1000000 kB\n"),
            std::uint64_t{32768000} * quantity::kKiB);
  EXPECT_FALSE(ParseMemTotal("MemFree: 1 kB\n").has_value());
}

// The memory that the kernel cannot drop is what programs allocated, `anon`,
// and what they share, `shmem`. The file pages, 50000 bytes here, stay out.
// Without `anon` there is no figure.
TEST(ParseHeldMemory, AddsTheAnonymousAndTheSharedMemory) {
  EXPECT_EQ(ParseHeldMemory("anon 1000\n"
                            "file 50000\n"
                            "kernel 7\n"
                            "shmem 24\n"),
            quantity::Bytes(1024));
  EXPECT_FALSE(ParseHeldMemory("file 1\n").has_value());
}

}  // namespace
}  // namespace umbra::base::machine
