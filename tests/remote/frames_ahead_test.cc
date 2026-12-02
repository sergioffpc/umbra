// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a distributed render whose workers each move to the next frame on
// their own (docs/adr/0027-devices-run-one-frame-ahead.md; see
// include/umbra/remote/workers.h), over the transport in memory, with no
// network. The coordinator's Workers is driven as the render delegate's
// frame pipeline drives a device that renders several products at once
// (src/delegate/frame_render.h): it commits a frame, waits for room for each
// product, renders each on a thread of its own, and commits the next frame
// once it has started the last product of the one before, so that two
// frames are in progress; or, as the pipeline does once both frames are
// added, commits both before it waits for room for any product.
//
// The fake devices hold the frame of the last change set they committed,
// which the change set's count of cameras gives, and refuse to render a
// product of another frame: a worker that renders a product before
// committing its frame, or after committing the next, fails the render. A
// product's camera says its frame and its place in the frame, and every
// pass of a product draws a value of its own, so the merge of each product
// says which passes reached it.
//
// The overlap must happen on every run, whatever the scheduling: a worker
// held back waits, before its next batch of the first product, until
// another has rendered a pass of the next frame, and the test checks it did.
//
// A worker may fail once it has reported every pass of its blocks taken,
// its film still to come, as in a product's tail: a worker of the test then
// holds its film until its control connection has closed, and the passes
// it reported must still be merged once, through the others.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/bell.h"
#include "umbra/core/error.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/remote/worker.h"
#include "umbra/remote/workers.h"

namespace umbra::remote {
namespace {

using core::Error;
using core::ErrorCode;

// The pixels of every product's data window, one row.
constexpr std::int32_t kPixels = 3;
// The passes of each product: a prime, so that no block divides it, and
// many batches of every device.
constexpr std::uint32_t kSamplesPerPixel = 1009;
// The passes each fake device takes per batch.
constexpr std::uint32_t kBatchSize = 4;
// How long a fake device takes over a batch.
constexpr std::chrono::microseconds kBatchTime{500};
// How long a held-back worker waits for the sign it waits for before it
// renders on, and the test then fails.
constexpr std::chrono::seconds kGateWait{20};
// The cameras of one frame's products are numbered from the frame's times
// this: camera 12 is product 2 of frame 1.
constexpr std::uint32_t kCamerasPerFrame = 10;

// The frame product `camera` belongs to.
std::uint32_t FrameOf(std::uint32_t camera) {
  return camera / kCamerasPerFrame;
}

// The value pass `pass` of the product of `camera` draws at `pixel`.
double SampleOf(std::uint32_t camera, std::uint32_t pass, std::int32_t pixel) {
  return static_cast<double>(
      ((camera * 13U) + (pass * 7U) + static_cast<std::uint32_t>(pixel)) %
      101U);
}

// The change set of frame `frame`: nothing but its count of cameras, one
// more than the frame's number, which a device holds as its frame.
device::ChangeSet ChangesOf(std::uint32_t frame) {
  device::ChangeSet changes;
  changes.ids.cameras = frame + 1;
  return changes;
}

// A gate that waiters pass once it has opened, for good.
class Gate {
 public:
  // Opens it.
  void Open() {
    {
      const std::scoped_lock lock(mutex_);
      open_ = Openness::kOpen;
    }
    opened_.notify_all();
  }

  // Waits up to `wait` until it is open, and says whether it is.
  bool IsOpenWithin(std::chrono::seconds wait) {
    std::unique_lock lock(mutex_);
    return opened_.wait_for(lock, wait,
                            [this] { return open_ == Openness::kOpen; });
  }

 private:
  // Whether it is open.
  enum class Openness : std::uint8_t { kClosed, kOpen };

  // Guards open_.
  std::mutex mutex_;
  // Woken as it opens.
  std::condition_variable opened_;
  // See Openness.
  Openness open_ = Openness::kClosed;
};

// Which device rendered each pass of each product, by the product's camera.
class Tally {
 public:
  // Records that `device` rendered `batch` of the product of `camera`.
  void Add(const std::string& device, std::uint32_t camera,
           device::PassBatch batch) {
    {
      const std::scoped_lock lock(mutex_);
      std::vector<int>& counts = counts_[camera];
      counts.resize(kSamplesPerPixel, 0);
      for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
        ++counts.at(pass);
      }
      cameras_[device].insert(camera);
    }
    added_.notify_all();
  }

  // How often each pass of the product of `camera` was rendered.
  [[nodiscard]] std::vector<int> CountsOf(std::uint32_t camera) const {
    const std::scoped_lock lock(mutex_);
    const auto found = counts_.find(camera);
    return found == counts_.end() ? std::vector<int>(kSamplesPerPixel, 0)
                                  : found->second;
  }

  // The cameras of the products `device` rendered a pass of.
  [[nodiscard]] std::set<std::uint32_t> CamerasOf(
      const std::string& device) const {
    const std::scoped_lock lock(mutex_);
    const auto found = cameras_.find(device);
    return found == cameras_.end() ? std::set<std::uint32_t>() : found->second;
  }

  // Waits up to `wait` until `device` has rendered a pass of the product of
  // `camera`, and says whether it has.
  bool HasRenderedCameraWithin(const std::string& device, std::uint32_t camera,
                               std::chrono::seconds wait) {
    std::unique_lock lock(mutex_);
    return added_.wait_for(lock, wait, [&] {
      const auto found = cameras_.find(device);
      return found != cameras_.end() && found->second.contains(camera);
    });
  }

  // Waits up to `wait` until every pass of the product of `camera` has been
  // rendered, by any device, and says whether it has.
  bool HasRenderedEveryPassWithin(std::uint32_t camera,
                                  std::chrono::seconds wait) {
    std::unique_lock lock(mutex_);
    return added_.wait_for(lock, wait, [&] {
      const auto found = counts_.find(camera);
      return found != counts_.end() &&
             std::ranges::none_of(found->second,
                                  [](int count) { return count == 0; });
    });
  }

