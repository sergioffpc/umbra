// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file reads one sample of a thread. What a sample says, and why, is
// in include/umbra/base/machine/thread_wait.h.
//
// 1. The state. The parser finds the last `)` of the stat text, which ends
//    the thread's name. The state is the letter after the space that
//    follows.
// 2. The system call. The parser reads the first field as a decimal number
//    and the second as a hexadecimal one, after its `0x`. `running` and -1
//    are no decimal number, so they give none.
// 3. The file system calls. Each architecture has a sorted table of their
//    numbers. A number is looked up in the table of its architecture.
// 4. The descriptor. A file descriptor is an `int` that is not negative.
//    The kernel reads the low 32 bits of the first argument. An argument
//    whose low 32 bits are negative as an `int` names no descriptor.
// 5. The file. A path starts with `/`. Any other link names a file with no
//    path: a pipe, a socket or an anonymous inode. The path's mount comes
//    from ParseFileSystem. A deleted file's link ends in " (deleted)", and
//    its mount is still the longest prefix of the link.

#include "umbra/base/machine/thread_wait.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/file_system.h"

namespace umbra::base::machine {
namespace {

// The numbers of the file system calls on x86-64, sorted: read, write,
// pread64, pwrite64, readv, writev, fsync, fdatasync, sync_file_range,
// preadv, pwritev, syncfs, preadv2 and pwritev2.
constexpr std::array<std::uint64_t, 14> kX64FileSyscalls{
    0, 1, 17, 18, 19, 20, 74, 75, 277, 295, 296, 306, 327, 328,
};

// The numbers of the file system calls on arm64, sorted: read, write,
// readv, writev, pread64, pwrite64, preadv, pwritev, fsync, fdatasync,
// sync_file_range, syncfs, preadv2 and pwritev2.
constexpr std::array<std::uint64_t, 14> kArm64FileSyscalls{
    63, 64, 65, 66, 67, 68, 69, 70, 82, 83, 84, 267, 286, 287,
};

// Takes the first field of `text`, up to a space or the text's end, off
// `text`, with the space after it.
std::string_view TakeField(std::string_view& text) {
  const std::size_t space = std::min(text.find(' '), text.size());
  const std::string_view field = text.substr(0, space);
  text.remove_prefix(std::min(space + 1, text.size()));
  return field;
}

// Returns the number that the whole of `field` writes in `base`, or none.
std::optional<std::uint64_t> NumberOf(std::string_view field, int base) {
  std::uint64_t value = 0;
  const char* const begin = std::to_address(field.begin());
  const char* const end = std::to_address(field.end());
  const auto [parsed, error] = std::from_chars(begin, end, value, base);
  if (error != std::errc() || parsed != end || field.empty()) {
    return std::nullopt;
  }
  return value;
}

// Whether a thread in `state` is asleep: in interruptible sleep, `S`, or
// in a sleep that takes no signal, `D`.
bool IsAsleep(char state) { return state == 'S' || state == 'D'; }

}  // namespace

WaitResource WaitResourceOf(const FileSystem& file_system) {
  if (file_system.type == "virtiofs") {
    return WaitResource::kDisk;
  }
  if (file_system.kind == FileSystemKind::kNetworkMount &&
      file_system.type.starts_with("fuse.")) {
    return WaitResource::kNetwork;
  }
  return WaitResource::kNone;
}

bool IsFileSyscall(Architecture architecture, SyscallNumber number) {
  switch (architecture) {
    case Architecture::kX64:
      return std::ranges::binary_search(kX64FileSyscalls,
                                        std::to_underlying(number));
    case Architecture::kArm64:
      return std::ranges::binary_search(kArm64FileSyscalls,
                                        std::to_underlying(number));
  }
  UMBRA_UNREACHABLE("the switch names every architecture");
}

std::optional<char> ParseThreadState(std::string_view stat) {
  const std::size_t name_end = stat.rfind(')');
  // The state is two characters past the name's end: ") S".
  constexpr std::size_t kStateOffset = 2;
  if (name_end == std::string_view::npos ||
      name_end + kStateOffset >= stat.size() || stat.at(name_end + 1) != ' ') {
    return std::nullopt;
  }
  return stat.at(name_end + kStateOffset);
}

std::optional<ThreadSyscall> ParseThreadSyscall(std::string_view syscall) {
  if (syscall.ends_with('\n')) {
    syscall.remove_suffix(1);
  }
  const std::optional<std::uint64_t> number = NumberOf(TakeField(syscall), 10);
  std::string_view argument = TakeField(syscall);
  if (!number.has_value() || !argument.starts_with("0x")) {
    return std::nullopt;
  }
  argument.remove_prefix(2);
  const std::optional<std::uint64_t> first = NumberOf(argument, 16);
  if (!first.has_value()) {
    return std::nullopt;
  }
  return ThreadSyscall{
      .number = SyscallNumber{*number},
      .first_argument = *first,
  };
}

std::optional<int> WaitedDescriptor(const ThreadTexts& texts,
                                    Architecture architecture) {
  const std::optional<ThreadSyscall> syscall =
      ParseThreadSyscall(texts.syscall);
  if (!syscall.has_value() || !IsFileSyscall(architecture, syscall->number)) {
    return std::nullopt;
  }
  const std::optional<char> state = ParseThreadState(texts.stat);
  if (!state.has_value() || !IsAsleep(*state)) {
    return std::nullopt;
  }
  const std::uint64_t low =
      syscall->first_argument & std::numeric_limits<std::uint32_t>::max();
  if (low > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
    return std::nullopt;
  }
  return static_cast<int>(low);
}

WaitResource WaitResourceOfFile(std::string_view link,
                                std::string_view mountinfo) {
  if (!link.starts_with('/')) {
    return WaitResource::kNone;
  }
  return WaitResourceOf(ParseFileSystem(mountinfo, link));
}

}  // namespace umbra::base::machine
