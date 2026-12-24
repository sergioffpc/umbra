// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the wait sampler (include/umbra/base/machine/wait_sampler.h). Most
// tests give the sampler a directory of their own in place of /proc/self,
// with the files of a process whose threads never move. A sample of it
// always catches the same threads, so the tests depend neither on a FUSE
// mount nor on the machine's load. The tests check that:
// - a thread asleep in a file system call on virtiofs counts toward the
//   disk, one on a FUSE network mount toward the network, and a thread on a
//   local disk or an unknown FUSE, running, or asleep in futex toward
//   neither;
// - each sample counts one interval: 10 ms under a phase's span, 100 ms
//   under a render's, and 10 ms under both;
// - the sampler never counts more than the time that passed, even while
//   spans open and close, and counts nothing once its last span closes;
// - without a readable system call the sampler has no source, and with one
//   and no wait it reads 0;
// - on the machine's own /proc, a thread blocked in a read of a pipe shows
//   as asleep in that read, and the sampler's thread runs only while a span
//   is open.

#include "umbra/base/machine/wait_sampler.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

namespace umbra::base::machine {
namespace {

using std::chrono::microseconds;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

// How long a test waits for the sampler before it fails. The sampler needs
// milliseconds, and a loaded machine may delay its thread.
constexpr std::chrono::seconds kPatience{20};

// The mounts of the process the tests make up: a local disk, a virtiofs
// mount, a FUSE network mount and a FUSE mount of an unknown type.
constexpr std::string_view kMountInfo =
    "618 483 0:55 / / rw,relatime - overlay overlay rw,lowerdir=/a\n"
    "458 618 8:1 / /data rw,relatime shared:1 - ext4 /dev/sda1 rw\n"
    "457 618 0:40 /src /workspaces/umbra rw,relatime - virtiofs a2a0 rw\n"
    "463 618 0:73 / /mnt/remote rw - fuse.sshfs user@host:/scenes rw\n"
    "464 618 0:74 / /mnt/odd rw - fuse.unknown odd rw\n";

// The numbers of pread64 and futex on the architecture of this build.
#ifdef __aarch64__
constexpr std::uint64_t kPread64 = 67;
constexpr std::uint64_t kFutex = 98;
#else
constexpr std::uint64_t kPread64 = 17;
constexpr std::uint64_t kFutex = 202;
#endif

// A thread of the made-up process, as its files show it.
struct FakeThread {
  // The thread's ID.
  std::uint64_t tid = 0;
  // The thread's state in its stat: `S`, `D` or `R`.
  char state = 'S';
  // The number of the system call in its syscall.
  std::uint64_t syscall = kPread64;
  // The call's first argument: a file descriptor of the process.
  int descriptor = 0;
};

// A directory with the files of a process, as /proc/<pid> holds them. The
// sampler reads it in place of /proc/self. The object removes the
// directory when destroyed.
class FakeProcess {
 public:
  // Creates the directory, with the mounts of kMountInfo and no thread.
  FakeProcess() {
    static std::atomic<int> count = 0;
    path_ = std::filesystem::path(::testing::TempDir()) /
            std::format("umbra_wait_sampler_{}_{}", ::getpid(), count++);
    std::error_code error;
    std::filesystem::remove_all(path_, error);
    std::filesystem::create_directories(path_ / "task", error);
    std::filesystem::create_directories(path_ / "fd", error);
    EXPECT_EQ(error, std::error_code()) << path_ << ": " << error.message();
    std::ofstream(path_ / "mountinfo") << kMountInfo;
  }
  FakeProcess(const FakeProcess&) = delete;
  FakeProcess& operator=(const FakeProcess&) = delete;
  FakeProcess(FakeProcess&&) = delete;
  FakeProcess& operator=(FakeProcess&&) = delete;
  // Removes the directory, with all it holds.
  ~FakeProcess() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }

  // Makes file descriptor `descriptor` a link to `file`, as /proc/self/fd
  // links an open file to its path.
  void Open(int descriptor, std::string_view file) const {
    std::error_code error;
    std::filesystem::create_symlink(
        file, path_ / "fd" / std::to_string(descriptor), error);
    EXPECT_EQ(error, std::error_code()) << error.message();
  }

