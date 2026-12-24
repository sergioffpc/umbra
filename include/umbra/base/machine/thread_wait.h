// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Decides whether a thread, at one instant, is waiting for a file that a FUSE
// file system serves. This file owns what a FUSE wait is. The wait sampler
// (include/umbra/base/machine/wait_sampler.h) asks it of every thread, again
// and again
// (docs/adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md).
//
// FUSE. Most file systems are part of the kernel. With FUSE (filesystem in
// userspace), the kernel hands each read and write to a normal program, the
// server, and the server answers. sshfs is one: its server fetches the file
// from another machine. The thread that reads sleeps until the answer comes:
//
//   thread   ──read──┐        asleep        ┌──▶ runs on
//   kernel           └─request─┐   ┌─answer─┘
//   server                     └───┘
//                              fetches the data
//
// That sleep is a FUSE wait. virtiofs, which shows a virtual machine a
// directory of its host, works the same way, with the host as the server.
//
// Why the kernel's own figure misses it. The kernel measures how long threads
// are stalled on IO: pressure stall information, PSI
// (include/umbra/base/machine/io_wait.h). It counts a sleep only where the
// kernel's code marks the sleep as a wait for IO. That is where it waits for a
// disk, and where it waits for a page of a file that is being read. A thread
// that waits for a FUSE server sleeps with no such mark, as a thread that waits
// for a message from another program does. So PSI misses most of the wait, and
// a render that waits on its files looks as if it did not.
//
// How the wait shows. A program asks the kernel for something with a system
// call, such as `read`. Each kind of call has a number. A file that is open has
// a number too, its file descriptor, which the program passes to the call.
// Linux shows both, for each thread of a process, in two files of
// /proc/self/task/<tid>, where <tid> is the thread's number:
//
// - `stat` says what the thread is doing, with a letter after its name. `R` is
//   running. `S` and `D` are asleep. A signal can wake `S`, and not `D`:
//
//     35362 (tbb-worker-3) S 35349 35357 ...
//
// - `syscall` says which call the thread sleeps in: the call's number, its six
//   arguments in hexadecimal, and two addresses of the program, the stack
//   pointer and the program counter. Here it is call 17, which is pread64 on
//   x86-64, on file descriptor 7:
//
//     17 0x7 0x78a26776ef00 0x1000 0x0 0x0 0x0 0x7ffc8a3e1f10 0x7f3a5c0a1e2b
//
//   It says `running` for a thread that is not asleep. For a thread asleep
//   outside a system call, as in a page fault, the number is -1.
//
// The decision. The thread is in a FUSE wait when three things hold:
//
// 1. It is asleep, in `S` or `D`.
// 2. It is in a call that reads, writes or saves an open file, and takes a file
//    descriptor as its first argument. They are read, pread64, readv, preadv,
//    preadv2, write, pwrite64, writev, pwritev, pwritev2, fsync, fdatasync,
//    sync_file_range and syncfs. Each processor architecture has its own
//    numbers for them.
// 3. The file is on a FUSE mount. /proc/self/fd/<fd> is a link to the file's
//    path, and the path tells the file system
//    (include/umbra/base/machine/file_system.h).
//
// What it waits for. The file system also decides which resource the wait
// counts toward:
//
//   virtiofs                                    the disk
//   a FUSE network mount (fuse.sshfs, ...)      the network
//   any other file system                       nothing
//
// A virtiofs mount is a directory on the host's disk. A FUSE network mount
// reaches a server. What an unknown FUSE file system waits for is unknown, so
// its waits count toward nothing. The others have figures of their own: PSI for
// a local disk, and the counters of include/umbra/base/machine/network_mounts.h
// for NFS and SMB.
//
// What it cannot see. Two waits on a FUSE mount show in neither file:
//
// - A page fault is no system call. A program that maps a file reads it through
//   page faults, as OpenUSD does with a .usdc layer. PSI counts part of them.
// - A call that takes a path and no descriptor, such as openat or stat, does
//   not say in these files which file it is about.
//
// The functions take the text of the kernel's files, so that tests give them
// texts of their own.
//
//   const std::optional<int> descriptor =
//       WaitedDescriptor({.stat = stat, .syscall = syscall},
//                        kBuildArchitecture);

