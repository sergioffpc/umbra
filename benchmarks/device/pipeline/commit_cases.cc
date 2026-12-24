// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The commit cases that every device runs.
// benchmarks/device/pipeline/commit_cases.h says what each measures, and why.
//
// 1. RegisterCommitCases registers each case at each size of the suite that
//    runs.
// 2. A case of a step builds its scene once, and three change sets from it: the
//    first adds the scene, the second moves its points, and the third moves
//    them again.
// 3. Each iteration makes a device, and commits every change set before the
//    step's, untimed. Then it times the commit of the step's own change set.
// 4. The iteration reads the figures of that commit, and fails the case when
//    the device did not build, rebuild or refit as the step says.
// 5. The copy case has one change set, of many prototypes. Its time is the copy
//    time that the device itself measured.

#include "device/pipeline/commit_cases.h"

#include <benchmark/benchmark.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fixtures/scenes.h"
#include "micro.h"
#include "umbra/base/core/error.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::device::pipeline {
namespace {

// The commit a case times.
enum class Step : std::uint8_t {
  // The scene's first commit.
  kBuild,
  // The next commit, which moves the points for the first time.
  kRebuild,
  // The commit after that, which moves the points again.
  kRefit,
};

// The scene a case commits.
enum class SceneKind : std::uint8_t {
  // fixtures::Cloud, of its first argument's triangles.
  kCloud,
  // fixtures::Instanced, of its first argument's instances of its second's
  // triangles.
  kInstanced,
};

// How far the points move along x at each commit, in meters.
constexpr float kStride = 0.01F;

// Returns the change set that adds `scene` without its light. A light's shape
// has a structure of its own, and these cases time the prototype's alone. The
// change set is valid while the scene lives.
contract::prim::ChangeSet WithoutLight(const fixtures::Scene& scene) {
  contract::prim::ChangeSet changes;
  changes.ids.prototypes =
      contract::prim::IdCount<contract::prim::PrototypeId>(1);
  changes.ids.cameras = contract::prim::IdCount<contract::prim::CameraId>(1);
  changes.prototypes.added = scene.changes().prototypes.added;
  changes.cameras.added = scene.changes().cameras.added;
  return changes;
}

// The update that moves the points of a scene's prototype by `offset` meters
// along x. It is a kPoints update of prototype 0, with the ids of
// WithoutLight. Like fixtures::Scene, it points into its own members, so it is
// neither copied nor moved.
class MovedPoints {
 public:
  MovedPoints(const fixtures::Scene& scene, float offset)
      : points_(scene.points().begin(), scene.points().end()),
        samples_{points_} {
    for (contract::prim::Float3& point : points_) {
      point.value = point.value +
                    base::math::Vectorf<base::math::Object>(offset, 0.0F, 0.0F);
    }
    const contract::prim::Prototype& added =
        scene.changes().prototypes.added.front();
    contract::prim::UpdatedPrototype& update = updates_.at(0);
    update.prototype.id = added.id;
    update.prototype.path = added.path;
    update.prototype.points = samples_;
    update.changes = contract::prim::ChangeFlags::kPoints;
    changes_.ids = WithoutLight(scene).ids;
    changes_.prototypes.updated = updates_;
  }
  MovedPoints(const MovedPoints&) = delete;
  MovedPoints& operator=(const MovedPoints&) = delete;
  MovedPoints(MovedPoints&&) = delete;
  MovedPoints& operator=(MovedPoints&&) = delete;
  ~MovedPoints() = default;

  // The change set to commit, valid while this object lives.
  [[nodiscard]] const contract::prim::ChangeSet& changes() const {
    return changes_;
  }

