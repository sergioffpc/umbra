// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The acceleration structure cases every device runs; what each measures,
// and why, is in benchmarks/device/commit_cases.h.

#include "device/commit_cases.h"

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
#include "umbra/core/error.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/device.h"
#include "umbra/device/render_data.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

namespace umbra::device {
namespace {

// The commit a case times.
enum class Step : std::uint8_t {
  // The scene's first commit.
  kBuild,
  // The next, which moves the points for the first time.
  kRebuild,
  // The one after it, which moves them again.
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

// What adds `scene` without its light: the shape of a light has a structure of
// its own, and these cases time the prototype's alone. Valid while the scene
// lives.
ChangeSet WithoutLight(const fixtures::Scene& scene) {
  ChangeSet changes;
  changes.ids = {.prototypes = 1, .cameras = 1};
  changes.prototypes.added = scene.changes().prototypes.added;
  changes.cameras.added = scene.changes().cameras.added;
  return changes;
}

// The update that moves the points of a scene's prototype by `offset`
// meters along x: a kPoints update of prototype 0, whose ids stay those of
// WithoutLight. As fixtures::Scene, it points into its own members, so it is
// neither copied nor moved.
class MovedPoints {
 public:
  MovedPoints(const fixtures::Scene& scene, float offset)
      : points_(scene.points().begin(), scene.points().end()),
        samples_{points_} {
    for (Float3& point : points_) {
      point.value =
          point.value + math::Vectorf<math::Object>(offset, 0.0F, 0.0F);
    }
    const Prototype& added = scene.changes().prototypes.added.front();
    UpdatedPrototype& update = updates_.at(0);
    update.prototype.id = added.id;
    update.prototype.path = added.path;
    update.prototype.points = samples_;
    update.changes = ChangeFlags::kPoints;
    changes_.ids = WithoutLight(scene).ids;
    changes_.prototypes.updated = updates_;
  }
  MovedPoints(const MovedPoints&) = delete;
  MovedPoints& operator=(const MovedPoints&) = delete;
  MovedPoints(MovedPoints&&) = delete;
  MovedPoints& operator=(MovedPoints&&) = delete;
  ~MovedPoints() = default;

  // The change set to commit; valid while this lives.
  [[nodiscard]] const ChangeSet& changes() const { return changes_; }

 private:
  // The moved points, one motion sample.
  std::vector<Float3> points_;
  // A view of points_.
  std::array<std::span<const Float3>, 1> samples_;
  // The one update, of prototype 0.
  std::array<UpdatedPrototype, 1> updates_;
  // Views of the members above.
  ChangeSet changes_;
};

// The scene of the copy case: `count` prototypes, each the prototype of a
// scene under an id and a path of its own, and the scene's camera. Every
// prototype's views point into the scene's arrays, which a device copies
// once per prototype as it would distinct meshes. It points into its own
// members, so it is neither copied nor moved.
class ManyPrototypes {
 public:
  ManyPrototypes(const fixtures::Scene& scene, std::uint32_t count) {
    const Prototype& prototype = scene.changes().prototypes.added.front();
    paths_.reserve(count);
    prototypes_.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
      paths_.push_back("/Bench/Mesh" + std::to_string(index));
      Prototype& added = prototypes_.emplace_back(prototype);
      added.id = PrototypeId{index};
      added.path = paths_.back();
    }
    changes_.ids = {.prototypes = count, .cameras = 1};
    changes_.prototypes.added = prototypes_;
    changes_.cameras.added = scene.changes().cameras.added;
  }
  ManyPrototypes(const ManyPrototypes&) = delete;
  ManyPrototypes& operator=(const ManyPrototypes&) = delete;
  ManyPrototypes(ManyPrototypes&&) = delete;
  ManyPrototypes& operator=(ManyPrototypes&&) = delete;
  ~ManyPrototypes() = default;

  // The change set to commit; valid while this and the scene live.
  [[nodiscard]] const ChangeSet& changes() const { return changes_; }

