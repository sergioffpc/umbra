// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The acceleration structure cases measure what a device's commit costs. A
// commit builds, rebuilds or refits the structures of a scene. Every device
// runs these cases. The CPU's run in
// benchmarks/device/cpu/cpu_device_benchmark.cc, and the GPU's in
// benchmarks/device/gpu/module_benchmark.cc.
// include/umbra/device/memory/accel_update.h owns the theory of the structures.
// It also says when a device refits rather than rebuilds.
// include/umbra/contract/metric/commit_figures.h says what each reported figure
// means.
//
// Each case times one commit of a synthetic scene (benchmarks/fixtures/
// scenes.h). Each iteration makes its device outside the timed region. The
// host's clock times Commit alone, as manual time. There are three cases:
//
// - Build: the scene's first commit. The device builds one BLAS over the
//   prototype's triangles, for tracing alone, and the TLAS over the
//   instances. Every render pays this at its first commit. Every edit to the
//   topology pays it for the structures it rebuilds.
// - Rebuild: the next commit, which moves the points. The device rebuilds
//   the BLAS so that it can be refitted (AccelUpdate::kRebuildToRefit), and
//   rebuilds the TLAS. An animated mesh pays this at its first frame that
//   moves.
// - Refit: the commit after that, which moves the points again. The device
//   refits the BLAS (AccelUpdate::kRefit) and rebuilds the TLAS. An animated
//   mesh pays this at every later frame, up to kMaxRefits in a row.
//
// The points move by 1 cm per commit, a translation. A refit visits every
// node, whatever the motion. So its cost depends on how many points move,
// not on how far. The distance decides how loose the refitted boxes grow.
// Loose boxes slow the render, not the commit, and these cases do not
// measure them.
//
// The copy case times the copy step of a commit, not the whole commit. It
// commits a scene of many small prototypes for the first time. Each
// prototype is the same cloud of 12 triangles. A quick size has 10 k
// prototypes and a full size 100 k. The commit's CommitFigures::copy_time is
// each iteration's time. A scene of props makes many small copies. Its copy
// time is the cost of making and filling many small arrays. A single large
// mesh's copy time is the cost of moving its bytes.
//
// Before its timed loop, a case warms up the device kind with three commits
// on a device of its own: a build, a rebuild and a refit. The copy case warms
// up with its one commit. A process's first commit pays for the library's
// threads, its kernels and the pages of the scene's arrays. No render pays
// for them twice. These commits replace the micro default of a 0.5 s warm-up.
//
// A repetition times a fixed number of commits: 20 at a quick size and 3 at
// a full one. The copy case times 20 at both. A fixed count is needed
// because a GPU device takes far longer to make than to commit a quick
// scene. A minimum time of commits would make thousands of devices. Every
// iteration checks that its commit did what the case names. The case fails
// otherwise.
//
// Each case reports these figures per commit:
//
// - structures_seconds and tlas_seconds: the device's own
//   CommitFigures::structures_time and tlas_time;
// - held_bytes: what the device holds after the commit;
// - mtris_per_second: the prototype's triangles per second of the whole
//   commit, in millions.
//
// The mtris_per_second figure counts the triangles the BLAS is built or
// refitted over. Each instance only adds a leaf to the TLAS. The copy case
// reports commit_seconds, the whole commit's time, and held_bytes.
//
// The quick sizes run in every suite: a cloud of 100 k triangles, and 16
// instances of 1 k. The full sizes run only in the full suite
// (bench::FullSuite): clouds of 1 M and 10 M triangles, and 256 instances of
// 100 k.

#pragma once

#include <expected>
#include <functional>
#include <memory>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/device/pipeline/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// Makes a device that holds nothing, or says why it cannot.
using DeviceMaker =
    std::function<std::expected<std::unique_ptr<Device>, base::core::Error>()>;

// Registers every case on the devices `make` gives, and returns true. A file
// registers the cases as it initializes a constant with the result. The
// cases are:
//
// - build, rebuild and refit, of the cloud and the instanced cloud, at every
//   size. Each is named `<prefix>Build`, `<prefix>Rebuild` or
//   `<prefix>Refit`, then the scene and its sizes, as in
//   "BM_CpuRefit/cloud/triangles:100000";
// - copy, at every size, named `<prefix>Copy/prototypes`, then its sizes.
bool RegisterCommitCases(std::string_view prefix, const DeviceMaker& make);

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
