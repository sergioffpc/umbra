// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Entry point of every benchmark executable (see umbra_add_benchmark): runs
// the Google Benchmark cases linked into it, on a main thread whose
// floating-point state is the one umbra renders with, so that a benchmark
// times the arithmetic a render does. Subnormal flushing: see
// include/umbra/core/floating_point.h.
//
// A number means something only beside what produced it, so the context of
// every run, the header of its console output and the "context" object of
// its JSON, records, beside Google Benchmark's own (the date, the host, the
// CPUs' count and frequency, the caches, the load):
//
//   umbra_version     umbra's version, "MAJOR.MINOR.PATCH";
//   umbra_commit      the commit built, "-dirty" when it had changes;
//   umbra_build_type  the CMake build type: numbers count only from Release;
//   umbra_arch        the architecture the build targets;
//   integrator        the integrator the devices render with: a series
//                     timed with one is never compared with another;
//   cpu_model         the CPU's model name;
//   cpu_cores         the physical cores of every NUMA node;
//   cpu_isa           the widest vector ISA the CPU runs;
//   numa_nodes        the NUMA nodes with CPUs, one CPU device each;
//   cpu_governor      the frequency governor of CPU 0: "performance"
//                     holds the clock high, the others let it drop between
//                     repetitions;
//   thp               the transparent huge page mode ("always",
//                     "madvise" or "never"): huge pages cut the TLB misses
//                     of a large BVH or film;
//   gpu, gpu_driver   the NVIDIA GPUs' models and the kernel driver's
//                     version, "none" without them;
//   tmp_filesystem    the type of the file system of build/bench/tmp, where
//                     the cases that write files write them ("ext4",
//                     "tmpfs", "overlay"): a write that ends in fsync is
//                     timed as much on the disk as on the CPU.
//
// Each is read from the build or from procfs and sysfs, never by
// initializing CUDA, which would leave its threads in a CPU benchmark;
// "unknown" when it cannot be read.
//
// It also counts the allocations of a case. Google Benchmark runs each
// case once more after timing it, between the Start and Stop of the
// registered MemoryManager, and reports what that run allocated per
// iteration ("allocs_per_iter", "max_bytes_used"): an allocation inside a
// timed loop is one the render's hot path may make, which ADR 0003 forbids
// (docs/adr/0003-no-allocations-on-the-hot-path.md). The count covers every
// thread and every caller of the C allocator, the libraries' included,
// since this executable defines malloc and its kin, which the dynamic
// linker binds every library's calls to; each forwards to glibc's
// allocator under the names glibc exports for that purpose
// (__libc_malloc, ...), and counts while a count runs. Sizes are the
// usable sizes of the blocks, malloc_usable_size, which the frees can read
// too, so that the bytes freed match the bytes allocated. A case counts the
// allocations of one piece of its work with bench::AllocationCount
// (benchmarks/micro.h), which this file defines over the same counts.
//
// The flags default to the micro defaults: a warm-up of 0.5 s before each
// case is timed, 5 repetitions, and the repetitions of every case
// interleaved in a random order, so that a drift of the machine (its
// clock, its temperature) spreads over every case rather than landing on
// the last. A flag given on the command line overrides its default, so
// that `forge bench` sets them per suite.
//
// `--umbra_context` runs no case: it writes the context alone to stdout,
// as the JSON of a run with no case, so that `forge bench` files a run of
// the macro tier, which runs none of these cases, under the same machine.
//
// How:
//
// 1. Configure the floating-point state of the thread.
// 2. Put the default flags before the command line's.
// 3. Add umbra's context; with --umbra_context, write it and stop.
// 4. Register the allocation counter and run the cases the filter
//    selects.

#include <benchmark/benchmark.h>
#include <malloc.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "micro.h"
#include "umbra/core/build_info.h"
#include "umbra/core/cpu_topology.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"
#include "umbra/core/version.h"

// glibc's allocator, under the names it exports for an allocator that
// replaces malloc and forwards to it.
extern "C" {
void* __libc_malloc(std::size_t size) noexcept;
void* __libc_calloc(std::size_t count, std::size_t size) noexcept;
void* __libc_realloc(void* pointer, std::size_t size) noexcept;
void* __libc_memalign(std::size_t alignment, std::size_t size) noexcept;
void __libc_free(void* pointer) noexcept;
}