  // Waits up to `wait` until `device` has rendered a pass of a product of
  // frame `frame`, and says whether it has.
  bool HasRenderedFrameWithin(const std::string& device, std::uint32_t frame,
                              std::chrono::seconds wait) {
    std::unique_lock lock(mutex_);
    return added_.wait_for(lock, wait, [&] {
      const auto found = cameras_.find(device);
      return found != cameras_.end() &&
             std::ranges::any_of(found->second, [frame](std::uint32_t camera) {
               return FrameOf(camera) == frame;
             });
    });
  }

 private:
  // Guards the counts.
  mutable std::mutex mutex_;
  // Woken at each batch added.
  std::condition_variable added_;
  // The times each pass was rendered, by camera.
  std::map<std::uint32_t, std::vector<int>> counts_;
  // The cameras each device rendered a pass of.
  std::map<std::string, std::set<std::uint32_t>> cameras_;
};

// Called after each batch a device renders, with the product's camera and
// the batches it has rendered of it so far.
using OnBatch = std::function<void(std::uint32_t camera, int batches)>;

// Called once a device has taken every batch it takes of a product, before
// it writes its film, with the product's camera: a worker's feed has then
// reported every pass of its blocks taken.
using OnRendered = std::function<void(std::uint32_t camera)>;

// A device that holds the frame of the last change set it committed, and
// renders SampleOf for every pixel of every pass it takes, as the running
// mean a film holds, recording its passes into a tally; it fails a render
// of a product of a frame other than the one it holds.
class FrameDevice final : public device::Device {
 public:
  // A device called `name`, counting into `tally`, which outlives it,
  // calling `on_batch`, if set, after each batch, and `on_rendered`, if
  // set, after its last batch of a product.
  FrameDevice(std::string name, Tally& tally UMBRA_LIFETIME_CAPTURE_BY_THIS,
              OnBatch on_batch = {}, OnRendered on_rendered = {})
      : name_(std::move(name)),
        tally_(&tally),
        on_batch_(std::move(on_batch)),
        on_rendered_(std::move(on_rendered)) {}

  [[nodiscard]] std::string_view name() const override { return name_; }

  // Holds the frame of `changes`, and counts the commit.
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& changes) override {
    if (changes.ids.cameras == 0) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument, "a change set of no frame"));
    }
    frame_.store(changes.ids.cameras - 1);
    commits_.fetch_add(1);
    return {};
  }

  // See the class.
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override {
    const auto camera = static_cast<std::uint32_t>(frame.camera);
    if (FrameOf(camera) != frame_.load()) {
      return std::unexpected(
          Error(ErrorCode::kInternal,
                std::format("{} renders a product of frame {} holding frame {}",
                            name_, FrameOf(camera), frame_.load())));
    }
    std::vector<double> sums(kPixels, 0.0);
    device::PassRanges ranges;
    int count = 0;
    auto result = passes.ForEachBatch(
        kBatchSize, batches,
        [&](device::PassBatch batch) -> std::expected<void, Error> {
          for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
            for (std::int32_t pixel = 0; pixel < kPixels; ++pixel) {
              sums.at(static_cast<std::size_t>(pixel)) +=
                  SampleOf(camera, pass, pixel);
            }
          }
          ranges.Add(batch);
          tally_->Add(name_, camera, batch);
          std::this_thread::sleep_for(kBatchTime);
          if (on_batch_) {
            on_batch_(camera, ++count);
          }
          return {};
        });
    if (on_rendered_) {
      on_rendered_(camera);
    }
    if (!result.has_value() || ranges.passes() == 0) {
      return result;
    }
    const std::optional<device::FilmLayout> layout = device::PlanFilm(frame);
    if (!layout.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kOutOfRange, "the product has no film"));
    }
    const auto rendered = static_cast<double>(ranges.passes());
    return film.Write(layout->floats, ranges, [&](std::span<float> means) {
      std::ranges::transform(sums, means.begin(), [rendered](double sum) {
        return static_cast<float>(sum / rendered);
      });
      return std::expected<void, Error>();
    });
  }

  // The change sets it committed.
  [[nodiscard]] int commits() const { return commits_.load(); }

 private:
  // See name().
  std::string name_;
  // Where its passes are counted; never null.
  Tally* tally_;
  // Called after each batch, if set.
  OnBatch on_batch_;
  // Called after its last batch of a product, if set.
  OnRendered on_rendered_;
  // The frame it holds.
  std::atomic<std::uint32_t> frame_{0};
  // See commits().
  std::atomic<int> commits_{0};
};

// One worker of the test, serving the coordinator of `network` on one
// FrameDevice, from a thread of its own, until it leaves or the run ends.
class TestWorker {
 public:
  // A worker whose device is called `name`, counts into `tally` and calls
  // `on_batch`, which may ask the worker to leave through Leave, and
  // `on_rendered`.
  TestWorker(cluster::InMemoryNetwork& network, const std::string& name,
             Tally& tally, OnBatch on_batch = {}, OnRendered on_rendered = {})
      : device_(name, tally, std::move(on_batch), std::move(on_rendered)) {
    auto link = network.Connect({});
    if (!link.has_value()) {
      ADD_FAILURE() << link.error().message();
      return;
    }
    link_ = std::move(*link);
    thread_ = std::jthread([this, name] {
      const std::array<device::Device*, 1> devices = {&device_};
      end_ = Serve(link_, devices, name, [this] { return leave_.load(); });
    });
  }
  TestWorker(const TestWorker&) = delete;
  TestWorker& operator=(const TestWorker&) = delete;
  TestWorker(TestWorker&&) = delete;
  TestWorker& operator=(TestWorker&&) = delete;
  ~TestWorker() { static_cast<void>(Join()); }

  // Asks it to leave, as SIGINT does.
  void Leave() { leave_.store(true); }

  // Closes its end of its control connection, as a machine whose link
  // fails.
  void CloseControl() const { link_.control->Close(); }

  // Waits until its service has ended, and gives how.
  ServiceEnd Join() {
    if (thread_.joinable()) {
      thread_.join();
    }
    return end_;
  }

