// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file parses the byte counters of the machine's network mounts. What
// the files hold is in include/umbra/base/machine/network_mounts.h.
//
// 1. Each parser walks its text a line at a time. A line that names a mount
//    or a share opens it. The bytes line that follows fills it.
// 2. A mount line of another file system closes the mount open before it.
//    So the bytes of a local mount never land on an NFS mount.
// 3. The first block of an NFS export wins. A later block of the same
//    export most often holds the same counters. The blocks of an SMB share
//    are its sessions, each counted apart, so they add up.

#include "umbra/base/machine/network_mounts.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "cgroup.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::machine {
namespace {

// The prefix of a mountstats line that opens a mount's block.
constexpr std::string_view kDevicePrefix = "device ";

// What separates a mount's export from the rest of its line.
constexpr std::string_view kMountedOn = " mounted on ";

// The prefix of a mountstats line that holds a mount's byte counters, once
// its leading tab is trimmed.
constexpr std::string_view kBytesPrefix = "bytes:";

// The counters of a `bytes:` line before the server's read bytes:
// normalreadbytes, normalwritebytes, directreadbytes, directwritebytes.
constexpr std::size_t kClientCounters = 4;

// The labels of the mountstats lines of the READ and WRITE requests, once
// their leading tabs are trimmed.
constexpr std::string_view kReadOp = "READ:";
constexpr std::string_view kWriteOp = "WRITE:";

// The counters of a request's line before its execute time, in ms: ops,
// transmissions, timeouts, bytes sent, bytes received, queue time and
// round-trip time.
constexpr std::size_t kCountersBeforeExecute = 7;

// The labels of a cifs Stats line that holds a share's bytes.
constexpr std::string_view kBytesRead = "Bytes read: ";
constexpr std::string_view kBytesWritten = "Bytes written: ";

// Returns the first line of `text`, and removes it and its newline.
std::string_view TakeLine(std::string_view& text) {
  const std::size_t end = text.find('\n');
  const std::string_view line = text.substr(0, end);
  text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
  return line;
}

// Returns `text` without its leading spaces and tabs.
std::string_view TrimmedFront(std::string_view text) {
  const std::size_t start = text.find_first_not_of(" \t");
  return start == std::string_view::npos ? std::string_view()
                                         : text.substr(start);
}

// Returns the next whitespace-separated number of `text`, and removes it.
std::optional<std::uint64_t> TakeNumber(std::string_view& text) {
  text = TrimmedFront(text);
  const std::optional<std::uint64_t> number = internal::LeadingNumber(text);
  const std::size_t end = text.find_first_of(" \t");
  text.remove_prefix(end == std::string_view::npos ? text.size() : end);
  return number;
}

// Returns the export of a mountstats `device` line when its file system is
// nfs or nfs4, or empty.
std::string_view NfsExport(std::string_view line) {
  const std::size_t mounted_on = line.find(kMountedOn);
  if (mounted_on == std::string_view::npos ||
      (!line.contains(" with fstype nfs ") &&
       !line.contains(" with fstype nfs4 "))) {
    return {};
  }
  return line.substr(kDevicePrefix.size(), mounted_on - kDevicePrefix.size());
}

// Returns the server bytes of a mountstats `bytes:` line's counters, or
// none when it holds fewer than six.
std::optional<MountBytes> ServerBytes(std::string_view counters) {
  for (std::size_t skipped = 0; skipped < kClientCounters; ++skipped) {
    if (!TakeNumber(counters).has_value()) {
      return std::nullopt;
    }
  }
  const std::optional<std::uint64_t> read = TakeNumber(counters);
  const std::optional<std::uint64_t> written = TakeNumber(counters);
  if (!read.has_value() || !written.has_value()) {
    return std::nullopt;
  }
  return MountBytes{
      .read = quantity::Bytes(*read),
      .written = quantity::Bytes(*written),
  };
}

// Returns the execute time of a READ or WRITE line's counters, or none when
// it holds fewer than eight.
std::optional<std::chrono::milliseconds> ExecuteTime(
    std::string_view counters) {
  for (std::size_t skipped = 0; skipped < kCountersBeforeExecute; ++skipped) {
    if (!TakeNumber(counters).has_value()) {
      return std::nullopt;
    }
  }
  const std::optional<std::uint64_t> execute = TakeNumber(counters);
  if (!execute.has_value()) {
    return std::nullopt;
  }
  return std::chrono::milliseconds(*execute);
}

// Returns the counters of a READ or WRITE line, `trimmed` without its
// leading tabs, or empty for any other line.
std::string_view RequestCounters(std::string_view trimmed) {
  for (const std::string_view label : {kReadOp, kWriteOp}) {
    if (trimmed.starts_with(label)) {
      return trimmed.substr(label.size());
    }
  }
  return {};
}

// Returns the export a mountstats `device` line opens when it is an NFS
// export not in `seen`, and adds it there. It returns empty otherwise, so
// an export mounted twice counts once.
std::string_view NewNfsExport(std::string_view line,
                              std::set<std::string_view, std::less<>>& seen) {
  const std::string_view nfs_export = NfsExport(line);
  return !nfs_export.empty() && seen.insert(nfs_export).second
             ? nfs_export
             : std::string_view();
}

// Returns the share a cifs Stats line opens, "\\server\share", or empty.
// The line is "<number>) <share>", the share maybe followed by a tab and
// "DISCONNECTED".
std::string_view CifsShare(std::string_view line) {
  const std::size_t paren = line.find(") ");
  if (paren == 0 || paren == std::string_view::npos ||
      !internal::LeadingNumber(line).has_value()) {
    return {};
  }
  const std::string_view share = line.substr(paren + 2);
  return share.substr(0, share.find('\t'));
}

// Returns the bytes of a cifs Stats line "Bytes read: R  Bytes written: W",
// or none for any other line.
std::optional<MountBytes> CifsBytes(std::string_view line) {
  const std::size_t written = line.find(kBytesWritten);
  if (!line.starts_with(kBytesRead) || written == std::string_view::npos) {
    return std::nullopt;
  }
  const std::optional<std::uint64_t> read_bytes =
      internal::LeadingNumber(line.substr(kBytesRead.size()));
  const std::optional<std::uint64_t> written_bytes =
      internal::LeadingNumber(line.substr(written + kBytesWritten.size()));
  if (!read_bytes.has_value() || !written_bytes.has_value()) {
    return std::nullopt;
  }
  return MountBytes{
      .read = quantity::Bytes(*read_bytes),
      .written = quantity::Bytes(*written_bytes),
  };
}

// Returns the whole file at `path`, or empty when it cannot be read.
std::string FileText(const std::string& path) {
  const std::ifstream file(path);
  std::ostringstream text;
  text << file.rdbuf();
  return std::move(text).str();
}

// Returns `end` − `start`, or 0 when the counter fell.
quantity::Bytes Growth(quantity::Bytes start, quantity::Bytes end) {
  return end >= start ? end - start : quantity::Bytes();
}

}  // namespace