  // Adds `thread`, with its stat and its syscall.
  void Add(const FakeThread& thread) const {
    const std::filesystem::path directory = AddWithoutSyscall(thread);
    std::ofstream(directory / "syscall")
        << std::format("{} {:#x} 0x7f00 0x1000 0x0 0x0 0x0 0x7ffc 0x7f3a\n",
                       thread.syscall, thread.descriptor);
  }

  // Adds `thread` with its stat alone, as a kernel that hides the system
  // calls shows it. Returns the thread's directory.
  [[nodiscard]] std::filesystem::path AddWithoutSyscall(
      const FakeThread& thread) const {
    const std::filesystem::path directory =
        path_ / "task" / std::to_string(thread.tid);
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    EXPECT_EQ(error, std::error_code()) << error.message();
    std::ofstream(directory / "stat")
        << std::format("{} (tbb-worker-3) {} 1 1 1 0 -1 4194368 3 0 0 0\n",
                       thread.tid, thread.state);
    return directory;
  }

  // The directory, as the sampler takes it.
  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  // The directory's absolute path, under GoogleTest's temporary directory.
  std::filesystem::path path_;
};

// The file descriptors of the made-up process, by the mount of their file.
constexpr int kOnVirtiofs = 7;
constexpr int kOnSshfs = 8;
constexpr int kOnLocalDisk = 9;
constexpr int kOnUnknownFuse = 10;

// Opens a file of each mount of kMountInfo in `process`.
void OpenAFileOfEachMount(const FakeProcess& process) {
  process.Open(kOnVirtiofs, "/workspaces/umbra/scene.usda");
  process.Open(kOnSshfs, "/mnt/remote/texture.tx");
  process.Open(kOnLocalDisk, "/data/beauty.exr");
  process.Open(kOnUnknownFuse, "/mnt/odd/scene.usda");
}

// Waits until `sampler` has caught `enough` on the disk or on the network,
// and returns what it has caught. Fails after kPatience.
SampledWaits AwaitCaught(const WaitSampler& sampler, microseconds enough) {
  const steady_clock::time_point deadline = steady_clock::now() + kPatience;
  while (steady_clock::now() < deadline) {
    const SampledWaits waits = sampler.Read().value_or(SampledWaits());
    if (waits.disk >= enough || waits.network >= enough) {
      return waits;
    }
    std::this_thread::sleep_for(milliseconds(1));
  }
  ADD_FAILURE() << "the sampler caught no wait of " << enough.count() << " µs";
  return sampler.Read().value_or(SampledWaits());
}

// The shortest interval among the open spans holds. The cases have no span,
// one of each kind, and both kinds at once.
TEST(SamplingInterval, IsTheShortestOfTheOpenSpans) {
  EXPECT_EQ(SamplingInterval(SpanCount(0), SpanCount(0)), std::nullopt);
  EXPECT_EQ(SamplingInterval(SpanCount(1), SpanCount(0)), milliseconds(10));
  EXPECT_EQ(SamplingInterval(SpanCount(0), SpanCount(1)), milliseconds(100));
  EXPECT_EQ(SamplingInterval(SpanCount(2), SpanCount(3)), milliseconds(10));
}

// A thread asleep in a read of a file on virtiofs counts toward the disk, and
// not toward the network. The case has that one thread.
TEST(WaitSampler, CountsAThreadAsleepInAReadOnVirtiofsTowardTheDisk) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  process.Add({.tid = 101, .descriptor = kOnVirtiofs});
  WaitSampler sampler(process.path());
  const WaitSampler::Span span(sampler, SamplingPace::kPhase);
  const SampledWaits waits = AwaitCaught(sampler, milliseconds(30));
  EXPECT_GE(waits.disk, milliseconds(30));
  EXPECT_EQ(waits.network, microseconds(0));
}

// A thread in uninterruptible sleep waits as one in interruptible sleep.
TEST(WaitSampler, CountsAThreadAsleepOnAFuseNetworkMountTowardTheNetwork) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  process.Add({.tid = 101, .state = 'D', .descriptor = kOnSshfs});
  WaitSampler sampler(process.path());
  const WaitSampler::Span span(sampler, SamplingPace::kPhase);
  const SampledWaits waits = AwaitCaught(sampler, milliseconds(30));
  EXPECT_EQ(waits.disk, microseconds(0));
  EXPECT_GE(waits.network, milliseconds(30));
}