 private:
  // The moved points, one motion sample.
  std::vector<contract::prim::Float3> points_;
  // A view of points_.
  std::array<std::span<const contract::prim::Float3>, 1> samples_;
  // The one update, of prototype 0.
  std::array<contract::prim::UpdatedPrototype, 1> updates_;
  // Views of the members above.
  contract::prim::ChangeSet changes_;
};

// The scene of the copy case: `count` prototypes and the scene's camera. Each
// prototype is the scene's prototype, under an id and a path of its own. Every
// prototype's views point into the scene's arrays. A device copies them once
// per prototype, as it would distinct meshes. This class points into its own
// members, so it is neither copied nor moved.
class ManyPrototypes {
 public:
  ManyPrototypes(const fixtures::Scene& scene, std::uint32_t count) {
    const contract::prim::Prototype& prototype =
        scene.changes().prototypes.added.front();
    paths_.reserve(count);
    prototypes_.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
      paths_.push_back("/Bench/Mesh" + std::to_string(index));
      contract::prim::Prototype& added = prototypes_.emplace_back(prototype);
      added.id = contract::prim::PrototypeId{index};
      added.path = paths_.back();
    }
    changes_.ids.prototypes =
        contract::prim::IdCount<contract::prim::PrototypeId>(count);
    changes_.ids.cameras = contract::prim::IdCount<contract::prim::CameraId>(1);
    changes_.prototypes.added = prototypes_;
    changes_.cameras.added = scene.changes().cameras.added;
  }
  ManyPrototypes(const ManyPrototypes&) = delete;
  ManyPrototypes& operator=(const ManyPrototypes&) = delete;
  ManyPrototypes(ManyPrototypes&&) = delete;
  ManyPrototypes& operator=(ManyPrototypes&&) = delete;
  ~ManyPrototypes() = default;

  // The change set to commit, valid while this object and the scene live.
  [[nodiscard]] const contract::prim::ChangeSet& changes() const {
    return changes_;
  }

 private:
  // The path of each prototype.
  std::vector<std::string> paths_;
  // The prototypes. Their paths are views of paths_.
  std::vector<contract::prim::Prototype> prototypes_;
  // Views of the members above and of the scene's camera.
  contract::prim::ChangeSet changes_;
};

// Builds the scene of `kind` at the sizes of `state`'s arguments.
fixtures::Scene MakeScene(const benchmark::State& state, SceneKind kind) {
  if (kind == SceneKind::kCloud) {
    return fixtures::Cloud(static_cast<std::uint32_t>(state.range(0)));
  }
  return fixtures::Instanced(static_cast<std::uint32_t>(state.range(0)),
                             static_cast<std::uint32_t>(state.range(1)));
}

// Whether a commit did to its BLAS what `step` names. `figures` are those of
// a commit of a scene of one prototype.
bool DidStep(const contract::metric::CommitFigures& figures, Step step) {
  if (step == Step::kRefit) {
    return figures.structures_refit.Value() == 1 &&
           figures.structures_rebuilt.Value() == 0;
  }
  return figures.structures_rebuilt.Value() == 1 &&
         figures.structures_refit.Value() == 0;
}

// The commits of `step` in order: the untimed ones before it, then itself.
std::vector<const contract::prim::ChangeSet*> CommitsUpTo(
    Step step, const contract::prim::ChangeSet& build,
    const contract::prim::ChangeSet& rebuild,
    const contract::prim::ChangeSet& refit) {
  switch (step) {
    case Step::kBuild:
      return {&build};
    case Step::kRebuild:
      return {&build, &rebuild};
    case Step::kRefit:
      return {&build, &rebuild, &refit};
  }
  return {};
}

// Makes a device with `make` and commits `commits` to it in order. Returns
// null, with `state` skipped, when the device cannot be made or a commit
// fails.
std::unique_ptr<Device> MakeAndCommit(
    benchmark::State& state, const DeviceMaker& make,
    std::span<const contract::prim::ChangeSet* const> commits) {
  auto device = make();
  if (!device.has_value()) {
    // A machine without such a device has nothing to time, so the case is
    // skipped. Any other failure fails the case.
    if (device.error().code() == base::core::ErrorCode::kUnavailable) {
      state.SkipWithMessage(std::string(device.error().message()));
    } else {
      state.SkipWithError(std::string(device.error().message()));
    }
    return nullptr;
  }
  for (const contract::prim::ChangeSet* changes : commits) {
    const std::expected<void, base::core::Error> committed =
        (*device)->Commit(*changes);
    if (!committed.has_value()) {
      state.SkipWithError(std::string(committed.error().message()));
      return nullptr;
    }
  }
  return *std::move(device);
}

