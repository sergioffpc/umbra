// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of the checkpoint file (apps/umbra/checkpoint.h) and of the
// resume that reads it back (apps/umbra/resume.h), the costs a run pays to
// survive a crash or a suspend
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
//
// BM_WriteCheckpoint times WriteCheckpoint: every var of every product
// compressed with ZIP into one multipart OpenEXR file, flushed to the disk
// and renamed over the previous one. A run writes one every interval while
// it renders, on a thread of its own, and warns when a write takes more
// than 5% of the interval (kSlowCheckpointShare, checkpoint_thread.h),
// since its CPU and its disk are then taken from the render often enough
// for a user to notice. So beside the time of a write, the case reports
// `interval_share`, that time as a percentage of the default interval,
// kDefaultCheckpointInterval: read it against that 5%. It also reports the
// rate of the means written (`bytes_per_second`, of float32 before
// compression) and `compression`, those bytes over the file's.
//
// BM_ReadCheckpoint times what `umbra render --resume` does before it
// renders: ReadCheckpoint, which decompresses every part back into the
// means, then CheckSameRun, which compares the run's identity part by part.
// The frame lists no texture, so the check stats no file.
//
// BM_DigestLayers times DigestLayers over the forest scene that
// forge/bench_scenes.py generates: the SHA-1 of every layer of the stage,
// which every run computes once for its identity before it renders, and a
// resume again to compare. Its file was just written or read, so it is in
// the page cache, as a stage's layers are once loaded: the rate is the
// digest's, not the disk's.
//
// The products are those of a render in progress, the color with the
// albedo, the depth and the normal a denoiser reads (4 + 3 + 1 + 3 = 11
// floats per pixel), at 1080p. ZIP compresses what is predictable: a
// film of zeros compresses to almost nothing, one of random bits not at
// all, so the ratio, and the time of a write, depend on what the means
// hold. A render's means are a smooth image plus the noise of the samples
// not yet taken, which shrinks as 1/√N with the N samples taken (Pharr,
// Jakob and Humphreys, "Physically Based Rendering", 4th ed., §2.1.4): the
// means here are a smooth gradient, with seeded noise of 5% on the color
// and 1% on the albedo and the normal, which converge faster, and none on
// the depth, which the first sample of a pixel settles. The full suite adds
// a frame of three products of different resolutions, 4K, 1080p and 720p,
// whose parts share the largest display window, as checkpoint.h tells.
//
// The files go to build/bench/tmp/checkpoint, and the write's time is the
// disk's as much as the CPU's: the run's context names the file system of
// build/bench/tmp (benchmarks/main.cc), so that a number is read beside it.

#include <Imath/ImathRandom.h>
#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "checkpoint.h"
#include "fixtures/films.h"
#include "micro.h"
#include "resume.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/device.h"
#include "umbra/ext/oiio/oiio.h"

