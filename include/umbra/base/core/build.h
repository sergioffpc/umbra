// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A build of umbra (GLOSSARY.md, "Build"): one version of umbra, built from
// one commit. This file owns the type. A version and a commit travel
// together as a Build, wherever they appear
// (docs/adr/0069-quantities-carry-their-unit.md, rule 9):
//
// - each greeting of a connection carries one, so that two builds refuse
//   each other (include/umbra/network/transport/transport.h,
//   docs/adr/0031-a-cluster-runs-one-build-of-umbra.md);
// - a coordinator node announces its own to people who browse the network
//   (include/umbra/network/discovery/cluster.h);
// - a checkpoint records the build that wrote it, so that only that build
//   resumes the run (include/umbra/coordinator/checkpoint/checkpoint_file.h);
// - a run's stats report records the build that rendered it.
//
// A Build's own two strings are the only place where a version and a
// commit stand as text.
//
// The commit is all that a Build knows of the sources. Two builds of one
// commit with uncommitted changes are the same Build: each commit ends in
// "-dirty". So are two builds outside a git checkout, each "unknown".
//
// A Build holds its commit in full, as git names it. A checkpoint and a
// report record the commit abbreviated, as people quote one. Abbreviated
// gives that form. A build read back from a checkpoint holds its commit
// abbreviated, so a comparison with it abbreviates both sides.

#pragma once

#include <string>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core {

// One version of umbra, built from one commit.
struct Build {
  // The version of umbra, "MAJOR.MINOR.PATCH"
  // (include/umbra/base/core/version.h).
  // NOLINTNEXTLINE(umbra-unit-field): a Build is the type of a version.
  std::string version;
  // The commit the build comes from: a full hash. "-dirty" follows the hash
  // when tracked files had uncommitted changes. It is "unknown" outside a
  // git checkout.
  // NOLINTNEXTLINE(umbra-unit-field): a Build is the type of a commit.
  std::string commit;

  // Whether both the version and the commit are equal: the same build.
  [[nodiscard]] bool operator==(const Build&) const = default;
};

// The build of this binary. Its version is Version's. Its commit is the one
// the build system read as it built the binary
// (cmake/UmbraBuildInfo.cmake).
[[nodiscard]] Build ThisBuild();

// `build` with its commit as a checkpoint and a report record it:
// - the hash is cut to its first 12 hexadecimal digits;
// - "-dirty" still follows it when the build had uncommitted changes;
// - an unknown commit is empty.
//
// A build already abbreviated stays as it is.
[[nodiscard]] Build Abbreviated(const Build& build);

// `build` as people read it: "umbra 0.4.0 built from 1a2b3c...".
[[nodiscard]] std::string FormatBuild(const Build& build);

}  // namespace umbra::base::core

UMBRA_ASSUME_NONNULL_END
