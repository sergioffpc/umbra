// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the parsers of the machine's counters that the live progress reads
// (include/umbra/core/machine_sample.h). Each test parses a fixture, the
// text of the file as Linux writes it, so that no test depends on the
// machine it runs on. The tests check that:
// - /proc/diskstats sums the whole block devices, not their partitions;
// - a PSI file gives the total of its `some` line;
// - /proc/self/mountstats sums the NFS mounts' bytes and their READ and
//   WRITE execute times, and ignores every other mount;
// - /proc/fs/cifs/Stats sums the bytes of every SMB share;
// - the cgroup's cpu.stat, cpu.max, memory.max and memory.stat, and
//   /proc/meminfo, give the CPU and memory figures, and a quota above the
//   CPUs of the affinity leaves them as they are.

#include "umbra/core/machine_sample.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/core/quantity.h"

namespace umbra::core {
namespace {

using std::chrono::microseconds;
using std::chrono::milliseconds;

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

TEST(ParseDiskstats, SumsTheSectorsOfTheWholeDevicesNamed) {
  const std::array<std::string, 2> whole = {"vda", "nvme0n1"};
  const BlockBytes bytes = ParseDiskstats(kDiskstats, whole);
  EXPECT_EQ(bytes.read.Value(), (1000 + 24) * 512U);
  EXPECT_EQ(bytes.written.Value(), (400 + 16) * 512U);
}

TEST(ParseDiskstats, CountsNothingWithoutAWholeDevice) {
  const BlockBytes bytes = ParseDiskstats(kDiskstats, {});
  EXPECT_EQ(bytes.read.Value(), 0U);
  EXPECT_EQ(bytes.written.Value(), 0U);
}

TEST(ParseDiskstats, SkipsALineCutShort) {
  const std::array<std::string, 1> whole = {"vda"};
  const BlockBytes bytes = ParseDiskstats(" 253 0 vda 1 2\n", whole);
  EXPECT_EQ(bytes.read.Value(), 0U);
}

TEST(ParsePsiSomeTotal, GivesTheTotalOfTheSomeLine) {
  EXPECT_EQ(ParsePsiSomeTotal(
                "some avg10=0.00 avg60=0.00 avg300=0.00 total=1067330\n"
                "full avg10=0.00 avg60=0.00 avg300=0.00 total=1061806\n"),
            microseconds(1067330));
}

TEST(ParsePsiSomeTotal, GivesNoneWithoutASomeLine) {
  EXPECT_FALSE(ParsePsiSomeTotal("").has_value());
  EXPECT_FALSE(ParsePsiSomeTotal("some avg10=0.00\n").has_value());
}

// /proc/self/mountstats with a local mount, an NFS mount, a virtiofs mount
// and a second NFS mount. Only the NFS mounts have statistics.
constexpr std::string_view kMountstats =
    "device /dev/vda4 mounted on /workspaces with fstype xfs\n"
    "device server:/export mounted on /mnt/a with fstype nfs4 statvers=1.1\n"
    "\topts:\trw,vers=4.2,rsize=1048576\n"
    "\tage:\t12\n"
    "\tbytes:\t100 200 300 400 1000 2000 0 0\n"
    "\tRPC iostats version: 1.1  p/v: 100003/4 (nfs)\n"
    "\tper-op statistics\n"
    "\t        NULL: 0 0 0 0 0 0 0 0\n"
    "\t        READ: 10 10 0 1600 1001600 3 120 150 0\n"
    "\t       WRITE: 5 5 0 2600 600 1 30 40 0\n"
    "\t      COMMIT: 1 1 0 100 100 0 9 9 0\n"
    "\n"
    "device tag mounted on /workspaces/umbra with fstype virtiofs\n"
    "device server:/b mounted on /mnt/b with fstype nfs statvers=1.1\n"
    "\tbytes:\t0 0 0 0 5 7 0 0\n"
    "\tper-op statistics\n"
    "\t        READ: 1 1 0 0 0 0 0 2\n"
    "\t       WRITE: 1 1 0 0 0 0 0 3\n";

TEST(ParseMountstats, SumsTheServerBytesOfTheNfsMounts) {
  const NfsCounters nfs = ParseMountstats(kMountstats);
  EXPECT_EQ(nfs.mounts, 2U);
  EXPECT_EQ(nfs.read.Value(), 1005U);
  EXPECT_EQ(nfs.written.Value(), 2007U);
}

TEST(ParseMountstats, SumsTheExecuteTimeOfReadsAndWrites) {
  const NfsCounters nfs = ParseMountstats(kMountstats);
  EXPECT_EQ(nfs.execute_time, milliseconds(150 + 40 + 2 + 3));
}

TEST(ParseMountstats, FindsNoMountAmongLocalOnes) {
  const NfsCounters nfs = ParseMountstats(
      "device /dev/vda4 mounted on / with fstype xfs\n"
      "device tag mounted on /w with fstype virtiofs\n");
  EXPECT_EQ(nfs.mounts, 0U);
  EXPECT_EQ(nfs.read.Value(), 0U);
}

// /proc/fs/cifs/Stats of a client with two shares.
constexpr std::string_view kCifsStats =
    "Resources in use\n"
    "CIFS Session: 1\n"
    "Share (unique mount targets): 2\n"
    "SMB Request/Response Buffer: 1 Pool size: 5\n"
    "Operations (MIDs): 0\n"
    "\n"
    "0 session 0 share reconnects\n"
    "Total vfs operations: 160 maximum at one time: 2\n"
    "\n"
    "1) \\\\server\\one\n"
    "SMBs: 136\n"
    "Bytes read: 1048576  Bytes written: 2097152\n"
    "TreeConnects: 1 total 0 failed\n"
    "2) \\\\server\\two\n"
    "SMBs: 3\n"
    "Bytes read: 10  Bytes written: 20\n";

TEST(ParseCifsStats, SumsTheBytesOfEveryShare) {
  const SmbCounters smb = ParseCifsStats(kCifsStats);
  EXPECT_EQ(smb.shares, 2U);
  EXPECT_EQ(smb.read.Value(), 1048586U);
  EXPECT_EQ(smb.written.Value(), 2097172U);
}

TEST(ParseCifsStats, FindsNoShareInAnEmptyFile) {
  EXPECT_EQ(ParseCifsStats("").shares, 0U);
}

// cpu.stat of a cgroup v2 with a CPU quota.
constexpr std::string_view kCpuStat =
    "usage_usec 29708577073\n"
    "user_usec 25895918027\n"
    "system_usec 3812659046\n"
    "nr_periods 12\n"
    "nr_throttled 3\n"
    "throttled_usec 4500\n";

TEST(ParseKeyedValue, GivesTheValueOfAKey) {
  EXPECT_EQ(ParseKeyedValue(kCpuStat, "usage_usec"), 29708577073U);
  EXPECT_EQ(ParseKeyedValue(kCpuStat, "throttled_usec"), 4500U);
}

TEST(ParseKeyedValue, GivesNoneForAMissingKeyOrAKeyThatOnlyStartsOne) {
  EXPECT_FALSE(ParseKeyedValue(kCpuStat, "burst_usec").has_value());
  EXPECT_FALSE(ParseKeyedValue(kCpuStat, "usage").has_value());
}

TEST(ParseCpuMax, GivesTheQuotaInCpus) {
  EXPECT_EQ(ParseCpuMax("250000 100000\n"), 2.5);
}

TEST(ParseCpuMax, GivesNoneWithoutAQuota) {
  EXPECT_FALSE(ParseCpuMax("max 100000\n").has_value());
  EXPECT_FALSE(ParseCpuMax("").has_value());
}

TEST(UsableCpus, IsTheLesserOfTheQuotaAndTheAffinity) {
  EXPECT_EQ(UsableCpus(std::nullopt, 12), 12.0);
  EXPECT_EQ(UsableCpus(2.5, 12), 2.5);
  EXPECT_EQ(UsableCpus(16.0, 12), 12.0);
}

TEST(ParseMemoryMax, GivesTheLimit) {
  EXPECT_EQ(ParseMemoryMax("8589934592\n"), Bytes(8589934592));
}

TEST(ParseMemoryMax, GivesNoneWithoutALimit) {
  EXPECT_FALSE(ParseMemoryMax("max\n").has_value());
}

TEST(ParseMemTotal, GivesTheMachinesMemory) {
  EXPECT_EQ(ParseMemTotal("MemTotal:       32768000 kB\n"
                          "MemFree:         1000000 kB\n"),
            Bytes(std::uint64_t{32768000} * 1024));
  EXPECT_FALSE(ParseMemTotal("MemFree: 1 kB\n").has_value());
}

// memory.stat of a cgroup: the memory that only swap or the OOM killer
// frees is its anonymous memory and its shared memory.
TEST(ParseHeldMemory, AddsTheAnonymousAndTheSharedMemory) {
  EXPECT_EQ(ParseHeldMemory("anon 1000\n"
                            "file 50000\n"
                            "kernel 7\n"
                            "shmem 24\n"),
            Bytes(1024));
  EXPECT_FALSE(ParseHeldMemory("file 1\n").has_value());
}

}  // namespace
}  // namespace umbra::core
