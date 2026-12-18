// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file finds the file system of a file. What the kinds mean is in
// include/umbra/core/file_system.h.
//
// 1. The parser walks the mountinfo text a line at a time. It decodes each
//    line's mount point, and keeps the line whose mount point is the
//    longest prefix of the path. A prefix ends at a `/` of the path, or at
//    its end. Of two lines at the same mount point, the later one wins: it
//    was mounted over the other.
// 2. The kept line's type and source give the kind, checked in this order:
//    a network file system, then FUSE and virtiofs, then a memory file
//    system or overlay, then a source under /dev. Any other is an other
//    mount.
// 3. FileSystemOf() makes the path absolute and resolves its symbolic
//    links, as far as the path exists, then parses /proc/self/mountinfo.

#include "umbra/core/file_system.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace umbra::core {
namespace {

// A network file system: its type in mountinfo, and its name as a hint
// gives it.
struct NetworkType {
  // The type mountinfo gives.
  std::string_view type;
  // The name a hint gives. NFS and SMB versions share one name.
  std::string_view name;
};

// The network file systems umbra recognizes.
constexpr std::array<NetworkType, 12> kNetworkTypes{
    {
        {.type = "nfs", .name = "nfs"},
        {.type = "nfs4", .name = "nfs"},
        {.type = "cifs", .name = "smb"},
        {.type = "smb3", .name = "smb"},
        {.type = "ceph", .name = "ceph"},
        {.type = "lustre", .name = "lustre"},
        {.type = "9p", .name = "9p"},
        {.type = "fuse.sshfs", .name = "fuse.sshfs"},
        {.type = "fuse.s3fs", .name = "fuse.s3fs"},
        {.type = "fuse.gcsfuse", .name = "fuse.gcsfuse"},
        {.type = "fuse.rclone", .name = "fuse.rclone"},
        {.type = "fuse.juicefs", .name = "fuse.juicefs"},
    },
};

// The file systems that count as a local disk with no block device: those
// in memory, and overlay, which stacks directories of other file systems.
constexpr std::array<std::string_view, 3> kLocalTypes{
    "tmpfs",
    "ramfs",
    "overlay",
};

// The fields of a mountinfo line that the kind reads.
struct Mount {
  // The mount point, decoded.
  std::string point;
  // The file system's type.
  std::string_view type;
  // The file system's source: a block device, a server's export, or a name.
  std::string_view source;
};

// The digits of an octal escape, after its backslash.
constexpr std::size_t kEscapeDigits = 3;

// Returns the next space-separated field of `line`, and removes it.
std::string_view TakeField(std::string_view& line) {
  const std::size_t end = line.find(' ');
  const std::string_view field = line.substr(0, end);
  line.remove_prefix(end == std::string_view::npos ? line.size() : end + 1);
  return field;
}

// Returns the character of the octal escape at the start of `digits`, or
// none when they are not three octal digits.
std::optional<char> OctalCharacter(std::string_view digits) {
  if (digits.size() < kEscapeDigits) {
    return std::nullopt;
  }
  unsigned value = 0;
  for (const char digit : digits.substr(0, kEscapeDigits)) {
    if (digit < '0' || digit > '7') {
      return std::nullopt;
    }
    value = (value * 8) + static_cast<unsigned>(digit - '0');
  }
  return static_cast<char>(value);
}

// Returns `field` with its octal escapes decoded.
std::string Decoded(std::string_view field) {
  std::string decoded;
  decoded.reserve(field.size());
  for (std::size_t index = 0; index < field.size(); ++index) {
    const std::optional<char> escaped =
        field.at(index) == '\\' ? OctalCharacter(field.substr(index + 1))
                                : std::nullopt;
    decoded.push_back(escaped.value_or(field.at(index)));
    index += escaped.has_value() ? kEscapeDigits : 0;
  }
  return decoded;
}

// Returns the mount of a mountinfo `line`, or none when it has no `-`
// separator, or no type after it.
std::optional<Mount> MountOf(std::string_view line) {
  constexpr std::size_t kFieldsBeforePoint = 4;
  for (std::size_t field = 0; field < kFieldsBeforePoint; ++field) {
    TakeField(line);
  }
  Mount mount{.point = Decoded(TakeField(line)), .type = {}, .source = {}};
  const std::size_t separator = line.find(" - ");
  if (mount.point.empty() || separator == std::string_view::npos) {
    return std::nullopt;
  }
  line.remove_prefix(separator + 3);
  mount.type = TakeField(line);
  mount.source = TakeField(line);
  return mount.type.empty() ? std::nullopt : std::optional(std::move(mount));
}

// Returns whether mount point `point` contains `path`: it is a prefix of the
// path that ends at a `/` of it, or at its end.
bool ContainsPath(std::string_view point, std::string_view path) {
  if (!path.starts_with(point)) {
    return false;
  }
  return point.ends_with('/') || path.size() == point.size() ||
         path.at(point.size()) == '/';
}

// Returns whether `type` is a FUSE file system or virtiofs.
bool IsFuseOrVirtiofs(std::string_view type) {
  return type == "fuse" || type == "fuseblk" || type.starts_with("fuse.") ||
         type == "virtiofs";
}

// Returns the file system of `mount`.
FileSystem FileSystemOfMount(const Mount& mount) {
  for (const NetworkType& network : kNetworkTypes) {
    if (network.type == mount.type) {
      return {
          .kind = FileSystemKind::kNetworkMount,
          .type = std::string(network.name),
      };
    }
  }
  const bool local = !IsFuseOrVirtiofs(mount.type) &&
                     (std::ranges::contains(kLocalTypes, mount.type) ||
                      mount.source.starts_with("/dev/"));
  return {
      .kind = local ? FileSystemKind::kLocalDisk : FileSystemKind::kOtherMount,
      .type = std::string(mount.type),
  };
}

// Returns the whole file at `path`, or empty when it cannot be read.
std::string FileText(const std::string& path) {
  const std::ifstream file(path);
  std::ostringstream text;
  text << file.rdbuf();
  return std::move(text).str();
}

}  // namespace

FileSystem ParseFileSystem(std::string_view text, std::string_view real_path) {
  std::optional<Mount> holder;
  while (!text.empty()) {
    const std::size_t end = text.find('\n');
    const std::optional<Mount> mount = MountOf(text.substr(0, end));
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    if (mount.has_value() && ContainsPath(mount->point, real_path) &&
        (!holder.has_value() || mount->point.size() >= holder->point.size())) {
      holder = mount;
    }
  }
  return holder.has_value() ? FileSystemOfMount(*holder) : FileSystem{};
}

FileSystem FileSystemOf(const std::string& path) {
  std::error_code error;
  std::filesystem::path real = std::filesystem::absolute(path, error);
  if (!error) {
    real = std::filesystem::weakly_canonical(real, error);
  }
  if (error) {
    return {};
  }
  return ParseFileSystem(FileText("/proc/self/mountinfo"), real.native());
}

}  // namespace umbra::core
