// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The entry point of every benchmark executable (umbra_add_benchmark). It
// runs the Google Benchmark cases linked into the executable. The main
// thread has the floating-point state that umbra renders with, so a
// benchmark times the arithmetic that a render does.
// include/umbra/base/thread/floating_point.h owns subnormal flushing.
//
// A number means something only beside what produced it. Each run thus
// records its context: the header of its console output, and the "context"
// object of its JSON. Google Benchmark records the date, the host, the CPUs'
// count and frequency, the caches and the load. umbra adds these:
//
//   umbra_version     umbra's version, "MAJOR.MINOR.PATCH";
//   umbra_commit      the commit built, "-dirty" when it had changes;
//   umbra_build_type  the CMake build type: numbers count only from Release;
//   umbra_arch        the architecture the build targets;
//   integrator        the integrator the devices render with: a series
//                     timed with one is not compared with another;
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
// The file reads each entry from the build, or from procfs and sysfs. It
// never initializes CUDA, which would leave CUDA's threads in a CPU
// benchmark. An entry that cannot be read is "unknown".
//
// The executable also counts the allocations of a case. Google Benchmark
// runs each case once more after timing it. That run lies between the
// Start and Stop of the registered MemoryManager. Google Benchmark reports
// what the run allocated per iteration ("allocs_per_iter",
// "max_bytes_used"). An allocation inside a timed loop is one that the
// render's hot path may make. ADR 0003 forbids it
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The count covers every thread and every caller of the C allocator,
// libraries included. This executable defines malloc and its kin. The
// dynamic linker binds every library's calls to these definitions. Each
// forwards to glibc's allocator, under the names glibc exports for that
// purpose (__libc_malloc, ...). Each counts while a count runs. Sizes are
// the usable sizes of the blocks, from malloc_usable_size. The frees read
// the same sizes, so the bytes freed match the bytes allocated. A case
// counts the allocations of one piece of its work with
// bench::AllocationCount (benchmarks/micro.h). This file defines
// AllocationCount over the same counts.
//
// The flags default to the micro defaults:
// - a warm-up of 0.5 s before each case is timed;
// - 5 repetitions;
// - the repetitions of every case interleaved in a random order.
//
// The random order spreads a drift of the machine, such as its clock or
// its temperature, over every case. Without it, the drift lands on the
// last case. A flag given on the command line overrides its default, so
// `forge bench` sets the flags per suite.
//
// `--umbra_context` runs no case. It writes the context alone to stdout, as
// the JSON of a run with no case. The macro tier of `forge bench` runs
// none of these cases. `forge bench` reads this context to file a macro run
// under the same machine.
//
// main runs these steps:
// 1. Configure the floating-point state of the thread.
// 2. Put the default flags before the command line's.
// 3. Add umbra's context. With --umbra_context, write it and stop.
// 4. Register the allocation counter and run the cases that the filter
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
#include "umbra/base/core/build.h"
#include "umbra/base/core/build_info.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/version.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/thread/thread_setup.h"

// glibc's allocator, under the names glibc exports for an allocator that
// replaces malloc and forwards to glibc's.
extern "C" {
void* __libc_malloc(std::size_t size) noexcept;
void* __libc_calloc(std::size_t count, std::size_t size) noexcept;
void* __libc_realloc(void* pointer, std::size_t size) noexcept;
void* __libc_memalign(std::size_t alignment, std::size_t size) noexcept;
void __libc_free(void* pointer) noexcept;
}

namespace {

// The integrator that the CPU devices render with
// (include/umbra/render/backend/integrator/path_throughput.h).
constexpr std::string_view kIntegrator = "path-tracer";

// The flags a run starts from, before the command line's.
constexpr std::string_view kDefaultFlags[] = {
    "--benchmark_min_warmup_time=0.5",
    "--benchmark_repetitions=5",
    "--benchmark_enable_random_interleaving=true",
};

// The flag that writes the context and runs no case.
constexpr std::string_view kContextFlag = "--umbra_context";

// What the allocator counted since the last Start, on every thread. The
// counts are constant-initialized, since the allocator runs before any
// static constructor.
struct AllocationCounts {
  // Whether a count runs: the allocator counts nothing outside one.
  std::atomic<bool> counting{false};
  // The blocks allocated. A realloc that moves or grows a block counts.
  std::atomic<std::int64_t> allocations{0};
  // The usable bytes of those blocks.
  std::atomic<std::int64_t> allocated_bytes{0};
  // The usable bytes allocated minus those freed. It is negative when the
  // count frees more bytes allocated before it than it allocates.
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

// The MemoryManager that Google Benchmark starts and stops around the run
// that counts a case's allocations.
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

// The word that sysfs brackets in a list of choices, such as
// "always [madvise] never": the choice in force. It is empty when no word
// is bracketed.
std::string Bracketed(std::string_view choices) {
  const std::size_t open = choices.find('[');
  const std::size_t close = choices.find(']', open);
  if (open == std::string_view::npos || close == std::string_view::npos) {
    return {};
  }
  return std::string(choices.substr(open + 1, close - open - 1));
}

// The models of the NVIDIA GPUs, in PCI order, joined by ", ". Each model
// comes from the "Model:" line of the GPU's information, under
// /proc/driver/nvidia/gpus/. The result is "none" without the driver.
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

// `field` of /proc/self/mountinfo, with its octal escapes decoded, such as
// "\040" for a space.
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

// The type of the file system that holds `directory`, which it makes if
// missing. The type is that of the mount whose mount point is the longest
// prefix of `directory`. The mounts come from /proc/self/mountinfo. The
// result is empty when no type can be read. Each line of mountinfo reads:
//
//   <id> <parent> <device> <root> <mount point> <options> [<optional>...]
//   - <type> <source> <options>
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

// Adds umbra's context to every run's output (the file's description lists
// it).
void AddUmbraContext() {
  const umbra::base::core::BuildInfo build = umbra::base::core::GetBuildInfo();
  const umbra::base::core::Build this_build = umbra::base::core::ThisBuild();
  benchmark::AddCustomContext("umbra_version", this_build.version);
  benchmark::AddCustomContext("umbra_commit", this_build.commit);
  benchmark::AddCustomContext("umbra_build_type",
                              std::string(build.build_type));
  benchmark::AddCustomContext("umbra_arch", std::string(build.arch));
  benchmark::AddCustomContext("integrator", std::string(kIntegrator));

  const auto nodes = umbra::base::machine::ReadCpuNodes();
  std::string model;
  umbra::base::machine::CoreCount cores;
  if (nodes.has_value() && !nodes->empty()) {
    model = nodes->front().model;
    for (const umbra::base::machine::CpuNode& node : *nodes) {
      cores += node.cores;
    }
  }
  benchmark::AddCustomContext("cpu_model", OrUnknown(model));
  benchmark::AddCustomContext("cpu_cores", std::to_string(cores.Value()));
  benchmark::AddCustomContext(
      "cpu_isa", std::string(umbra::base::machine::CpuVectorIsa()));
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

// The C allocator's entry points. Every library of the process calls them
// through these definitions (the file's description tells why). Each
// forwards to glibc's allocator and counts. Each is exported, past the
// build's hidden visibility, so the dynamic linker binds the libraries'
// calls here.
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
  // A realloc counts as a free of the old block and an allocation of the
  // new one. The two are the same block when it grows in place.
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
  // posix_memalign's own checks: the alignment is a power of two, and a
  // multiple of the size of a pointer.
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
  // This runs before any case. With unflushed subnormals, a case would
  // time microcode assists that a render never pays.
  umbra::base::thread::ConfigureThread();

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
