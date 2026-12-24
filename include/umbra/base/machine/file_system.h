// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tells what kind of storage a file is on: a disk of this machine, a server
// across a network, or something else. This file owns what the kind of a file
// system is.
//
// The problem. When umbra spends most of a phase waiting for a file, it gives
// the user a hint of what to do (include/umbra/contract/metric/hints.h). The
// right advice depends on where the file is. A slow disk calls for a faster
// disk. A slow server calls for a copy of the scene on a local disk. The path
// does not tell: /mnt/scenes/a.usd may be on either.
//
// Mounts. A file system is what turns a store of bytes into files with names.
// Linux joins all the file systems into one tree of directories. Each one is
// mounted: it is attached at a directory, its mount point, and every path below
// that directory belongs to it. For example:
//
//   mount point        type       holds the file
//   /                  overlay    /usr/bin/umbra
//   /mnt/scenes        nfs4       /mnt/scenes/a.usd
//
// /mnt/scenes/a.usd is below both mount points. The longest one wins, since it
// is the nearest above the file.
//
// The kinds. There are three:
//
// - A local disk: a file system on a block device, which is Linux's name for a
//   disk, such as ext4 or xfs. getrusage counts its reads and writes
//   (include/umbra/base/machine/io_wait.h). A few others count as local disks
//   too: tmpfs and ramfs, which keep files in memory, overlay, which is a
//   container's root, and zfs.
// - A network mount: the files are on a server that other machines share. It is
//   as fast as the link and the server allow. These are NFS, SMB, Ceph, Lustre
//   and 9p, and the FUSE file systems that reach a server, such as sshfs and
//   s3fs. A program outside the kernel serves a FUSE file system
//   (include/umbra/base/machine/thread_wait.h).
// - An other mount: any other file system with no block device that umbra knows
//   of. One is virtiofs, which shows a virtual machine a directory of its host.
//   Another is any FUSE file system that is not in the list above, even one
//   whose program reads a disk of this machine. getrusage does not count their
//   reads and writes, and what is behind them is unknown.
//
// The kind also tells which waits umbra can measure, and how
// (include/umbra/base/machine/thread_wait.h).
//
// Where it is read. The kernel lists the mounts that umbra sees in
// /proc/self/mountinfo, one per line:
//
//   457 456 0:40 /src /workspaces/umbra rw,relatime - virtiofs a2a0 rw
//
// - The fifth field is the mount point.
// - The field after `-` is the type. A FUSE file system's type names the
//   program too: `fuse.sshfs`.
// - The next field is the source. A source under /dev is a block device.
//
// Fields are separated by spaces. So where a mount point itself holds a space,
// a tab, a newline or a backslash, the kernel writes its code in octal: `\040`,
// `\011`, `\012` or `\134`.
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