 private:
  // The path of each prototype.
  std::vector<std::string> paths_;
  // The prototypes, their paths views of paths_.
  std::vector<Prototype> prototypes_;
  // Views of the members above and of the scene's camera.
  ChangeSet changes_;
};

// The scene of `kind` at the sizes of `state`'s arguments.
fixtures::Scene MakeScene(const benchmark::State& state, SceneKind kind) {
  if (kind == SceneKind::kCloud) {
    return fixtures::Cloud(static_cast<std::uint32_t>(state.range(0)));
  }
  return fixtures::Instanced(static_cast<std::uint32_t>(state.range(0)),
                             static_cast<std::uint32_t>(state.range(1)));
}

// Whether `figures`, of a commit of a scene of one prototype, did what
// `step` names to its BLAS.
bool DidStep(const CommitFigures& figures, Step step) {
  if (step == Step::kRefit) {
    return figures.structures_refit == 1 && figures.structures_rebuilt == 0;
  }
  return figures.structures_rebuilt == 1 && figures.structures_refit == 0;
}

// The commits of `step` in order: those before it, untimed, then it.
std::vector<const ChangeSet*> CommitsUpTo(Step step, const ChangeSet& build,
                                          const ChangeSet& rebuild,
                                          const ChangeSet& refit) {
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

// A device of `make` that committed `commits` in order, or null, with
// `state` skipped, when it cannot be made or a commit fails.
std::unique_ptr<Device> MakeAndCommit(
    benchmark::State& state, const DeviceMaker& make,
    std::span<const ChangeSet* const> commits) {
  auto device = make();
  if (!device.has_value()) {
    // Skipped, not failed, when the machine has no such device: it has
    // nothing to time. Any other failure fails the case.
    if (device.error().code() == core::ErrorCode::kUnavailable) {
      state.SkipWithMessage(std::string(device.error().message()));
    } else {
      state.SkipWithError(std::string(device.error().message()));
    }
    return nullptr;
  }
  for (const ChangeSet* changes : commits) {
    const std::expected<void, core::Error> committed =
        (*device)->Commit(*changes);
    if (!committed.has_value()) {
      state.SkipWithError(std::string(committed.error().message()));
      return nullptr;
    }
  }
  return *std::move(device);
}

// Times the commit of `step` of the scene of `kind`, on a new device of
// `make` per iteration.
void RunCommitCase(benchmark::State& state, const DeviceMaker& make,
                   SceneKind kind, Step step) {
  const fixtures::Scene scene = MakeScene(state, kind);
  const ChangeSet build = WithoutLight(scene);
  const MovedPoints moved(scene, kStride);
  const MovedPoints moved_again(scene, 2.0F * kStride);
  const std::vector<const ChangeSet*> warm_up =
      CommitsUpTo(Step::kRefit, build, moved.changes(), moved_again.changes());
  const std::vector<const ChangeSet*> commits =
      CommitsUpTo(step, build, moved.changes(), moved_again.changes());

  if (MakeAndCommit(state, make, warm_up) == nullptr) {
    return;
  }

  std::chrono::duration<double> structures_time{};
  std::chrono::duration<double> tlas_time{};
  std::chrono::duration<double> commit_time{};
  std::uint64_t held_bytes = 0;
  for (auto _ : state) {
    std::unique_ptr<Device> device = MakeAndCommit(
        state, make, std::span(commits).first(commits.size() - 1));
    if (device == nullptr) {
      return;
    }
    const auto start = std::chrono::steady_clock::now();
    const std::expected<void, core::Error> committed =
        device->Commit(*commits.back());
    const std::chrono::duration<double> elapsed =
        std::chrono::steady_clock::now() - start;
    state.SetIterationTime(elapsed.count());
    if (!committed.has_value()) {
      state.SkipWithError(std::string(committed.error().message()));
      return;
    }
    const CommitFigures figures = device->last_commit();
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
      static_cast<double>(held_bytes), benchmark::Counter::kDefaults,
      benchmark::Counter::kIs1024);
  if (commit_time.count() > 0.0) {
    state.counters["mtris_per_second"] = benchmark::Counter(
        static_cast<double>(scene.prototype_triangles()) *
        static_cast<double>(state.iterations()) / commit_time.count() / 1e6);
  }
}

// Times the copy of the first commit of `state.range(0)` prototypes, each a
// cloud of `state.range(1)` triangles, on a new device of `make` per
// iteration: the commit's copy_time is the iteration's time.
void RunCopyCase(benchmark::State& state, const DeviceMaker& make) {
  const auto count = static_cast<std::uint32_t>(state.range(0));
  const fixtures::Scene scene =
      fixtures::Cloud(static_cast<std::uint32_t>(state.range(1)));
  const ManyPrototypes prototypes(scene, count);
  const std::array<const ChangeSet*, 1> commit = {&prototypes.changes()};

  if (MakeAndCommit(state, make, commit) == nullptr) {
    return;
  }

  std::chrono::duration<double> commit_time{};
  std::uint64_t held_bytes = 0;
  for (auto _ : state) {
    std::unique_ptr<Device> device = MakeAndCommit(state, make, {});
    if (device == nullptr) {
      return;
    }
    const auto start = std::chrono::steady_clock::now();
    const std::expected<void, core::Error> committed =
        device->Commit(prototypes.changes());
    const std::chrono::duration<double> elapsed =
        std::chrono::steady_clock::now() - start;
    if (!committed.has_value()) {
      state.SkipWithError(std::string(committed.error().message()));
      return;
    }
    const CommitFigures figures = device->last_commit();
    if (figures.structures_rebuilt != count) {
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
      static_cast<double>(held_bytes), benchmark::Counter::kDefaults,
      benchmark::Counter::kIs1024);
}

// A scene and the sizes it runs at, as a case's name gives them.
struct Sizes {
  // The scene.
  SceneKind kind;
  // Its name in the case's.
  std::string_view name;
  // Whether they are the full suite's alone (bench::FullSuite).
  bool full;
  // Each argument's name.
  std::vector<std::string> arg_names;
  // The arguments of each size.
  std::vector<std::vector<std::int64_t>> args;
  // The commits each repetition times.
  benchmark::IterationCount iterations;
};

// The commits a repetition of a quick size times, and of a full one. A
// fixed count, since each iteration makes a device, which takes far longer
// than the commit it times on a GPU: left to itself, Google Benchmark would
// make thousands of devices to gather its minimum time of commits.
constexpr benchmark::IterationCount kQuickIterations = 20;
constexpr benchmark::IterationCount kFullIterations = 3;

// The minimum time of Google Benchmark's own warm-up, short enough that it
// runs a single iteration: the warm-up commits of RunCommitCase stand in for
// it, which would otherwise run for 0.5 s of commits. Google Benchmark
// reads a case's warm-up only when the case has a minimum time of its own,
// which its fixed iterations then override.
constexpr double kWarmUpSeconds = 1e-9;
constexpr double kMinSeconds = 0.5;

// The prototypes of the copy case at a quick size and at a full one, and
// the triangles of each: a scene of many small meshes, as a set dressed
// with props, whose copy makes many small arrays rather than a few large
// ones.
constexpr std::int64_t kQuickPrototypes = 10'000;
constexpr std::int64_t kFullPrototypes = 100'000;
constexpr std::int64_t kPrototypeTriangles = 12;

// Every scene at every size; see commit_cases.h.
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

}  // namespace umbra::device
