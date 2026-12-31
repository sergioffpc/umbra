// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads the NUMA nodes, cores and caches of the machine. What they are, and
// why a renderer works per node, is in
// include/umbra/base/machine/cpu_topology.h.
//
// Linux describes the hardware in small text files: sysfs, under /sys, holds
// one value per file, and procfs, under /proc, holds longer texts. This file
// reads them with no library. The vector instructions are the exception. On
// amd64 the processor itself says which it has, through its instruction
// CPUID. On arm64 they are always NEON.
//
// 1. Find the nodes with CPUs: each sys/devices/system/node/nodeN and its
//    cpulist. With no node, take one node 0 with every online CPU. A node
//    directory that cannot be read fails the read.
// 2. Read every CPU's model from proc/cpuinfo once, for all nodes. On
//    x86-64 it is the model name. On arm64 it is the core that the
//    implementer and part numbers stand for.
// 3. For each node, map every CPU (hardware thread) to its core. The core
//    is the triple (package, die, core_id) of the CPU's topology directory.
//    Keep one entry per core, with the caches of its first thread. The
//    caches come from the thread's cache/indexN directories.
// 4. Group the node's cores by the level, type and size of every cache.
//    Cores of different kinds (P-cores and E-cores) form separate groups.
// 5. For each group, take its first core's caches. Per level, count the
//    distinct shared_cpu_list values among its cores: the instances. Count
//    too the node's cores in one of them: the cores per instance.
// 6. Read the node's memory from its meminfo, or the machine's from
//    proc/meminfo. Read the cache line from the first CPU's L1.

#include "umbra/base/machine/cpu_topology.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::machine {
namespace {

namespace fs = std::filesystem;

// Returns a file's content without its trailing whitespace. It returns
// nothing when the file cannot be read.
std::optional<std::string> ReadText(const fs::path& path) {
  const std::ifstream file(path);
  if (!file) {
    return std::nullopt;
  }
  std::ostringstream content;
  content << file.rdbuf();
  std::string text = std::move(content).str();
  while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) {
    text.pop_back();
  }
  return text;
}

// Returns the leading decimal number of `text`, or nothing.
std::optional<std::uint64_t> ParseNumber(std::string_view text) {
  std::uint64_t value = 0;
  const char* const begin = std::to_address(text.begin());
  const auto [end, error] =
      std::from_chars(begin, std::to_address(text.end()), value);
  if (error != std::errc() || end == begin) {
    return std::nullopt;
  }
  return value;
}

// Returns the leading decimal number of a file. It returns nothing when the
// file cannot be read or starts with no digit.
std::optional<int> ReadInt(const fs::path& path) {
  return ReadText(path).and_then([](const std::string& text) {
    return ParseNumber(text).transform(
        [](std::uint64_t value) { return static_cast<int>(value); });
  });
}

// Parses a sysfs cache size ("32K", "16384K", "1M"). Its K and M are
// binary: a KiB and a MiB. No text, as for a cache whose size sysfs omits,
// gives 0.
quantity::Bytes ParseCacheSize(std::string_view text) {
  const std::uint64_t value = ParseNumber(text).value_or(0);
  if (text.ends_with('K')) {
    return quantity::kKiB * value;
  }
  if (text.ends_with('M')) {
    return quantity::kMiB * value;
  }
  return quantity::Bytes(value);
}

// Parses a sysfs cache type ("Data", "Instruction", "Unified"). Any other
// text is unified.
CacheType ParseCacheType(std::string_view text) {
  if (text == "Data") {
    return CacheType::kData;
  }
  if (text == "Instruction") {
    return CacheType::kInstruction;
  }
  return CacheType::kUnified;
}

// The sysfs directory of logical CPU `cpu` under `root`.
fs::path CpuDirectory(const fs::path& root, int cpu) {
  return root / "sys/devices/system/cpu" / ("cpu" + std::to_string(cpu));
}

