// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of what a distributed render moves between its coordinator and
// its workers (see include/umbra/remote/workers.h), through the coordinator's
// Workers and a worker's Serve as umbra runs them, in memory and over TCP on
// the loopback:
//
// - BM_ChangeSetTrip: a change set's whole trip, from the coordinator's
//   Commit to the worker's answer that its devices committed it: its
//   encoding, its transfer, its decoding on the worker and the answer back.
//   Every frame whose stage changed pays it before its first pass, the first
//   frame for the whole scene.
// - BM_SnapshotCatchUp: a worker that joins a run in progress, from its
//   connection to its devices holding the stage, which the coordinator
//   writes from its copy as one change set, a snapshot. A worker that comes
//   back, or one that starts late, renders nothing before it.
// - BM_FilmReturn: a product of one pass per pixel, from the coordinator's
//   Render to the merge of the worker's film: the product out, a block, and
//   the film back, w·h·4 floats of an RGBA color. Every product pays it after
//   its last pass.
// - BM_ChangeSetEncodeShare: the change set's trip in memory and over the
//   loopback, one after the other in each iteration; its encode_share, the
//   in-memory time over the TCP time, is the part of the trip that is
//   umbra's own work, the encoding, decoding and copies a faster link does
//   not shorten.
//
// The scenes are the triangle clouds of benchmarks/fixtures/scenes.h, of 1k
// to 1M triangles (1M only in the full suite). bytes_per_triangle is the bytes
// the change set took on the wire over the scene's triangles; bytes_per_second
// the bytes that crossed over the time, the frames' headers included. The
// worker's device holds nothing and renders a film of zeros, so the cases time
// the transfer and the protocol around it, not a device's commit or render,
// which the device benchmarks time.
//
// Loopback numbers (labelled "loopback") are the kernel's TCP path without a
// network: the trip of a real cluster adds its link's round trips and
// bandwidth. CONTRIBUTING.md tells how to measure two machines.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "fixtures/scenes.h"
#include "micro.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/tcp_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/device/worker_figures.h"
#include "umbra/remote/worker.h"
#include "umbra/remote/workers.h"

namespace umbra::remote {
namespace {

using core::Error;
using core::ErrorCode;

// What a case's cluster runs over.
enum class Medium : std::uint8_t {
  // The in-memory transport, in the process.
  kMemory,
  // TCP between sockets of this machine.
  kLoopback,
};

// The loopback address, 127.0.0.1.
constexpr std::array<std::uint8_t, 4> kLoopbackAddress = {127, 0, 0, 1};
// How long a case waits for a late worker to hold the stage before it fails.
constexpr std::chrono::seconds kCatchUpWait{60};
// The passes a hollow device takes in one batch: every pass of a product.
constexpr std::uint32_t kAllPasses = std::uint32_t{1} << 30U;

// Raised once by one thread, waited for by another.
class Signal {
 public:
  // Raises it, waking the wait.
  void Raise() {
    {
      const std::scoped_lock lock(mutex_);
      raised_ = true;
    }
    changed_.notify_all();
  }

  // Waits at most `wait` for it to be raised, says whether it was, and
  // lowers it.
  bool Take(std::chrono::seconds wait) {
    std::unique_lock lock(mutex_);
    const bool raised =
        changed_.wait_for(lock, wait, [this] { return raised_; });
    raised_ = false;
    return raised;
  }

 private:
  // Guards raised_.
  std::mutex mutex_;
  // Woken when raised.
  std::condition_variable changed_;
  // Whether it is raised.
  bool raised_ = false;
};

// A worker's device that holds nothing: its commits only raise `committed`,
// when it has one, and it renders every pass of a product in one batch, into
// a film of zeros.
class HollowDevice final : public device::Device {
 public:
  // See the class; `committed` outlives it.
  explicit HollowDevice(Signal* committed = nullptr) : committed_(committed) {}

  // See the class.
  [[nodiscard]] std::string_view name() const override { return "hollow"; }

  // See the class.
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& /*changes*/) override {
    if (committed_ != nullptr) {
      committed_->Raise();
    }
    return {};
  }

  // See the class. Its film grows at the first product of a size, and is
  // reused after.
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override {
    const std::optional<device::FilmLayout> layout = device::PlanFilm(frame);
    if (!layout.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument, "too many vars for a film"));
    }
    means_.resize(static_cast<std::size_t>(layout->floats));
    device::PassRanges ranges;
    auto rendered = passes.ForEachBatch(
        kAllPasses, batches,
        [&ranges](device::PassBatch batch) -> std::expected<void, Error> {
          ranges.Add(batch);
          return {};
        });
    if (!rendered.has_value()) {
      return rendered;
    }
    return film.Write(layout->floats, ranges, [this](std::span<float> into) {
      std::ranges::copy(means_, into.begin());
      return std::expected<void, Error>();
    });
  }

 private:
  // See the constructor.
  Signal* committed_;
  // The film's means, all zero.
  std::vector<float> means_;
};