namespace {

// The integrator the CPU devices render with; see
// include/umbra/integrator/path_throughput.h.
constexpr std::string_view kIntegrator = "path-tracer";

// The flags a run starts from, before the command line's.
constexpr std::string_view kDefaultFlags[] = {
    "--benchmark_min_warmup_time=0.5",
    "--benchmark_repetitions=5",
    "--benchmark_enable_random_interleaving=true",
};

// The flag that writes the context and runs no case.
constexpr std::string_view kContextFlag = "--umbra_context";

// What the allocator counted since the last Start, on every thread.
// Constant-initialized, since the allocator runs before any static
// constructor.
struct AllocationCounts {
  // Whether a count runs: the allocator counts nothing outside one.
  std::atomic<bool> counting{false};
  // The blocks allocated, a realloc that moves or grows one included.
  std::atomic<std::int64_t> allocations{0};
  // The usable bytes of those blocks.
  std::atomic<std::int64_t> allocated_bytes{0};
  // The usable bytes allocated minus those freed: negative when the count
  // frees more blocks allocated before it than it allocates.
  std::atomic<std::int64_t> live_bytes{0};
  // The most live_bytes reached.
  std::atomic<std::int64_t> peak_bytes{0};
};

constinit AllocationCounts counts;

// Counts the allocation of `block`, null when it failed.
void CountAllocation(void* block) {
  if (block == nullptr || !counts.counting.load(std::memory_order_relaxed)) {
    return;
  }
  const auto bytes = static_cast<std::int64_t>(malloc_usable_size(block));
  counts.allocations.fetch_add(1, std::memory_order_relaxed);
  counts.allocated_bytes.fetch_add(bytes, std::memory_order_relaxed);
  const std::int64_t live =
      counts.live_bytes.fetch_add(bytes, std::memory_order_relaxed) + bytes;
  std::int64_t peak = counts.peak_bytes.load(std::memory_order_relaxed);
  while (live > peak && !counts.peak_bytes.compare_exchange_weak(
                            peak, live, std::memory_order_relaxed)) {
  }
}

// Counts the free of `block`, null for none.
void CountFree(void* block) {
  if (block == nullptr || !counts.counting.load(std::memory_order_relaxed)) {
    return;
  }
  counts.live_bytes.fetch_sub(
      static_cast<std::int64_t>(malloc_usable_size(block)),
      std::memory_order_relaxed);
}

// The MemoryManager Google Benchmark starts and stops around the run that
// counts a case's allocations.
class AllocationCounter final : public benchmark::MemoryManager {
 public:
  void Start() override {
    counts.allocations.store(0, std::memory_order_relaxed);
    counts.allocated_bytes.store(0, std::memory_order_relaxed);
    counts.live_bytes.store(0, std::memory_order_relaxed);
    counts.peak_bytes.store(0, std::memory_order_relaxed);
    counts.counting.store(true, std::memory_order_seq_cst);
  }