// A core, as its package, its die in the package and its core number in the
// die. core_id restarts on each die of a multi-die package.
using CoreKey = std::tuple<int, int, int>;

// The core of each CPU of a node.
using CoreMap = std::map<int, CoreKey>;

// Returns the core of logical CPU `cpu`. A missing file reads as 0. A
// missing core_id reads as the CPU's own number. So a CPU that sysfs says
// nothing of is a core of its own.
CoreKey CoreOf(const fs::path& root, int cpu) {
  const fs::path topology = CpuDirectory(root, cpu) / "topology";
  return {ReadInt(topology / "physical_package_id").value_or(0),
          ReadInt(topology / "die_id").value_or(0),
          ReadInt(topology / "core_id").value_or(cpu)};
}

// The core of each of `cpus`.
CoreMap CoreMapOf(const fs::path& root, const std::vector<int>& cpus) {
  CoreMap cores;
  for (const int cpu : cpus) {
    cores.emplace(cpu, CoreOf(root, cpu));
  }
  return cores;
}

// One cache of one CPU, as sysfs describes it.
struct CpuCache {
  // See CacheLevel::level.
  int level = 0;
  // See CacheLevel::type.
  CacheType type = CacheType::kUnified;
  // See CacheLevel::size_bytes.
  quantity::Bytes size_bytes{0};
  // The logical CPUs sharing this instance, as sysfs's shared_cpu_list
  // ("0-3,32-35"). Equal strings on two cores mean the same instance.
  std::string shared_cpus;
};

// The caches of a CPU, from L1 up, data before instruction.
std::vector<CpuCache> CachesOf(const fs::path& root, int cpu) {
  std::vector<CpuCache> caches;
  // sysfs numbers the caches index0, index1, ... with no gap. The first
  // missing one ends them.
  for (int index = 0;; ++index) {
    const fs::path cache =
        CpuDirectory(root, cpu) / "cache" / ("index" + std::to_string(index));
    const std::optional<int> level = ReadInt(cache / "level");
    if (!level.has_value()) {
      break;
    }
    caches.push_back({
        .level = *level,
        .type = ParseCacheType(ReadText(cache / "type").value_or("")),
        .size_bytes = ParseCacheSize(ReadText(cache / "size").value_or("")),
        .shared_cpus = ReadText(cache / "shared_cpu_list").value_or(""),
    });
  }
  // CacheType's order puts data before instruction within a level.
  std::ranges::stable_sort(caches, {}, [](const CpuCache& cache) {
    return std::pair(cache.level, cache.type);
  });
  return caches;
}

// Returns the NUMA nodes with CPUs, and their CPUs, as sysfs lists them.
// The kernel describes no node when the node directory is missing. Then
// the result is one node 0 with every online CPU. Fails with kUnavailable
// when the directory exists but cannot be read.
std::expected<std::map<identity::NumaNode, std::vector<int>>, core::Error>
NodeCpus(const fs::path& root) {
  std::map<identity::NumaNode, std::vector<int>> nodes;
  const fs::path directory = root / "sys/devices/system/node";
  // The iterator advances with an error_code. Its plain increment would
  // throw.
  std::error_code error;
  for (fs::directory_iterator entry(directory, error), end;
       error == std::error_code() && entry != end; entry.increment(error)) {
    const std::string name = entry->path().filename().string();
    const auto node = std::string_view(name).starts_with("node")
                          ? ParseNumber(std::string_view(name).substr(4))
                          : std::nullopt;
    std::vector<int> cpus =
        ParseCpuList(ReadText(entry->path() / "cpulist").value_or(""));
    if (node.has_value() && !cpus.empty()) {
      nodes.emplace(identity::NumaNode{static_cast<std::int32_t>(*node)},
                    std::move(cpus));
    }
  }
  if (error != std::error_code() &&
      error != std::errc::no_such_file_or_directory) {
    return std::unexpected(
        core::Error(core::ErrorCode::kUnavailable,
                    std::format("cannot read {}: {}", directory.string(),
                                error.message())));
  }
  if (nodes.empty()) {
    std::vector<int> online = ParseCpuList(
        ReadText(root / "sys/devices/system/cpu/online").value_or(""));
    if (!online.empty()) {
      nodes.emplace(identity::NumaNode{0}, std::move(online));
    }
  }
  return nodes;
}

