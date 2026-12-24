// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the file system of a path (include/umbra/base/machine/file_system.h).
// The tests check that:
// - the mount holding a path is the one whose mount point is the longest
//   prefix of the path, a mount point with an escaped space included;
// - each kind of mount gets its kind: local disks and memory file systems,
//   network mounts, and other mounts such as FUSE and virtiofs;
// - a path no mount holds, or text with no mount, is a local disk;
// - the machine's own mounts are read, for a file that does not exist too.

#include "umbra/base/machine/file_system.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>

namespace umbra::base::machine {
namespace {

// A mountinfo text with a mount of each kind, as a container sees them.
// The mount point of the last line holds a space, which the kernel writes
// as \040.
constexpr std::string_view kMountInfo =
    "618 483 0:55 / / rw,relatime - overlay overlay rw,lowerdir=/a\n"
    "620 618 0:64 / /proc rw,nosuid - proc proc rw\n"
    "456 618 253:4 /volumes/work /workspaces rw,relatime - xfs /dev/vda4 rw\n"
    "457 456 0:40 /src /workspaces/umbra rw,relatime - virtiofs a2a0 rw\n"
    "458 618 8:1 / /data rw,relatime shared:1 - ext4 /dev/sda1 rw\n"
    "459 618 0:53 / /dev/shm rw,nosuid - tmpfs shm rw,size=64000k\n"
    "460 618 0:70 / /mnt/scenes rw - nfs4 fileserver:/scenes rw,vers=4.2\n"
    "461 618 0:71 / /mnt/share rw - cifs //fileserver/share rw\n"
    "462 618 0:72 / /mnt/ceph rw - ceph 10.0.0.1:/ rw\n"
    "463 618 0:73 / /mnt/remote rw - fuse.sshfs user@host:/scenes rw\n"
    "464 618 0:74 / /mnt/odd rw - fuse.unknown odd rw\n"
    "465 618 8:17 / /mnt/usb rw - fuseblk /dev/sdb1 rw\n"
    "466 618 0:75 / /mnt/my\\040scenes rw - nfs fileserver:/my rw\n"
    "467 618 0:76 / /tank rw - zfs tank/scenes rw\n";

// Expects the file at `path` to be on a mount of `kind` and `type`.
void ExpectFileSystem(std::string_view path, FileSystemKind kind,
                      std::string_view type) {
  const FileSystem file_system = ParseFileSystem(kMountInfo, path);
  EXPECT_EQ(file_system.kind, kind) << path;
  EXPECT_EQ(file_system.type, type) << path;
}

// A file system on a block device is a local disk. So are one in memory, a
// container's root and zfs, though their source is not under /dev.
TEST(ParseFileSystemTest, DisksAndMemoryFileSystemsAreLocalDisks) {
  ExpectFileSystem("/data/scene.usd", FileSystemKind::kLocalDisk, "ext4");
  ExpectFileSystem("/workspaces/run/beauty.exr", FileSystemKind::kLocalDisk,
                   "xfs");
  ExpectFileSystem("/dev/shm/scene.usd", FileSystemKind::kLocalDisk, "tmpfs");
  ExpectFileSystem("/scene.usd", FileSystemKind::kLocalDisk, "overlay");
  ExpectFileSystem("/tank/scene.usd", FileSystemKind::kLocalDisk, "zfs");
}

// The hints name NFS and SMB by their family, whatever their version.
TEST(ParseFileSystemTest, NetworkFileSystemsAreNetworkMounts) {
  ExpectFileSystem("/mnt/scenes/shot/a.usd", FileSystemKind::kNetworkMount,
                   "nfs");
  ExpectFileSystem("/mnt/share/a.usd", FileSystemKind::kNetworkMount, "smb");
  ExpectFileSystem("/mnt/ceph/a.usd", FileSystemKind::kNetworkMount, "ceph");
  ExpectFileSystem("/mnt/remote/a.usd", FileSystemKind::kNetworkMount,
                   "fuse.sshfs");
}

// virtiofs, and a FUSE file system that umbra does not know to reach a server,
// are other mounts. The last case is a FUSE file system on a block device: its
// program still stands between umbra and the disk.
TEST(ParseFileSystemTest, FuseAndVirtiofsAreOtherMounts) {
  ExpectFileSystem("/workspaces/umbra/scene.usd", FileSystemKind::kOtherMount,
                   "virtiofs");
  ExpectFileSystem("/mnt/odd/a.usd", FileSystemKind::kOtherMount,
                   "fuse.unknown");
  ExpectFileSystem("/mnt/usb/a.usd", FileSystemKind::kOtherMount, "fuseblk");
}

// A file system with no block device behind it, which is neither a network
// nor a memory file system, is an other mount.
TEST(ParseFileSystemTest, AFileSystemWithoutABlockDeviceIsAnOtherMount) {
  ExpectFileSystem("/proc/self/status", FileSystemKind::kOtherMount, "proc");
}

// A mount point is a prefix of whole names: /workspaces/umbra2 is on
// /workspaces, not on /workspaces/umbra.
TEST(ParseFileSystemTest, TheLongestMountPointOfWholeNamesHoldsThePath) {
  ExpectFileSystem("/workspaces/umbra", FileSystemKind::kOtherMount,
                   "virtiofs");
  ExpectFileSystem("/workspaces/umbra2/a.usd", FileSystemKind::kLocalDisk,
                   "xfs");
}

// A mount point with a space holds the files below it. The kernel writes the
// space as \040, and the path has a real one.
TEST(ParseFileSystemTest, AnEscapedSpaceInAMountPointIsDecoded) {
  ExpectFileSystem("/mnt/my scenes/a.usd", FileSystemKind::kNetworkMount,
                   "nfs");
}

// A mount mounted over another at the same point hides it, and comes later
// in the text.
TEST(ParseFileSystemTest, TheLastMountAtAPointHoldsThePath) {
  const FileSystem file_system = ParseFileSystem(
      "1 0 8:1 / /data rw - ext4 /dev/sda1 rw\n"
      "2 0 0:40 / /data rw - nfs4 fileserver:/data rw\n",
      "/data/a.usd");
  EXPECT_EQ(file_system.kind, FileSystemKind::kNetworkMount);
  EXPECT_EQ(file_system.type, "nfs");
}

// Without a mount that holds the path, the file system is a local disk of
// unknown type. The cases are an empty text, and a line of another form.
TEST(ParseFileSystemTest, WithoutAMountThePathIsOnALocalDisk) {
  for (const std::string_view text :
       {std::string_view(), std::string_view("not a mountinfo line\n")}) {
    const FileSystem file_system = ParseFileSystem(text, "/data/a.usd");
    EXPECT_EQ(file_system.kind, FileSystemKind::kLocalDisk);
    EXPECT_EQ(file_system.type, "");
  }
}

// A file that does not exist yet, as a product before its write, is on its
// directory's mount. Every Linux machine mounts proc on /proc.
TEST(FileSystemOfTest, ReadsTheMountsOfTheMachine) {
  for (const std::string path : {"/proc/self/status", "/proc/no-such-file"}) {
    const FileSystem file_system = FileSystemOf(path);
    EXPECT_EQ(file_system.kind, FileSystemKind::kOtherMount) << path;
    EXPECT_EQ(file_system.type, "proc") << path;
  }
}

}  // namespace
}  // namespace umbra::base::machine
