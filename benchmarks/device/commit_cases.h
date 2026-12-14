// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The acceleration structure cases every device runs, the CPU's in
// benchmarks/device/cpu_device_benchmark.cc and the GPU's in
// benchmarks/device/gpu/module_benchmark.cc: what a device's commit costs
// to build, rebuild and refit the structures of a scene. The theory of
// those structures, and of when a device refits rather than rebuilds, is in
// include/umbra/device/accel_update.h; what each figure a case reports
// means is in include/umbra/device/commit_figures.h.
//
// Each case times one commit of a synthetic scene (benchmarks/fixtures/
// scenes.h) on a device made for the iteration, outside the timed region,
// on the host's clock around Commit alone (manual time):
//
// - Build, the first commit of the scene: one bottom-level structure built
//   over the prototype's triangles, for tracing alone, and the top level
//   over its instances. What every render pays at its first commit, and
//   the cost of every structure an edit to the topology rebuilds.
// - Rebuild, the next commit, which moves the points: the bottom level is
//   rebuilt to be refitted (AccelUpdate::kRebuildToRefit), and the top level
//   rebuilt. What an animated mesh pays at its first frame that moves.
// - Refit, the commit after it, which moves the points again: the bottom
//   level refitted (AccelUpdate::kRefit), the top level rebuilt. What an
//   animated mesh pays at every later frame, up to kMaxRefits in a row.
//
// The points move by a translation of a centimetre per commit: a refit
// visits every node whatever the motion, so its cost depends on how many
// points move, not on how far. How far they move decides how loose the
// refitted boxes grow, which slows the render, not the commit, and is not
// measured here.
//
// The copy case times the copy of a commit rather than the whole commit:
// the first commit of a scene of many small prototypes, the same cloud of
// 12 triangles under 10 k ids at a quick size and 100 k at a full one, each
// iteration timed by the commit's CommitFigures::copy_time. A scene of
// props makes many small copies, so its copy time is that of making and
// filling many small arrays, where a single large mesh's is that of moving
// its bytes.
//
// Before its timed loop, a case warms the device kind up with three commits on
// a device of its own, a build, a rebuild and a refit (the copy case with its
// one commit): the first commit of a process pays for the library's threads,
// its kernels and the pages of the scene's arrays, which no render pays twice.
// These replace the micro default of a 0.5 s warm-up, and a repetition times a
// fixed number of commits, 20 at a quick size and 3 at a full one (20 at both
// for the copy case): a GPU device takes far longer to make than to commit a
// quick scene, so a minimum time of commits would make thousands of devices.
// Every iteration checks that its commit did what the case names, and fails the
// case otherwise.
//
// Each case reports, per commit:
// - structures_seconds and top_level_seconds, the device's own
//   CommitFigures::structures_time and top_level_time;
// - held_bytes, what the device holds after the commit;
// - mtris_per_second, the prototype's triangles, the ones the bottom level
//   is built or refitted over, per second of the whole commit (each
//   instance only adds a leaf to the top level).
// The copy case reports commit_seconds, the whole commit's time, and
// held_bytes.
//
// The quick sizes, a cloud of 100 k triangles and 16 instances of 1 k, run
// in every suite; the full ones, clouds of 1 M and 10 M triangles and 256
// instances of 100 k, only in the full suite (bench::FullSuite).

#pragma once

#include <expected>
#include <functional>
#include <memory>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// Makes a device that holds nothing, or says why it cannot.
using DeviceMaker =
    std::function<std::expected<std::unique_ptr<Device>, core::Error>()>;

// Registers the build, rebuild and refit cases of the cloud and the
// instanced cloud, at every size, on the devices `make` gives, each named
// `<prefix>Build`, `<prefix>Rebuild` or `<prefix>Refit`, then the scene and
// its sizes: "BM_CpuRefit/cloud/triangles:100000"; and the copy case, at
// every size, named `<prefix>Copy/prototypes`, then its sizes. Returns
// true, so that a file registers them as it initializes a constant.
bool RegisterCommitCases(std::string_view prefix, const DeviceMaker& make);

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
