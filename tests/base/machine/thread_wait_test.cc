// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how one sample of a thread is read as a wait on a FUSE mount
// (include/umbra/base/machine/thread_wait.h). Each test gives the functions
// the text of a /proc file as Linux writes it, so that no test depends on
// the machine it runs on. The tests check that:
// - a thread's state is the field after its name, a name with spaces and
//   parentheses included;
// - a thread's system call is its number and its first argument, and a
//   running thread, or one asleep outside a system call, has none;
// - the reads, writes and syncs are file system calls, under their numbers
//   on x86-64 and on arm64, and a number of one architecture is not taken
//   for the other's;
// - a thread asleep in a file system call waits on the call's file
//   descriptor, and a thread that runs, or sleeps in another call, on none;
// - a file on virtiofs is the disk's wait, a file on a FUSE network mount
//   the network's, and any other file, pipe or socket nobody's.

#include "umbra/base/machine/thread_wait.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

#include "umbra/base/machine/file_system.h"

namespace umbra::base::machine {
namespace {

// The stat of a thread asleep, as /proc/self/task/<tid>/stat gives it. The
// thread's name holds a space and a parenthesis.
constexpr std::string_view kAsleepStat =
    "35362 (Thread-1 (reade) S 35349 35357 35349 0 -1 4194368 3 0 0 0 0 0 0 "
    "0 20 0 2 0 32988875 92135424 2536 18446744073709551615 4333568 8024065 "
    "140733880712352 0 0 0 0 16781312 2 1 0 0 -1 35 0 0 0 0 0 11038136 "
    "11672456 486637568 140733880716348 140733880716365 140733880716365 "
    "140733880721383 0\n";

// The stats of a thread in uninterruptible sleep, of one that runs and of
// one that is stopped.
constexpr std::string_view kUninterruptibleStat =
    "412 (tbb-worker-3) D 1 412 412 0 -1 4194368 3 0 0 0 0 0 0 0 20 0 2 0\n";
constexpr std::string_view kRunningStat =
    "412 (tbb-worker-3) R 1 412 412 0 -1 4194368 3 0 0 0 0 0 0 0 20 0 2 0\n";
constexpr std::string_view kStoppedStat =
    "412 (tbb-worker-3) T 1 412 412 0 -1 4194368 3 0 0 0 0 0 0 0 20 0 2 0\n";

// The syscall texts of a thread on x86-64, as /proc/self/task/<tid>/syscall
// gives them: in pread64 on file descriptor 7, in futex, and in
// clock_nanosleep.
constexpr std::string_view kPread64OfSeven =
    "17 0x7 0x78a26776ef00 0x1000 0x0 0x0 0x0 0x78a2676cb428 0x78a267a438e2\n";
constexpr std::string_view kFutex =
    "202 0x55d0c4a1b2c8 0x189 0x0 0x0 0x0 0x0 0x7ffc8a3e1f10 0x7f3a5c0a1e2b\n";
constexpr std::string_view kClockNanosleep =
    "230 0x1 0x0 0x7ffc8a3e1f60 0x0 0x0 0x0 0x7ffc8a3e1f10 0x7f3a5c0a1e2b\n";

// A mountinfo text with a local disk, a virtiofs mount, a FUSE network
// mount, an NFS mount and a FUSE mount of an unknown type.
constexpr std::string_view kMountInfo =
    "618 483 0:55 / / rw,relatime - overlay overlay rw,lowerdir=/a\n"
    "458 618 8:1 / /data rw,relatime shared:1 - ext4 /dev/sda1 rw\n"
    "457 618 0:40 /src /workspaces/umbra rw,relatime - virtiofs a2a0 rw\n"
    "463 618 0:73 / /mnt/remote rw - fuse.sshfs user@host:/scenes rw\n"
    "460 618 0:70 / /mnt/scenes rw - nfs4 fileserver:/scenes rw,vers=4.2\n"
    "464 618 0:74 / /mnt/odd rw - fuse.unknown odd rw\n";

// The state is the letter after the thread's name. A name may hold spaces and
// parentheses, so the last parenthesis of the text ends it.
TEST(ParseThreadState, ReadsTheStateAfterANameWithSpacesAndParentheses) {
  EXPECT_EQ(ParseThreadState(kAsleepStat), 'S');
  EXPECT_EQ(ParseThreadState(kUninterruptibleStat), 'D');
  EXPECT_EQ(ParseThreadState(kRunningStat), 'R');
}

// A text cut before its state, or with no name, holds no state.
TEST(ParseThreadState, GivesNoneForATextWithoutAState) {
  EXPECT_EQ(ParseThreadState(""), std::nullopt);
  EXPECT_EQ(ParseThreadState("412 (tbb-worker-3)"), std::nullopt);
  EXPECT_EQ(ParseThreadState("412 (tbb-worker-3) "), std::nullopt);
  EXPECT_EQ(ParseThreadState("412 tbb-worker-3 S 1"), std::nullopt);
}

// The first field is the call's number, in decimal, and the second its first
// argument, in hexadecimal. The case is pread64, 17, on descriptor 7.
TEST(ParseThreadSyscall, ReadsTheNumberAndTheFirstArgument) {
  const std::optional<ThreadSyscall> syscall =
      ParseThreadSyscall(kPread64OfSeven);
  ASSERT_TRUE(syscall.has_value());
  EXPECT_EQ(syscall->number, SyscallNumber{17});
  EXPECT_EQ(syscall->first_argument, 7U);
}

// The kernel writes "running" for a thread that is not asleep, and -1 for
// a thread asleep outside a system call, such as in a page fault.
TEST(ParseThreadSyscall, GivesNoneForAThreadInNoSystemCall) {
  EXPECT_EQ(ParseThreadSyscall("running\n"), std::nullopt);
  EXPECT_EQ(ParseThreadSyscall("-1 0x7ffc8a3e1f10 0x7f3a5c0a1e2b\n"),
            std::nullopt);
  EXPECT_EQ(ParseThreadSyscall(""), std::nullopt);
  EXPECT_EQ(ParseThreadSyscall("17\n"), std::nullopt);
  EXPECT_EQ(ParseThreadSyscall("17 seven\n"), std::nullopt);
}

// One architecture's number of a system call, by its name.
struct NumberedSyscall {
  // The system call's name, as its manual page has it.
  std::string_view name;
  // Its number.
  std::uint64_t number;
};

// The numbers of the file system calls on x86-64, from Linux's
// arch/x86/entry/syscalls/syscall_64.tbl.
constexpr std::array<NumberedSyscall, 14> kX64FileSyscalls{{
    {.name = "read", .number = 0},
    {.name = "write", .number = 1},
    {.name = "pread64", .number = 17},
    {.name = "pwrite64", .number = 18},
    {.name = "readv", .number = 19},
    {.name = "writev", .number = 20},
    {.name = "fsync", .number = 74},
    {.name = "fdatasync", .number = 75},
    {.name = "sync_file_range", .number = 277},
    {.name = "preadv", .number = 295},
    {.name = "pwritev", .number = 296},
    {.name = "syncfs", .number = 306},
    {.name = "preadv2", .number = 327},
    {.name = "pwritev2", .number = 328},
}};

// The numbers of the file system calls on arm64, from Linux's
// include/uapi/asm-generic/unistd.h.
constexpr std::array<NumberedSyscall, 14> kArm64FileSyscalls{{
    {.name = "read", .number = 63},
    {.name = "write", .number = 64},
    {.name = "readv", .number = 65},
    {.name = "writev", .number = 66},
    {.name = "pread64", .number = 67},
    {.name = "pwrite64", .number = 68},
    {.name = "preadv", .number = 69},
    {.name = "pwritev", .number = 70},
    {.name = "fsync", .number = 82},
    {.name = "fdatasync", .number = 83},
    {.name = "sync_file_range", .number = 84},
    {.name = "syncfs", .number = 267},
    {.name = "preadv2", .number = 286},
    {.name = "pwritev2", .number = 287},
}};

// Every read, write and sync is a file system call under its x86-64 number.
// The case goes through Linux's own table.
TEST(IsFileSyscall, HoldsTheReadsWritesAndSyncsOfX64) {
  for (const NumberedSyscall& syscall : kX64FileSyscalls) {
    EXPECT_TRUE(
        IsFileSyscall(Architecture::kX64, SyscallNumber{syscall.number}))
        << syscall.name;
  }
}

// Every read, write and sync is a file system call under its arm64 number. The
// case goes through Linux's own table.
TEST(IsFileSyscall, HoldsTheReadsWritesAndSyncsOfArm64) {
  for (const NumberedSyscall& syscall : kArm64FileSyscalls) {
    EXPECT_TRUE(
        IsFileSyscall(Architecture::kArm64, SyscallNumber{syscall.number}))
        << syscall.name;
  }
}

// futex, the sleeps, the polls and the calls that take a path are no file
// system calls. On x86-64 they are futex 202, clock_nanosleep 230,
// epoll_wait 232, openat 257 and poll 7. On arm64 they are futex 98,
// clock_nanosleep 115, epoll_pwait 22, openat 56 and ppoll 73.
TEST(IsFileSyscall, LeavesOutTheCallsThatWaitOnNoFile) {
  for (const std::uint64_t number : {202U, 230U, 232U, 257U, 7U}) {
    EXPECT_FALSE(IsFileSyscall(Architecture::kX64, SyscallNumber{number}))
        << number;
  }
  for (const std::uint64_t number : {98U, 115U, 22U, 56U, 73U}) {
    EXPECT_FALSE(IsFileSyscall(Architecture::kArm64, SyscallNumber{number}))
        << number;
  }
}

// Number 63 is read on arm64 and uname on x86-64. Number 17 is pread64 on
// x86-64 and getcwd on arm64.
TEST(IsFileSyscall, TakesNoNumberOfTheOtherArchitecture) {
  EXPECT_FALSE(IsFileSyscall(Architecture::kX64, SyscallNumber{63}));
  EXPECT_FALSE(IsFileSyscall(Architecture::kArm64, SyscallNumber{17}));
}

// A thread asleep in a file system call waits on the call's first argument.
// The cases are a sleep that a signal can end, `S`, and one that it cannot,
// `D`.
TEST(WaitedDescriptor, IsTheDescriptorOfAThreadAsleepInAFileSyscall) {
  EXPECT_EQ(WaitedDescriptor({.stat = kAsleepStat, .syscall = kPread64OfSeven},
                             Architecture::kX64),
            7);
  EXPECT_EQ(WaitedDescriptor(
                {.stat = kUninterruptibleStat, .syscall = kPread64OfSeven},
                Architecture::kX64),
            7);
}

// The same texts on arm64: 65 is readv there.
TEST(WaitedDescriptor, ReadsTheNumberByItsArchitecture) {
  constexpr std::string_view kReadvOfNine =
      "65 0x9 0xffff8a3e1f10 0x1 0x0 0x0 0x0 0xffffc2a1b2c8 0xffff9d0a1e2b\n";
  EXPECT_EQ(WaitedDescriptor({.stat = kAsleepStat, .syscall = kReadvOfNine},
                             Architecture::kArm64),
            9);
  EXPECT_EQ(WaitedDescriptor({.stat = kAsleepStat, .syscall = kReadvOfNine},
                             Architecture::kX64),
            std::nullopt);
}

// A thread that runs or is stopped waits on nothing, whatever its call. A
// thread asleep in futex or in a sleep waits on no file.
TEST(WaitedDescriptor, IsNoneForAThreadThatRunsOrSleepsInAnotherCall) {
  EXPECT_EQ(WaitedDescriptor({.stat = kRunningStat, .syscall = kPread64OfSeven},
                             Architecture::kX64),
            std::nullopt);
  EXPECT_EQ(WaitedDescriptor({.stat = kStoppedStat, .syscall = kPread64OfSeven},
                             Architecture::kX64),
            std::nullopt);
  EXPECT_EQ(WaitedDescriptor({.stat = kAsleepStat, .syscall = kFutex},
                             Architecture::kX64),
            std::nullopt);
  EXPECT_EQ(WaitedDescriptor({.stat = kAsleepStat, .syscall = kClockNanosleep},
                             Architecture::kX64),
            std::nullopt);
  EXPECT_EQ(WaitedDescriptor({.stat = kAsleepStat, .syscall = "running\n"},
                             Architecture::kX64),
            std::nullopt);
}

// A first argument that is no file descriptor, as -1 written in 64 bits,
// gives none.
TEST(WaitedDescriptor, IsNoneForAnArgumentThatIsNoDescriptor) {
  constexpr std::string_view kReadOfMinusOne =
      "0 0xffffffffffffffff 0x78a26776ef00 0x1 0x0 0x0 0x0 0x7ffc 0x7f3a\n";
  EXPECT_EQ(WaitedDescriptor({.stat = kAsleepStat, .syscall = kReadOfMinusOne},
                             Architecture::kX64),
            std::nullopt);
}

// A virtiofs mount is a directory on the host's disk.
TEST(WaitResourceOf, CountsVirtiofsTowardTheDisk) {
  EXPECT_EQ(
      WaitResourceOf({.kind = FileSystemKind::kOtherMount, .type = "virtiofs"}),
      WaitResource::kDisk);
}

// A FUSE file system known to reach a server waits on the network. The cases
// are sshfs and s3fs.
TEST(WaitResourceOf, CountsAFuseNetworkMountTowardTheNetwork) {
  EXPECT_EQ(WaitResourceOf(
                {.kind = FileSystemKind::kNetworkMount, .type = "fuse.sshfs"}),
            WaitResource::kNetwork);
  EXPECT_EQ(WaitResourceOf(
                {.kind = FileSystemKind::kNetworkMount, .type = "fuse.s3fs"}),
            WaitResource::kNetwork);
}

// PSI counts the waits of a local disk, and the mounts' own counters those
// of NFS and SMB. Nothing says what an unknown FUSE file system waits on.
TEST(WaitResourceOf, CountsEveryOtherFileSystemTowardNothing) {
  EXPECT_EQ(
      WaitResourceOf({.kind = FileSystemKind::kLocalDisk, .type = "ext4"}),
      WaitResource::kNone);
  EXPECT_EQ(
      WaitResourceOf({.kind = FileSystemKind::kNetworkMount, .type = "nfs"}),
      WaitResource::kNone);
  EXPECT_EQ(WaitResourceOf(
                {.kind = FileSystemKind::kOtherMount, .type = "fuse.unknown"}),
            WaitResource::kNone);
  EXPECT_EQ(
      WaitResourceOf({.kind = FileSystemKind::kOtherMount, .type = "fuseblk"}),
      WaitResource::kNone);
}

// The whole decision for one sample: a thread asleep in pread64 on a file
// descriptor, by the mount that the descriptor's file is on.
TEST(WaitResourceOfFile, DecidesByTheMountOfTheDescriptorsFile) {
  ASSERT_EQ(WaitedDescriptor({.stat = kAsleepStat, .syscall = kPread64OfSeven},
                             Architecture::kX64),
            7);
  EXPECT_EQ(WaitResourceOfFile("/workspaces/umbra/scene.usdc", kMountInfo),
            WaitResource::kDisk);
  EXPECT_EQ(WaitResourceOfFile("/mnt/remote/scene.usdc", kMountInfo),
            WaitResource::kNetwork);
  EXPECT_EQ(WaitResourceOfFile("/data/scene.usdc", kMountInfo),
            WaitResource::kNone);
  EXPECT_EQ(WaitResourceOfFile("/mnt/odd/scene.usdc", kMountInfo),
            WaitResource::kNone);
  EXPECT_EQ(WaitResourceOfFile("/mnt/scenes/scene.usdc", kMountInfo),
            WaitResource::kNone);
}

// The kernel names a file that is no path by its kind, and marks a deleted
// file after its path.
TEST(WaitResourceOfFile, CountsOnlyAFileWithAPath) {
  EXPECT_EQ(WaitResourceOfFile("pipe:[27564587]", kMountInfo),
            WaitResource::kNone);
  EXPECT_EQ(WaitResourceOfFile("socket:[81237]", kMountInfo),
            WaitResource::kNone);
  EXPECT_EQ(WaitResourceOfFile("anon_inode:[eventfd]", kMountInfo),
            WaitResource::kNone);
  EXPECT_EQ(WaitResourceOfFile("", kMountInfo), WaitResource::kNone);
  EXPECT_EQ(
      WaitResourceOfFile("/workspaces/umbra/film.tmp (deleted)", kMountInfo),
      WaitResource::kDisk);
}

}  // namespace
}  // namespace umbra::base::machine