// Four threads are no wait on the disk. One reads a local disk, and one
// an unknown FUSE. One runs in a read on virtiofs. One sleeps in futex, on
// an address that reads as the virtiofs descriptor. A fifth thread waits
// on the network. Once the sampler has caught it, the sampler has looked
// at the other four too.
TEST(WaitSampler, CountsNoOtherThreadTowardTheDisk) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  process.Add({.tid = 101, .descriptor = kOnLocalDisk});
  process.Add({.tid = 102, .descriptor = kOnUnknownFuse});
  process.Add({.tid = 103, .state = 'R', .descriptor = kOnVirtiofs});
  process.Add({.tid = 104, .syscall = kFutex, .descriptor = kOnVirtiofs});
  process.Add({.tid = 105, .descriptor = kOnSshfs});
  WaitSampler sampler(process.path());
  const WaitSampler::Span span(sampler, SamplingPace::kPhase);
  const SampledWaits waits = AwaitCaught(sampler, milliseconds(30));
  EXPECT_EQ(waits.disk, microseconds(0));
  EXPECT_GE(waits.network, milliseconds(30));
}

// The time is a wall time: two threads that wait on the disk at once count
// one interval per sample, as one does. So the disk's time stays the
// network's, which one thread waits on.
TEST(WaitSampler, CountsOneIntervalHoweverManyThreadsWait) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  process.Add({.tid = 101, .descriptor = kOnVirtiofs});
  process.Add({.tid = 102, .descriptor = kOnVirtiofs});
  process.Add({.tid = 103, .descriptor = kOnSshfs});
  WaitSampler sampler(process.path());
  {
    const WaitSampler::Span span(sampler, SamplingPace::kPhase);
    AwaitCaught(sampler, milliseconds(30));
  }
  const SampledWaits waits = sampler.Read().value_or(SampledWaits());
  EXPECT_EQ(waits.disk, waits.network);
}

// Under a phase's span, the sampler counts 10 ms per sample. While the span
// is open, its time is a whole number of them. The time never passes the
// time since the span opened. A sampler that counted 100 ms per sample, or
// sampled faster than its pace, would pass it.
TEST(WaitSampler, SamplesEveryTenMillisecondsInAMeteredPhase) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  process.Add({.tid = 101, .descriptor = kOnVirtiofs});
  WaitSampler sampler(process.path());
  const steady_clock::time_point start = steady_clock::now();
  const WaitSampler::Span span(sampler, SamplingPace::kPhase);
  const SampledWaits waits = AwaitCaught(sampler, milliseconds(50));
  const steady_clock::duration passed = steady_clock::now() - start;
  EXPECT_EQ(waits.disk % milliseconds(10), microseconds(0));
  EXPECT_LE(waits.disk, passed);
}

// Under a render's span, the sampler counts 100 ms per sample, and takes its
// samples 100 ms apart or more. So three samples take 300 ms or more. A
// sampler that sampled every 10 ms would take them in 30 ms.
TEST(WaitSampler, SamplesEveryHundredMillisecondsDuringTheRender) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  process.Add({.tid = 101, .descriptor = kOnVirtiofs});
  WaitSampler sampler(process.path());
  const steady_clock::time_point start = steady_clock::now();
  const WaitSampler::Span span(sampler, SamplingPace::kRender);
  const SampledWaits waits = AwaitCaught(sampler, milliseconds(300));
  const steady_clock::duration passed = steady_clock::now() - start;
  EXPECT_EQ(waits.disk % milliseconds(100), microseconds(0));
  EXPECT_GE(passed, milliseconds(300));
  EXPECT_LE(waits.disk, passed);
}