  // Its device.
  [[nodiscard]] const FrameDevice& device() const { return device_; }

 private:
  // Its one device.
  FrameDevice device_;
  // Its connections to the coordinator.
  cluster::Link link_;
  // Set to have it leave.
  std::atomic<bool> leave_{false};
  // How its service ended, once thread_ has.
  ServiceEnd end_ = ServiceEnd::kCoordinatorLost;
  // Serves the coordinator.
  std::jthread thread_;
};

// One product of the test's frames, of kPixels × 1 pixels and one var of
// color, and what each device renders it into.
struct TestProduct {
  // Its camera, which says its frame (FrameOf).
  std::uint32_t camera = 0;
  // The render buffer of its var: one value per pixel.
  std::vector<float> pixels = std::vector<float>(kPixels, 0.0F);
  // Its var.
  std::array<device::FilmVar, 1> vars{};
  // Its frame parameters.
  device::FrameParameters frame;
  // Its counter.
  std::unique_ptr<device::PassCounter> passes =
      std::make_unique<device::PassCounter>(kSamplesPerPixel);
  // The films of the coordinator's devices, then of Workers, in that order.
  std::vector<device::HostFilm> films;
  // How Workers' render of it went; unset when it was not rendered.
  std::optional<std::expected<void, Error>> rendered;

  // The product of `camera`, with films for `devices` devices of the
  // coordinator's and Workers.
  TestProduct(std::uint32_t camera_number, std::size_t devices)
      : camera(camera_number), films(devices + 1) {
    vars.at(0) = {
        .source = device::VarSource::kColor,
        .pixels = pixels,
        .channels = 1,
    };
    frame.camera = device::CameraId{camera};
    frame.image.resolution = {kPixels, 1};
    frame.image.window = {.x_min = 0, .y_min = 0, .x_end = kPixels, .y_end = 1};
    frame.samples_per_pixel = kSamplesPerPixel;
    frame.vars = vars;
  }
};

// The frames of a test: `frames` frames of `products` products each, the
// products of all frames in their order.
std::vector<std::unique_ptr<TestProduct>> MakeFrames(std::uint32_t frames,
                                                     std::uint32_t products,
                                                     std::size_t devices) {
  std::vector<std::unique_ptr<TestProduct>> made;
  for (std::uint32_t frame = 0; frame < frames; ++frame) {
    for (std::uint32_t product = 0; product < products; ++product) {
      made.push_back(std::make_unique<TestProduct>(
          (frame * kCamerasPerFrame) + product, devices));
    }
  }
  return made;
}

// What a run of the frames is told, between its steps.
struct Hooks {
  // After the commit of frame `frame` has returned.
  std::function<void(std::uint32_t frame)> after_commit;
  // Whether the run is stopped: no product starts any more.
  const std::atomic<bool>* UMBRA_NULLABLE stopped = nullptr;
  // Whether Workers commits both frames, of two, before it waits for room
  // for any product: as the frame pipeline commits the next frame as soon
  // as it is added, while the products of the frame before still wait for
  // room.
  bool commit_ahead = false;
  // After Workers' render of the product of `camera` has returned, its
  // films taken in and merged.
  std::function<void(std::uint32_t camera)> after_render = {};
};

// Has `local`, the `index`th of the coordinator's devices, which holds
// frame `held` and has left `product`, come back for the passes returned to
// it, as the frame pipeline has it (src/delegate/frame_render.h): rebuilt
// to the product's frame when it is earlier, it renders them into a film of
// its own, combines that with its film of the product, and moves forward
// again.
void GoBack(Workers& workers, FrameDevice& local, std::size_t index,
            std::uint32_t held, TestProduct& product) {
  if (!workers.HasReturnedPasses(*product.passes)) {
    return;
  }
  const bool rebuilt = FrameOf(product.camera) < held;
  if (rebuilt) {
    const auto rebuild = workers.RebuildTo(*product.passes, local, held);
    ASSERT_TRUE(rebuild.has_value()) << rebuild.error().message();
  }
  device::HostFilm again;
  device::BatchLog log;
  const auto rendered =
      local.Render(product.frame, *product.passes, again, log);
  EXPECT_TRUE(rendered.has_value())
      << (rendered.has_value() ? "" : rendered.error().message());
  EXPECT_TRUE(device::AddFilm(product.films.at(index), again).has_value());
  if (rebuilt) {
    const auto moved = workers.MoveForward(local, held);
    EXPECT_TRUE(moved.has_value()) << moved.error().message();
  }
}