// Times the commit of `step` of the scene of `kind`. Each iteration makes a
// new device with `make`.
void RunCommitCase(benchmark::State& state, const DeviceMaker& make,
                   SceneKind kind, Step step) {
  const fixtures::Scene scene = MakeScene(state, kind);
  const contract::prim::ChangeSet build = WithoutLight(scene);
  const MovedPoints moved(scene, kStride);
  const MovedPoints moved_again(scene, 2.0F * kStride);
  const std::vector<const contract::prim::ChangeSet*> warm_up =
      CommitsUpTo(Step::kRefit, build, moved.changes(), moved_again.changes());
  const std::vector<const contract::prim::ChangeSet*> commits =
      CommitsUpTo(step, build, moved.changes(), moved_again.changes());

  if (MakeAndCommit(state, make, warm_up) == nullptr) {
    return;
  }

  std::chrono::duration<double> structures_time{};
  std::chrono::duration<double> tlas_time{};
  std::chrono::duration<double> commit_time{};
  base::quantity::Bytes held_bytes;
  for (auto _ : state) {
    std::unique_ptr<Device> device = MakeAndCommit(
        state, make, std::span(commits).first(commits.size() - 1));
    if (device == nullptr) {
      return;
    }
    const auto start = std::chrono::steady_clock::now();
    const std::expected<void, base::core::Error> committed =
        device->Commit(*commits.back());
    const std::chrono::duration<double> elapsed =
        std::chrono::steady_clock::now() - start;
    state.SetIterationTime(elapsed.count());
    if (!committed.has_value()) {
      state.SkipWithError(std::string(committed.error().message()));
      return;
    }
    const contract::metric::CommitFigures figures = device->last_commit();
    if (!DidStep(figures, step)) {
      state.SkipWithError(
          "the commit did not build, rebuild or refit as named");
      return;
    }
    structures_time += figures.structures_time;
    tlas_time += figures.tlas_time;
    commit_time += elapsed;
    held_bytes = figures.held_bytes;
  }

  state.counters["structures_seconds"] = benchmark::Counter(
      structures_time.count(), benchmark::Counter::kAvgIterations);
  state.counters["tlas_seconds"] =
      benchmark::Counter(tlas_time.count(), benchmark::Counter::kAvgIterations);
  state.counters["held_bytes"] = benchmark::Counter(
      static_cast<double>(held_bytes.Value()), benchmark::Counter::kDefaults,
      benchmark::Counter::kIs1024);
  if (commit_time.count() > 0.0) {
    state.counters["mtris_per_second"] = benchmark::Counter(
        static_cast<double>(scene.prototype_triangles()) *
        static_cast<double>(state.iterations()) / commit_time.count() / 1e6);
  }
}

// Times the copy step of the first commit of `state.range(0)` prototypes. Each
// prototype is a cloud of `state.range(1)` triangles. Each iteration makes a
// new device with `make`, and the commit's copy_time is the iteration's time.
void RunCopyCase(benchmark::State& state, const DeviceMaker& make) {
  const auto count = static_cast<std::uint32_t>(state.range(0));
  const fixtures::Scene scene =
      fixtures::Cloud(static_cast<std::uint32_t>(state.range(1)));
  const ManyPrototypes prototypes(scene, count);
  const std::array<const contract::prim::ChangeSet*, 1> commit = {
      &prototypes.changes()};

  if (MakeAndCommit(state, make, commit) == nullptr) {
    return;
  }

  std::chrono::duration<double> commit_time{};
  base::quantity::Bytes held_bytes;
  for (auto _ : state) {
    std::unique_ptr<Device> device = MakeAndCommit(state, make, {});
    if (device == nullptr) {
      return;
    }
    const auto start = std::chrono::steady_clock::now();
    const std::expected<void, base::core::Error> committed =
        device->Commit(prototypes.changes());
    const std::chrono::duration<double> elapsed =
        std::chrono::steady_clock::now() - start;
    if (!committed.has_value()) {
      state.SkipWithError(std::string(committed.error().message()));
      return;
    }
    const contract::metric::CommitFigures figures = device->last_commit();
    if (figures.structures_rebuilt.Value() != count) {
      state.SkipWithError("the commit did not build every prototype");
      return;
    }
    state.SetIterationTime(figures.copy_time.count());
    commit_time += elapsed;
    held_bytes = figures.held_bytes;
  }

  state.counters["commit_seconds"] = benchmark::Counter(
      commit_time.count(), benchmark::Counter::kAvgIterations);
  state.counters["held_bytes"] = benchmark::Counter(
      static_cast<double>(held_bytes.Value()), benchmark::Counter::kDefaults,
      benchmark::Counter::kIs1024);
}

