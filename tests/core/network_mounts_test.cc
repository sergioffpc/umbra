// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the bytes of the machine's network mounts
// (include/umbra/core/network_mounts.h). The tests check that:
// - the NFS parser reads the server bytes of each nfs and nfs4 mount of a
//   mountstats text, and ignores local mounts;
// - the SMB parser reads the bytes of each share of a cifs Stats text;
// - the growth between two samples sums every mount, gives 0 for a mount
//   that vanished, and is none when neither sample has a mount.

#include "umbra/core/network_mounts.h"

#include <gtest/gtest.h>

#include <optional>
#include <string_view>

namespace umbra::core {
namespace {

// A mountstats text with local mounts, an NFSv3 mount and an NFSv4 mount.
// Its `bytes:` lines hold the normal, direct and server bytes, then pages.
constexpr std::string_view kMountStats =
    "device /dev/vda4 mounted on /workspaces with fstype xfs \n"
    "device proc mounted on /proc with fstype proc\n"
    "device fileserver:/scenes mounted on /mnt/scenes with fstype nfs "
    "statvers=1.1\n"
    "\topts:\trw,vers=3,rsize=1048576,wsize=1048576\n"
    "\tage:\t3600\n"
    "\tevents:\t1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22\n"
    "\tbytes:\t1000 200 30 4 5000 600 2 1\n"
    "\tRPC iostats version: 1.1  p/v: 100003/3 (nfs)\n"
    "\tper-op statistics\n"
    "\t        READ: 10 10 0 1200 5100 0 0 0\n"
    "device fileserver:/textures mounted on /mnt/textures with fstype nfs4 "
    "statvers=1.1\n"
    "\tage:\t60\n"
    "\tbytes:\t0 0 0 0 70000 8 0 0\n"
    "device shm mounted on /dev/shm with fstype tmpfs\n";

// A cifs Stats text with two shares, as SMB2 and later print it.
constexpr std::string_view kCifsStats =
    "Resources in use\n"
    "CIFS Session: 1\n"
    "Share (unique mount targets): 2\n"
    "SMB Request/Response Buffer: 1 Pool size: 5\n"
    "Operations (MIDs): 0\n"
    "\n"
    "0 session 0 share reconnects\n"
    "Total vfs operations: 120 maximum at one time: 3\n"
    "\n"
    "Max requests in flight: 4\n"
    "1) \\\\fileserver\\scenes\n"
    "SMBs: 81 since 2026-12-18 10:00:00 UTC\n"
    "Bytes read: 104857600  Bytes written: 0\n"
    "Open files: 0 total (local), 0 open on server\n"
    "Reads: 25 total 0 failed\n"
    "Writes: 0 total 0 failed\n"
    "2) \\\\fileserver\\renders\tDISCONNECTED \n"
    "SMBs: 12 since 2026-12-18 10:00:00 UTC\n"
    "Bytes read: 512  Bytes written: 4194304\n";

TEST(ParseNfsMountStatsTest, ReadsTheServerBytesOfEachNfsMount) {
  const NetworkMountBytes mounts = ParseNfsMountStats(kMountStats);
  ASSERT_EQ(mounts.size(), 2U);
  EXPECT_EQ(mounts.at("fileserver:/scenes").read, 5000U);
  EXPECT_EQ(mounts.at("fileserver:/scenes").written, 600U);
  EXPECT_EQ(mounts.at("fileserver:/textures").read, 70000U);
  EXPECT_EQ(mounts.at("fileserver:/textures").written, 8U);
}

TEST(ParseNfsMountStatsTest, HasNoMountWithoutAnNfsMount) {
  EXPECT_TRUE(ParseNfsMountStats("").empty());
  EXPECT_TRUE(
      ParseNfsMountStats("device proc mounted on /proc with fstype proc\n"
                         "device shm mounted on /dev/shm with fstype tmpfs\n")
          .empty());
}

// The same export mounted twice shares its counters, so it counts once.
TEST(ParseNfsMountStatsTest, CountsAnExportMountedTwiceOnce) {
  const NetworkMountBytes mounts = ParseNfsMountStats(
      "device fileserver:/scenes mounted on /a with fstype nfs4 statvers=1.1\n"
      "\tbytes:\t0 0 0 0 300 4 0 0\n"
      "device fileserver:/scenes mounted on /b with fstype nfs4 statvers=1.1\n"
      "\tbytes:\t0 0 0 0 300 4 0 0\n");
  ASSERT_EQ(mounts.size(), 1U);
  EXPECT_EQ(mounts.at("fileserver:/scenes").read, 300U);
}

TEST(ParseCifsStatsTest, ReadsTheBytesOfEachShare) {
  const NetworkMountBytes shares = ParseCifsStats(kCifsStats);
  ASSERT_EQ(shares.size(), 2U);
  EXPECT_EQ(shares.at("\\\\fileserver\\scenes").read, 104857600U);
  EXPECT_EQ(shares.at("\\\\fileserver\\scenes").written, 0U);
  EXPECT_EQ(shares.at("\\\\fileserver\\renders").read, 512U);
  EXPECT_EQ(shares.at("\\\\fileserver\\renders").written, 4194304U);
}

TEST(ParseCifsStatsTest, HasNoShareWithoutOne) {
  EXPECT_TRUE(ParseCifsStats("").empty());
  EXPECT_TRUE(ParseCifsStats("Resources in use\nCIFS Session: 0\n").empty());
}

// Each mount gives its own growth, and the growths add up.
TEST(NetworkGrowthTest, SumsTheGrowthOfEveryMount) {
  const NetworkMountBytes start{{"a:/x", {.read = 100, .written = 10}},
                                {"\\\\b\\y", {.read = 0, .written = 0}}};
  const NetworkMountBytes end{{"a:/x", {.read = 400, .written = 10}},
                              {"\\\\b\\y", {.read = 50, .written = 7}}};
  const std::optional<MountBytes> growth = NetworkGrowth(start, end);
  ASSERT_TRUE(growth.has_value());
  EXPECT_EQ(growth->read, 350U);
  EXPECT_EQ(growth->written, 7U);
}

// A mount gone by the end gives 0. A mount new at the end moved all its
// bytes since the start.
TEST(NetworkGrowthTest, GivesZeroForAVanishedMount) {
  const NetworkMountBytes start{{"a:/x", {.read = 100, .written = 10}}};
  const NetworkMountBytes end{{"c:/z", {.read = 30, .written = 2}}};
  const std::optional<MountBytes> growth = NetworkGrowth(start, end);
  ASSERT_TRUE(growth.has_value());
  EXPECT_EQ(growth->read, 30U);
  EXPECT_EQ(growth->written, 2U);
}

// A counter that fell is a misread or a remount, and gives 0.
TEST(NetworkGrowthTest, GivesZeroForACounterThatFell) {
  const NetworkMountBytes start{{"a:/x", {.read = 100, .written = 10}}};
  const NetworkMountBytes end{{"a:/x", {.read = 40, .written = 12}}};
  const std::optional<MountBytes> growth = NetworkGrowth(start, end);
  ASSERT_TRUE(growth.has_value());
  EXPECT_EQ(growth->read, 0U);
  EXPECT_EQ(growth->written, 2U);
}

// Without a source, or without a network mount, there is no figure.
TEST(NetworkGrowthTest, IsNoneWithoutAMount) {
  EXPECT_EQ(NetworkGrowth({}, {}), std::nullopt);
}

}  // namespace
}  // namespace umbra::core