  void Stop(Result& result) override {
    counts.counting.store(false, std::memory_order_seq_cst);
    result.num_allocs = counts.allocations.load(std::memory_order_relaxed);
    result.total_allocated_bytes =
        counts.allocated_bytes.load(std::memory_order_relaxed);
    result.net_heap_growth = counts.live_bytes.load(std::memory_order_relaxed);
    result.max_bytes_used = counts.peak_bytes.load(std::memory_order_relaxed);
  }
};

// The first line of the file at `path`, empty when it cannot be read.
std::string FirstLine(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::string line;
  std::getline(file, line);
  return line;
}

// `text`, or "unknown" when empty.
std::string OrUnknown(std::string text) {
  return text.empty() ? std::string("unknown") : text;
}

// The word sysfs brackets in a list of choices ("always [madvise] never"),
// the one in force; empty when none is.
std::string Bracketed(std::string_view choices) {
  const std::size_t open = choices.find('[');
  const std::size_t close = choices.find(']', open);
  if (open == std::string_view::npos || close == std::string_view::npos) {
    return {};
  }
  return std::string(choices.substr(open + 1, close - open - 1));
}

// The models of the NVIDIA GPUs, in PCI order, joined by ", ", from the
// "Model:" line of each GPU's information under /proc/driver/nvidia/gpus/;
// "none" without the driver.
std::string GpuModels() {
  std::error_code error;
  std::vector<std::filesystem::path> gpus;
  for (const auto& entry :
       std::filesystem::directory_iterator("/proc/driver/nvidia/gpus", error)) {
    gpus.push_back(entry.path());
  }
  if (gpus.empty()) {
    return "none";
  }
  std::ranges::sort(gpus);
  std::string models;
  for (const std::filesystem::path& gpu : gpus) {
    std::ifstream information(gpu / "information");
    constexpr std::string_view kModel = "Model:";
    std::string line;
    while (std::getline(information, line)) {
      if (line.starts_with(kModel)) {
        const std::string_view value = std::string_view(line).substr(std::min(
            line.find_first_not_of(" \t", kModel.size()), line.size()));
        models += models.empty() ? "" : ", ";
        models += value;
        break;
      }
    }
  }
  return OrUnknown(models);
}

// `field` of /proc/self/mountinfo, its octal escapes ("\040" for a
// space) decoded.
std::string Unescaped(std::string_view field) {
  std::string text;
  for (std::size_t index = 0; index < field.size(); ++index) {
    constexpr std::size_t kEscape = 4;
    if (field[index] == '\\' && index + kEscape <= field.size()) {
      constexpr int kOctal = 8;
      int code = 0;
      for (std::size_t digit = 1; digit < kEscape; ++digit) {
        code = code * kOctal + (field[index + digit] - '0');
      }
      text += static_cast<char>(code);
      index += kEscape - 1;
    } else {
      text += field[index];
    }
  }
  return text;
}

// The type of the file system that holds `directory`, made if missing:
// that of the mount of /proc/self/mountinfo whose mount point is its
// longest prefix. Each line of mountinfo is "<id> <parent> <device>
// <root> <mount point> <options> [<optional>...] - <type> <source>
// <options>"; empty when none can be read.
std::string FileSystemOf(const std::filesystem::path& directory) {
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  const std::filesystem::path path =
      std::filesystem::weakly_canonical(directory, error);
  if (error) {
    return {};
  }
  std::ifstream mounts("/proc/self/mountinfo");
  std::string line;
  std::string type;
  std::size_t longest = 0;
  while (std::getline(mounts, line)) {
    std::istringstream fields(line);
    std::string id;
    std::string parent;
    std::string device;
    std::string root;
    std::string escaped;
    fields >> id >> parent >> device >> root >> escaped;
    const std::filesystem::path point(Unescaped(escaped));
    const bool holds =
        std::mismatch(point.begin(), point.end(), path.begin(), path.end())
            .first == point.end();
    if (!holds || point.native().size() < longest) {
      continue;
    }
    const std::size_t separator = line.find(" - ");
    if (separator == std::string::npos) {
      continue;
    }
    std::istringstream rest(line.substr(separator + 3));
    rest >> type;
    longest = point.native().size();
  }
  return type;
}

// Adds umbra's context to every run's output (see the file's description).
void AddUmbraContext() {
  const umbra::core::BuildInfo build = umbra::core::GetBuildInfo();
  benchmark::AddCustomContext("umbra_version",
                              std::string(umbra::core::Version()));
  benchmark::AddCustomContext("umbra_commit", std::string(build.commit));
  benchmark::AddCustomContext("umbra_build_type",
                              std::string(build.build_type));
  benchmark::AddCustomContext("umbra_arch", std::string(build.arch));
  benchmark::AddCustomContext("integrator", std::string(kIntegrator));

  const auto nodes = umbra::core::ReadCpuNodes();
  std::string model;
  int cores = 0;
  if (nodes.has_value() && !nodes->empty()) {
    model = nodes->front().model;
    for (const umbra::core::CpuNode& node : *nodes) {
      cores += node.cores;
    }
  }
  benchmark::AddCustomContext("cpu_model", OrUnknown(model));
  benchmark::AddCustomContext("cpu_cores", std::to_string(cores));
  benchmark::AddCustomContext("cpu_isa",
                              std::string(umbra::core::CpuVectorIsa()));
  benchmark::AddCustomContext(
      "numa_nodes", std::to_string(nodes.has_value() ? nodes->size() : 0));
  benchmark::AddCustomContext(
      "cpu_governor",
      OrUnknown(
          FirstLine("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor")));
  benchmark::AddCustomContext(
      "thp", OrUnknown(Bracketed(
                 FirstLine("/sys/kernel/mm/transparent_hugepage/enabled"))));

  const std::string gpus = GpuModels();
  benchmark::AddCustomContext("gpu", gpus);
  benchmark::AddCustomContext(
      "gpu_driver", gpus == "none"
                        ? std::string("none")
                        : OrUnknown(FirstLine("/sys/module/nvidia/version")));
  benchmark::AddCustomContext("tmp_filesystem",
                              OrUnknown(FileSystemOf(UMBRA_BENCH_TMP_DIR)));
}

}  // namespace