// A scene and the sizes it runs at, as a case's name gives them.
struct Sizes {
  // The scene.
  SceneKind kind;
  // The scene's part of the case's name.
  std::string_view name;
  // Whether the sizes run in the full suite alone (bench::FullSuite).
  bool full;
  // Each argument's name.
  std::vector<std::string> arg_names;
  // The arguments of each size.
  std::vector<std::vector<std::int64_t>> args;
  // The commits each repetition times.
  benchmark::IterationCount iterations;
};

// The commits a repetition times at a quick size, and at a full one. The
// count is fixed because each iteration makes a device. On a GPU, making the
// device takes far longer than the commit it times. Left to itself, Google
// Benchmark would make thousands of devices to gather its minimum time.
constexpr benchmark::IterationCount kQuickIterations = 20;
constexpr benchmark::IterationCount kFullIterations = 3;

// The minimum time of Google Benchmark's own warm-up, short enough to run a
// single iteration. The warm-up commits of RunCommitCase stand in for it.
// Otherwise it would run 0.5 s of commits. Google Benchmark reads a case's
// warm-up only when the case has a minimum time of its own. The case's fixed
// iterations then override that minimum time.
constexpr double kWarmUpSeconds = 1e-9;
constexpr double kMinSeconds = 0.5;

// The prototypes of the copy case at a quick size and at a full one, and the
// triangles of each. The scene has many small meshes, like a set dressed with
// props. Its copy makes many small arrays rather than a few large ones.
constexpr std::int64_t kQuickPrototypes = 10'000;
constexpr std::int64_t kFullPrototypes = 100'000;
constexpr std::int64_t kPrototypeTriangles = 12;

// Every scene at every size, as commit_cases.h lists them.
std::vector<Sizes> AllSizes() {
  return {
      {.kind = SceneKind::kCloud,
       .name = "cloud",
       .full = false,
       .arg_names = {"triangles"},
       .args = {{100'000}},
       .iterations = kQuickIterations},
      {.kind = SceneKind::kCloud,
       .name = "cloud",
       .full = true,
       .arg_names = {"triangles"},
       .args = {{1'000'000}, {10'000'000}},
       .iterations = kFullIterations},
      {.kind = SceneKind::kInstanced,
       .name = "instanced",
       .full = false,
       .arg_names = {"instances", "triangles"},
       .args = {{16, 1'000}},
       .iterations = kQuickIterations},
      {.kind = SceneKind::kInstanced,
       .name = "instanced",
       .full = true,
       .arg_names = {"instances", "triangles"},
       .args = {{256, 100'000}},
       .iterations = kFullIterations},
  };
}

}  // namespace

bool RegisterCommitCases(std::string_view prefix, const DeviceMaker& make) {
  constexpr std::array<std::pair<Step, std::string_view>, 3> kSteps = {{
      {Step::kBuild, "Build"},
      {Step::kRebuild, "Rebuild"},
      {Step::kRefit, "Refit"},
  }};
  for (const auto& [step, step_name] : kSteps) {
    for (const Sizes& sizes : AllSizes()) {
      if (sizes.full && !bench::FullSuite()) {
        continue;
      }
      const std::string name = std::string(prefix) + std::string(step_name) +
                               "/" + std::string(sizes.name);
      benchmark::Benchmark* registered = benchmark::RegisterBenchmark(
          name, [make, kind = sizes.kind, step](benchmark::State& state) {
            RunCommitCase(state, make, kind, step);
          });
      registered->ArgNames(sizes.arg_names)
          ->UseManualTime()
          ->Iterations(sizes.iterations)
          ->MinTime(kMinSeconds)
          ->MinWarmUpTime(kWarmUpSeconds)
          ->Unit(benchmark::kMillisecond)
          ->Apply(bench::Micro);
      for (const std::vector<std::int64_t>& args : sizes.args) {
        registered->Args(args);
      }
    }
  }

  benchmark::Benchmark* copy = benchmark::RegisterBenchmark(
      std::string(prefix) + "Copy/prototypes",
      [make](benchmark::State& state) { RunCopyCase(state, make); });
  copy->ArgNames({"prototypes", "triangles"})
      ->UseManualTime()
      ->Iterations(kQuickIterations)
      ->MinTime(kMinSeconds)
      ->MinWarmUpTime(kWarmUpSeconds)
      ->Unit(benchmark::kMillisecond)
      ->Apply(bench::Micro)
      ->Args({kQuickPrototypes, kPrototypeTriangles});
  if (bench::FullSuite()) {
    copy->Args({kFullPrototypes, kPrototypeTriangles});
  }
  return true;
}

}  // namespace umbra::device::pipeline
