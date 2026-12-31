// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file runs the wait sampler. What it samples, when, and what a
// sample counts are in include/umbra/base/machine/wait_sampler.h.
//
// One sample, of the process at a directory of /proc:
// 1. List the threads: the entries of `task` whose name is a number. Skip
//    the sampler's own thread.
// 2. Read each thread's `syscall`. Most threads run, or sleep in futex, the
//    system call in which a thread waits for another one. Their sample ends
//    here, after one read.
// 3. For a thread in a file system call, read its `stat` too, and decide
//    whether it waits on a file descriptor (WaitedDescriptor).
// 4. Read the link of the descriptor under `fd`. Read `mountinfo`, once a
//    sample at most, and only when a thread waits. Decide the resource the
//    wait counts toward (WaitResourceOfFile).
// 5. Stop reading threads once both resources hold a thread.
//
// A thread may move on between the reads of its two files. Such a sample
// is wrong by at most one interval.
//
// The sampler's thread:
// 1. Takes the pace of the open spans. It ends when none is open.
// 2. Notes the time of the next sample: now plus the interval.
// 3. Takes a sample.
// 4. Sleeps until the noted time. A span that opens or closes ends the
//    sleep, so that a new pace holds at once.
// 5. Counts the time since the sample for each resource caught: one
//    interval at most, and less after a sleep that ended early.
//
// A span opens and closes under a lock of its own, which the thread never
// takes. So the last span to close waits for the thread with no deadlock,
// and a span that opens meanwhile starts a new thread after the old one.

#include "umbra/base/machine/wait_sampler.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "cgroup.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/thread_wait.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/thread/thread_setup.h"

namespace umbra::base::machine {
namespace {

// The most bytes read of a thread's `stat` and `syscall`. The state lies
// in the first bytes of `stat`, and `syscall` is one short line.
constexpr std::size_t kTextBytes = 256;

// The most bytes read of a descriptor's link: Linux's longest path.
constexpr std::size_t kLinkBytes = 4096;

// Reads the start of the file at `path` into `buffer`, and returns what it
// read. It returns an empty text when the file cannot be read.
std::string_view ReadStart(const std::string& path, std::span<char> buffer) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open is variadic.
  const int file = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (file < 0) {
    return {};
  }
  auto length = read(file, buffer.data(), buffer.size());
  while (length < 0 && errno == EINTR) {
    length = read(file, buffer.data(), buffer.size());
  }
  close(file);
  return {buffer.data(), length > 0 ? static_cast<std::size_t>(length) : 0};
}

// Reads the symbolic link at `path` into `buffer`, and returns its target.
// It returns an empty text when the link cannot be read.
std::string_view ReadLink(const std::string& path, std::span<char> buffer) {
  const auto length = readlink(path.c_str(), buffer.data(), buffer.size());
  return {buffer.data(), length > 0 ? static_cast<std::size_t>(length) : 0};
}

// Returns the IDs of the threads of the process at `process_directory`.
std::vector<std::uint64_t> ThreadsOf(const std::string& process_directory) {
  std::vector<std::uint64_t> tids;
  std::error_code error;
  for (std::filesystem::directory_iterator
           entry(process_directory + "/task", error),
       end;
       !error && entry != end; entry.increment(error)) {
    const std::string name = entry->path().filename().string();
    if (const auto tid = internal::LeadingNumber(name); tid.has_value()) {
      tids.push_back(*tid);
    }
  }
  return tids;
}

// Returns the directory of thread `tid` of the process at
// `process_directory`.
std::string ThreadDirectory(const std::string& process_directory,
                            std::uint64_t tid) {
  return std::format("{}/task/{}", process_directory, tid);
}

// Whether the system call of a thread of the process at `process_directory`
// can be read: the sampler's source.
bool HasSource(const std::string& process_directory) {
  std::array<char, kTextBytes> text{};
  return std::ranges::any_of(
      ThreadsOf(process_directory), [&](std::uint64_t tid) {
        return !ReadStart(ThreadDirectory(process_directory, tid) + "/syscall",
                          text)
                    .empty();
      });
}

// One sample in progress, of the process at a directory of /proc.
class Sample {
 public:
  // A sample of the process at `process_directory`.
  explicit Sample(const std::string& process_directory UMBRA_LIFETIMEBOUND)
      : process_directory_(process_directory) {}
  Sample(const Sample&) = delete;
  Sample& operator=(const Sample&) = delete;
  Sample(Sample&&) = delete;
  Sample& operator=(Sample&&) = delete;
  ~Sample() = default;

