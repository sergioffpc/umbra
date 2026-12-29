// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A build of umbra: one version of umbra, compiled from one commit. This file
// owns the type, and what makes two builds the same.
//
// Why the version is not enough. A version such as 0.6.1 names a release. But
// between two releases, umbra is compiled from many commits, and they all
// carry the same version. Two programs that both say 0.6.1 may then compute a
// pixel in two different ways. The commit tells them apart, because it names
// the exact state of the sources. So the two always travel together, as a
// Build (docs/adr/0069-quantities-carry-their-unit.md, rule 9).
//
// Where a build matters. umbra may split one image among several machines, and
// add up what they render. It may also stop halfway through an image, and go
// on later. Either way the parts must come from the same code, or the image
// mixes the results of two programs. So umbra compares builds, or records
// them, in four places:
//
// - Two machines that connect tell each other their build. If the builds
//   differ, they refuse to work together
//   (include/umbra/network/transport/transport.h,
//   docs/adr/0031-a-cluster-runs-one-build-of-umbra.md).
// - The machine that leads a render, the coordinator node, announces its build
//   on the network, for people who look at what runs there
//   (include/umbra/network/discovery/cluster.h).
// - A checkpoint, the file from which a stopped render goes on, records the
//   build that wrote it. Only that build goes on from it
//   (include/umbra/coordinator/checkpoint/checkpoint_file.h).
// - The report of a render records the build that rendered it.
//
// What a build cannot tell. The commit is all that a Build knows of the
// sources. When someone compiles umbra with changes that they have not
// committed, git cannot name those changes. The commit then ends in "-dirty",
// which says that there were some, and not which. So two builds of one commit
// with different uncommitted changes count as the same Build. So do two builds
// made outside a git checkout, where the commit is "unknown".
//
// Full and abbreviated. git names a commit by a hash of 40 hexadecimal digits.
// A Build holds it in full. A checkpoint and a report record it abbreviated,
// to its first 12 digits, as people quote one. For example, the commit
//
//   0123456789abcdef0123456789abcdef01234567-dirty
//
// is recorded as
//
//   0123456789ab-dirty
//
// A build read back from a checkpoint therefore has a short commit, and this
// program's own build has a full one. To compare them, the code abbreviates
// both first.

#pragma once

#include <string>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core {

// One version of umbra, built from one commit.
struct Build {
  // The version of umbra, "MAJOR.MINOR.PATCH"
  // (include/umbra/base/core/version.h).
  // NOLINTNEXTLINE(custom-umbra-unit-field): a Build is the type of a version.
  std::string version;
  // The commit the build comes from: a full hash. "-dirty" follows the hash
  // when tracked files had uncommitted changes. It is "unknown" outside a
  // git checkout.
  // NOLINTNEXTLINE(custom-umbra-unit-field): a Build is the type of a commit.
  std::string commit;

  // Whether both the version and the commit are equal: the same build.
  [[nodiscard]] bool operator==(const Build&) const = default;
};

// Returns the build of this binary. Its version is Version's. Its commit is
// the one that the build system read from git as it compiled the binary
// (cmake/UmbraBuildInfo.cmake).
[[nodiscard]] Build ThisBuild();

// Returns `build` with its commit as a checkpoint and a report record it:
// - the hash is cut to its first 12 hexadecimal digits;
// - "-dirty" still follows it when the build had uncommitted changes;
// - an unknown commit is empty.
//
// A build already abbreviated stays as it is.
[[nodiscard]] Build Abbreviated(const Build& build);

// Returns `build` as people read it: "umbra 0.4.0 built from 1a2b3c...".
[[nodiscard]] std::string FormatBuild(const Build& build);

}  // namespace umbra::base::core

UMBRA_ASSUME_NONNULL_END