// A coordinator: Workers over `medium`. With OwnDevices::kNone its first
// commit waits for a worker; with kSome it does not, though no device of
// its own renders here.
class Coordinator {
 public:
  // Opens the transport; ok() says whether it opened.
  Coordinator(Medium medium, OwnDevices own) : medium_(medium) {
    cluster::Listener* listener = &network_;
    if (medium == Medium::kLoopback) {
      auto opened =
          cluster::TcpListener::Open({.address = kLoopbackAddress, .port = 0});
      if (!opened.has_value()) {
        return;
      }
      tcp_ = std::move(*opened);
      listener = tcp_.get();
    }
    workers_ = Workers::Start(*listener, own);
  }

  // Whether the transport opened.
  [[nodiscard]] bool ok() const { return workers_ != nullptr; }

  // The device the render drives.
  [[nodiscard]] Workers& workers() { return *workers_; }

  // Opens a worker's Link to it, from the worker's thread.
  [[nodiscard]] std::expected<cluster::Link, Error> Connect() {
    if (medium_ == Medium::kMemory) {
      return network_.Connect(cluster::Endpoint{});
    }
    cluster::TcpDialer dialer;
    return dialer.Connect({.address = kLoopbackAddress, .port = tcp_->port()});
  }

 private:
  // See the constructor.
  Medium medium_;
  // The transport in memory, used when the medium is.
  cluster::InMemoryNetwork network_;
  // The TCP listener over the loopback, when the medium is.
  std::unique_ptr<cluster::TcpListener> tcp_;
  // Declared last, so that it ends its run before its transport closes.
  std::unique_ptr<Workers> workers_;
};

// A worker of a coordinator, with one hollow device, serving it from a
// thread of its own until it leaves or the run ends.
class Worker {
 public:
  // Connects at once to `coordinator`, which outlives it; its device raises
  // `committed`, when given, at each commit.
  explicit Worker(Coordinator& coordinator, Signal* committed = nullptr)
      : device_(committed) {
    thread_ = std::jthread([this, &coordinator] {
      auto link = coordinator.Connect();
      if (!link.has_value()) {
        return;
      }
      const std::array<device::Device*, 1> devices = {&device_};
      static_cast<void>(
          Serve(*link, devices, "bench", [this] { return stop_.load(); }));
      received_bytes_ = link->data->figures().received_bytes;
    });
  }
  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;
  Worker(Worker&&) = delete;
  Worker& operator=(Worker&&) = delete;
  // Leaves, as Leave does.
  ~Worker() { Leave(); }

  // Leaves the run cleanly, if it has not ended, and waits for its service
  // to return.
  void Leave() {
    stop_ = true;
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  // The bytes its data connection received, once it has left.
  [[nodiscard]] std::uint64_t received_bytes() const { return received_bytes_; }

 private:
  // Its one device.
  HollowDevice device_;
  // Set to leave.
  std::atomic<bool> stop_{false};
  // See received_bytes(); written by the thread before it ends.
  std::uint64_t received_bytes_ = 0;
  // Connects and serves.
  std::jthread thread_;
};

// The change set that removes what `scene` adds, so that the next iteration
// can add it again.
class Removal {
 public:
  // The removal of `scene`'s prototype and camera, under its id counts.
  explicit Removal(const fixtures::Scene& scene) {
    changes_.ids = scene.changes().ids;
    changes_.prototypes.removed = prototypes_;
    changes_.cameras.removed = cameras_;
  }

  // See the class.
  [[nodiscard]] const device::ChangeSet& changes() const { return changes_; }