  // Looks at thread `tid`, and counts it when it waits on a FUSE mount.
  void Look(std::uint64_t tid) {
    const std::optional<int> descriptor =
        ReadWaitedDescriptor(process_directory_, ThreadId{tid});
    if (!descriptor.has_value()) {
      return;
    }
    std::array<char, kLinkBytes> link{};
    const std::string_view file = ReadLink(
        std::format("{}/fd/{}", process_directory_, *descriptor), link);
    if (!file.starts_with('/')) {
      return;
    }
    if (!mountinfo_.has_value()) {
      mountinfo_ = internal::FileText(process_directory_ + "/mountinfo")
                       .value_or(std::string());
    }
    switch (WaitResourceOfFile(file, *mountinfo_)) {
      case WaitResource::kDisk:
        waiting_.disk += WaitingThreadCount(1);
        break;
      case WaitResource::kNetwork:
        waiting_.network += WaitingThreadCount(1);
        break;
      case WaitResource::kNone:
        break;
    }
  }

  // See waiting_.
  [[nodiscard]] const WaitingThreads& waiting() const { return waiting_; }

 private:
  // The process's directory of /proc.
  const std::string& process_directory_;
  // The text of the process's mountinfo, read when the first thread waits
  // on a file with a path.
  std::optional<std::string> mountinfo_;
  // The threads caught so far.
  WaitingThreads waiting_;
};

// Takes one sample of the process at `process_directory`: looks at each
// thread but `self`, until both resources hold a thread.
WaitingThreads TakeSample(const std::string& process_directory,
                          std::uint64_t self) {
  Sample sample(process_directory);
  for (const std::uint64_t tid : ThreadsOf(process_directory)) {
    if (tid == self) {
      continue;
    }
    sample.Look(tid);
    if (sample.waiting().disk > WaitingThreadCount() &&
        sample.waiting().network > WaitingThreadCount()) {
      break;
    }
  }
  return sample.waiting();
}

}  // namespace

std::optional<std::chrono::milliseconds> SamplingInterval(SpanCount phases,
                                                          SpanCount renders) {
  if (phases > SpanCount()) {
    return kPhaseInterval;
  }
  if (renders > SpanCount()) {
    return kRenderInterval;
  }
  return std::nullopt;
}

std::optional<int> ReadWaitedDescriptor(const std::string& process_directory,
                                        ThreadId tid) {
  const std::string thread =
      ThreadDirectory(process_directory, std::to_underlying(tid));
  std::array<char, kTextBytes> syscall_text{};
  const std::string_view syscall = ReadStart(thread + "/syscall", syscall_text);
  const std::optional<ThreadSyscall> call = ParseThreadSyscall(syscall);
  if (!call.has_value() || !IsFileSyscall(kBuildArchitecture, call->number)) {
    return std::nullopt;
  }
  std::array<char, kTextBytes> stat_text{};
  const std::string_view stat = ReadStart(thread + "/stat", stat_text);
  return WaitedDescriptor({.stat = stat, .syscall = syscall},
                          kBuildArchitecture);
}

WaitSampler::WaitSampler(std::string process_directory)
    : process_directory_(std::move(process_directory)),
      waits_(HasSource(process_directory_) ? std::optional(SampledWaits())
                                           : std::nullopt) {}