// Renders `products` on `locals`, the coordinator's devices, each going
// through the products in order on a thread of its own and committing each
// frame before its first product, and on `workers`, driven as the frame
// pipeline drives a device that renders several products at once: frame
// N+2 is committed only once Workers has rendered every product of frame N.
void RenderFrames(Workers& workers, std::span<FrameDevice* const> locals,
                  std::span<const std::unique_ptr<TestProduct>> products,
                  const Hooks& hooks = {}) {
  // Raised once every Render on Workers has returned: the coordinator's
  // devices stop coming back for returned passes then.
  std::atomic<bool> rendered_on_workers{false};
  std::vector<std::jthread> threads;
  for (std::size_t index = 0; index < locals.size(); ++index) {
    threads.emplace_back([&, index] {
      FrameDevice& local = *locals[index];
      std::optional<std::uint32_t> held;
      const auto go_back = [&](std::size_t before) {
        for (std::size_t at = 0; at < before; ++at) {
          GoBack(workers, local, index, *held, *products[at]);
        }
      };
      for (std::size_t at = 0; at < products.size(); ++at) {
        TestProduct& product = *products[at];
        if (held.has_value()) {
          go_back(at);
        }
        const std::uint32_t frame = FrameOf(product.camera);
        if (held != frame) {
          EXPECT_TRUE(local.Commit(ChangesOf(frame)).has_value());
          held = frame;
        }
        device::BatchLog log;
        const auto rendered = local.Render(product.frame, *product.passes,
                                           product.films.at(index), log);
        EXPECT_TRUE(rendered.has_value())
            << (rendered.has_value() ? "" : rendered.error().message());
      }
      // Between products, as the frame pipeline does, it comes back when
      // Workers rings that passes came back, and once it is done.
      const core::Bell& returns = workers.return_bell();
      while (held.has_value()) {
        const std::uint32_t seen = returns.rings();
        if (rendered_on_workers.load()) {
          break;
        }
        go_back(products.size());
        returns.AwaitRingAfter(seen);
      }
    });
  }
  // The threads that render each frame's products on Workers, by frame.
  std::map<std::uint32_t, std::vector<std::jthread>> lanes;
  std::optional<std::uint32_t> committed;
  if (hooks.commit_ahead && !products.empty()) {
    for (std::uint32_t frame = 0; frame <= FrameOf(products.back()->camera);
         ++frame) {
      EXPECT_TRUE(workers.Commit(ChangesOf(frame)).has_value());
      committed = frame;
    }
  }
  for (const std::unique_ptr<TestProduct>& product : products) {
    const std::uint32_t frame = FrameOf(product->camera);
    if (!hooks.commit_ahead && committed != frame) {
      // Joins the lanes of the frame two before.
      if (frame >= 2) {
        lanes.erase(frame - 2);
      }
      const auto commit = workers.Commit(ChangesOf(frame));
      EXPECT_TRUE(commit.has_value())
          << (commit.has_value() ? "" : commit.error().message());
      committed = frame;
      if (hooks.after_commit) {
        hooks.after_commit(frame);
      }
    }
    workers.AwaitRoomFor(*product->passes, frame);
    if (hooks.stopped != nullptr && hooks.stopped->load()) {
      continue;
    }
    TestProduct& rendering = *product;
    lanes[frame].emplace_back([&workers, &rendering, &hooks, locals] {
      device::BatchLog log;
      rendering.rendered =
          workers.Render(rendering.frame, *rendering.passes,
                         rendering.films.at(locals.size()), log);
      if (hooks.after_render) {
        hooks.after_render(rendering.camera);
      }
    });
  }
  lanes.clear();
  rendered_on_workers.store(true);
  workers.return_bell().Ring();
  threads.clear();
}

// The mean of SampleOf over every pass of the product of `camera`, at
// `pixel`: what the merge must give, computed apart from any device.
double ExpectedMean(std::uint32_t camera, std::int32_t pixel) {
  double sum = 0.0;
  for (std::uint32_t pass = 0; pass < kSamplesPerPixel; ++pass) {
    sum += SampleOf(camera, pass, pixel);
  }
  return sum / kSamplesPerPixel;
}

// Merges `product`'s films into its render buffer, and gives the passes
// merged and the ranges they are.
std::pair<std::uint64_t, device::PassRanges> Merge(TestProduct& product) {
  const std::optional<device::FilmLayout> layout =
      device::PlanFilm(product.frame);
  if (!layout.has_value()) {
    ADD_FAILURE() << "the product has no film";
    return {};
  }
  device::PassRanges ranges;
  const std::uint64_t merged =
      device::MergeFilms(product.films, *layout, product.vars, &ranges);
  return {merged, ranges};
}

// Checks that `product` was rendered without error, that every pass of it
// reached the merge exactly once, and that it holds the mean of every
// sample, up to the rounding of float32 merges. A pass rendered by a worker
// that then failed reaches the merge through another, so the merge, not the
// tally, says it is merged once.
void ExpectEveryPassMergedOnce(TestProduct& product) {
  SCOPED_TRACE(std::format("camera {}", product.camera));
  ASSERT_TRUE(product.rendered.has_value()) << "Workers did not render it";
  ASSERT_TRUE(product.rendered->has_value())
      << product.rendered->error().message();
  const auto [merged, ranges] = Merge(product);
  EXPECT_EQ(merged, kSamplesPerPixel);
  EXPECT_EQ(ranges,
            device::PassRanges({{.first = 0, .end = kSamplesPerPixel}}));
  for (std::int32_t pixel = 0; pixel < kPixels; ++pixel) {
    const double expected = ExpectedMean(product.camera, pixel);
    EXPECT_NEAR(product.pixels.at(static_cast<std::size_t>(pixel)), expected,
                expected * 1e-5)
        << "pixel " << pixel;
  }
}

// ExpectEveryPassMergedOnce, and every pass of `product` rendered once.
void ExpectEveryPassOnce(TestProduct& product, const Tally& tally) {
  ExpectEveryPassMergedOnce(product);
  SCOPED_TRACE(std::format("camera {}", product.camera));
  EXPECT_EQ(tally.CountsOf(product.camera),
            std::vector<int>(kSamplesPerPixel, 1));
}

// Waits until the workers connected so far have been accepted: the first
// commit waits for the joins on their way, but a link not yet accepted is
// not on its way.
void AwaitAccepted() {
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
}

// A hook that has a device wait, after its first batch of the first
// product, until `other` has rendered a pass of it too: a worker's second
// block is sized for half a second of its rate, which could take every
// pass left before the other's first request.
OnBatch AwaitingFirstPassOf(Tally& tally, std::string other) {
  return [&tally, other = std::move(other)](std::uint32_t camera, int batches) {
    if (camera == 0 && batches == 1) {
      EXPECT_TRUE(tally.HasRenderedCameraWithin(other, 0, kGateWait));
    }
  };
}

// A hook that has a worker's device, once it has taken every pass it takes
// of the product of `camera`, open `filmless` and hold its film until
// `release` opens: what a machine that fails between its last request and
// its film leaves behind.
OnRendered HoldingFilmOf(std::uint32_t camera, Gate& filmless, Gate& release) {
  return [camera, &filmless, &release](std::uint32_t rendered) {
    if (rendered == camera) {
      filmless.Open();
      static_cast<void>(release.IsOpenWithin(kGateWait));
    }
  };
}