// Returns the leading hexadecimal number of `text`, or nothing. The "0x"
// prefix is optional.
std::optional<std::uint64_t> ParseHex(std::string_view text) {
  if (text.starts_with("0x") || text.starts_with("0X")) {
    text.remove_prefix(2);
  }
  std::uint64_t value = 0;
  const char* const begin = std::to_address(text.begin());
  const auto [end, error] =
      std::from_chars(begin, std::to_address(text.end()), value, 16);
  if (error != std::errc() || end == begin) {
    return std::nullopt;
  }
  return value;
}

// Returns the vendor an arm64 implementer code stands for, or empty. The
// code is the top byte of the core's Main ID Register (MIDR_EL1). Arm
// assigns it. The list is the kernel's, in arch/arm64/include/asm/cputype.h.
// It holds the vendors of server and desktop cores.
std::string_view ArmImplementer(std::uint64_t implementer) {
  switch (implementer) {
    case 0x41:
      return "ARM";
    case 0x42:
      return "Broadcom";
    case 0x43:
      return "Cavium";
    case 0x46:
      return "Fujitsu";
    case 0x48:
      return "HiSilicon";
    case 0x4e:
      return "NVIDIA";
    case 0x50:
      return "APM";
    case 0x51:
      return "Qualcomm";
    case 0x61:
      return "Apple";
    case 0x6d:
      return "Microsoft";
    case 0xc0:
      return "Ampere";
    default:
      return {};
  }
}

// Returns the core an arm64 implementer and part number stand for, or empty.
// The part number is bits 15:4 of MIDR_EL1, and the implementer assigns it.
// The list is the kernel's (arch/arm64/include/asm/cputype.h). It holds the
// cores servers are built on. These are Arm's Neoverse, which AWS Graviton,
// NVIDIA Grace and Ampere Altra use, and Ampere's own.
std::string_view ArmPart(std::uint64_t implementer, std::uint64_t part) {
  if (implementer == 0x41) {
    switch (part) {
      case 0xd0c:
        return "Neoverse-N1";
      case 0xd40:
        return "Neoverse-V1";
      case 0xd49:
        return "Neoverse-N2";
      case 0xd4f:
        return "Neoverse-V2";
      case 0xd84:
        return "Neoverse-V3";
      case 0xd8e:
        return "Neoverse-N3";
      default:
        return {};
    }
  }
  if (implementer == 0xc0 && part == 0xac3) {
    return "AmpereOne";
  }
  return {};
}

// What /proc/cpuinfo says of one CPU's model. x86-64 names the model. arm64
// gives only the two numbers of MIDR_EL1 that identify the core.
struct CpuInfo {
  // The model name line, or empty.
  std::string model_name;
  // The CPU implementer line, on arm64.
  std::optional<std::uint64_t> implementer;
  // The CPU part line, on arm64.
  std::optional<std::uint64_t> part;
};

// Returns the model of a CPU as CpuNode::model describes it.
std::string ModelOf(const CpuInfo& info) {
  if (!info.model_name.empty()) {
    return info.model_name;
  }
  if (!info.implementer.has_value()) {
    return "unknown CPU";
  }
  const std::uint64_t part = info.part.value_or(0);
  const std::string_view vendor = ArmImplementer(*info.implementer);
  const std::string_view core = ArmPart(*info.implementer, part);
  if (!core.empty()) {
    return std::format("{} {}", vendor, core);
  }
  if (!vendor.empty()) {
    return std::format("{} CPU, part {:#05x}", vendor, part);
  }
  return std::format("unknown CPU, implementer {:#04x}, part {:#05x}",
                     *info.implementer, part);
}