WaitSampler::~WaitSampler() {
  {
    const std::scoped_lock lock(mutex_);
    phases_ = SpanCount();
    renders_ = SpanCount();
    changes_ += PaceChangeCount(1);
  }
  changed_.notify_all();
}

WaitSampler::Span::Span(WaitSampler& sampler, SamplingPace pace)
    : sampler_(sampler), pace_(pace) {
  sampler_.Open(pace_);
}

WaitSampler::Span::~Span() { sampler_.Close(pace_); }

std::optional<SampledWaits> WaitSampler::Read() const {
  const std::scoped_lock lock(mutex_);
  return waits_;
}

void WaitSampler::Open(SamplingPace pace) {
  const std::scoped_lock lifecycle(lifecycle_);
  bool has_source = false;
  {
    const std::scoped_lock lock(mutex_);
    (pace == SamplingPace::kPhase ? phases_ : renders_) += SpanCount(1);
    changes_ += PaceChangeCount(1);
    has_source = waits_.has_value();
  }
  changed_.notify_all();
  // Without a source, a sample reads nothing, so no thread runs.
  if (has_source && !thread_.joinable()) {
    thread_ = std::jthread([this] { Run(); });
  }
}

void WaitSampler::Close(SamplingPace pace) {
  const std::scoped_lock lifecycle(lifecycle_);
  bool is_idle = false;
  {
    const std::scoped_lock lock(mutex_);
    SpanCount& spans = pace == SamplingPace::kPhase ? phases_ : renders_;
    UMBRA_ASSERT(spans > SpanCount(), "a span closes once, after it opened");
    spans -= SpanCount(1);
    changes_ += PaceChangeCount(1);
    is_idle = phases_ == SpanCount() && renders_ == SpanCount();
  }
  changed_.notify_all();
  if (is_idle && thread_.joinable()) {
    thread_.join();
  }
}

void WaitSampler::Run() {
  // umbra owns this thread, so it sets the state every thread runs with.
  thread::ConfigureThread("wait sampler");
  const auto self = static_cast<std::uint64_t>(gettid());
  for (Pace pace = PaceNow(); pace.interval.has_value(); pace = PaceNow()) {
    const std::chrono::steady_clock::time_point start =
        std::chrono::steady_clock::now();
    const WaitingThreads waiting = TakeSample(process_directory_, self);
    SleepUntil(start + *pace.interval, pace.changes);
    // A span that opens or closes ends the sleep early. The sample then
    // stands for the time slept alone, so no time counts twice.
    Count(waiting,
          std::chrono::duration_cast<std::chrono::microseconds>(
              std::min<std::chrono::steady_clock::duration>(
                  std::chrono::steady_clock::now() - start, *pace.interval)));
  }
}

WaitSampler::Pace WaitSampler::PaceNow() const {
  const std::scoped_lock lock(mutex_);
  return {
      .interval = SamplingInterval(phases_, renders_),
      .changes = changes_,
  };
}

void WaitSampler::Count(const WaitingThreads& waiting,
                        std::chrono::microseconds time) {
  const std::scoped_lock lock(mutex_);
  if (!waits_.has_value()) {
    return;
  }
  if (waiting.disk > WaitingThreadCount()) {
    waits_->disk += time;
  }
  if (waiting.network > WaitingThreadCount()) {
    waits_->network += time;
  }
}

void WaitSampler::SleepUntil(std::chrono::steady_clock::time_point wake,
                             PaceChangeCount changes) {
  const std::scoped_lock lock(mutex_);
  while (changes_ == changes) {
    if (changed_.wait_until(mutex_, wake) == std::cv_status::timeout) {
      return;
    }
  }
}

WaitSampler& ProcessWaitSampler() {
  static WaitSampler sampler("/proc/self");
  return sampler;
}

}  // namespace umbra::base::machine