// A worker that finds no pass left of the frame it renders moves to the
// next frame while another still renders the first: every pass of every
// product of both frames is merged exactly once, each worker's devices
// rendering every product from the frame it belongs to.
TEST(FramesAheadTest, WorkersOnTwoFramesMergeEveryPassOfEveryProductOnce) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kNone);
  TestWorker ahead(network, "ahead", tally,
                   AwaitingFirstPassOf(tally, "behind"));
  // The worker held back stays on the first product of frame 0 until the
  // other has rendered a pass of frame 1.
  std::atomic<bool> overlapped{false};
  TestWorker behind(
      network, "behind", tally, [&](std::uint32_t camera, int batches) {
        if (camera == 0 && batches == 1) {
          overlapped.store(tally.HasRenderedFrameWithin("ahead", 1, kGateWait));
        }
      });
  AwaitAccepted();
  auto products = MakeFrames(2, 2, 0);

  RenderFrames(*workers, {}, products);

  EXPECT_TRUE(overlapped.load())
      << "no worker moved to frame 1 while another rendered frame 0";
  for (const std::unique_ptr<TestProduct>& product : products) {
    ExpectEveryPassOnce(*product, tally);
  }
  EXPECT_EQ(tally.CamerasOf("behind").count(0), 1U);
  workers.reset();
  EXPECT_EQ(ahead.Join(), ServiceEnd::kRunEnded);
  EXPECT_EQ(behind.Join(), ServiceEnd::kRunEnded);
}

// Workers sends frame 1's change set before it has room for any product of
// frame 0: each product still goes out with its own frame, and a worker
// with no product yet does not commit frame 1 before it renders frame 0.
TEST(FramesAheadTest, AChangeSetSentAheadOfTheFrameBeforesProductsWaits) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kNone);
  TestWorker first(network, "first", tally);
  TestWorker second(network, "second", tally);
  AwaitAccepted();
  auto products = MakeFrames(2, 2, 0);

  RenderFrames(*workers, {}, products,
               {.after_commit = {}, .stopped = nullptr, .commit_ahead = true});

  for (const std::unique_ptr<TestProduct>& product : products) {
    ExpectEveryPassOnce(*product, tally);
  }
  workers.reset();
  EXPECT_EQ(first.Join(), ServiceEnd::kRunEnded);
  EXPECT_EQ(second.Join(), ServiceEnd::kRunEnded);
}

// A worker leaves in the middle of frame 0, holding frame 1's change set
// too: the passes it returns are rendered by the coordinator's device,
// which comes back for them, rebuilt to frame 0 when it has moved to frame
// 1, and every pass of both frames is merged once.
TEST(FramesAheadTest, AWorkerThatLeavesHoldingTwoFramesReturnsItsPasses) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kSome);
  Gate frame_one_sent;
  Gate left;
  // The others wait after their first batch until the leaving worker has
  // asked to leave, so that it holds passes of frame 0 when it goes.
  const OnBatch wait_for_leave = [&](std::uint32_t /*camera*/, int batches) {
    if (batches == 1) {
      EXPECT_TRUE(left.IsOpenWithin(kGateWait));
    }
  };
  FrameDevice local("cpu0", tally, wait_for_leave);
  TestWorker staying(network, "staying", tally, wait_for_leave);
  std::optional<TestWorker> leaving;
  leaving.emplace(network, "leaving", tally,
                  [&](std::uint32_t camera, int batches) {
                    if (camera == 0 && batches == 5) {
                      EXPECT_TRUE(frame_one_sent.IsOpenWithin(kGateWait));
                      leaving->Leave();
                      left.Open();
                    }
                  });
  AwaitAccepted();
  auto products = MakeFrames(2, 1, 1);
  const std::array<FrameDevice*, 1> locals = {&local};

  RenderFrames(*workers, locals, products,
               {.after_commit =
                    [&](std::uint32_t frame) {
                      if (frame == 1) {
                        frame_one_sent.Open();
                      }
                    },
                .stopped = nullptr});

  for (const std::unique_ptr<TestProduct>& product : products) {
    ExpectEveryPassOnce(*product, tally);
  }
  EXPECT_EQ(leaving->Join(), ServiceEnd::kLeft);
  EXPECT_FALSE(tally.CamerasOf("leaving").contains(kCamerasPerFrame));
  workers.reset();
  EXPECT_EQ(staying.Join(), ServiceEnd::kRunEnded);
}

// The only worker leaves frame 0's product, returning passes of it, and the
// coordinator's device, which already holds frame 1, comes back for them
// before Workers has committed frame 1: its rebuild to frame 0 waits for
// that commit, which goes to no worker, and goes on once it is made. The
// render of frame 1's product, which wakes the rebuild's wait too, starts
// only once the rebuild is checked.
TEST(FramesAheadTest, ARebuildGoesOnOnceACommitToNoWorkerIsMade) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kSome);
  FrameDevice local("cpu0", tally);
  std::optional<TestWorker> leaving;
  leaving.emplace(network, "leaving", tally,
                  [&](std::uint32_t camera, int batches) {
                    if (camera == 0 && batches == 1) {
                      leaving->Leave();
                    }
                  });
  AwaitAccepted();
  auto products = MakeFrames(2, 1, 1);
  TestProduct& first = *products.at(0);
  TestProduct& second = *products.at(1);
  ASSERT_TRUE(workers->Commit(ChangesOf(0)).has_value());
  workers->AwaitRoomFor(*first.passes, 0);
  std::jthread lane([&] {
    device::BatchLog log;
    first.rendered =
        workers->Render(first.frame, *first.passes, first.films.at(1), log);
  });
  const auto deadline = std::chrono::steady_clock::now() + kGateWait;
  while (!workers->HasReturnedPasses(*first.passes) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_TRUE(workers->HasReturnedPasses(*first.passes));
  EXPECT_EQ(leaving->Join(), ServiceEnd::kLeft);
  ASSERT_TRUE(local.Commit(ChangesOf(1)).has_value());
  Gate rebuilt;
  std::jthread back([&] {
    GoBack(*workers, local, 0, 1, first);
    rebuilt.Open();
  });
  // Long enough for the rebuild to be waiting for frame 1.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  ASSERT_TRUE(workers->Commit(ChangesOf(1)).has_value());

  EXPECT_TRUE(rebuilt.IsOpenWithin(kGateWait))
      << "the rebuild still waits for a commit made";
  workers->AwaitRoomFor(*second.passes, 1);
  device::BatchLog log;
  EXPECT_TRUE(
      workers->Render(second.frame, *second.passes, second.films.at(1), log)
          .has_value());
  back.join();
  lane.join();
  ExpectEveryPassOnce(first, tally);
  workers.reset();
}

