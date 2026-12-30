// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How every thread of the process is kept on some CPUs.
// include/umbra/base/machine/cpu_affinity.h says what an affinity is.
//
// 1. Make the set of the CPUs.
// 2. List the threads of the process in /proc/self/task, one directory per
//    thread, named by its thread ID, and set the affinity of each.
// 3. List them again, until a list holds no thread that was not set. A
//    thread that an unset thread started during the first list is set in the
//    second.

#include "umbra/base/machine/cpu_affinity.h"

#include <sched.h>

#include <cerrno>
#include <charconv>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/cpu_topology.h"

namespace umbra::base::machine {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The error of a system call `what` that failed with `error`.
Error SystemError(std::string_view what, int error) {
  return {ErrorCode::kUnavailable,
          std::format("cannot {}: {}", what,
                      std::system_category().message(error))};
}

// The IDs of the threads of the process. Fails with kUnavailable when
// /proc/self/task cannot be read.
std::expected<std::set<int>, Error> ThreadsOfProcess() {
  std::set<int> threads;
  std::error_code error;
  for (std::filesystem::directory_iterator entry("/proc/self/task", error), end;
       error == std::error_code() && entry != end; entry.increment(error)) {
    const std::string name = entry->path().filename().string();
    int thread = 0;
    const char* const last = std::to_address(name.end());
    const auto [rest, parsed] =
        std::from_chars(std::to_address(name.begin()), last, thread);
    if (parsed == std::errc() && rest == last) {
      threads.insert(thread);
    }
  }
  if (error != std::error_code()) {
    return std::unexpected(SystemError("list the threads", error.value()));
  }
  return threads;
}

// The CPUs of `cpus` that Linux can hold in a cpu_set_t, and their count.
struct CpuSet {
  // The CPUs.
  cpu_set_t set{};
  // How many.
  int count = 0;
};

// Adds `cpu`, a number below CPU_SETSIZE, to `set`.
void Add(int cpu, cpu_set_t& set) {
  // SAFETY: CPU_SET indexes the words of the set by `cpu`, which lies below
  // CPU_SETSIZE, the number of CPUs that the set holds.
  UMBRA_UNSAFE_BUFFER_BEGIN
  CPU_SET(cpu, &set);
  UMBRA_UNSAFE_BUFFER_END
}

// The set of `cpus`.
CpuSet SetOf(std::span<const int> cpus) {
  // Value-initialization clears every CPU, as CPU_ZERO would.
  CpuSet set;
  for (const int cpu : cpus) {
    if (cpu >= 0 && cpu < CPU_SETSIZE) {
      Add(cpu, set.set);
    }
  }
  set.count = CPU_COUNT(&set.set);
  return set;
}

// Sets the affinity of each thread of `threads` that `done` lacks to `set`,
// and adds it to `done`. Returns the threads that it set. A thread that ended
// since its list is no error. Fails with kUnavailable when Linux refuses.
std::expected<std::vector<int>, Error> SetNew(const std::set<int>& threads,
                                              const cpu_set_t& set,
                                              std::set<int>& done) {
  std::vector<int> set_now;
  for (const int thread : threads) {
    if (!done.insert(thread).second) {
      continue;
    }
    set_now.push_back(thread);
    const int failed =
        sched_setaffinity(thread, sizeof(set), &set) != 0 ? errno : 0;
    if (failed != 0 && failed != ESRCH) {
      return std::unexpected(SystemError("set the affinity", failed));
    }
  }
  return set_now;
}

// How many CPUs the calling thread may run on. Fails with kUnavailable when
// sched_getaffinity fails.
std::expected<CpuCount, Error> AffinityCount() {
  cpu_set_t now{};
  if (sched_getaffinity(0, sizeof(now), &now) != 0) {
    return std::unexpected(SystemError("read the affinity", errno));
  }
  return CpuCount(static_cast<CpuCount::Rep>(CPU_COUNT(&now)));
}

}  // namespace

std::expected<CpuCount, Error> RunEveryThreadOn(std::span<const int> cpus) {
  const CpuSet set = SetOf(cpus);
  if (set.count == 0) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "there is no CPU to run on"));
  }
  std::set<int> done;
  for (bool is_new = true; is_new;) {
    const auto threads = ThreadsOfProcess();
    if (!threads.has_value()) {
      return std::unexpected(threads.error());
    }
    const auto set_now = SetNew(*threads, set.set, done);
    if (!set_now.has_value()) {
      return std::unexpected(set_now.error());
    }
    is_new = !set_now->empty();
  }
  return AffinityCount();
}

}  // namespace umbra::base::machine
