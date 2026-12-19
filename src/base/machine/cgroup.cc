// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file finds and parses the files of umbra's cgroup. What the files
// hold is in src/base/machine/cgroup.h.

#include "cgroup.h"

#include <sched.h>

#include <charconv>
#include <chrono>
#include <cstdint>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "umbra/base/machine/machine_sample.h"

namespace umbra::base::machine::internal {
namespace {

// Where the cgroup v2 hierarchy is mounted.
constexpr std::string_view kCgroupRoot = "/sys/fs/cgroup";

// The prefix of the cgroup v2 line of /proc/self/cgroup: hierarchy 0, no
// controllers.
constexpr std::string_view kUnifiedPrefix = "0::";

}  // namespace

std::optional<std::uint64_t> LeadingNumber(std::string_view text) {
  std::uint64_t value = 0;
  const char* const begin = std::to_address(text.begin());
  const auto [end, error] =
      std::from_chars(begin, std::to_address(text.end()), value);
  if (error != std::errc() || end == begin) {
    return std::nullopt;
  }
  return value;
}

std::string CgroupDirectory() {
  std::ifstream file("/proc/self/cgroup");
  std::string line;
  while (std::getline(file, line)) {
    if (!line.starts_with(kUnifiedPrefix)) {
      continue;
    }
    std::string_view path(line);
    path.remove_prefix(kUnifiedPrefix.size());
    // "/" is the root of the hierarchy umbra sees. In a container's cgroup
    // namespace, it is the container's own cgroup, with all its files.
    // Outside one, it is the machine's root, which has fewer files.
    if (path == "/") {
      path = "";
    }
    return std::format("{}{}", kCgroupRoot, path);
  }
  return {};
}

std::optional<std::string> FileText(const std::string& path) {
  if (path.empty()) {
    return std::nullopt;
  }
  const std::ifstream file(path);
  if (!file) {
    return std::nullopt;
  }
  std::ostringstream text;
  text << file.rdbuf();
  if (file.bad()) {
    return std::nullopt;
  }
  return std::move(text).str();
}

std::optional<std::uint64_t> PsiSomeTotal(const std::string& path) {
  const std::optional<std::string> text = FileText(path);
  if (!text.has_value()) {
    return std::nullopt;
  }
  const std::optional<std::chrono::microseconds> total =
      ParsePsiSomeTotal(*text);
  return total.has_value()
             ? std::optional(static_cast<std::uint64_t>(total->count()))
             : std::nullopt;
}

std::optional<std::uint64_t> KeyedValue(const std::string& path,
                                        std::string_view key) {
  if (path.empty()) {
    return std::nullopt;
  }
  // Line by line, so that the read stops at the key.
  std::ifstream file(path);
  std::string line;
  while (std::getline(file, line)) {
    if (const auto value = ParseKeyedValue(line, key); value.has_value()) {
      return value;
    }
  }
  return std::nullopt;
}

std::uint64_t AffinityCpus() {
  // Value-initialization clears every CPU, as CPU_ZERO would.
  cpu_set_t set{};
  if (sched_getaffinity(0, sizeof(set), &set) != 0) {
    return 0;
  }
  const int count = CPU_COUNT(&set);
  return count < 0 ? 0 : static_cast<std::uint64_t>(count);
}

std::optional<std::string> FirstLine(const std::string& path) {
  if (path.empty()) {
    return std::nullopt;
  }
  std::ifstream file(path);
  std::string line;
  if (!std::getline(file, line)) {
    return std::nullopt;
  }
  return line;
}

}  // namespace umbra::base::machine::internal
