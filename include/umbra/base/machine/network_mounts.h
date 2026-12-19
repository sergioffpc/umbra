// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file reads the bytes the machine's network mounts moved. A network
// file system, NFS or SMB, is no block device. Its reads and writes never
// reach the block layer that getrusage counts
// (include/umbra/base/machine/io_wait.h). So a stage loaded from NFS shows no
// bytes read there, though its load waits on the network. The kernel counts
// those bytes per mount instead:
//
// - NFS: /proc/self/mountstats holds a block per mount. An nfs or nfs4
//   mount's block has a `bytes:` line of eight counters. The fifth and
//   sixth are the bytes read from and written to the server:
//
//     device fileserver:/scenes mounted on /mnt/scenes with fstype nfs4 ...
//         bytes:  1000 200 30 4 5000 600 2 1
//
//   The first four count what processes read and wrote, the page cache
//   included. The server bytes count what crossed the network, as the
//   block counts count what reached the disk.
//   Each request kind has a line too. The eighth counter of the READ and
//   WRITE lines is the time, in ms, the server took on them: the time the
//   mount kept its readers and writers waiting.
// - SMB: /proc/fs/cifs/Stats holds a block per share, when the kernel has
//   the cifs module. SMB2 and later print each share's bytes on one line:
//
//     1) \\fileserver\scenes
//     SMBs: 81
//     Bytes read: 104857600  Bytes written: 0
//
// Each counter belongs to the mount's superblock, not to a process. So the
// bytes are the whole machine's: another process reading the same mount
// adds to them. mountstats lists only the mounts of umbra's mount
// namespace, a container's own in a container. The same NFS export mounted
// twice shares one superblock by default, so an export counts once. An SMB
// share used by several sessions lists each session's counters, which add.
//
// Any other file system, FUSE and virtiofs among them, has no such counter.
// Then no mount is read, and the bytes are absent.
//
//   const NetworkMountBytes start = ReadNetworkMounts();
//   ... the phase ...
//   const auto bytes = NetworkGrowth(start,
//   ReadNetworkMounts());

#pragma once

#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// The bytes a network mount moved: since it was mounted, or over a span.
struct MountBytes {
  // The bytes read from the server.
  quantity::Bytes read;
  // The bytes written to the server.
  quantity::Bytes written;

  friend bool operator==(const MountBytes&, const MountBytes&) = default;
};

// The bytes each network mount moved since it was mounted, by its export:
// "fileserver:/scenes" for NFS, "\\fileserver\scenes" for SMB.
using NetworkMountBytes = std::map<std::string, MountBytes, std::less<>>;

// Returns the server bytes of each nfs and nfs4 mount of a
// /proc/self/mountstats text. Other mounts are left out.
[[nodiscard]] NetworkMountBytes ParseNfsMountStats(std::string_view text);

// Returns the time the servers of a /proc/self/mountstats text's nfs and
// nfs4 mounts took on READ and WRITE requests, summed over the mounts: the
// execute time of those requests' lines. It returns none without an NFS
// mount.
[[nodiscard]] std::optional<std::chrono::milliseconds> ParseNfsExecuteTime(
    std::string_view text);

// Returns the bytes of each share of a /proc/fs/cifs/Stats text, summed
// over the share's sessions.
[[nodiscard]] NetworkMountBytes ParseCifsStats(std::string_view text);

// Returns the bytes of the machine's NFS and SMB mounts now. A file that
// cannot be read gives no mount.
[[nodiscard]] NetworkMountBytes ReadNetworkMounts();

// Returns the bytes the mounts moved from `start` to `end`, summed over
// every mount. A mount absent at the start counts from 0. A mount absent
// at the end, or a counter that fell, gives 0. It returns none when
// neither sample has a mount.
[[nodiscard]] std::optional<MountBytes> NetworkGrowth(
    const NetworkMountBytes& start, const NetworkMountBytes& end);

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