// A worker fails, its control connection closed, holding a batch of frame 0
// and frame 1's change set: every pass of its blocks reaches the merge
// through the others, and every pass of both frames is merged once.
TEST(FramesAheadTest, AWorkerThatFailsHoldingTwoFramesHasItsPassesRendered) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kSome);
  Gate frame_one_sent;
  Gate held;
  Gate release;
  // The others wait after their first batch until the failing worker holds
  // its own, so that it fails holding passes of frame 0.
  const OnBatch wait_for_held = [&](std::uint32_t /*camera*/, int batches) {
    if (batches == 1) {
      EXPECT_TRUE(held.IsOpenWithin(kGateWait));
    }
  };
  FrameDevice local("cpu0", tally, wait_for_held);
  TestWorker alive(network, "alive", tally, wait_for_held);
  // The failing worker's device holds its first batch, unrendered for the
  // merge, until the test lets it go.
  std::optional<TestWorker> failing;
  failing.emplace(network, "failing", tally,
                  [&](std::uint32_t camera, int batches) {
                    if (camera == 0 && batches == 1) {
                      held.Open();
                      static_cast<void>(release.IsOpenWithin(kGateWait));
                    }
                  });
  AwaitAccepted();
  auto products = MakeFrames(2, 1, 1);
  // Once it holds its batch and frame 1's change set has gone out, its
  // control connection closes.
  const std::jthread closer([&] {
    EXPECT_TRUE(held.IsOpenWithin(kGateWait));
    EXPECT_TRUE(frame_one_sent.IsOpenWithin(kGateWait));
    failing->CloseControl();
  });
  const std::array<FrameDevice*, 1> locals = {&local};

  RenderFrames(*workers, locals, products,
               {.after_commit =
                    [&](std::uint32_t frame) {
                      if (frame == 1) {
                        frame_one_sent.Open();
                      }
                    },
                .stopped = nullptr});

  release.Open();
  EXPECT_EQ(failing->Join(), ServiceEnd::kCoordinatorLost);
  // Its batch was counted in the tally but never merged: the tally of
  // frame 0 counts it twice, once by it and once by whoever rendered it
  // again, so only the merge is checked for that product.
  ExpectEveryPassMergedOnce(*products.at(0));
  ExpectEveryPassOnce(*products.at(1), tally);
  workers.reset();
  EXPECT_EQ(alive.Join(), ServiceEnd::kRunEnded);
}

// A worker joins once frame 1's change set has gone out, while a worker
// still renders frame 0: it catches up from a snapshot of frame 0, the
// oldest in progress, with frame 1's change set behind it, renders frame 0,
// then moves to frame 1, committing it, while the other still holds
// passes of frame 0, and every pass of both frames is merged once. The
// coordinator's own device renders what a worker would return, so no
// worker stays behind on frame 0 for it.
TEST(FramesAheadTest, ALateWorkerJoinsMidOverlapOnTheNextFrame) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kSome);
  // The coordinator's device and the late worker wait after their first
  // batch of frame 0 until the worker held back has a pass of it too:
  // alone, they would take every pass before it asks. The coordinator's
  // device, which takes from frame 1's counter as soon as it is done with
  // frame 0, whatever the workers do, also waits after its first batch of
  // frame 1 until the late worker has a pass of it: alone, it would take
  // every pass of frame 1 before the late worker has caught up.
  const OnBatch await_behind = AwaitingFirstPassOf(tally, "behind");
  FrameDevice local("cpu0", tally, [&](std::uint32_t camera, int batches) {
    await_behind(camera, batches);
    if (camera == kCamerasPerFrame && batches == 1) {
      EXPECT_TRUE(tally.HasRenderedFrameWithin("late", 1, kGateWait));
    }
  });
  // It holds its block of frame 0, after its first batch, until the late
  // worker has rendered a pass of frame 1.
  std::atomic<bool> late_rendered{false};
  TestWorker behind(network, "behind", tally,
                    [&](std::uint32_t camera, int batches) {
                      if (camera == 0 && batches == 1) {
                        late_rendered.store(
                            tally.HasRenderedFrameWithin("late", 1, kGateWait));
                      }
                    });
  AwaitAccepted();
  auto products = MakeFrames(2, 1, 1);
  std::optional<TestWorker> late;
  const std::array<FrameDevice*, 1> locals = {&local};

  RenderFrames(*workers, locals, products,
               {.after_commit =
                    [&](std::uint32_t frame) {
                      if (frame == 1) {
                        late.emplace(network, "late", tally,
                                     AwaitingFirstPassOf(tally, "behind"));
                      }
                    },
                .stopped = nullptr});

  EXPECT_TRUE(late_rendered.load())
      << "the late worker rendered no pass of frame 1 while frame 0 rendered";
  for (const std::unique_ptr<TestProduct>& product : products) {
    ExpectEveryPassOnce(*product, tally);
  }
  workers.reset();
  EXPECT_EQ(late->Join(), ServiceEnd::kRunEnded);
  EXPECT_EQ(behind.Join(), ServiceEnd::kRunEnded);
}