namespace umbra::umbra {
namespace {

// Heights of the 16:9 products the full suite's frame holds, beside
// fixtures::k1080p and fixtures::k4K.
constexpr std::int32_t k720p = 720;

// The copies of a frame's means a case may hold at once: the frame, and
// what OpenImageIO holds of it while it writes or reads the file.
constexpr std::uint64_t kCopies = 3;

// The seed of the means' noise, so that every machine writes the same file.
constexpr std::uint64_t kSeed = 379;

// The samples per pixel of every product, and the passes its means hold:
// a quarter of the way through.
constexpr std::uint32_t kSamplesPerPixel = 256;
constexpr std::uint32_t kPassesRendered = 64;

// A var of the products: its name, its channels, and the noise its means
// carry, as a fraction of their value.
struct VarShape {
  // The name the checkpoint stores it under.
  std::string_view name;
  // The floats of a pixel.
  std::uint32_t channels;
  // The relative amplitude of the noise added to the gradient: 0 for none.
  float noise;
};

// The vars a denoised render keeps: see the file's description.
constexpr std::array<VarShape, 4> kVars{{
    {.name = "color", .channels = 4, .noise = 0.05F},
    {.name = "albedo", .channels = 3, .noise = 0.01F},
    {.name = "depth", .channels = 1, .noise = 0.0F},
    {.name = "normal", .channels = 3, .noise = 0.01F},
}};

// A product of a 16:9 window `height` pixels tall, its means a smooth
// gradient with each var's noise, drawn from `random`.
delegate::CheckpointProduct ProductOf(std::int32_t height,
                                      Imath::Rand48& random) {
  const std::int32_t width = height * 16 / 9;
  delegate::CheckpointProduct product{
      .file = "bench.exr",
      .resolution = {width, height},
      .data_origin = {0, 0},
      .data_size = {width, height},
      .samples_per_pixel = kSamplesPerPixel,
      .ranges = device::PassRanges{{.first = 0, .end = kPassesRendered}},
      .vars = {},
  };
  for (const VarShape& shape : kVars) {
    delegate::CheckpointVar var{
        .name = std::string(shape.name),
        .channels = shape.channels,
        .means = {},
    };
    var.means.reserve(static_cast<std::size_t>(width) *
                      static_cast<std::size_t>(height) * shape.channels);
    for (std::int32_t y = 0; y < height; ++y) {
      for (std::int32_t x = 0; x < width; ++x) {
        for (std::uint32_t channel = 0; channel < shape.channels; ++channel) {
          const float smooth =
              (static_cast<float>(x) / static_cast<float>(width) +
               static_cast<float>(y) / static_cast<float>(height) +
               static_cast<float>(channel)) /
              (2.0F + static_cast<float>(channel));
          const auto noise =
              static_cast<float>(random.nextf(-1.0, 1.0)) * shape.noise;
          var.means.push_back(smooth * (1.0F + noise));
        }
      }
    }
    product.vars.push_back(std::move(var));
  }
  return product;
}

// The frame of products `heights` tall.
delegate::CheckpointFrame FrameOf(std::span<const std::int32_t> heights) {
  Imath::Rand48 random(kSeed);
  delegate::CheckpointFrame frame{.frame = 1.0, .products = {}, .files = {}};
  for (const std::int32_t height : heights) {
    frame.products.push_back(ProductOf(height, random));
  }
  return frame;
}

// The heights of the products of the frame a case's argument names: 1, a
// product at 1080p; 3, products at 4K, 1080p and 720p.
std::span<const std::int32_t> HeightsFor(std::int64_t products) {
  static constexpr std::array<std::int32_t, 1> kOne{fixtures::k1080p};
  static constexpr std::array<std::int32_t, 3> kThree{fixtures::k4K,
                                                      fixtures::k1080p, k720p};
  if (products == 1) {
    return kOne;
  }
  return kThree;
}

// The bytes of the means of products `heights` tall, as float32 before
// compression, without making them.
std::uint64_t MeanBytesOf(std::span<const std::int32_t> heights) {
  std::uint64_t channels = 0;
  for (const VarShape& shape : kVars) {
    channels += shape.channels;
  }
  std::uint64_t bytes = 0;
  for (const std::int32_t height : heights) {
    const auto pixels = static_cast<std::uint64_t>(height * 16 / 9) *
                        static_cast<std::uint64_t>(height);
    bytes += pixels * channels * sizeof(float);
  }
  return bytes;
}

// The run the checkpoints belong to: three layers, as a shot's stage with
// its sublayers holds.
CheckpointIdentity Identity() {
  return {
      .umbra = "0.0.0",
      .commit = "0123456789ab",
      .scene = "shot.usda",
      .settings = "/Render/bench",
      .layers =
          {
              {.identifier = "/shots/shot.usda",
               .sha1 = "da39a3ee5e6b4b0d3255bfef95601890afd80709"},
              {.identifier = "/shots/layout.usd",
               .sha1 = "a9993e364706816aba3e25717850c26c9cd0d89d"},
              {.identifier = "/shots/anim.usd",
               .sha1 = "84983e441c3bd26ebaae4aa1f95129e5e54670f1"},
          },
  };
}

// The directory the cases write their checkpoints into, made if missing.
std::filesystem::path Directory() {
  const std::filesystem::path directory =
      std::filesystem::path(UMBRA_BENCH_TMP_DIR) / "checkpoint";
  std::error_code ignored;
  std::filesystem::create_directories(directory, ignored);
  return directory;
}

// Initializes OpenImageIO as umbra does at startup; once per process.
bool Initialized() {
  static const bool initialized = ext::oiio::Initialize().has_value();
  return initialized;
}

// The frames' size: products, 1 or 3. The full suite adds the 3.
void Frames(benchmark::Benchmark* benchmark) {
  benchmark->ArgName("products")->Arg(1);
  if (bench::FullSuite()) {
    benchmark->Arg(3);
  }
}

void BM_WriteCheckpoint(benchmark::State& state) {
  if (!Initialized()) {
    state.SkipWithError("OpenImageIO failed to initialize");
    return;
  }
  const std::span<const std::int32_t> heights = HeightsFor(state.range(0));
  const std::uint64_t mean_bytes = MeanBytesOf(heights);
  if (!fixtures::Affordable(kCopies * mean_bytes)) {
    state.SkipWithMessage("the frame does not fit in half the free memory");
    return;
  }
  const delegate::CheckpointFrame frame = FrameOf(heights);
  const CheckpointIdentity identity = Identity();
  const std::string path = (Directory() / "write").string();
  std::uint64_t file_bytes = 0;
  const auto start = std::chrono::steady_clock::now();
  for (auto _ : state) {
    const auto written = WriteCheckpoint(path, identity, frame);
    if (!written.has_value()) {
      state.SkipWithError(std::string(written.error().message()));
      return;
    }
    file_bytes = written->bytes;
  }
  const std::chrono::duration<double> loop =
      std::chrono::steady_clock::now() - start;
  state.SetBytesProcessed(static_cast<std::int64_t>(mean_bytes) *
                          state.iterations());
  const std::chrono::duration<double> interval = kDefaultCheckpointInterval;
  state.counters["interval_share"] = benchmark::Counter(
      100.0 * loop.count() / static_cast<double>(state.iterations()) /
      interval.count());
  state.counters["compression"] = benchmark::Counter(
      static_cast<double>(mean_bytes) /
      static_cast<double>(std::max<std::uint64_t>(file_bytes, 1)));
  state.counters["file_bytes"] = benchmark::Counter(
      static_cast<double>(file_bytes), benchmark::Counter::kDefaults,
      benchmark::Counter::kIs1024);
  if (auto removed = RemoveCheckpoint(path); !removed.has_value()) {
    state.SkipWithError(std::string(removed.error().message()));
  }
}
BENCHMARK(BM_WriteCheckpoint)
    ->Apply(bench::Micro)
    ->Apply(Frames)
    ->UseRealTime()
    ->Unit(benchmark::kMillisecond);

void BM_ReadCheckpoint(benchmark::State& state) {
  if (!Initialized()) {
    state.SkipWithError("OpenImageIO failed to initialize");
    return;
  }
  const std::span<const std::int32_t> heights = HeightsFor(state.range(0));
  const std::uint64_t mean_bytes = MeanBytesOf(heights);
  if (!fixtures::Affordable(kCopies * mean_bytes)) {
    state.SkipWithMessage("the frame does not fit in half the free memory");
    return;
  }
  const CheckpointIdentity identity = Identity();
  const std::string path = (Directory() / "read").string();
  {
    const delegate::CheckpointFrame frame = FrameOf(heights);
    if (auto written = WriteCheckpoint(path, identity, frame);
        !written.has_value()) {
      state.SkipWithError(std::string(written.error().message()));
      return;
    }
  }
  for (auto _ : state) {
    const auto stored = ReadCheckpoint(path);
    if (!stored.has_value()) {
      state.SkipWithError(std::string(stored.error().message()));
      return;
    }
    if (auto same = CheckSameRun(*stored, identity); !same.has_value()) {
      state.SkipWithError(std::string(same.error().message()));
      return;
    }
    benchmark::DoNotOptimize(stored->frame.products.data());
  }
  state.SetBytesProcessed(static_cast<std::int64_t>(mean_bytes) *
                          state.iterations());
  if (auto removed = RemoveCheckpoint(path); !removed.has_value()) {
    state.SkipWithError(std::string(removed.error().message()));
  }
}
BENCHMARK(BM_ReadCheckpoint)
    ->Apply(bench::Micro)
    ->Apply(Frames)
    ->UseRealTime()
    ->Unit(benchmark::kMillisecond);

void BM_DigestLayers(benchmark::State& state, const std::string& scene) {
  if (!Initialized()) {
    state.SkipWithError("OpenImageIO failed to initialize");
    return;
  }
  const std::filesystem::path path =
      std::filesystem::path(UMBRA_BENCH_SCENES_DIR) / (scene + ".usdc");
  std::error_code error;
  const std::uintmax_t bytes = std::filesystem::file_size(path, error);
  if (error) {
    state.SkipWithError(path.string() +
                        " is missing: python3 -m forge bench generates it");
    return;
  }
  const std::array<delegate::LayerSource, 1> layers{{
      {.identifier = path.string(), .file = path.string(), .text = {}},
  }};
  for (auto _ : state) {
    const auto digests = DigestLayers(layers);
    if (!digests.has_value()) {
      state.SkipWithError(std::string(digests.error().message()));
      return;
    }
    benchmark::DoNotOptimize(digests->data());
  }
  state.SetBytesProcessed(static_cast<std::int64_t>(bytes) *
                          state.iterations());
}

// The digest of the forest, in the full suite only.
[[maybe_unused]] const bool kDigestRegistered = [] {
  if (bench::FullSuite()) {
    benchmark::RegisterBenchmark("BM_DigestLayers/forest", BM_DigestLayers,
                                 std::string("forest"))
        ->Apply(bench::Micro)
        ->UseRealTime()
        ->Unit(benchmark::kMillisecond);
  }
  return true;
}();

}  // namespace
}  // namespace umbra::umbra
