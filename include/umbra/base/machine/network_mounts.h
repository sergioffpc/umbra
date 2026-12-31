// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads how many bytes the machine moved to and from its file servers.
//
// The problem. A directory may be on a server across the network, through NFS
// or SMB, the two common ways to share one. A read there never goes to a disk
// of this machine, so the counters of disk traffic do not see it
// (include/umbra/base/machine/io_wait.h). A scene loaded from NFS would show
// 0 bytes read, though the load waits on the network. But the kernel also
// counts the bytes of each network mount. This file reads those counters. What
// a mount is, is in include/umbra/base/machine/file_system.h.
//
// NFS. /proc/self/mountstats has a block of lines per mount. The line `bytes:`
// of an nfs or nfs4 mount holds eight counters:
//
//   device fileserver:/scenes mounted on /mnt/scenes with fstype nfs4 ...
//       bytes:  1000 200 30 4 5000 600 2 1
//
// - The first four are what programs read and wrote. A read served from memory
//   counts there too.
// - The fifth and the sixth are what crossed the network: here, 5000 bytes read
//   from the server and 600 written to it. These are the two this file takes.
//
// The block also has a line per kind of request. On the lines READ and WRITE,
// the eighth counter is the time, in ms, that the requests took, from when each
// was made until it was done. So it tells how long the mount kept its readers
// and writers waiting. Requests overlap, and each one counts its own time.
//
// SMB. /proc/fs/cifs/Stats has a block per share, when the kernel has the
// module for SMB, called cifs. Since version 2 of SMB, one line holds the
// bytes:
//
//   1) \\fileserver\scenes
//   SMBs: 81
//   Bytes read: 104857600  Bytes written: 0
//
// Whose bytes. The counters belong to the mount, not to a program. So another
// program that reads the same mount adds to them. Three details follow from how
// Linux keeps them:
//
// - The NFS file lists only the mounts that umbra sees. In a container, those
//   are the container's.
// - A directory of an NFS server that is mounted twice usually has one set of
//   counters, listed twice. So it counts once.
// - A share of an SMB server used through several sessions has counters for
//   each session, which add up.
//
// Other file systems, FUSE and virtiofs among them, have no such counters. On a
// machine with neither NFS nor SMB, the bytes are absent.
//
//   const NetworkMountBytes start = ReadNetworkMounts();
//   ... the phase ...
//   const auto bytes = NetworkGrowth(start, ReadNetworkMounts());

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
// nfs4 mounts took on READ and WRITE requests, summed over the requests and
// the mounts. The kernel calls it the execute time. It returns none without
// an NFS mount.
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
