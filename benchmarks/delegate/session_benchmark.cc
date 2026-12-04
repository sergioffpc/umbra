// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of opening a scene (see include/umbra/delegate/session.h).
// BM_SessionOpen times the two phases that turn a USD file into umbra's
// own copy of it, before any device sees it: loading the stage, where
// OpenUSD reads and composes the layers, and the first frame's sync, where
// Hydra walks every prim and the delegate copies the meshes, instances,
// lights and cameras into host memory, dicing each subdivision surface on
// the way (docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md).
//
// The macro benchmarks of `forge bench` (forge/bench_macro.py) measure the
// same phases in a process of umbra's, whose start-up, the loading of
// OpenUSD's plugins and the creation of the devices, they pay at every run.
// This case opens the session again and again in one process, so its
// numbers are the phases' alone: those a long render, or a frame of a shot
// after the first, pays.
//
// It adds no timer: the time of an iteration is the sum of the two phases'
// times as the session measured them, the figures `umbra render --stats`
// reports (docs/adr/0023-phases-are-timed-and-reported.md). Each iteration
// opens a session on a fresh CPU device and renders its first frame with
// the scene's /Render/open settings, as a render node whose coordinator
// hands it no pass, so that the commit and the render that follow the sync
// cost little; neither is in the time.
//
// The scenes are those forge/bench_scenes.py generates in
// build/bench/scenes/, which `forge bench` generates before it runs the
// cases: cloud, forest, subdiv and animated.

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
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/delegate/session.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/product_passes.h"
#include "umbra/ext/embree/embree.h"
#include "umbra/ext/ocio/ocio.h"
#include "umbra/ext/oidn/oidn.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/ext/opensubdiv/opensubdiv.h"
#include "umbra/ext/openvdb/openvdb.h"
#include "umbra/ext/osl/osl.h"
#include "umbra/ext/usd/usd.h"

namespace umbra::delegate {
namespace {

// The settings the case renders, as forge/bench_scenes.py names them.
constexpr std::string_view kOpenSettings = "/Render/open";

// What a render node's coordinator would hand out, were it to hand out no
// pass: every product's feed is empty, and no partial film is ever due.
class NoPasses final : public device::ProductPasses,
                       device::PassFeed,
                       device::FilmSchedule {
 public:
  [[nodiscard]] device::PassFeed* FeedOf(std::size_t /*index*/) override {
    return this;
  }
  [[nodiscard]] device::FilmSchedule& Rendering(
      std::size_t /*index*/, device::PartialFilms& /*films*/) override {
    return *this;
  }
  void Finished(std::size_t /*index*/) override {}

 private:
  [[nodiscard]] device::PassBatch Take(std::uint32_t /*size*/) override {
    return {};
  }
  void AfterBatch() override {}
  void AfterHandOver() override {}
};

// Configures the log to show warnings and errors only, and initializes
// the libraries a session uses, as umbra does at startup; once per
// process.
std::expected<void, core::Error> Initialize() {
  static const std::expected<void, core::Error> initialized =
      []() -> std::expected<void, core::Error> {
    if (auto configured =
            core::ConfigureLogging(core::LogFilter(core::LogLevel::kWarning));
        !configured.has_value()) {
      return configured;
    }
    return ext::ocio::Initialize()
        .and_then(ext::oiio::Initialize)
        .and_then(ext::oidn::Initialize)
        .and_then(ext::openvdb::Initialize)
        .and_then(ext::opensubdiv::Initialize)
        .and_then(ext::embree::Initialize)
        .and_then(ext::usd::Initialize)
        .and_then(ext::osl::Initialize);
  }();
  return initialized;
}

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
    // A fresh device for each session: one that holds a scene's prims
    // refuses them again.
    device::cpu::CpuDevice device(0);
    device::Device* const devices[] = {&device};
    auto session = OpenSession(path.string(), options, devices);
    if (!session.has_value()) {
      state.SkipWithError(std::string(session.error().message()));
      return;
    }
    if (auto started = (*session)->StartFrame(1.0); !started.has_value()) {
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
    const render::FrameStatistics& figures = (*session)->statistics();
    state.SetIterationTime((*session)->load_statistics().time.count() +
                           figures.sync.time.count());
    triangles = static_cast<double>(figures.sync.triangles);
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
}  // namespace umbra::delegate