// A worker joins once frame 1's change set has gone out, and the only
// worker on frame 0 then leaves: the late worker, caught up from a
// snapshot of frame 0, renders the passes returned, and every pass of both
// frames is merged once, with no device of the coordinator's own.
TEST(FramesAheadTest, ALateWorkerRendersWhatALeavingOneReturnsOfTheOldFrame) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kNone);
  Gate late_started;
  std::optional<TestWorker> late;
  std::optional<TestWorker> leaving;
  leaving.emplace(
      network, "leaving", tally, [&](std::uint32_t camera, int batches) {
        if (camera != 0 || batches != 1) {
          return;
        }
        // It leaves once the late worker has committed its snapshot, from
        // its first batch, which it renders whatever the late worker takes.
        EXPECT_TRUE(late_started.IsOpenWithin(kGateWait));
        const auto deadline = std::chrono::steady_clock::now() + kGateWait;
        while (late->device().commits() == 0 &&
               std::chrono::steady_clock::now() < deadline) {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        leaving->Leave();
      });
  AwaitAccepted();
  auto products = MakeFrames(2, 1, 0);

  RenderFrames(*workers, {}, products,
               {.after_commit =
                    [&](std::uint32_t frame) {
                      if (frame == 1) {
                        late.emplace(network, "late", tally);
                        late_started.Open();
                      }
                    },
                .stopped = nullptr});

  for (const std::unique_ptr<TestProduct>& product : products) {
    ExpectEveryPassOnce(*product, tally);
  }
  EXPECT_EQ(leaving->Join(), ServiceEnd::kLeft);
  EXPECT_EQ(tally.CamerasOf("late"),
            std::set<std::uint32_t>({0, kCamerasPerFrame}));
  workers.reset();
  EXPECT_EQ(late->Join(), ServiceEnd::kRunEnded);
}

// With no device of the coordinator's own, the only worker left on frame 0
// fails, its control connection closed, holding a batch of it, once the
// other has moved to frame 1: no worker holds frame 0 any more, and every
// pass of the failed worker's blocks goes back. The one on frame 1 rebuilds
// its render data from the snapshot of frame 0, renders the passes
// returned, and moves on to frame 2 through frame 1 again. Its device
// refuses a product of a frame it does not hold, so the rebuild is checked
// by the render itself; and every pass of every frame is merged once.
TEST(FramesAheadTest, PassesReturnedToAFrameEveryWorkerLeftAreRenderedOnce) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kNone);
  Gate held;
  Gate release;
  // The staying worker waits after its first batch of frame 0 until the
  // failing one holds its own.
  TestWorker staying(network, "staying", tally,
                     [&](std::uint32_t camera, int batches) {
                       if (camera == 0 && batches == 1) {
                         EXPECT_TRUE(held.IsOpenWithin(kGateWait));
                       }
                     });
  // The failing worker's device holds its first batch, unrendered for the
  // merge, until the test lets it go.
  std::optional<TestWorker> failing;
  failing.emplace(network, "failing", tally,
                  [&](std::uint32_t camera, int batches) {
                    if (camera == 0 && batches == 1) {
                      held.Open();
                      static_cast<void>(release.IsOpenWithin(kGateWait));
                    }
                  });
  AwaitAccepted();
  auto products = MakeFrames(3, 1, 0);
  // Once the staying worker is on frame 1, the failing one's control
  // connection closes.
  const std::jthread closer([&] {
    EXPECT_TRUE(held.IsOpenWithin(kGateWait));
    EXPECT_TRUE(tally.HasRenderedFrameWithin("staying", 1, kGateWait));
    failing->CloseControl();
  });

  RenderFrames(*workers, {}, products);

  release.Open();
  EXPECT_EQ(failing->Join(), ServiceEnd::kCoordinatorLost);
  // Its batch is in the tally, but never merged: see
  // ExpectEveryPassMergedOnce.
  ExpectEveryPassMergedOnce(*products.at(0));
  ExpectEveryPassOnce(*products.at(1), tally);
  ExpectEveryPassOnce(*products.at(2), tally);
  EXPECT_EQ(tally.CamerasOf("failing"), std::set<std::uint32_t>({0}));
  // Frames 0 and 1, the rebuild to frame 0, then frames 1 and 2.
  EXPECT_EQ(staying.device().commits(), 5);
  workers.reset();
  EXPECT_EQ(staying.Join(), ServiceEnd::kRunEnded);
}

// The run is suspended while workers render two frames: every counter in
// flight is stopped, each worker finishes the batches it holds, and every
// product holds exactly the passes its devices rendered, each once.
TEST(FramesAheadTest, ASuspendWithTwoFramesInProgressKeepsEveryPassOnce) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kNone);
  auto products = MakeFrames(2, 2, 0);
  std::atomic<bool> stopped{false};
  TestWorker ahead(network, "ahead", tally,
                   AwaitingFirstPassOf(tally, "behind"));
  // Once the other is on frame 1, the held-back worker stops the run, as a
  // signal does, by stopping the counter of every product.
  TestWorker behind(
      network, "behind", tally, [&](std::uint32_t camera, int batches) {
        if (camera == 0 && batches == 1) {
          EXPECT_TRUE(tally.HasRenderedFrameWithin("ahead", 1, kGateWait));
          stopped.store(true);
          for (const auto& product : products) {
            product->passes->Stop();
          }
        }
      });
  AwaitAccepted();

  RenderFrames(*workers, {}, products,
               {.after_commit = {}, .stopped = &stopped});

  std::uint64_t rendered = 0;
  for (const std::unique_ptr<TestProduct>& product : products) {
    SCOPED_TRACE(std::format("camera {}", product->camera));
    if (!product->rendered.has_value()) {
      EXPECT_EQ(tally.CountsOf(product->camera),
                std::vector<int>(kSamplesPerPixel, 0));
      continue;
    }
    ASSERT_TRUE(product->rendered->has_value())
        << product->rendered->error().message();
    const auto [merged, ranges] = Merge(*product);
    const std::vector<int> counts = tally.CountsOf(product->camera);
    device::PassRanges tallied;
    for (std::uint32_t pass = 0; pass < kSamplesPerPixel; ++pass) {
      EXPECT_LE(counts.at(pass), 1) << "pass " << pass;
      if (counts.at(pass) > 0) {
        tallied.Add({.first = pass, .end = pass + 1});
      }
    }
    EXPECT_EQ(ranges, tallied);
    EXPECT_EQ(merged, tallied.passes());
    rendered += merged;
  }
  EXPECT_TRUE(tally.CamerasOf("ahead").contains(kCamerasPerFrame));
  EXPECT_GT(rendered, 0U);
  workers.reset();
}