NetworkMountBytes ParseNfsMountStats(std::string_view text) {
  NetworkMountBytes mounts;
  std::string_view current;
  while (!text.empty()) {
    const std::string_view line = TakeLine(text);
    if (line.starts_with(kDevicePrefix)) {
      current = NfsExport(line);
      continue;
    }
    const std::string_view trimmed = TrimmedFront(line);
    if (current.empty() || !trimmed.starts_with(kBytesPrefix)) {
      continue;
    }
    if (const auto bytes = ServerBytes(trimmed.substr(kBytesPrefix.size()))) {
      mounts.emplace(std::string(current), *bytes);
    }
    current = {};
  }
  return mounts;
}

std::optional<std::chrono::milliseconds> ParseNfsExecuteTime(
    std::string_view text) {
  std::set<std::string_view, std::less<>> seen;
  std::chrono::milliseconds total{0};
  std::string_view current;
  while (!text.empty()) {
    const std::string_view line = TakeLine(text);
    if (line.starts_with(kDevicePrefix)) {
      current = NewNfsExport(line, seen);
      continue;
    }
    const std::string_view counters = RequestCounters(TrimmedFront(line));
    if (!current.empty() && !counters.empty()) {
      total += ExecuteTime(counters).value_or(std::chrono::milliseconds(0));
    }
  }
  return seen.empty() ? std::nullopt : std::optional(total);
}

NetworkMountBytes ParseCifsStats(std::string_view text) {
  NetworkMountBytes shares;
  std::string_view current;
  while (!text.empty()) {
    const std::string_view line = TakeLine(text);
    if (const std::string_view share = CifsShare(line); !share.empty()) {
      current = share;
      continue;
    }
    const std::optional<MountBytes> bytes = CifsBytes(line);
    if (current.empty() || !bytes.has_value()) {
      continue;
    }
    MountBytes& share = shares[std::string(current)];
    share.read += bytes->read;
    share.written += bytes->written;
    current = {};
  }
  return shares;
}

NetworkMountBytes ReadNetworkMounts() {
  NetworkMountBytes mounts =
      ParseNfsMountStats(FileText("/proc/self/mountstats"));
  mounts.merge(ParseCifsStats(FileText("/proc/fs/cifs/Stats")));
  return mounts;
}

std::optional<MountBytes> NetworkGrowth(const NetworkMountBytes& start,
                                        const NetworkMountBytes& end) {
  if (start.empty() && end.empty()) {
    return std::nullopt;
  }
  MountBytes growth;
  for (const auto& [name, bytes] : end) {
    const auto before = start.find(name);
    const MountBytes from =
        before == start.end() ? MountBytes{} : before->second;
    growth.read += Growth(from.read, bytes.read);
    growth.written += Growth(from.written, bytes.written);
  }
  return growth;
}

}  // namespace umbra::base::machine
