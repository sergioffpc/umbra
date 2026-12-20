// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file reads one sample of a thread as a wait on a FUSE mount, or as
// none (docs/adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md).
// The wait sampler (include/umbra/base/machine/wait_sampler.h) takes the
// samples. The functions here decide what each one says. They take the text
// of the kernel's files, so that tests give them fixtures.
//
// Why PSI misses the wait. A FUSE file system runs in a server outside the
// kernel. The kernel hands each read and write to the server, and the
// calling thread sleeps until the server answers. virtiofs works the same
// way: its server is the host of a virtual machine. The kernel counts a
// sleep as an IO wait only where its own code marks the sleep as one: in
// the block layer, and on a page that is being read. The pressure stall
// information (PSI) of include/umbra/base/machine/io_wait.h counts those
// sleeps alone. A thread that waits on a FUSE server sleeps as a thread
// that waits on a pipe does. PSI counts neither.
//
// The signal. The kernel shows where each thread of a process is, in two
// files of /proc/self/task/<tid>:
//
// - `stat` holds the thread's state after its name: `R` runs, `S` sleeps,
//   `D` sleeps and takes no signal:
//
//     35362 (tbb-worker-3) S 35349 35357 ...
//
// - `syscall` holds the system call the thread sleeps in: its number, its
//   six arguments in hexadecimal, then the stack pointer and the program
//   counter. It holds `running` for a thread that is not asleep. It holds
//   -1 in place of the number for a thread asleep outside a system call,
//   as in a page fault:
//
//     17 0x7 0x78a26776ef00 0x1000 0x0 0x0 0x0 0x7ffc8a3e1f10 0x7f3a5c0a1e2b
//
// A sample is a wait when three things hold:
//
// 1. The thread is in `S` or `D`.
// 2. The thread is in a file system call: a read, a write or a sync that
//    takes a file descriptor as its first argument. They are read, pread64,
//    readv, preadv, preadv2, write, pwrite64, writev, pwritev, pwritev2,
//    fsync, fdatasync, sync_file_range and syncfs. Each architecture
//    numbers them its own way.
// 3. The descriptor's file is on a FUSE mount. /proc/self/fd/<fd> is a
//    link to the file's path, and the path's mount gives its file system
//    (include/umbra/base/machine/file_system.h).
//
// The file system decides which resource the wait counts toward:
//
//   virtiofs                                    the disk
//   a FUSE network mount (fuse.sshfs, ...)      the network
//   any other file system                       nothing
//
// A virtiofs mount is a directory of the host, on the host's disk. A FUSE
// network mount reaches a server. What an unknown FUSE file system waits
// on is unknown, so its waits count toward nothing. PSI counts the waits
// of a local disk. The mounts' own counters count those of NFS and SMB
// (include/umbra/base/machine/network_mounts.h).
//
// Two waits on a FUSE mount show in neither file, and are not sampled:
//
// - A page fault of a mapped file is no system call. OpenUSD maps a .usdc
//   layer, so the layer's reads are page faults. PSI counts part of them.
// - A call that takes a path, such as openat or stat, names no descriptor.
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