// A worker reports every pass of its blocks of the only product taken, the
// counter exhausted, and fails, its control connection closed, before its
// film arrives: its passes are in no film taken in, so they go back, and
// the coordinator's device comes back for them. Every pass is merged once,
// and the progress counts each pass once, those rendered again included.
TEST(FramesAheadTest, AWorkerLostBeforeItsFilmArrivesHasItsPassesRendered) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kSome);
  Gate filmless;
  Gate release;
  FrameDevice local("cpu0", tally, AwaitingFirstPassOf(tally, "failing"));
  TestWorker failing(network, "failing", tally, {},
                     HoldingFilmOf(0, filmless, release));
  AwaitAccepted();
  core::ProgressPhase progress("Rendering", "passes");
  auto products = MakeFrames(1, 1, 1);
  products.at(0)->passes =
      std::make_unique<device::PassCounter>(kSamplesPerPixel, &progress);
  const std::jthread closer([&] {
    EXPECT_TRUE(filmless.IsOpenWithin(kGateWait));
    failing.CloseControl();
  });
  const std::array<FrameDevice*, 1> locals = {&local};

  RenderFrames(*workers, locals, products);

  release.Open();
  EXPECT_EQ(failing.Join(), ServiceEnd::kCoordinatorLost);
  EXPECT_TRUE(tally.CamerasOf("failing").contains(0));
  // Its passes are in the tally, but never merged: see
  // ExpectEveryPassMergedOnce.
  ExpectEveryPassMergedOnce(*products.at(0));
  EXPECT_EQ(progress.Work(), kSamplesPerPixel);
  workers.reset();
}

// With no device of the coordinator's own, a worker reports every pass of
// its blocks of the first product taken once the other has rendered every
// pass of the second, and fails, its control connection closed, before its
// film of the first arrives: the other worker goes back to the first
// product for the passes that went back, and every pass is merged once.
TEST(FramesAheadTest, AWorkerOnTheNextProductGoesBackForALostWorkersPasses) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kNone);
  Gate filmless;
  Gate release;
  TestWorker ahead(network, "ahead", tally,
                   AwaitingFirstPassOf(tally, "failing"));
  // It holds its block of the first product, after its first batch, until
  // the other has rendered every pass of the second: no product has a pass
  // at hand then, so it renders the rest of its blocks and asks again,
  // every pass of them taken.
  TestWorker failing(
      network, "failing", tally,
      [&](std::uint32_t camera, int batches) {
        if (camera == 0 && batches == 1) {
          EXPECT_TRUE(tally.HasRenderedEveryPassWithin(1, kGateWait));
        }
      },
      HoldingFilmOf(0, filmless, release));
  AwaitAccepted();
  auto products = MakeFrames(1, 2, 0);
  const std::jthread closer([&] {
    EXPECT_TRUE(filmless.IsOpenWithin(kGateWait));
    failing.CloseControl();
  });

  RenderFrames(*workers, {}, products);

  release.Open();
  EXPECT_EQ(failing.Join(), ServiceEnd::kCoordinatorLost);
  EXPECT_EQ(tally.CamerasOf("failing"), std::set<std::uint32_t>({0}));
  ExpectEveryPassMergedOnce(*products.at(0));
  ExpectEveryPassOnce(*products.at(1), tally);
  workers.reset();
  EXPECT_EQ(ahead.Join(), ServiceEnd::kRunEnded);
}

// With no device of the coordinator's own, a worker moves to the second
// product while the other still holds a block of the first, and reports
// every pass of the second taken. It fails, its control connection
// closed, once its film of the first product has been taken in and merged,
// and before its film of the second arrives. Its film of the first product
// stays merged, each of its passes once, and the passes of the second go
// back, for the other worker to render once.
TEST(FramesAheadTest, ALostWorkersFilmTakenInStaysMergedAndTheRestGoesBack) {
  cluster::InMemoryNetwork network;
  Tally tally;
  auto workers = Workers::Start(network, OwnDevices::kNone);
  Gate filmless;
  Gate release;
  // It holds its block of the first product, after its first batch, until
  // the other holds its film of the second.
  TestWorker slow(network, "slow", tally,
                  [&](std::uint32_t camera, int batches) {
                    if (camera == 0 && batches == 1) {
                      EXPECT_TRUE(filmless.IsOpenWithin(kGateWait));
                    }
                  });
  TestWorker failing(network, "failing", tally,
                     AwaitingFirstPassOf(tally, "slow"),
                     HoldingFilmOf(1, filmless, release));
  AwaitAccepted();
  auto products = MakeFrames(1, 2, 0);
  Gate first_merged;
  // Once the failing worker holds its film of the second product and the
  // first product's render has taken its film of the first in.
  const std::jthread closer([&] {
    EXPECT_TRUE(filmless.IsOpenWithin(kGateWait));
    EXPECT_TRUE(first_merged.IsOpenWithin(kGateWait));
    failing.CloseControl();
  });

  RenderFrames(*workers, {}, products,
               {.after_commit = {},
                .stopped = nullptr,
                .commit_ahead = false,
                .after_render = [&](std::uint32_t camera) {
                  if (camera == 0) {
                    first_merged.Open();
                  }
                }});

  release.Open();
  EXPECT_EQ(failing.Join(), ServiceEnd::kCoordinatorLost);
  EXPECT_EQ(tally.CamerasOf("failing"), std::set<std::uint32_t>({0, 1}));
  ExpectEveryPassOnce(*products.at(0), tally);
  ExpectEveryPassMergedOnce(*products.at(1));
  workers.reset();
  EXPECT_EQ(slow.Join(), ServiceEnd::kRunEnded);
}

}  // namespace
}  // namespace umbra::remote