// A phase's span opened during the render brings the pace to 10 ms at
// once. The sampler's time then grows in steps of 10 ms. Under the
// render's span alone, no step is under 100 ms. A read may miss a step, so
// the test looks for a step of a few whole 10 ms.
TEST(WaitSampler, SamplesAtThePhasesPaceWhileBothSpansAreOpen) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  process.Add({.tid = 101, .descriptor = kOnVirtiofs});
  WaitSampler sampler(process.path());
  const WaitSampler::Span render(sampler, SamplingPace::kRender);
  microseconds before = AwaitCaught(sampler, milliseconds(100)).disk;
  const WaitSampler::Span phase(sampler, SamplingPace::kPhase);
  const steady_clock::time_point deadline = steady_clock::now() + kPatience;
  bool stepped = false;
  while (!stepped && steady_clock::now() < deadline) {
    std::this_thread::sleep_for(milliseconds(1));
    const microseconds now = sampler.Read().value_or(SampledWaits()).disk;
    const microseconds step = now - before;
    stepped = step > microseconds(0) && step < milliseconds(100) &&
              step % milliseconds(10) == microseconds(0);
    before = now;
  }
  EXPECT_TRUE(stepped);
}

// A span that opens or closes brings the next sample forward. The sample
// before it then counts the time to that sample alone. So spans that open
// and close during a render count no time twice. The sampler's time stays
// within the time that passed. The case opens and closes 100 phases.
TEST(WaitSampler, CountsNoMoreThanTheTimeThatPassed) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  process.Add({.tid = 101, .descriptor = kOnVirtiofs});
  WaitSampler sampler(process.path());
  const steady_clock::time_point start = steady_clock::now();
  const WaitSampler::Span render(sampler, SamplingPace::kRender);
  for (int phases = 0; phases < 100; ++phases) {
    const WaitSampler::Span phase(sampler, SamplingPace::kPhase);
    std::this_thread::sleep_for(milliseconds(1));
  }
  const SampledWaits waits = sampler.Read().value_or(SampledWaits());
  const steady_clock::duration passed = steady_clock::now() - start;
  EXPECT_GT(waits.disk, microseconds(0));
  EXPECT_LE(waits.disk, passed);
}

// Once its last span closes, the sampler's thread is gone, so the time it
// caught stays as it is.
TEST(WaitSampler, CountsNothingOnceItsLastSpanCloses) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  process.Add({.tid = 101, .descriptor = kOnVirtiofs});
  WaitSampler sampler(process.path());
  {
    const WaitSampler::Span span(sampler, SamplingPace::kPhase);
    AwaitCaught(sampler, milliseconds(20));
  }
  const SampledWaits closed = sampler.Read().value_or(SampledWaits());
  std::this_thread::sleep_for(milliseconds(50));
  EXPECT_EQ(sampler.Read().value_or(SampledWaits()).disk, closed.disk);
}

// A sampler that samples again after its spans all closed goes on from the
// time it had caught.
TEST(WaitSampler, GoesOnFromItsTimeWhenASpanOpensAgain) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  process.Add({.tid = 101, .descriptor = kOnVirtiofs});
  WaitSampler sampler(process.path());
  {
    const WaitSampler::Span span(sampler, SamplingPace::kPhase);
    AwaitCaught(sampler, milliseconds(20));
  }
  const SampledWaits closed = sampler.Read().value_or(SampledWaits());
  const WaitSampler::Span span(sampler, SamplingPace::kPhase);
  const SampledWaits waits =
      AwaitCaught(sampler, closed.disk + milliseconds(20));
  EXPECT_GE(waits.disk, closed.disk + milliseconds(20));
}

// With a readable system call and no thread that waits, the sampler reads
// 0, not none.
TEST(WaitSampler, ReadsZeroWithASourceAndNoWait) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  process.Add({.tid = 101, .syscall = kFutex, .descriptor = kOnVirtiofs});
  WaitSampler sampler(process.path());
  const std::optional<SampledWaits> before = sampler.Read();
  ASSERT_TRUE(before.has_value());
  EXPECT_EQ(before->disk, microseconds(0));
  EXPECT_EQ(before->network, microseconds(0));
  {
    const WaitSampler::Span span(sampler, SamplingPace::kPhase);
    std::this_thread::sleep_for(milliseconds(30));
  }
  const std::optional<SampledWaits> after = sampler.Read();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->disk, microseconds(0));
  EXPECT_EQ(after->network, microseconds(0));
}

