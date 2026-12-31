// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The node figures of include/umbra/base/machine/node_figures.h. A NodeMeter
// finds the node's CPUs once, from its cpulist, and reads their throttle counts
// and the node's meminfo at each read.

#include "umbra/base/machine/node_figures.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::machine {
namespace {

namespace fs = std::filesystem;

// The text of a file, or none when it cannot be read.
std::optional<std::string> TextOf(const fs::path& path) {
  const std::ifstream file(path);
  if (!file) {
    return std::nullopt;
  }
  std::ostringstream text;
  text << file.rdbuf();
  return std::move(text).str();
}

// The number after `key` and its colon on a line of `text`, such as the
// 16384 of "Node 0 MemTotal: 16384 kB", or none.
std::optional<std::uint64_t> ValueAfter(std::string_view text,
                                        std::string_view key) {
  const std::size_t found = text.find(key);
  if (found == std::string_view::npos) {
    return std::nullopt;
  }
  std::string_view rest = text.substr(found + key.size());
  rest.remove_prefix(std::min(rest.size(), rest.find_first_not_of(" \t")));
  std::uint64_t value = 0;
  const char* const begin = std::to_address(rest.begin());
  const auto [end, error] =
      std::from_chars(begin, std::to_address(rest.end()), value);
  if (error != std::errc() || end == begin) {
    return std::nullopt;
  }
  return value;
}

// The size of a meminfo value, which counts kB.
quantity::Bytes FromKibibytes(std::uint64_t kibibytes) {
  return quantity::kKiB * kibibytes;
}

// The node's used memory in kB, as the header defines it, out of `total`.
// None when a field is missing. The kernel updates each field on its own,
// so a sum past the total gives 0.
std::optional<std::uint64_t> UsedKibibytes(std::string_view text,
                                           std::optional<std::uint64_t> total) {
  const std::optional<std::uint64_t> free = ValueAfter(text, "MemFree:");
  const std::optional<std::uint64_t> cache = ValueAfter(text, "FilePages:");
  const std::optional<std::uint64_t> shared = ValueAfter(text, "Shmem:");
  const std::optional<std::uint64_t> slab = ValueAfter(text, "SReclaimable:");
  if (!total || !free || !cache || !shared || !slab) {
    return std::nullopt;
  }
  const std::uint64_t dropped =
      *free + (*cache - std::min(*shared, *cache)) + *slab;
  return *total - std::min(dropped, *total);
}

}  // namespace

NodeMemory ParseNodeMeminfo(std::string_view text) {
  const std::optional<std::uint64_t> total = ValueAfter(text, "MemTotal:");
  return {
      .used = UsedKibibytes(text, total).transform(FromKibibytes),
      .total = total.transform(FromKibibytes),
  };
}

std::optional<Slowdown> SlowdownSince(std::optional<std::uint64_t> before,
                                      std::optional<std::uint64_t> now) {
  if (!now.has_value()) {
    return std::nullopt;
  }
  return before.has_value() && *now > *before ? Slowdown::kThermal
                                              : Slowdown::kNone;
}

NodeMeter::NodeMeter(identity::NumaNode node, const fs::path& root)
    : meminfo_(root /
               std::format("sys/devices/system/node/node{}/meminfo", node)) {
  const std::string cpus =
      TextOf(root / std::format("sys/devices/system/node/node{}/cpulist", node))
          .value_or("");
  for (const int cpu : ParseCpuList(cpus)) {
    fs::path count = root / std::format(
                                "sys/devices/system/cpu/cpu{}/thermal_throttle/"
                                "core_throttle_count",
                                cpu);
    std::error_code error;
    if (fs::exists(count, error)) {
      throttle_counts_.push_back(std::move(count));
    }
  }
}

std::optional<std::uint64_t> NodeMeter::ThrottleCount() const {
  if (throttle_counts_.empty()) {
    return std::nullopt;
  }
  std::uint64_t sum = 0;
  for (const fs::path& path : throttle_counts_) {
    sum += TextOf(path)
               .and_then(
                   [](const std::string& text) { return ValueAfter(text, ""); })
               .value_or(0);
  }
  return sum;
}

LiveFigures NodeMeter::Read() const {
  const NodeMemory memory =
      TextOf(meminfo_).transform(ParseNodeMeminfo).value_or(NodeMemory());
  const std::optional<std::uint64_t> count = ThrottleCount();
  const std::scoped_lock lock(mutex_);
  LiveFigures figures{
      .waited = std::nullopt,
      .memory_used = memory.used,
      .memory_total = memory.total,
      .slowdown = SlowdownSince(last_count_, count),
      .busy = std::nullopt,
      .throttled = std::nullopt,
      .others = std::nullopt,
  };
  last_count_ = count;
  return figures;
}

}  // namespace umbra::base::machine
