// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of opening a session
// (include/umbra/render/frontend/session/session.h): how long a render waits
// before its first frame can go to the devices. BM_SessionOpen times the two
// phases that turn a USD file into umbra's host copies, its own form of the
// scene:
//
// 1. The load. OpenUSD reads the stage's files, its layers, and combines them
//    into one scene.
// 2. The first frame's sync. Hydra, OpenUSD's framework for renderers, goes
//    through every prim, every object of the scene. umbra's render delegate
//    converts the meshes, instances, lights and cameras into host memory. It
//    dices each subdivision surface on the way: it cuts the smooth surface into
//    triangles (docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md).
//
// Why not a whole umbra. The macro benchmarks of `forge bench`
// (forge/bench_macro.py) measure the same phases in an umbra process. They pay
// umbra's start-up at every run: the loading of OpenUSD's plugins and the
// creation of the devices. This case opens the session again and again in one
// process. So its numbers are those of the phases alone. A long render pays the
// load once. It pays the sync at every frame, but after the first only for what
// changed.
//
// What is timed. The case adds no timer. The time of an iteration is the sum of
// the two phases' times, as the session measured them. `umbra render` reports
// the same figures in its stats
// (docs/adr/0023-phases-are-timed-and-reported.md). Each iteration opens a
// session on a fresh CPU device, and renders the first frame with the scene's
// /Render/open settings. It acts as a render node whose coordinator node, which
// hands out the work, has none to give. So the commit and the render that come
// after the sync cost little, and neither is in the time.
//
// The scenes are cloud, forest, subdiv and animated. forge/bench_scenes.py
// says what each holds, and generates them in build/bench/scenes/. `forge
// bench` generates them before it runs the cases.

#include <benchmark/benchmark.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "micro.h"
#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/bridge/ocio/ocio.h"
#include "umbra/base/bridge/oidn/oidn.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/bridge/opensubdiv/opensubdiv.h"
#include "umbra/base/bridge/openvdb/openvdb.h"
#include "umbra/base/bridge/osl/osl.h"
#include "umbra/base/bridge/usd/usd.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra::render::frontend::session {
namespace {

// The render settings of the case, as forge/bench_scenes.py names them.
constexpr std::string_view kOpenSettings = "/Render/open";

// The sample passes of a render node whose coordinator node hands out none.
// Every product's feed is empty, and no partial film is ever due
// (include/umbra/contract/pass/product_passes.h).
class NoPasses final : public contract::pass::ProductPasses,
                       contract::pass::PassFeed,
                       contract::product::FilmSchedule {
 public:
  [[nodiscard]] contract::pass::PassFeed* FeedOf(
      base::quantity::ProductIndex /*product*/) override {
    return this;
  }
  [[nodiscard]] contract::product::FilmSchedule& Rendering(
      base::quantity::ProductIndex /*product*/,
      contract::pass::PartialFilms& /*films*/) override {
    return *this;
  }
  void Finished(base::quantity::ProductIndex /*product*/) override {}

 private:
  [[nodiscard]] contract::pass::TakenZone TakeZone(
      contract::product::Zone /*image*/,
      const contract::pass::ZoneLimit& /*limit*/,
      contract::pass::FeedIdle& /*idle*/) override {
    return {};
  }
  void AfterBatch() override {}
  void AfterHandOver() override {}
};

// Sets the log's thresholds to warnings, so only warnings and errors pass.
// Initializes the libraries that a session uses, as umbra does at
// start-up. Runs once per process. No log sink is installed, so nothing is
// written.
std::expected<void, base::core::Error> Initialize() {
  static const std::expected<void, base::core::Error> initialized =
      []() -> std::expected<void, base::core::Error> {
    base::diagnostic::SetLogFilter(
        base::diagnostic::LogFilter(base::diagnostic::LogLevel::kWarning));
    return base::bridge::ocio::Initialize()
        .and_then(base::bridge::oiio::Initialize)
        .and_then(base::bridge::oidn::Initialize)
        .and_then(base::bridge::openvdb::Initialize)
        .and_then(base::bridge::opensubdiv::Initialize)
        .and_then(base::bridge::embree::Initialize)
        .and_then(base::bridge::usd::Initialize)
        .and_then(base::bridge::osl::Initialize);
  }();
  return initialized;
}

// Measures the time to load a scene's stage and sync its first frame. It
// also reports the triangles synced, and millions of them per second.
void BM_SessionOpen(benchmark::State& state, const std::string& scene) {
  if (const auto initialized = Initialize(); !initialized.has_value()) {
    state.SkipWithError(std::string(initialized.error().message()));
    return;
  }
  const std::filesystem::path path =
      std::filesystem::path(UMBRA_BENCH_SCENES_DIR) / (scene + ".usdc");
  if (!std::filesystem::is_regular_file(path)) {
    state.SkipWithError(path.string() +
                        " is missing: python3 -m forge bench generates it");
    return;
  }
  NoPasses passes;
  const LoadOptions options{.settings = std::string(kOpenSettings),
                            .passes = &passes};
  double triangles = 0;
  for (auto _ : state) {
    // Each session takes a fresh device. A device that holds a scene's prims
    // refuses them again, because a new session gives them the same ids
    // (include/umbra/device/memory/id_table.h).
    device::cpu::CpuDevice device(base::identity::NumaNode{0});
    device::pipeline::Device* const devices[] = {&device};
    auto session = OpenSession(path.string(), options, devices);
    if (!session.has_value()) {
      state.SkipWithError(std::string(session.error().message()));
      return;
    }
    if (auto started = (*session)->StartFrame(base::quantity::FrameIndex(0),
                                              base::quantity::TimeCode(1.0));
        !started.has_value()) {
      state.SkipWithError(std::string(started.error().message()));
      return;
    }
    if (auto committed = (*session)->CommitFrame(); !committed.has_value()) {
      state.SkipWithError(std::string(committed.error().message()));
      return;
    }
    if (auto frame = (*session)->FinishFrame(); !frame.has_value()) {
      state.SkipWithError(std::string(frame.error().message()));
      return;
    }
    const contract::metric::FrameStatistics& figures = (*session)->statistics();
    state.SetIterationTime((*session)->load_statistics().time.count() +
                           figures.sync.time.count());
    triangles = static_cast<double>(figures.sync.triangles.Value());
  }
  state.counters["triangles"] = benchmark::Counter(triangles);
  state.counters["mtris_per_second"] = benchmark::Counter(
      triangles * static_cast<double>(state.iterations()) / 1e6,
      benchmark::Counter::kIsRate);
}
BENCHMARK_CAPTURE(BM_SessionOpen, cloud, std::string("cloud"))
    ->Apply(bench::Micro)
    ->UseManualTime()
    ->Unit(benchmark::kMillisecond);
BENCHMARK_CAPTURE(BM_SessionOpen, forest, std::string("forest"))
    ->Apply(bench::Micro)
    ->UseManualTime()
    ->Unit(benchmark::kMillisecond);
BENCHMARK_CAPTURE(BM_SessionOpen, subdiv, std::string("subdiv"))
    ->Apply(bench::Micro)
    ->UseManualTime()
    ->Unit(benchmark::kMillisecond);
BENCHMARK_CAPTURE(BM_SessionOpen, animated, std::string("animated"))
    ->Apply(bench::Micro)
    ->UseManualTime()
    ->Unit(benchmark::kMillisecond);

}  // namespace
}  // namespace umbra::render::frontend::session