 private:
  // The scene's one prototype and one camera.
  std::array<device::PrototypeId, 1> prototypes_ = {device::PrototypeId{0}};
  std::array<device::CameraId, 1> cameras_ = {device::CameraId{0}};
  // Views of them.
  device::ChangeSet changes_;
};

// The bytes the coordinator sent its one worker during the last commit.
std::uint64_t CommitBytes(const Workers& workers) {
  const std::vector<device::WorkerFigures> figures =
      workers.last_commit_workers();
  return figures.empty() ? 0 : figures.front().sent_bytes;
}

// Labels a case run over `medium`, so that loopback numbers say what they
// are.
void Label(benchmark::State& state, Medium medium) {
  state.SetLabel(medium == Medium::kMemory ? "in memory" : "loopback");
}

// Reports `bytes` on the wire for `triangles`, over the iterations.
void ReportBytes(benchmark::State& state, std::uint64_t bytes,
                 std::uint64_t triangles) {
  state.SetBytesProcessed(static_cast<std::int64_t>(bytes));
  const auto iterations = static_cast<double>(state.iterations());
  state.counters["triangles"] =
      benchmark::Counter(static_cast<double>(triangles));
  state.counters["bytes_per_triangle"] = benchmark::Counter(
      static_cast<double>(bytes) / iterations / static_cast<double>(triangles));
}

// The trip of a cloud's whole change set; see the file.
void BM_ChangeSetTrip(benchmark::State& state, Medium medium) {
  const fixtures::Scene scene =
      fixtures::Cloud(static_cast<std::uint32_t>(state.range(0)));
  const Removal removal(scene);
  Coordinator coordinator(medium, OwnDevices::kNone);
  if (!coordinator.ok()) {
    state.SkipWithError("the transport did not open");
    return;
  }
  const Worker worker(coordinator);
  Workers& workers = coordinator.workers();
  // The first commit waits for the worker to join: once, before the loop.
  if (!workers.Commit(scene.changes()).has_value() ||
      !workers.Commit(removal.changes()).has_value()) {
    state.SkipWithError("the first commit failed");
    return;
  }
  std::uint64_t bytes = 0;
  for (auto _ : state) {
    const bool added = workers.Commit(scene.changes()).has_value();
    state.PauseTiming();
    bytes += CommitBytes(workers);
    const bool removed = workers.Commit(removal.changes()).has_value();
    state.ResumeTiming();
    if (!added || !removed) {
      state.SkipWithError("a commit failed");
      break;
    }
  }
  ReportBytes(state, bytes, scene.triangles());
  Label(state, medium);
}

// A late worker's catch-up to a cloud's stage; see the file.
void BM_SnapshotCatchUp(benchmark::State& state, Medium medium) {
  const fixtures::Scene scene =
      fixtures::Cloud(static_cast<std::uint32_t>(state.range(0)));
  // With devices of its own, the coordinator's first commit waits for no
  // worker: every worker after it catches up from a snapshot.
  Coordinator coordinator(medium, OwnDevices::kSome);
  if (!coordinator.ok() ||
      !coordinator.workers().Commit(scene.changes()).has_value()) {
    state.SkipWithError("the stage was not committed");
    return;
  }
  Signal committed;
  std::uint64_t bytes = 0;
  for (auto _ : state) {
    std::optional<Worker> late;
    late.emplace(coordinator, &committed);
    const bool caught_up = committed.Take(kCatchUpWait);
    state.PauseTiming();
    late->Leave();
    bytes += late->received_bytes();
    late.reset();
    state.ResumeTiming();
    if (!caught_up) {
      state.SkipWithError("the late worker did not catch up");
      break;
    }
  }
  ReportBytes(state, bytes, scene.triangles());
  Label(state, medium);
}

// A film's return, of width × height pixels; see the file.
void BM_FilmReturn(benchmark::State& state, Medium medium) {
  const auto width = static_cast<std::int32_t>(state.range(0));
  const auto height = static_cast<std::int32_t>(state.range(1));
  const fixtures::Scene scene = fixtures::Plane();
  Coordinator coordinator(medium, OwnDevices::kNone);
  if (!coordinator.ok()) {
    state.SkipWithError("the transport did not open");
    return;
  }
  const Worker worker(coordinator);
  Workers& workers = coordinator.workers();
  if (!workers.Commit(scene.changes()).has_value()) {
    state.SkipWithError("the commit failed");
    return;
  }
  constexpr std::uint32_t kChannels = 4;
  std::vector<float> pixels(static_cast<std::size_t>(width) *
                            static_cast<std::size_t>(height) * kChannels);
  const std::array<device::FilmVar, 1> vars = {
      device::FilmVar{
          .source = device::VarSource::kColor,
          .pixels = pixels,
          .channels = kChannels,
      },
  };
  device::FrameParameters frame;
  frame.camera = device::CameraId{0};
  frame.image.resolution = {width, height};
  frame.image.window = {
      .x_min = 0,
      .y_min = 0,
      .x_end = width,
      .y_end = height,
  };
  frame.samples_per_pixel = 1;
  frame.vars = vars;
  device::HostFilm film;
  device::BatchLog batches;
  std::uint64_t bytes = 0;
  for (auto _ : state) {
    device::PassCounter passes(frame.samples_per_pixel);
    const bool rendered =
        workers.Render(frame, passes, film, batches).has_value();
    state.PauseTiming();
    const std::vector<device::WorkerFigures> figures =
        workers.TakeRenderWorkers(passes);
    bytes += figures.empty() ? 0 : figures.front().received_bytes;
    state.ResumeTiming();
    if (!rendered) {
      state.SkipWithError("the render failed");
      break;
    }
  }
  state.SetBytesProcessed(static_cast<std::int64_t>(bytes));
  state.counters["pixels"] =
      benchmark::Counter(static_cast<double>(width) * height);
  Label(state, medium);
}

// The trip of BM_ChangeSetTrip in memory over the one over the loopback;
// see the file.
void BM_ChangeSetEncodeShare(benchmark::State& state) {
  const fixtures::Scene scene =
      fixtures::Cloud(static_cast<std::uint32_t>(state.range(0)));
  const Removal removal(scene);
  Coordinator memory(Medium::kMemory, OwnDevices::kNone);
  Coordinator loopback(Medium::kLoopback, OwnDevices::kNone);
  if (!memory.ok() || !loopback.ok()) {
    state.SkipWithError("a transport did not open");
    return;
  }
  const Worker in_memory(memory);
  const Worker over_loopback(loopback);
  const std::array<Workers*, 2> both = {&memory.workers(), &loopback.workers()};
  for (Workers* workers : both) {
    if (!workers->Commit(scene.changes()).has_value() ||
        !workers->Commit(removal.changes()).has_value()) {
      state.SkipWithError("the first commit failed");
      return;
    }
  }
  // The trips' time in memory and over the loopback.
  std::array<std::chrono::duration<double>, 2> trips{};
  for (auto _ : state) {
    bool committed = true;
    for (std::size_t medium = 0; medium < both.size(); ++medium) {
      const auto start = std::chrono::steady_clock::now();
      committed =
          both.at(medium)->Commit(scene.changes()).has_value() && committed;
      trips.at(medium) += std::chrono::steady_clock::now() - start;
    }
    state.PauseTiming();
    for (Workers* workers : both) {
      committed = workers->Commit(removal.changes()).has_value() && committed;
    }
    state.ResumeTiming();
    if (!committed) {
      state.SkipWithError("a commit failed");
      break;
    }
  }
  state.counters["triangles"] =
      benchmark::Counter(static_cast<double>(scene.triangles()));
  state.counters["encode_share"] = benchmark::Counter(
      trips.back().count() > 0 ? trips.front().count() / trips.back().count()
                               : 0.0);
  state.SetLabel("in memory over loopback");
}

// Triangle clouds of 1k and 100k triangles, and 1M in the full suite.
void Clouds(benchmark::Benchmark* benchmark) {
  benchmark->Arg(1'000)->Arg(100'000);
  if (bench::FullSuite()) {
    benchmark->Arg(1'000'000);
  }
  benchmark->ArgName("triangles")->UseRealTime()->Apply(bench::Micro);
}

// A late worker's leave waits for its service to look, up to 250 ms, outside
// the timed region: a few catch-ups per repetition keep the run short.
void LateClouds(benchmark::Benchmark* benchmark) {
  Clouds(benchmark);
  benchmark->Iterations(4);
}

// Films of 720p and 1080p, and 2160p in the full suite.
void Films(benchmark::Benchmark* benchmark) {
  benchmark->Args({1280, 720})->Args({1920, 1080});
  if (bench::FullSuite()) {
    benchmark->Args({3840, 2160});
  }
  benchmark->ArgNames({"width", "height"})->UseRealTime()->Apply(bench::Micro);
}

BENCHMARK_CAPTURE(BM_ChangeSetTrip, memory, Medium::kMemory)->Apply(Clouds);
BENCHMARK_CAPTURE(BM_ChangeSetTrip, loopback, Medium::kLoopback)->Apply(Clouds);
BENCHMARK_CAPTURE(BM_SnapshotCatchUp, memory, Medium::kMemory)
    ->Apply(LateClouds);
BENCHMARK_CAPTURE(BM_SnapshotCatchUp, loopback, Medium::kLoopback)
    ->Apply(LateClouds);
BENCHMARK_CAPTURE(BM_FilmReturn, memory, Medium::kMemory)->Apply(Films);
BENCHMARK_CAPTURE(BM_FilmReturn, loopback, Medium::kLoopback)->Apply(Films);
BENCHMARK(BM_ChangeSetEncodeShare)->Apply(Clouds);

}  // namespace
}  // namespace umbra::remote