// Returns the model of each CPU in /proc/cpuinfo.
std::map<int, std::string> CpuModels(const fs::path& root) {
  std::map<int, CpuInfo> infos;
  std::istringstream lines(ReadText(root / "proc/cpuinfo").value_or(""));
  int processor = -1;
  for (std::string line; std::getline(lines, line);) {
    const std::size_t colon = line.find(':');
    if (colon == std::string::npos || colon + 2 > line.size()) {
      continue;
    }
    const std::string_view key = std::string_view(line).substr(0, colon);
    const std::string_view value = std::string_view(line).substr(colon + 2);
    if (key.starts_with("processor")) {
      processor = static_cast<int>(ParseNumber(value).value_or(0));
    } else if (key.starts_with("model name")) {
      infos[processor].model_name = value;
    } else if (key.starts_with("CPU implementer")) {
      infos[processor].implementer = ParseHex(value);
    } else if (key.starts_with("CPU part")) {
      infos[processor].part = ParseHex(value);
    }
  }
  std::map<int, std::string> models;
  for (const auto& [cpu, info] : infos) {
    models.emplace(cpu, ModelOf(info));
  }
  return models;
}

// Returns the MemTotal of a meminfo file. The file gives it in kB, which
// are kibibytes. It returns 0 when the file or the line is missing.
quantity::Bytes MemTotal(const fs::path& meminfo) {
  const std::string text = ReadText(meminfo).value_or("");
  const std::size_t label = text.find("MemTotal:");
  if (label == std::string::npos) {
    return {};
  }
  std::string_view value = std::string_view(text).substr(label + 9);
  value.remove_prefix(std::min(value.find_first_not_of(' '), value.size()));
  return quantity::kKiB * ParseNumber(value).value_or(0);
}

// Returns the memory of node `node`: its own meminfo's MemTotal. A node
// with no meminfo, on a machine with no NUMA in sysfs, gives the machine's.
quantity::Bytes NodeMemory(const fs::path& root, identity::NumaNode node) {
  const quantity::Bytes memory =
      MemTotal(root / "sys/devices/system/node" / std::format("node{}", node) /
               "meminfo");
  return memory != quantity::Bytes() ? memory : MemTotal(root / "proc/meminfo");
}

// A core of a node: its key and the caches of its first thread.
struct NodeCore {
  // Which core it is.
  CoreKey key;
  // From L1 up, data before instruction. The core's hardware threads share
  // them.
  std::vector<CpuCache> caches;
};

// Returns the cores of `cpus`, in order of their first thread.
std::vector<NodeCore> CoresOf(const fs::path& root,
                              const std::vector<int>& cpus,
                              const CoreMap& core_map) {
  std::vector<NodeCore> cores;
  std::set<CoreKey> seen;
  for (const int cpu : cpus) {
    const CoreKey key = core_map.at(cpu);
    if (seen.insert(key).second) {
      cores.push_back({.key = key, .caches = CachesOf(root, cpu)});
    }
  }
  return cores;
}

// Returns the level, type and size of each cache. Two cores with the same
// signature are alike. Level and type pack into one key, level · 4 + type.
// The 4 fits, as CacheType has 3 values.
std::vector<std::pair<int, quantity::Bytes>> SignatureOf(const NodeCore& core) {
  std::vector<std::pair<int, quantity::Bytes>> signature;
  signature.reserve(core.caches.size());
  for (const CpuCache& cache : core.caches) {
    signature.emplace_back((cache.level * 4) + static_cast<int>(cache.type),
                           cache.size_bytes);
  }
  return signature;
}

