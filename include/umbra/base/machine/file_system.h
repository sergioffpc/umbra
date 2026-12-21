// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file tells what kind of file system a file is on. The IO hints
// (include/umbra/contract/metric/hints.h) read it to explain a phase blocked on
// IO. A file system is one of three kinds:
//
// - A local disk: a file system on a block device, such as ext4 or xfs.
//   Its reads and writes reach the block layer, which getrusage counts
//   (include/umbra/base/machine/io_wait.h). A memory file system, tmpfs or
//   ramfs, overlay, a container's root, and zfs count as local disks too.
// - A network mount: NFS, SMB, Ceph, Lustre or 9p, or a FUSE file system
//   that reaches a server, such as sshfs or s3fs. It runs at the speed of
//   the link, and of a server other machines share.
// - An other mount: virtiofs, which shares a host's directory with a
//   virtual machine, any other FUSE file system, and any file system with
//   no block device behind it. Its reads and writes never reach the block
//   layer, and what is behind it is unknown.
//
// The kernel lists the mounts of umbra's mount namespace in
// /proc/self/mountinfo, one per line:
//
//   457 456 0:40 /src /workspaces/umbra rw,relatime - virtiofs a2a0 rw
//
// The fifth field is the mount point. The field after `-` is the type, a
// FUSE file system's with its subtype (`fuse.sshfs`), then the source. A
// source under /dev is a block device. The mount that holds a file is the
// one whose mount point is the longest prefix of the file's real path. The
// kernel writes a space, a tab, a newline and a backslash of a mount point
// as octal escapes: `\040`, `\011`, `\012` and `\134`.
//
//   const FileSystem file_system = FileSystemOf(scene);

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// The kind of a file system, as the IO hints tell them apart. The file's
// description says which file systems are of each kind.
enum class FileSystemKind : std::uint8_t {
  // A file system on a block device, or in memory.
  kLocalDisk,
  // A file system that reads and writes across a network.
  kNetworkMount,
  // Any other mount: virtiofs, FUSE, or no block device.
  kOtherMount,
};

// The file system a file is on.
struct FileSystem {
  // What kind of file system it is.
  FileSystemKind kind = FileSystemKind::kLocalDisk;
  // The mount's type, as the hints name it. NFS of any version is "nfs",
  // and SMB "smb". Any other type is mountinfo's ("xfs", "virtiofs",
  // "fuse.sshfs"). It is empty when the mount is unknown.
  std::string type;
};

// Returns the file system of the mount that holds `real_path`, among the
// mounts of the mountinfo `text`. `real_path` is absolute, with no symbolic
// link. It returns a local disk of empty type when no mount holds the path.
[[nodiscard]] FileSystem ParseFileSystem(std::string_view text,
                                         std::string_view real_path);

// Returns the file system `path` is on, read from /proc/self/mountinfo. A
// file that does not exist yet is on its directory's file system. It
// returns a local disk of empty type when mountinfo cannot be read.
[[nodiscard]] FileSystem FileSystemOf(const std::string& path);

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
