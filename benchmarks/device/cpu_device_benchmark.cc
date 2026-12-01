// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of a CPU device's commit (see
// include/umbra/device/cpu/cpu_device.h). BM_CommitPlane times the first
// commit of the plane fixture, two triangles and a camera, on a device that
// holds nothing: what a commit costs beyond its geometry, the copy of the
// change set into the device's memory and the build of one bottom-level and
// one top-level BVH. Every render pays it at its first commit whatever the
// scene, so it is the floor under the commit time of any scene.

#include <benchmark/benchmark.h>

#include <expected>
#include <optional>

#include "fixtures/scenes.h"
#include "micro.h"
#include "umbra/core/error.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/ext/embree/embree.h"

namespace umbra::device::cpu {
namespace {

void BM_CommitPlane(benchmark::State& state) {
  if (!ext::embree::Initialize().has_value()) {
    state.SkipWithError("Embree cannot be initialized");
    return;
  }
  const fixtures::Scene scene = fixtures::Plane();
  std::optional<CpuDevice> device;
  for (auto _ : state) {
    // A fresh device for each commit, made and destroyed outside the timed
    // region: a second commit of the same additions would fail, since the
    // device already holds their ids.
    state.PauseTiming();
    device.emplace(0);
    state.ResumeTiming();
    const std::expected<void, core::Error> committed =
        device->Commit(scene.changes());
    state.PauseTiming();
    device.reset();
    state.ResumeTiming();
    if (!committed.has_value()) {
      state.SkipWithError("the commit failed");
      return;
    }
  }
  state.counters["triangles"] =
      benchmark::Counter(static_cast<double>(scene.triangles()));
}
BENCHMARK(BM_CommitPlane)->Apply(bench::Micro);

}  // namespace
}  // namespace umbra::device::cpu