// Counts the node's cores in the CPU list `shared`. A cache shared with
// another node (sub-NUMA clustering) counts only this node's cores.
int CoresSharing(const CoreMap& core_map, std::string_view shared) {
  std::set<CoreKey> cores;
  for (const int cpu : ParseCpuList(shared)) {
    if (const auto core = core_map.find(cpu); core != core_map.end()) {
      cores.insert(core->second);
    }
  }
  // A list that names none of the node's CPUs still counts the core itself.
  return std::max(1, static_cast<int>(cores.size()));
}

// Returns the caches of a group of alike cores: each level of the first
// core. Each level counts the cores that share an instance. It counts too
// the instances the group uses.
std::vector<CacheLevel> GroupCaches(const CoreMap& core_map,
                                    const std::vector<NodeCore>& cores) {
  const std::vector<CpuCache>& first = cores.front().caches;
  std::vector<CacheLevel> levels;
  levels.reserve(first.size());
  for (std::size_t index = 0; index < first.size(); ++index) {
    // Cores sharing an instance list the same CPUs. The distinct lists are
    // the instances.
    std::set<std::string> instances;
    for (const NodeCore& core : cores) {
      instances.insert(core.caches.at(index).shared_cpus);
    }
    const CpuCache& cache = first.at(index);
    levels.push_back({
        .level = CacheDepth{static_cast<std::uint8_t>(cache.level)},
        .type = cache.type,
        .size_bytes = cache.size_bytes,
        .cores_per_instance = CoreCount(static_cast<CoreCount::Rep>(
            CoresSharing(core_map, cache.shared_cpus))),
        .instances = CacheInstanceCount(
            static_cast<CacheInstanceCount::Rep>(instances.size())),
    });
  }
  return levels;
}

// Groups the node's cores by their cache sizes, in order of their first
// core.
std::vector<CoreGroup> GroupCores(const CoreMap& core_map,
                                  const std::vector<NodeCore>& cores) {
  std::vector<std::vector<std::pair<int, quantity::Bytes>>> signatures;
  std::vector<std::vector<NodeCore>> groups;
  for (const NodeCore& core : cores) {
    const auto signature = SignatureOf(core);
    // A linear search: a node has one group or a few.
    const auto found = std::ranges::find(signatures, signature);
    const auto index = static_cast<std::size_t>(
        std::ranges::distance(signatures.begin(), found));
    if (found == signatures.end()) {
      signatures.push_back(signature);
      groups.emplace_back();
    }
    groups.at(index).push_back(core);
  }
  std::vector<CoreGroup> result;
  result.reserve(groups.size());
  for (const std::vector<NodeCore>& group : groups) {
    result.push_back({
        .cores = CoreCount(static_cast<CoreCount::Rep>(group.size())),
        .caches = GroupCaches(core_map, group),
    });
  }
  return result;
}

// Describes node `node`, whose logical CPUs are `cpus`, not empty.
// `models` holds the model of each CPU. The node's model is its first
// CPU's.
CpuNode ReadNode(const fs::path& root, identity::NumaNode node,
                 const std::vector<int>& cpus,
                 const std::map<int, std::string>& models) {
  const CoreMap core_map = CoreMapOf(root, cpus);
  const std::vector<NodeCore> cores = CoresOf(root, cpus, core_map);
  const auto model = models.find(cpus.front());
  return {
      .node = node,
      .model = model == models.end() ? "unknown CPU" : model->second,
      .cores = CoreCount(static_cast<CoreCount::Rep>(cores.size())),
      .threads = CpuCount(cpus.size()),
      .memory_bytes = NodeMemory(root, node),
      .cache_line_bytes =
          quantity::Bytes(ReadText(CpuDirectory(root, cpus.front()) /
                                   "cache/index0/coherency_line_size")
                              .and_then(ParseNumber)
                              .value_or(0)),
      .core_groups = GroupCores(core_map, cores),
  };
}

}  // namespace