// A kernel that hides the threads' system calls leaves the sampler without
// a source. It then reads none, and a span changes nothing.
TEST(WaitSampler, ReadsNoneWithoutAReadableSystemCall) {
  const FakeProcess process;
  OpenAFileOfEachMount(process);
  EXPECT_FALSE(process.AddWithoutSyscall({.tid = 101}).empty());
  WaitSampler sampler(process.path());
  EXPECT_FALSE(sampler.Read().has_value());
  {
    const WaitSampler::Span span(sampler, SamplingPace::kPhase);
    std::this_thread::sleep_for(milliseconds(30));
  }
  EXPECT_FALSE(sampler.Read().has_value());
}

// The machine's own /proc shows a thread blocked in a read of an empty
// pipe as asleep in that read, on the pipe's descriptor. A pipe is no FUSE
// mount: the test checks the signal, which a FUSE wait shows the same way.
TEST(ReadWaitedDescriptor, ShowsAThreadBlockedInAReadOfAPipe) {
  std::array<int, 2> ends{};
  ASSERT_EQ(pipe(ends.data()), 0);
  std::atomic<std::uint64_t> tid = 0;
  std::thread reader([&] {
    tid.store(static_cast<std::uint64_t>(gettid()));
    char byte = 0;
    EXPECT_EQ(read(ends.at(0), &byte, 1), 1);
  });
  const steady_clock::time_point deadline = steady_clock::now() + kPatience;
  std::optional<int> descriptor;
  while (descriptor != ends.at(0) && steady_clock::now() < deadline) {
    std::this_thread::sleep_for(milliseconds(1));
    if (tid.load() != 0) {
      descriptor = ReadWaitedDescriptor("/proc/self", ThreadId{tid.load()});
    }
  }
  EXPECT_EQ(descriptor, ends.at(0));
  const char byte = 'x';
  EXPECT_EQ(write(ends.at(1), &byte, 1), 1);
  reader.join();
  close(ends.at(0));
  close(ends.at(1));
}

// A thread that runs, as the calling one does, waits on no descriptor.
TEST(ReadWaitedDescriptor, IsNoneForTheCallingThread) {
  EXPECT_EQ(ReadWaitedDescriptor(
                "/proc/self", ThreadId{static_cast<std::uint64_t>(gettid())}),
            std::nullopt);
}

// Returns how many threads of this process are named `name`, by their
// /proc/self/task/<tid>/comm.
std::size_t ThreadsNamed(std::string_view name) {
  std::size_t count = 0;
  std::error_code error;
  for (std::filesystem::directory_iterator entry("/proc/self/task", error), end;
       !error && entry != end; entry.increment(error)) {
    std::string comm;
    std::getline(std::ifstream(entry->path() / "comm"), comm);
    count += comm == name ? 1 : 0;
  }
  return count;
}

// Returns ThreadsNamed(`name`) once it is `wanted`, or after kPatience. /proc
// trails the threads both ways. A thread names itself as it starts. A joined
// thread stays listed until the kernel takes its task out of /proc.
std::size_t AwaitThreadsNamed(std::string_view name, std::size_t wanted) {
  const steady_clock::time_point deadline = steady_clock::now() + kPatience;
  std::size_t count = ThreadsNamed(name);
  while (count != wanted && steady_clock::now() < deadline) {
    std::this_thread::sleep_for(milliseconds(1));
    count = ThreadsNamed(name);
  }
  return count;
}

// The process's own sampler reads the machine's /proc, so it has a source.
// Its thread, named "wait sampler", runs while a span is open, and is gone
// once the span closes: the sampler stops with what it measures.
TEST(ProcessWaitSampler, RunsItsThreadOnlyWhileASpanIsOpen) {
  WaitSampler& sampler = ProcessWaitSampler();
  EXPECT_TRUE(sampler.Read().has_value());
  EXPECT_EQ(AwaitThreadsNamed("wait sampler", 0), 0U);
  {
    const WaitSampler::Span span(sampler, SamplingPace::kRender);
    EXPECT_EQ(AwaitThreadsNamed("wait sampler", 1), 1U);
  }
  EXPECT_EQ(AwaitThreadsNamed("wait sampler", 0), 0U);
}

}  // namespace
}  // namespace umbra::base::machine