#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/file_system.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// The resource a wait counts toward, as the live progress and the report
// name the two.
enum class WaitResource : std::uint8_t {
  // Neither: the wait is not on a FUSE mount, or nothing says what the
  // mount waits on.
  kNone,
  // The disk: a virtiofs mount.
  kDisk,
  // The network: a FUSE file system that reaches a server.
  kNetwork,
};

// Returns the resource that a wait on a file of `file_system` counts
// toward. The file's description gives the table.
[[nodiscard]] WaitResource WaitResourceOf(const FileSystem& file_system);

// A CPU architecture umbra builds for. Each numbers the system calls its
// own way.
enum class Architecture : std::uint8_t {
  // x86-64, numbered by Linux's arch/x86/entry/syscalls/syscall_64.tbl.
  kX64,
  // arm64, numbered by Linux's include/uapi/asm-generic/unistd.h.
  kArm64,
};

// The architecture this build of umbra runs on.
#ifdef __aarch64__
inline constexpr Architecture kBuildArchitecture = Architecture::kArm64;
#else
inline constexpr Architecture kBuildArchitecture = Architecture::kX64;
#endif

// Is a system call, by its number on one architecture. The kernel names a
// call by its number, and the number means nothing else.
enum class SyscallNumber : std::uint64_t {};

// Is a thread of the machine, by its Linux thread ID: the tid of gettid(2)
// and of /proc/<pid>/task/<tid>.
enum class ThreadId : std::uint64_t {};

// Whether `number` is a file system call on `architecture`: a read, a
// write or a sync whose first argument is a file descriptor.
[[nodiscard]] bool IsFileSyscall(Architecture architecture,
                                 SyscallNumber number);

// Returns the state of the thread whose /proc/self/task/<tid>/stat is
// `stat`: `R`, `S`, `D` or another letter of proc(5). The state follows
// the last `)` of the text, since a thread's name may hold any character.
// It returns none for a text that holds no state.
[[nodiscard]] std::optional<char> ParseThreadState(std::string_view stat);

// The system call a thread sleeps in.
struct ThreadSyscall {
  // The system call's number, on the machine's architecture.
  SyscallNumber number{};
  // The call's first argument, as the thread passed it. It is a register's
  // bits: what they mean depends on the call.
  std::uint64_t first_argument = 0;
};

// Returns the system call of the thread whose /proc/self/task/<tid>/syscall
// is `syscall`. It returns none for a thread that is not asleep, for one
// asleep outside a system call, and for a text that holds no call.
[[nodiscard]] std::optional<ThreadSyscall> ParseThreadSyscall(
    std::string_view syscall);

// The two texts of one sample of a thread, read one after the other.
struct ThreadTexts {
  // The text of /proc/self/task/<tid>/stat.
  std::string_view stat;
  // The text of /proc/self/task/<tid>/syscall.
  std::string_view syscall;
};

// Returns the file descriptor that the thread of `texts` waits on: the
// first argument of the file system call it sleeps in, by the numbers of
// `architecture`. It returns none for a thread that is not in `S` or `D`,
// or that sleeps in any other call.
[[nodiscard]] std::optional<int> WaitedDescriptor(const ThreadTexts& texts,
                                                  Architecture architecture);

// Returns the resource that a wait on a file descriptor counts toward.
// `link` is the descriptor's /proc/self/fd/<fd>: the file's path, or a name
// such as `pipe:[27564587]` for a file with no path. `mountinfo` is the
// text of /proc/self/mountinfo. A file with no path counts toward nothing.
[[nodiscard]] WaitResource WaitResourceOfFile(std::string_view link,
                                              std::string_view mountinfo);

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