namespace umbra::bench {

AllocationCount::AllocationCount()
    : start_(counts.allocations.load(std::memory_order_relaxed)),
      started_(!counts.counting.exchange(true, std::memory_order_seq_cst)) {}

AllocationCount::~AllocationCount() {
  if (started_) {
    counts.counting.store(false, std::memory_order_seq_cst);
  }
}

std::int64_t AllocationCount::allocations() const {
  return counts.allocations.load(std::memory_order_relaxed) - start_;
}

}  // namespace umbra::bench

// The C allocator's entry points, which every library of the process calls
// through this executable's definitions (see the file's description). Each
// forwards to glibc's and counts. Exported, past the build's hidden
// visibility, so that the dynamic linker binds the libraries' calls here.
extern "C" {

[[gnu::visibility("default")]] void* malloc(std::size_t size) noexcept {
  void* block = __libc_malloc(size);
  CountAllocation(block);
  return block;
}

[[gnu::visibility("default")]] void* calloc(std::size_t count,
                                            std::size_t size) noexcept {
  void* block = __libc_calloc(count, size);
  CountAllocation(block);
  return block;
}

[[gnu::visibility("default")]] void* realloc(void* pointer,
                                             std::size_t size) noexcept {
  // Counted as a free of the old block and an allocation of the new one,
  // the same block when it grows in place.
  CountFree(pointer);
  void* block = __libc_realloc(pointer, size);
  CountAllocation(block);
  return block;
}

[[gnu::visibility("default")]] void free(void* pointer) noexcept {
  CountFree(pointer);
  __libc_free(pointer);
}

[[gnu::visibility("default")]] void* memalign(std::size_t alignment,
                                              std::size_t size) noexcept {
  void* block = __libc_memalign(alignment, size);
  CountAllocation(block);
  return block;
}

[[gnu::visibility("default")]] void* aligned_alloc(std::size_t alignment,
                                                   std::size_t size) noexcept {
  return memalign(alignment, size);
}

[[gnu::visibility("default")]] int posix_memalign(void** pointer,
                                                  std::size_t alignment,
                                                  std::size_t size) noexcept {
  // posix_memalign's own checks: a power of two, and a multiple of the
  // size of a pointer.
  if (alignment % sizeof(void*) != 0 || !std::has_single_bit(alignment)) {
    return EINVAL;
  }
  void* block = memalign(alignment, size);
  if (block == nullptr) {
    return ENOMEM;
  }
  *pointer = block;
  return 0;
}

}  // extern "C"

int main(int argc, char** argv) {
  // Before any case runs: with subnormals not flushed, a case would time
  // microcode assists a render never pays.
  umbra::core::ConfigureThread();

  // SAFETY: the C runtime passes argc arguments in argv.
  UMBRA_UNSAFE_BUFFER_BEGIN
  const std::span<char*> given(argv, static_cast<std::size_t>(argc));
  UMBRA_UNSAFE_BUFFER_END
  std::vector<std::string> defaults(std::begin(kDefaultFlags),
                                    std::end(kDefaultFlags));
  std::vector<char*> args;
  args.push_back(given.front());
  for (std::string& flag : defaults) {
    args.push_back(flag.data());
  }
  bool context_only = false;
  for (char* arg : given.subspan(1)) {
    if (std::string_view(arg) == kContextFlag) {
      context_only = true;
    } else {
      args.push_back(arg);
    }
  }
  int count = static_cast<int>(args.size());
  // argv's terminating null, past the count.
  args.push_back(nullptr);

  benchmark::Initialize(&count, args.data());
  if (benchmark::ReportUnrecognizedArguments(count, args.data())) {
    return 1;
  }
  AddUmbraContext();
  if (context_only) {
    benchmark::JSONReporter reporter;
    reporter.SetOutputStream(&std::cout);
    reporter.SetErrorStream(&std::cerr);
    reporter.ReportContext(benchmark::BenchmarkReporter::Context());
    reporter.Finalize();
    benchmark::Shutdown();
    return 0;
  }
  AllocationCounter allocations;
  benchmark::RegisterMemoryManager(&allocations);
  benchmark::RunSpecifiedBenchmarks();
  benchmark::RegisterMemoryManager(nullptr);
  benchmark::Shutdown();
  return 0;
}