std::vector<int> ParseCpuList(std::string_view list) {
  std::vector<int> cpus;
  while (!list.empty()) {
    const std::string_view range = list.substr(0, list.find(','));
    list.remove_prefix(std::min(list.size(), range.size() + 1));
    const std::size_t dash = range.find('-');
    const auto first = ParseNumber(range.substr(0, dash));
    const auto last = dash == std::string_view::npos
                          ? first
                          : ParseNumber(range.substr(dash + 1));
    if (!first.has_value() || !last.has_value()) {
      continue;
    }
    for (std::uint64_t cpu = *first; cpu <= *last; ++cpu) {
      cpus.push_back(static_cast<int>(cpu));
    }
  }
  return cpus;
}

std::expected<std::vector<CpuNode>, core::Error> ReadCpuNodes(
    const std::filesystem::path& root) {
  const auto read = NodeCpus(root);
  if (!read.has_value()) {
    return std::unexpected(read.error());
  }
  const std::map<identity::NumaNode, std::vector<int>>& nodes = *read;
  if (nodes.empty()) {
    return std::unexpected(core::Error(
        core::ErrorCode::kUnavailable,
        "no CPU is described in " + (root / "sys/devices/system").string()));
  }
  const std::map<int, std::string> models = CpuModels(root);
  std::vector<CpuNode> result;
  result.reserve(nodes.size());
  for (const auto& [node, cpus] : nodes) {
    result.push_back(ReadNode(root, node, cpus, models));
  }
  return result;
}

std::expected<std::vector<int>, core::Error> CpusOfNodes(
    std::span<const identity::NumaNode> nodes,
    const std::filesystem::path& root) {
  const auto read = NodeCpus(root);
  if (!read.has_value()) {
    return std::unexpected(read.error());
  }
  std::set<int> cpus;
  for (const identity::NumaNode node : nodes) {
    const auto found = read->find(node);
    if (found == read->end()) {
      return std::unexpected(core::Error(
          core::ErrorCode::kInvalidArgument,
          std::format("the machine has no NUMA node {} with CPUs", node)));
    }
    cpus.insert(found->second.begin(), found->second.end());
  }
  return std::vector<int>(cpus.begin(), cpus.end());
}

#ifdef __x86_64__
// Asks CPUID, through the compiler's builtins, from the widest ISA down.
std::string_view CpuVectorIsa() {
  // Fills the builtins' cache of CPUID. A call before the runtime's
  // constructors needs it, and a later call is unharmed.
  __builtin_cpu_init();
  if (__builtin_cpu_supports("avx512f")) {
    return "AVX-512";
  }
  if (__builtin_cpu_supports("avx2")) {
    return "AVX2";
  }
  if (__builtin_cpu_supports("avx")) {
    return "AVX";
  }
  return "SSE";
}
#elifdef __aarch64__
// NEON is part of every arm64 CPU umbra runs on, as the CPU check makes
// sure. It is the only vector ISA umbra and its libraries are built for
// there.
std::string_view CpuVectorIsa() { return "NEON"; }
#else
#error "umbra targets x86-64 and aarch64 only"
#endif

// Parses the number unsigned. libc++ stores a negative int result through
// a conversion that changes the sign. The sanitizer builds abort on that.
std::optional<base::identity::NumaNode> ParseNumaNode(std::string_view text) {
  if (text.ends_with('\n')) {
    text.remove_suffix(1);
  }
  if (text.starts_with('-')) {
    return std::nullopt;
  }
  std::uint64_t value = 0;
  const char* const begin = std::to_address(text.begin());
  const char* const last = std::to_address(text.end());
  const auto [end, error] = std::from_chars(begin, last, value);
  constexpr auto kLargestNode =
      static_cast<std::uint64_t>(std::numeric_limits<int>::max());
  if (error != std::errc() || end == begin || end != last ||
      value > kLargestNode) {
    return std::nullopt;
  }
  return base::identity::NumaNode{static_cast<std::int32_t>(value)};
}

}  // namespace umbra::base::machine
