// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The commit cases: how long a device takes to commit a scene. Every device
// runs them. The CPU's run in benchmarks/device/cpu/cpu_device_benchmark.cc,
// and the GPU's in benchmarks/device/gpu/module_benchmark.cc.
//
// What a commit costs. At each frame, a device copies what changed in the scene
// into its own memory, and brings its acceleration structures up to date
// (include/umbra/device/pipeline/device.h). An acceleration structure is a tree
// of boxes around the triangles, which lets a ray skip most of them. Each
// device has one structure per prototype, the BLAS, and one over all the
// instances, the TLAS. A prototype is a shape, and an instance is one place
// where it stands. include/umbra/device/memory/accel_update.h owns these
// structures, and says when a device refits one rather than rebuild it. To
// rebuild makes the whole tree again. To refit keeps the tree, and only makes
// its boxes fit the points that moved.
//
// Three cases time one commit each, of a synthetic scene
// (benchmarks/fixtures/scenes.h). They are the first three commits of a mesh
// that moves:
//
// - Build: the scene's first commit. The device builds the BLAS of the
//   prototype, made for tracing alone, and the TLAS. Every render pays this at
//   its first commit. Every edit to the topology, that is, to which triangles
//   there are, pays it for the structures it rebuilds.
// - Rebuild: the next commit, which moves the points. The device rebuilds the
//   BLAS so that it can be refitted (AccelUpdate::kRebuildToRefit), and
//   rebuilds the TLAS. An animated mesh pays this at its first frame that
//   moves.
// - Refit: the commit after that, which moves the points again. The device
//   refits the BLAS (AccelUpdate::kRefit) and rebuilds the TLAS. An animated
//   mesh pays this at every later frame, up to kMaxRefits in a row.
//
// At each commit, every point moves by the same 1 cm. A refit visits every node
// of the tree, however far the points move. So its cost depends on how many
// points there are, not on the distance. The distance decides how loose the
// refitted boxes grow. Loose boxes slow the render, not the commit, and these
// cases do not measure them.
//
// The copy case times only one step of a commit, the copy into the device's
// memory. It commits a scene of many small prototypes for the first time, each
// the same cloud of 12 triangles. A quick size has 10,000 prototypes, and a
// full size 100,000. A scene full of props is like this. Its copy time is the
// cost of making and filling many small arrays. The copy time of a single large
// mesh is instead the cost of moving its bytes. Each iteration's time is the
// commit's CommitFigures::copy_time.
//
// What is timed. Each iteration makes a device of its own, outside the timed
// region. The host's clock times Commit alone, and the case gives Google
// Benchmark that time (manual time).
//
// The warm-up. A process's first commit also pays for the threads and the
// kernels of the library that builds the structures, and for the first use of
// the scene's memory. No render pays for them twice. So before its timed loop,
// a case makes three commits on a device apart: a build, a rebuild and a refit.
// The copy case makes its one commit. These commits replace the 0.5 s warm-up
// of the other micro benchmarks.
//
// How many commits. A repetition times a fixed number of commits: 20 at a quick
// size and 3 at a full one. The copy case times 20 at both. A GPU device takes
// far longer to make than to commit a quick scene. Left to gather a minimum
// time of commits, Google Benchmark would make thousands of devices. Every
// iteration checks that its commit did what the case names, and the case fails
// otherwise.
//
// Each case but the copy case reports these figures per commit
// (include/umbra/contract/metric/commit_figures.h):
//
// - structures_seconds and tlas_seconds: the time of the BLAS and of the TLAS,
//   as the device measured them (CommitFigures::structures_time and tlas_time);
// - held_bytes: what the device holds after the commit;
// - mtris_per_second: the prototype's triangles over the time of the whole
//   commit, in millions per second.
//
// The mtris_per_second figure counts the triangles that the BLAS is built or
// refitted over, once each. An instance adds only a leaf to the TLAS. The copy
// case reports commit_seconds, the whole commit's time, and held_bytes.
//
// The quick sizes run in every suite: a cloud of 100,000 triangles, and 16
// instances of a cloud of 1000. The full sizes run only in the full suite
// (bench::FullSuite): clouds of 1 and 10 million triangles, and 256 instances
// of a cloud of 100,000.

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
