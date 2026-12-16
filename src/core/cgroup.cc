// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file finds and parses the files of umbra's cgroup. What the files
// hold is in src/core/cgroup.h.

#include "cgroup.h"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace umbra::core::internal {
namespace {

// Where the cgroup v2 hierarchy is mounted.
constexpr std::string_view kCgroupRoot = "/sys/fs/cgroup";

// The prefix of the cgroup v2 line of /proc/self/cgroup: hierarchy 0, no
// controllers.
constexpr std::string_view kUnifiedPrefix = "0::";

// The field of a PSI line that holds its total, in µs.
constexpr std::string_view kTotalField = "total=";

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

std::optional<std::uint64_t> PsiSomeTotal(const std::string& path) {
  if (path.empty()) {
    return std::nullopt;
  }
  std::ifstream file(path);
  std::string line;
  while (std::getline(file, line)) {
    if (!line.starts_with("some ")) {
      continue;
    }
    const std::size_t total = line.find(kTotalField);
    if (total == std::string::npos) {
      return std::nullopt;
    }
    return LeadingNumber(
        std::string_view(line).substr(total + kTotalField.size()));
  }
  return std::nullopt;
}

std::optional<std::uint64_t> KeyedValue(const std::string& path,
                                        std::string_view key) {
  if (path.empty()) {
    return std::nullopt;
  }
  std::ifstream file(path);
  std::string line;
  while (std::getline(file, line)) {
    const std::string_view text(line);
    if (text.size() > key.size() && text.starts_with(key) &&
        text.substr(key.size()).starts_with(' ')) {
      return LeadingNumber(text.substr(key.size() + 1));
    }
  }
  return std::nullopt;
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

}  // namespace umbra::core::internal
