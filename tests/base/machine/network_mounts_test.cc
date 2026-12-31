// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the bytes of the machine's network mounts
// (include/umbra/base/machine/network_mounts.h). The tests check that:
// - the NFS parser reads the server bytes of each nfs and nfs4 mount of a
//   mountstats text, and ignores local mounts;
// - the SMB parser reads the bytes of each share of a cifs Stats text;
// - the growth between two samples sums every mount, gives 0 for a mount
//   that vanished, and is none when neither sample has a mount.

#include "umbra/base/machine/network_mounts.h"

#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace umbra::base::machine {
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

// The bytes of a mount are its fifth and sixth counters, what crossed the
// network. The case has a mount of type nfs and one of type nfs4, among local
// ones.
TEST(ParseNfsMountStatsTest, ReadsTheServerBytesOfEachNfsMount) {
  const NetworkMountBytes mounts = ParseNfsMountStats(kMountStats);
  ASSERT_EQ(mounts.size(), 2U);
  EXPECT_EQ(mounts.at("fileserver:/scenes").read.Value(), 5000U);
  EXPECT_EQ(mounts.at("fileserver:/scenes").written.Value(), 600U);
  EXPECT_EQ(mounts.at("fileserver:/textures").read.Value(), 70000U);
  EXPECT_EQ(mounts.at("fileserver:/textures").written.Value(), 8U);
}

// A text with no NFS mount gives no mount. The cases are an empty text and one
// with local mounts alone.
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
  EXPECT_EQ(mounts.at("fileserver:/scenes").read.Value(), 300U);
}

// Each share has the bytes of its own block. The second share is disconnected,
// and its name ends before that word.
TEST(ParseCifsStatsTest, ReadsTheBytesOfEachShare) {
  const NetworkMountBytes shares = ParseCifsStats(kCifsStats);
  ASSERT_EQ(shares.size(), 2U);
  EXPECT_EQ(shares.at("\\\\fileserver\\scenes").read.Value(), 104857600U);
  EXPECT_EQ(shares.at("\\\\fileserver\\scenes").written.Value(), 0U);
  EXPECT_EQ(shares.at("\\\\fileserver\\renders").read.Value(), 512U);
  EXPECT_EQ(shares.at("\\\\fileserver\\renders").written.Value(), 4194304U);
}

// Each session of a share counts its own bytes, so they add up.
TEST(ParseCifsStatsTest, SumsTheSessionsOfAShare) {
  const NetworkMountBytes shares = ParseCifsStats(
      "1) \\\\fileserver\\scenes\n"
      "Bytes read: 100  Bytes written: 1\n"
      "2) \\\\fileserver\\scenes\n"
      "Bytes read: 20  Bytes written: 3\n");
  ASSERT_EQ(shares.size(), 1U);
  EXPECT_EQ(shares.at("\\\\fileserver\\scenes").read.Value(), 120U);
  EXPECT_EQ(shares.at("\\\\fileserver\\scenes").written.Value(), 4U);
}

// A text with no share gives none. The cases are an empty text, and the header
// that the kernel writes when nothing is mounted.
TEST(ParseCifsStatsTest, HasNoShareWithoutOne) {
  EXPECT_TRUE(ParseCifsStats("").empty());
  EXPECT_TRUE(ParseCifsStats("Resources in use\nCIFS Session: 0\n").empty());
}

// Each mount gives its own growth, and the growths add up.
TEST(NetworkGrowthTest, SumsTheGrowthOfEveryMount) {
  const NetworkMountBytes start{
      {"a:/x", {.read = quantity::Bytes(100), .written = quantity::Bytes(10)}},
      {"\\\\b\\y",
       {.read = quantity::Bytes(0), .written = quantity::Bytes(0)}}};
  const NetworkMountBytes end{
      {"a:/x", {.read = quantity::Bytes(400), .written = quantity::Bytes(10)}},
      {"\\\\b\\y",
       {.read = quantity::Bytes(50), .written = quantity::Bytes(7)}}};
  const std::optional<MountBytes> growth = NetworkGrowth(start, end);
  ASSERT_TRUE(growth.has_value());
  EXPECT_EQ(growth->read.Value(), 350U);
  EXPECT_EQ(growth->written.Value(), 7U);
}

// A mount gone by the end gives 0. A mount new at the end moved all its
// bytes since the start.
TEST(NetworkGrowthTest, GivesZeroForAVanishedMountAndAllOfANewOne) {
  const NetworkMountBytes start{
      {"a:/x", {.read = quantity::Bytes(100), .written = quantity::Bytes(10)}}};
  const NetworkMountBytes end{
      {"c:/z", {.read = quantity::Bytes(30), .written = quantity::Bytes(2)}}};
  const std::optional<MountBytes> growth = NetworkGrowth(start, end);
  ASSERT_TRUE(growth.has_value());
  EXPECT_EQ(growth->read.Value(), 30U);
  EXPECT_EQ(growth->written.Value(), 2U);
}

// A counter that fell is a misread or a remount, and gives 0.
TEST(NetworkGrowthTest, GivesZeroForACounterThatFell) {
  const NetworkMountBytes start{
      {"a:/x", {.read = quantity::Bytes(100), .written = quantity::Bytes(10)}}};
  const NetworkMountBytes end{
      {"a:/x", {.read = quantity::Bytes(40), .written = quantity::Bytes(12)}}};
  const std::optional<MountBytes> growth = NetworkGrowth(start, end);
  ASSERT_TRUE(growth.has_value());
  EXPECT_EQ(growth->read.Value(), 0U);
  EXPECT_EQ(growth->written.Value(), 2U);
}

// Without a source, or without a network mount, there is no figure.
TEST(NetworkGrowthTest, IsNoneWithoutAMount) {
  EXPECT_EQ(NetworkGrowth({}, {}), std::nullopt);
}

// /proc/self/mountstats with a local mount, an NFS mount, a virtiofs mount
// and a second NFS mount. Only the NFS mounts have statistics.
constexpr std::string_view kRequests =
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

// The time is the eighth counter of the READ and WRITE lines, in ms, over both
// NFS mounts. The other requests do not count.
TEST(ParseNfsExecuteTimeTest, SumsTheExecuteTimeOfReadsAndWrites) {
  EXPECT_EQ(ParseNfsExecuteTime(kRequests),
            std::chrono::milliseconds(150 + 40 + 2 + 3));
}

// Without an NFS mount, there is no time, rather than 0.
TEST(ParseNfsExecuteTimeTest, IsNoneWithoutAnNfsMount) {
  EXPECT_FALSE(
      ParseNfsExecuteTime("device /dev/vda4 mounted on / with fstype xfs\n"
                          "device tag mounted on /w with fstype virtiofs\n")
          .has_value());
}

// The same export mounted twice shares its counters, so its time counts once.
TEST(ParseNfsExecuteTimeTest, CountsAnExportMountedTwiceOnce) {
  const std::string twice =
      "device server:/b mounted on /mnt/b with fstype nfs statvers=1.1\n"
      "\t        READ: 1 1 0 0 0 0 0 2\n"
      "device server:/b mounted on /mnt/c with fstype nfs statvers=1.1\n"
      "\t        READ: 1 1 0 0 0 0 0 2\n";
  EXPECT_EQ(ParseNfsExecuteTime(twice), std::chrono::milliseconds(2));
}

}  // namespace
}  // namespace umbra::base::machine
