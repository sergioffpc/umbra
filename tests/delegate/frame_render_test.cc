// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of FramePipeline, which renders every product of a frame on every
// device at once, for frames one after another, each device moving to the
// next product, or the next frame, as soon as it finds no pass left in its
// own (docs/adr/0027-devices-run-one-frame-ahead.md). Its correctness is
// that of the merge: every pass of every product reaches the product's
// merge exactly once, whichever device renders it and whenever, so that
// the image is the mean of every sample, as with every device on one
// product. Beyond that: a device does move on while another still renders
// the product before, so that the tail of a product no longer idles the
// devices; the products are finished in their order; a device commits the
// next frame on its own and renders it while another finishes the frame
// before, and the host can wait for every commit; and a run asked to stop,
// or a device that fails, halts both frames, starting no product no device
// has started.
//
// The devices here render no image: pass s of a product writes s into the
// film's one value, so a film holds the mean of the pass numbers it
// rendered, and the merge of a product of n passes, each once, is the mean
// of 0 to n − 1, (n − 1) / 2.

#include "frame_render.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "frame_progress.h"
#include "umbra/core/bell.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"
#include "umbra/device/remote_workers.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// How long a test waits for another thread before it gives up: long enough
// never to fail a correct render, short enough that a wrong one fails
// rather than hangs.
constexpr std::chrono::seconds kPatience{10};

// A flag one thread raises and another waits for.
class Signal {
 public:
  // Raises it, waking whoever waits.
  void Raise() {
    {
      const std::scoped_lock lock(mutex_);
      state_ = State::kRaised;
    }
    raised_.notify_all();
  }

  // Waits until it is raised, at most kPatience: whether it was in time.
  bool IsRaisedInTime() {
    std::unique_lock lock(mutex_);
    return raised_.wait_for(lock, kPatience,
                            [this] { return state_ == State::kRaised; });
  }

 private:
  // Whether it is raised.
  enum class State : std::uint8_t { kLowered, kRaised };

  std::mutex mutex_;
  std::condition_variable raised_;
  State state_ = State::kLowered;
};

// What a device's render calls after each batch: given the frame
// parameters of the product, which tell the products apart, and the batch.
using BatchHook =
    std::function<void(const device::FrameParameters&, device::PassBatch)>;

// What a device that renders several products at once calls as it waits
// for room for a product: given the product's counter and frame number.
using RoomHook =
    std::function<void(const device::PassCounter&, std::uint32_t frame)>;

// A device that renders each pass s as the value s, in batches of its own
// size, into a film of one value, calling a hook after each batch, and
// failing the product whose frame parameters are `fails`, if any.
class PassDevice final : public device::Device, public device::RemoteWorkers {
 public:
  PassDevice(std::string name, std::uint32_t batch)
      : name_(std::move(name)), batch_(batch) {}

  [[nodiscard]] std::string_view name() const UMBRA_LIFETIMEBOUND override {
    return name_;
  }

  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& /*changes*/) override {
    if (committing_ != nullptr) {
      committing_->Raise();
      EXPECT_TRUE(halted_.IsRaisedInTime()) << "the device was not halted";
    }
    return {};
  }

  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override {
    if (before_ != nullptr) {
      before_(frame, {});
    }
    if (&frame == fails_) {
      return std::unexpected(Error(ErrorCode::kInternal, "out of memory"));
    }
    device::PassRanges held;
    double sum = 0.0;
    auto rendered = passes.ForEachBatch(
        batch_, batches,
        [&](device::PassBatch batch) -> std::expected<void, Error> {
          held.Add(batch);
          for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
            sum += pass;
          }
          if (after_ != nullptr) {
            after_(frame, batch);
          }
          return {};
        });
    if (held.passes() == 0) {
      return rendered;
    }
    const auto mean =
        static_cast<float>(sum / static_cast<double>(held.passes()));
    return film.Write(1, held, [mean](std::span<float> into) {
      into.front() = mean;
      return std::expected<void, Error>();
    });
  }

  // Calls `hook` as each render starts, with an empty batch.
  void BeforeEachRender(BatchHook hook) { before_ = std::move(hook); }
  // Calls `hook` after each batch it renders.
  void AfterEachBatch(BatchHook hook) { after_ = std::move(hook); }
  // Fails the render of the product of `frame`.
  void Fail(const device::FrameParameters& frame) { fails_ = &frame; }
  // Renders several products at once, as the workers of a distributed
  // render, calling `hook` as it waits for room for each.
  void RenderSeveral(RoomHook hook) { room_ = std::move(hook); }
  // Has each commit raise `committing`, then wait until the device is
  // halted, at most kPatience, as the workers' first commit waits for a
  // worker that never comes.
  void CommitOnceHalted(Signal& committing) { committing_ = &committing; }

  [[nodiscard]] device::RemoteWorkers* UMBRA_NULLABLE
  remote_workers() override {
    return room_ != nullptr ? this : nullptr;
  }
  void AwaitRoomFor(const device::PassCounter& passes,
                    std::uint32_t frame) override {
    room_(passes, frame);
  }
  [[nodiscard]] std::vector<device::WorkerFigures> TakeRenderWorkers(
      const device::PassCounter& /*passes*/) override {
    return {};
  }
  [[nodiscard]] bool HasReturnedPasses(
      const device::PassCounter& /*passes*/) override {
    return false;
  }
  [[nodiscard]] core::Bell& return_bell() override { return bell_; }
  [[nodiscard]] std::expected<void, Error> RebuildTo(
      const device::PassCounter& /*passes*/, device::Device& /*device*/,
      std::uint32_t /*held*/) override {
    return {};
  }
  [[nodiscard]] std::expected<void, Error> MoveForward(
      device::Device& /*device*/, std::uint32_t /*held*/) override {
    return {};
  }
  void Halt() override { halted_.Raise(); }

 private:
  std::string name_;
  std::uint32_t batch_;
  // See device::RemoteWorkers::return_bell.
  core::Bell bell_;
  BatchHook before_;
  BatchHook after_;
  RoomHook room_;
  // See CommitOnceHalted; null for a commit that waits for nothing.
  Signal* UMBRA_NULLABLE committing_ = nullptr;
  // Raised by Halt.
  Signal halted_;
  const device::FrameParameters* UMBRA_NULLABLE fails_ = nullptr;
};

// One product of the frame and everything its devices render into.
struct Product {
  // A product of `passes` passes, rendered by `devices` devices.
  Product(std::uint32_t passes, std::size_t devices)
      : counter(passes),
        films(devices),
        runs(devices),
        watches(devices),
        devices(devices) {
    frame.samples_per_pixel = passes;
  }

  // A product of `passes` passes, rendered by `devices` devices, resumed
  // from a checkpoint whose film holds the passes of `held`: one more film
  // after the devices', which a merge takes in as any device's.
  Product(std::uint32_t passes, std::size_t devices,
          const device::PassRanges& held)
      : counter(passes, held, nullptr),
        films(devices + 1),
        runs(devices),
        watches(devices),
        devices(devices) {
    frame.samples_per_pixel = passes;
    double sum = 0.0;
    for (const device::PassBatch range : held.ranges()) {
      for (std::uint32_t pass = range.first; pass < range.end; ++pass) {
        sum += pass;
      }
    }
    const auto mean =
        static_cast<float>(sum / static_cast<double>(held.passes()));
    const auto written =
        films.back().Write(1, held, [mean](std::span<float> into) {
          into.front() = mean;
          return std::expected<void, Error>();
        });
    EXPECT_TRUE(written.has_value());
  }

  device::PassCounter counter;
  // The devices' films, then the checkpoint's, if any.
  std::vector<device::HostFilm> films;
  std::vector<DeviceRun> runs;
  std::vector<DeviceWatch> watches;
  std::size_t devices;
  device::FrameParameters frame;

  // What the pipeline reads of it.
  [[nodiscard]] ProductRender Render() {
    return {
        .frame = &frame,
        .passes = &counter,
        .films = std::span(films).first(devices),
        .runs = runs,
        .watches = watches,
    };
  }
};

// The products of a frame, of these numbers of passes, on `devices`
// devices; a deque, since a product never moves.
std::deque<Product> ProductsOf(std::initializer_list<std::uint32_t> passes,
                               std::size_t devices) {
  std::deque<Product> products;
  for (const std::uint32_t count : passes) {
    products.emplace_back(count, devices);
  }
  return products;
}

// The renders of `products`, for FramePipeline::Add.
std::vector<ProductRender> RendersOf(std::deque<Product>& products) {
  std::vector<ProductRender> renders;
  renders.reserve(products.size());
  for (Product& product : products) {
    renders.push_back(product.Render());
  }
  return renders;
}

// Renders `products` on `devices` as the only frame of a pipeline, under
// `control`, if any, telling `events`: returns once every product is
// finished, with what FramePipeline::FinishOldest returns.
[[nodiscard]] std::expected<void, Error> RenderFrame(
    std::span<device::Device* const> devices,
    std::span<const ProductRender> products,
    const RunControl* UMBRA_NULLABLE control, ProductEvents& events) {
  FramePipeline pipeline(devices, control);
  pipeline.Add(products, events);
  return pipeline.FinishOldest();
}

// What the events said, in the order said.
class RecordedEvents final : public ProductEvents {
 public:
  explicit RecordedEvents(std::size_t products)
      : ends_(products, std::nullopt) {}

  // Commits an empty change set to `device`, as the frame's would be.
  [[nodiscard]] std::expected<void, Error> Commit(
      device::Device& device) override {
    if (held_ != nullptr && device.name() == holds_) {
      static_cast<void>(held_->IsRaisedInTime());
    }
    if (auto committed = device.Commit(device::ChangeSet{});
        !committed.has_value()) {
      return committed;
    }
    const std::scoped_lock lock(mutex_);
    committed_.emplace_back(device.name());
    if (device.name() == fails_) {
      return std::unexpected(Error(ErrorCode::kInternal, "no memory left"));
    }
    return {};
  }
  void Started(std::size_t index) override {
    const std::scoped_lock lock(mutex_);
    started_.push_back(index);
  }
  void Oldest(std::size_t index) override { oldest_.push_back(index); }
  void Finished(std::size_t index, ProductEnd end,
                std::chrono::steady_clock::time_point /*returned*/) override {
    finished_.push_back(index);
    ends_.at(index) = end;
  }

  [[nodiscard]] std::vector<std::size_t> started() {
    const std::scoped_lock lock(mutex_);
    return started_;
  }
  // The names of the devices that committed the frame, in the order they
  // did.
  [[nodiscard]] std::vector<std::string> committed() {
    const std::scoped_lock lock(mutex_);
    return committed_;
  }
  // Fails the commit of the device named `name`.
  void FailCommitOf(std::string name) { fails_ = std::move(name); }
  // Holds the commit of the device named `name` until `release`, which
  // outlives it, is raised.
  void HoldCommitOf(std::string name, Signal& release) {
    holds_ = std::move(name);
    held_ = &release;
  }
  [[nodiscard]] const std::vector<std::size_t>& oldest() const {
    return oldest_;
  }
  [[nodiscard]] const std::vector<std::size_t>& finished() const {
    return finished_;
  }
  [[nodiscard]] std::optional<ProductEnd> end(std::size_t index) const {
    return ends_.at(index);
  }

 private:
  std::mutex mutex_;
  std::vector<std::string> committed_;
  std::string fails_;
  std::string holds_;
  Signal* held_ = nullptr;
  std::vector<std::size_t> started_;
  std::vector<std::size_t> oldest_;
  std::vector<std::size_t> finished_;
  std::vector<std::optional<ProductEnd>> ends_;
};

// What the merge of a product's films gives.
struct Merged {
  // The merged value: the mean of the pass numbers merged.
  float value = 0.0F;
  // The passes merged, as one set.
  device::PassRanges ranges;
  // The passes of every film added up: as many as `ranges` holds only
  // when no pass is in two films.
  std::uint64_t passes = 0;
};

// Merges `product`'s films as the render pass does.
Merged Merge(const Product& product) {
  device::FilmLayout layout;
  layout.count = 1;
  layout.floats = 1;
  Merged merged;
  const std::array<device::FilmVar, 1> vars{
      device::FilmVar{
          .source = device::VarSource::kColor,
          .pixels = std::span(&merged.value, 1),
          .channels = 1,
      },
  };
  device::MergeFilms(product.films, layout, vars, &merged.ranges);
  for (const device::HostFilm& film : product.films) {
    film.Read([&merged](const device::FilmView& view) {
      merged.passes += view.passes;
    });
  }
  return merged;
}

// Expects that `product`, of `passes` passes, merged each of them once.
void ExpectEveryPassOnce(const Product& product, std::uint32_t passes) {
  const Merged merged = Merge(product);
  EXPECT_EQ(merged.ranges, (device::PassRanges{{.first = 0, .end = passes}}));
  EXPECT_EQ(merged.passes, passes);
  // The mean of 0 to n − 1.
  EXPECT_NEAR(merged.value, (static_cast<float>(passes) - 1.0F) / 2.0F, 1e-4F);
}

TEST(FramePipelineTest, MergesEveryPassOfEveryProductExactlyOnce) {
  PassDevice cpu0("cpu0", 1);
  PassDevice cpu1("cpu1", 2);
  PassDevice gpu0("gpu0", 5);
  const std::array<device::Device*, 3> devices{&cpu0, &cpu1, &gpu0};
  std::deque<Product> products = ProductsOf({7, 64, 1, 33}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());

  const auto rendered = RenderFrame(devices, renders, nullptr, events);

  ASSERT_TRUE(rendered.has_value());
  ExpectEveryPassOnce(products.at(0), 7);
  ExpectEveryPassOnce(products.at(1), 64);
  ExpectEveryPassOnce(products.at(2), 1);
  ExpectEveryPassOnce(products.at(3), 33);
  EXPECT_EQ(events.finished(), (std::vector<std::size_t>{0, 1, 2, 3}));
  EXPECT_EQ(events.oldest(), (std::vector<std::size_t>{0, 1, 2, 3}));
  for (std::size_t index = 0; index < products.size(); ++index) {
    EXPECT_EQ(events.end(index), ProductEnd::kRendered);
  }
}

// The slow device holds a batch of product 0 until the fast one has
// started product 1: with every device on one product at a time, the fast
// one would wait for it, and neither would ever go on.
TEST(FramePipelineTest, ADeviceStartsTheNextProductWhileAnotherFinishesOne) {
  PassDevice slow("cpu0", 1);
  PassDevice fast("gpu0", 1);
  const std::array<device::Device*, 2> devices{&slow, &fast};
  std::deque<Product> products = ProductsOf({4, 8}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());
  Signal slow_holds_a_batch;
  Signal fast_started_the_next;
  std::atomic<bool> overlapped{false};
  const device::FrameParameters& first = products.at(0).frame;
  const device::FrameParameters& second = products.at(1).frame;
  std::atomic<bool> held{false};
  slow.AfterEachBatch(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame == &first && !held.exchange(true)) {
          slow_holds_a_batch.Raise();
          overlapped = fast_started_the_next.IsRaisedInTime();
        }
      });
  fast.BeforeEachRender(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame == &first) {
          static_cast<void>(slow_holds_a_batch.IsRaisedInTime());
        } else if (&frame == &second) {
          fast_started_the_next.Raise();
        }
      });

  const auto rendered = RenderFrame(devices, renders, nullptr, events);

  ASSERT_TRUE(rendered.has_value());
  EXPECT_TRUE(overlapped);
  ExpectEveryPassOnce(products.at(0), 4);
  ExpectEveryPassOnce(products.at(1), 8);
}

TEST(FramePipelineTest, AStoppedRunStopsTheProductRenderingAndStartsNoOther) {
  PassDevice cpu0("cpu0", 1);
  const std::array<device::Device*, 1> devices{&cpu0};
  std::deque<Product> products = ProductsOf({1000, 8, 8}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());
  RunControl control;
  device::PassCounter& first = products.at(0).counter;
  cpu0.AfterEachBatch(
      [&](const device::FrameParameters& /*frame*/, device::PassBatch batch) {
        if (batch.first == 0) {
          control.Request(RunStop::kSuspend);
          // The run control's watch stops the counter within a poll.
          const auto deadline = std::chrono::steady_clock::now() + kPatience;
          while (!first.IsStopped() &&
                 std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
          }
        }
      });

  const auto rendered = RenderFrame(devices, renders, &control, events);

  ASSERT_TRUE(rendered.has_value());
  EXPECT_EQ(events.end(0), ProductEnd::kStopped);
  EXPECT_EQ(events.end(1), ProductEnd::kNotStarted);
  EXPECT_EQ(events.end(2), ProductEnd::kNotStarted);
  EXPECT_EQ(events.started(), (std::vector<std::size_t>{0}));
  EXPECT_EQ(events.oldest(), (std::vector<std::size_t>{0}));
  EXPECT_EQ(events.finished(), (std::vector<std::size_t>{0, 1, 2}));
  const Merged merged = Merge(products.at(0));
  EXPECT_GE(merged.passes, 1U);
  EXPECT_LT(merged.passes, 1000U);
  EXPECT_EQ(merged.passes, merged.ranges.passes());
}

// The workers' commit waits for what no counter's stop ends, as their first
// commit waits for a worker with no device of the coordinator's: a run
// asked to stop halts the workers too, which ends the wait, so that every
// commit is counted and the frame ends with no product started.
TEST(FramePipelineTest, AStoppedRunEndsTheWorkersWaitInTheirCommit) {
  PassDevice workers("workers", 1);
  workers.RenderSeveral(
      [](const device::PassCounter& /*passes*/, std::uint32_t /*frame*/) {});
  Signal committing;
  workers.CommitOnceHalted(committing);
  const std::array<device::Device*, 1> devices{&workers};
  std::deque<Product> products = ProductsOf({8}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());
  RunControl control;
  FramePipeline pipeline(devices, &control);
  pipeline.Add(renders, events);
  ASSERT_TRUE(committing.IsRaisedInTime());

  control.Request(RunStop::kCancel);

  Signal committed;
  const std::jthread awaiting([&] {
    pipeline.AwaitCommitted();
    committed.Raise();
  });
  EXPECT_TRUE(committed.IsRaisedInTime());
  EXPECT_TRUE(pipeline.FinishOldest().has_value());
  EXPECT_EQ(events.end(0), ProductEnd::kNotStarted);
}

// gpu0 fails product 1 once cpu0 has left product 0 too, which is then
// whole; cpu0 waits in product 1 until the failure has stopped its counter,
// so that it cannot reach product 2 first.
TEST(FramePipelineTest, AFailingDeviceHaltsTheFrameWithItsErrorNamingIt) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 4);
  const std::array<device::Device*, 2> devices{&cpu0, &gpu0};
  std::deque<Product> products = ProductsOf({16, 16, 16}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());
  const device::FrameParameters& second = products.at(1).frame;
  device::PassCounter& second_passes = products.at(1).counter;
  gpu0.Fail(second);
  Signal cpu0_left_the_first;
  cpu0.BeforeEachRender(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame == &second) {
          cpu0_left_the_first.Raise();
          const auto deadline = std::chrono::steady_clock::now() + kPatience;
          while (!second_passes.IsStopped() &&
                 std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
          }
        }
      });
  gpu0.BeforeEachRender(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame == &second) {
          static_cast<void>(cpu0_left_the_first.IsRaisedInTime());
        }
      });

  const auto rendered = RenderFrame(devices, renders, nullptr, events);

  ASSERT_FALSE(rendered.has_value());
  EXPECT_EQ(rendered.error().code(), ErrorCode::kInternal);
  EXPECT_EQ(rendered.error().message(), "device gpu0: out of memory");
  EXPECT_EQ(events.end(0), ProductEnd::kRendered);
  ExpectEveryPassOnce(products.at(0), 16);
  // The halt leaves alone a product every device had left: once finished,
  // its render, counter included, may be gone.
  EXPECT_FALSE(products.at(0).counter.IsStopped());
  EXPECT_EQ(events.end(1), ProductEnd::kFailed);
  EXPECT_EQ(events.end(2), ProductEnd::kNotStarted);
  EXPECT_EQ(events.finished(), (std::vector<std::size_t>{0, 1, 2}));
}

// A run resumed from a checkpoint taken while two products rendered: each
// holds some passes in its checkpoint's film, with gaps where the devices'
// batches were in flight, and the devices render only the others.
TEST(FramePipelineTest, ResumesProductsFromTheirCheckpointsFilms) {
  PassDevice cpu0("cpu0", 3);
  PassDevice gpu0("gpu0", 4);
  const std::array<device::Device*, 2> devices{&cpu0, &gpu0};
  std::deque<Product> products;
  products.emplace_back(
      32, devices.size(),
      device::PassRanges{{.first = 0, .end = 20}, {.first = 24, .end = 28}});
  products.emplace_back(
      16, devices.size(),
      device::PassRanges{{.first = 0, .end = 3}, {.first = 8, .end = 11}});
  products.emplace_back(8, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());

  const auto rendered = RenderFrame(devices, renders, nullptr, events);

  ASSERT_TRUE(rendered.has_value());
  ExpectEveryPassOnce(products.at(0), 32);
  ExpectEveryPassOnce(products.at(1), 16);
  ExpectEveryPassOnce(products.at(2), 8);
}

// The frames of a render, each its products, of these numbers of passes,
// on `devices` devices.
std::deque<std::deque<Product>> FramesOf(
    std::initializer_list<std::initializer_list<std::uint32_t>> frames,
    std::size_t devices) {
  std::deque<std::deque<Product>> out;
  for (const std::initializer_list<std::uint32_t> passes : frames) {
    out.push_back(ProductsOf(passes, devices));
  }
  return out;
}

TEST(FramePipelineTest, MergesEveryPassOfEveryProductOfEveryFrameOnce) {
  PassDevice cpu0("cpu0", 1);
  PassDevice cpu1("cpu1", 2);
  PassDevice gpu0("gpu0", 5);
  const std::array<device::Device*, 3> devices{&cpu0, &cpu1, &gpu0};
  std::deque<std::deque<Product>> frames =
      FramesOf({{7, 64}, {33, 1}, {16}}, devices.size());
  std::deque<std::vector<ProductRender>> renders;
  std::deque<RecordedEvents> events;
  for (std::deque<Product>& products : frames) {
    renders.push_back(RendersOf(products));
    events.emplace_back(products.size());
  }
  FramePipeline pipeline(devices, nullptr);

  pipeline.Add(renders.at(0), events.at(0));
  pipeline.Add(renders.at(1), events.at(1));
  const auto first = pipeline.FinishOldest();
  pipeline.Add(renders.at(2), events.at(2));
  const auto second = pipeline.FinishOldest();
  const auto third = pipeline.FinishOldest();

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  ASSERT_TRUE(third.has_value());
  ExpectEveryPassOnce(frames.at(0).at(0), 7);
  ExpectEveryPassOnce(frames.at(0).at(1), 64);
  ExpectEveryPassOnce(frames.at(1).at(0), 33);
  ExpectEveryPassOnce(frames.at(1).at(1), 1);
  ExpectEveryPassOnce(frames.at(2).at(0), 16);
  EXPECT_EQ(events.at(1).finished(), (std::vector<std::size_t>{0, 1}));
  EXPECT_EQ(events.at(2).finished(), (std::vector<std::size_t>{0}));
}

// The frames of `frames`, their renders and their events, for a pipeline.
struct Frames {
  // The frames, each its products, of these numbers of passes, on
  // `devices` devices.
  Frames(std::initializer_list<std::initializer_list<std::uint32_t>> passes,
         std::size_t devices)
      : products(FramesOf(passes, devices)) {
    for (std::deque<Product>& frame : products) {
      renders.push_back(RendersOf(frame));
      events.emplace_back(frame.size());
    }
  }

  std::deque<std::deque<Product>> products;
  std::deque<std::vector<ProductRender>> renders;
  std::deque<RecordedEvents> events;

  // Adds the `index`th frame to `pipeline`.
  void Add(FramePipeline& pipeline, std::size_t index) {
    pipeline.Add(renders.at(index), events.at(index));
  }
  // The frame parameters of the `product`th product of the `frame`th
  // frame, which tell it apart.
  [[nodiscard]] const device::FrameParameters& Of(std::size_t frame,
                                                  std::size_t product) const {
    return products.at(frame).at(product).frame;
  }
};

// The slow device holds a batch of frame 0 until the fast one has committed
// frame 1 and started its product: with every device on one frame at a
// time, the fast one would wait for it, and neither would ever go on.
TEST(FramePipelineTest,
     ADeviceCommitsAndStartsTheNextFrameWhileAnotherFinishes) {
  PassDevice slow("cpu0", 1);
  PassDevice fast("gpu0", 1);
  const std::array<device::Device*, 2> devices{&slow, &fast};
  Frames frames({{4}, {8}}, devices.size());
  Signal slow_holds_a_batch;
  Signal fast_started_the_next;
  std::atomic<bool> overlapped{false};
  std::vector<std::string> committed_meanwhile;
  std::atomic<bool> held{false};
  slow.AfterEachBatch(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame == &frames.Of(0, 0) && !held.exchange(true)) {
          slow_holds_a_batch.Raise();
          overlapped = fast_started_the_next.IsRaisedInTime();
          committed_meanwhile = frames.events.at(1).committed();
        }
      });
  fast.BeforeEachRender(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame == &frames.Of(0, 0)) {
          static_cast<void>(slow_holds_a_batch.IsRaisedInTime());
        } else if (&frame == &frames.Of(1, 0)) {
          fast_started_the_next.Raise();
        }
      });
  FramePipeline pipeline(devices, nullptr);

  frames.Add(pipeline, 0);
  frames.Add(pipeline, 1);
  const auto first = pipeline.FinishOldest();
  const auto second = pipeline.FinishOldest();

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_TRUE(overlapped);
  EXPECT_EQ(committed_meanwhile, (std::vector<std::string>{"gpu0"}));
  EXPECT_EQ(frames.events.at(1).committed(),
            (std::vector<std::string>{"gpu0", "cpu0"}));
  ExpectEveryPassOnce(frames.products.at(0).at(0), 4);
  ExpectEveryPassOnce(frames.products.at(1).at(0), 8);
}

// The change set a frame's commit reads may change only once every device
// has committed it: AwaitCommitted waits for the device still on the frame
// before.
TEST(FramePipelineTest, AwaitsTheCommitOfTheLastFrameOnEveryDevice) {
  PassDevice slow("cpu0", 1);
  PassDevice fast("gpu0", 1);
  const std::array<device::Device*, 2> devices{&slow, &fast};
  Frames frames({{4}, {4}}, devices.size());
  Signal fast_started_the_next;
  Signal released;
  slow.BeforeEachRender(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame == &frames.Of(0, 0)) {
          static_cast<void>(released.IsRaisedInTime());
        }
      });
  fast.BeforeEachRender(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame == &frames.Of(1, 0)) {
          fast_started_the_next.Raise();
        }
      });
  FramePipeline pipeline(devices, nullptr);
  frames.Add(pipeline, 0);
  frames.Add(pipeline, 1);
  ASSERT_TRUE(fast_started_the_next.IsRaisedInTime());
  Signal awaited;
  const std::jthread awaiting([&] {
    pipeline.AwaitCommitted();
    awaited.Raise();
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const std::vector<std::string> committed_before =
      frames.events.at(1).committed();

  released.Raise();

  EXPECT_TRUE(awaited.IsRaisedInTime());
  EXPECT_EQ(committed_before, (std::vector<std::string>{"gpu0"}));
  EXPECT_EQ(frames.events.at(1).committed(),
            (std::vector<std::string>{"gpu0", "cpu0"}));
  EXPECT_TRUE(pipeline.FinishOldest().has_value());
  EXPECT_TRUE(pipeline.FinishOldest().has_value());
}

// A device that renders several products at once waits for room for frame
// 0's product until it has committed frame 1: the commit of the next frame
// goes out as soon as the frame is added, not once the frame before has
// room for its products. Each product is given its own frame's number.
TEST(FramePipelineTest, ADeviceOfSeveralProductsCommitsTheNextFrameAtOnce) {
  PassDevice workers("workers", 2);
  const std::array<device::Device*, 1> devices{&workers};
  Frames frames({{8}, {8}}, devices.size());
  std::atomic<bool> committed_ahead{false};
  std::mutex mutex;
  std::vector<std::uint32_t> rooms;
  workers.RenderSeveral(
      [&](const device::PassCounter& passes, std::uint32_t frame) {
        {
          const std::scoped_lock lock(mutex);
          rooms.push_back(frame);
        }
        if (&passes != &frames.products.at(0).at(0).counter) {
          return;
        }
        const auto deadline = std::chrono::steady_clock::now() + kPatience;
        while (frames.events.at(1).committed().empty() &&
               std::chrono::steady_clock::now() < deadline) {
          std::this_thread::yield();
        }
        committed_ahead = !frames.events.at(1).committed().empty();
      });
  FramePipeline pipeline(devices, nullptr);

  frames.Add(pipeline, 0);
  frames.Add(pipeline, 1);
  const auto first = pipeline.FinishOldest();
  const auto second = pipeline.FinishOldest();

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_TRUE(committed_ahead);
  EXPECT_EQ(rooms, (std::vector<std::uint32_t>{0, 1}));
  ExpectEveryPassOnce(frames.products.at(0).at(0), 8);
  ExpectEveryPassOnce(frames.products.at(1).at(0), 8);
}

// The passes a worker returned to a product, kept beside its counter, as the
// coordinator keeps them (include/umbra/remote/returned_passes.h): a device
// takes them once every pass of the counter is taken, and waits for none.
class Returned final : public device::PassFeed {
 public:
  // Gives back `batch`, for a device to take.
  void Return(device::PassBatch batch) {
    const std::scoped_lock lock(mutex_);
    returned_.push_back(batch);
  }
  // Whether a pass is returned and not yet taken again.
  [[nodiscard]] bool HasAny() {
    const std::scoped_lock lock(mutex_);
    return !returned_.empty();
  }

  [[nodiscard]] device::PassBatch Take(std::uint32_t size) override {
    const std::scoped_lock lock(mutex_);
    if (returned_.empty()) {
      return {.first = 0, .end = 0};
    }
    device::PassBatch& range = returned_.front();
    const device::PassBatch batch{
        .first = range.first,
        .end = std::min(range.end, range.first + size),
    };
    range.first = batch.end;
    if (range.IsEmpty()) {
      returned_.erase(returned_.begin());
    }
    return batch;
  }

 private:
  std::mutex mutex_;
  std::vector<device::PassBatch> returned_;
};

// The workers of a distributed render, as one device that renders several
// products at once: of the product whose counter is `held`, a worker takes
// `size` passes before any device, then, once `moved` is raised, returns
// them, unrendered, ringing its bell as Workers does, and waits until they
// are taken again, rendering none of the run. It records each rebuild and move
// forward it is asked for.
class ReturningWorkers final : public device::Device,
                               public device::RemoteWorkers {
 public:
  ReturningWorkers(device::PassCounter& held, Returned& returned,
                   std::uint32_t size, Signal& took, Signal& moved)
      : held_(&held),
        returned_(&returned),
        size_(size),
        took_(&took),
        moved_(&moved) {}

  [[nodiscard]] std::string_view name() const override { return "workers"; }
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& /*changes*/) override {
    return {};
  }
  [[nodiscard]] device::RemoteWorkers* UMBRA_NULLABLE
  remote_workers() override {
    return this;
  }
  void AwaitRoomFor(const device::PassCounter& passes,
                    std::uint32_t /*frame*/) override {
    if (&passes == held_) {
      taken_ = held_->Take(size_);
      took_->Raise();
    }
  }
  [[nodiscard]] std::vector<device::WorkerFigures> TakeRenderWorkers(
      const device::PassCounter& /*passes*/) override {
    return {};
  }
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& /*frame*/, device::PassCounter& passes,
      device::HostFilm& /*film*/, device::BatchLog& /*batches*/) override {
    if (&passes != held_) {
      return {};
    }
    EXPECT_TRUE(moved_->IsRaisedInTime());
    returned_->Return(taken_);
    return_bell().Ring();
    const auto deadline = std::chrono::steady_clock::now() + kPatience;
    while (returned_->HasAny() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    return {};
  }
  [[nodiscard]] bool HasReturnedPasses(
      const device::PassCounter& passes) override {
    return &passes == held_ && returned_->HasAny();
  }
  [[nodiscard]] core::Bell& return_bell() override { return bell_; }
  [[nodiscard]] std::expected<void, Error> RebuildTo(
      const device::PassCounter& passes, device::Device& device,
      std::uint32_t held) override {
    const std::scoped_lock lock(mutex_);
    asked_.push_back(std::format("rebuild {} from frame {}{}", device.name(),
                                 held, &passes == held_ ? "" : " (other)"));
    return {};
  }
  [[nodiscard]] std::expected<void, Error> MoveForward(
      device::Device& device, std::uint32_t held) override {
    const std::scoped_lock lock(mutex_);
    asked_.push_back(
        std::format("forward {} to frame {}", device.name(), held));
    return {};
  }
  void Halt() override {}

  // What it was asked, in order.
  [[nodiscard]] std::vector<std::string> asked() {
    const std::scoped_lock lock(mutex_);
    return asked_;
  }

 private:
  device::PassCounter* held_;
  Returned* returned_;
  // See device::RemoteWorkers::return_bell.
  core::Bell bell_;
  std::uint32_t size_;
  Signal* took_;
  Signal* moved_;
  device::PassBatch taken_{.first = 0, .end = 0};
  std::mutex mutex_;
  std::vector<std::string> asked_;
};

// A worker returns passes of frame 0 once the coordinator's device has
// moved to frame 1, and no device holds frame 0 any more: the device
// rebuilds its render data to frame 0, renders them, and moves forward to
// frame 1 again, and every pass of frame 0 is merged once
// (docs/adr/0027-devices-run-one-frame-ahead.md).
TEST(FramePipelineTest, ADeviceGoesBackForPassesReturnedToAFrameEveryoneLeft) {
  Frames frames({{16}, {8}}, 2);
  device::PassCounter& first = frames.products.at(0).at(0).counter;
  Returned& returned = first.ContinueWith(std::make_unique<Returned>());
  Signal took;
  Signal moved;
  PassDevice cpu0("cpu0", 2);
  ReturningWorkers workers(first, returned, 6, took, moved);
  cpu0.BeforeEachRender(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame == &frames.Of(0, 0)) {
          EXPECT_TRUE(took.IsRaisedInTime());
        } else if (&frame == &frames.Of(1, 0)) {
          moved.Raise();
        }
      });
  const std::array<device::Device*, 2> devices{&cpu0, &workers};
  std::expected<void, Error> oldest;
  std::expected<void, Error> next;
  {
    // Joined before what it was asked is read: the device moves forward
    // after it has left frame 0's product, maybe once both frames are
    // finished.
    FramePipeline pipeline(devices, nullptr);
    frames.Add(pipeline, 0);
    frames.Add(pipeline, 1);
    oldest = pipeline.FinishOldest();
    next = pipeline.FinishOldest();
  }

  ASSERT_TRUE(oldest.has_value());
  ASSERT_TRUE(next.has_value());
  ExpectEveryPassOnce(frames.products.at(0).at(0), 16);
  ExpectEveryPassOnce(frames.products.at(1).at(0), 8);
  EXPECT_EQ(workers.asked(),
            (std::vector<std::string>{"rebuild cpu0 from frame 1",
                                      "forward cpu0 to frame 1"}));
}

// The workers of a distributed render that render nothing and return no
// pass, as one device that renders several products at once. It keeps the
// counters of the products finished, and whether a device asked it for the
// passes returned to one of them: the render pass destroys a product's
// counter as the product is finished (src/delegate/render_pass.h), so such a
// question would read a counter that is gone.
class AskedWorkers final : public device::Device, public device::RemoteWorkers {
 public:
  [[nodiscard]] std::string_view name() const override { return "workers"; }
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& /*changes*/) override {
    return {};
  }
  [[nodiscard]] device::RemoteWorkers* UMBRA_NULLABLE
  remote_workers() override {
    return this;
  }
  void AwaitRoomFor(const device::PassCounter& /*passes*/,
                    std::uint32_t /*frame*/) override {}
  [[nodiscard]] std::vector<device::WorkerFigures> TakeRenderWorkers(
      const device::PassCounter& /*passes*/) override {
    return {};
  }
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& /*frame*/, device::PassCounter& /*passes*/,
      device::HostFilm& /*film*/, device::BatchLog& /*batches*/) override {
    return {};
  }
  [[nodiscard]] bool HasReturnedPasses(
      const device::PassCounter& passes) override {
    const std::scoped_lock lock(mutex_);
    if (std::ranges::contains(finished_, &passes)) {
      asked_ = Asked::kOfAFinishedProduct;
    }
    return false;
  }
  [[nodiscard]] core::Bell& return_bell() override { return bell_; }
  [[nodiscard]] std::expected<void, Error> RebuildTo(
      const device::PassCounter& /*passes*/, device::Device& /*device*/,
      std::uint32_t /*held*/) override {
    return {};
  }
  [[nodiscard]] std::expected<void, Error> MoveForward(
      device::Device& /*device*/, std::uint32_t /*held*/) override {
    return {};
  }
  void Halt() override {}

  // The product whose counter is `passes` is finished: its counter may be
  // gone from now on.
  void Finish(const device::PassCounter& passes) {
    const std::scoped_lock lock(mutex_);
    finished_.push_back(&passes);
  }

  // Whether a device asked for the passes returned to a product that was
  // finished.
  [[nodiscard]] bool WasAskedOfAFinishedProduct() {
    const std::scoped_lock lock(mutex_);
    return asked_ == Asked::kOfAFinishedProduct;
  }

 private:
  // What the devices asked of.
  enum class Asked : std::uint8_t { kOfProductsRendering, kOfAFinishedProduct };

  // See device::RemoteWorkers::return_bell.
  core::Bell bell_;
  std::mutex mutex_;
  // The counters of the products finished, by address: never read.
  std::vector<const device::PassCounter*> finished_;
  Asked asked_ = Asked::kOfProductsRendering;
};

// The events of a frame that tell `workers` as each of `products` is
// finished, and raise `first` once the first is.
class FinishTelling final : public ProductEvents {
 public:
  FinishTelling(std::deque<Product>& products, AskedWorkers& workers,
                Signal& first)
      : products_(&products), workers_(&workers), first_(&first) {}

  void Started(std::size_t /*index*/) override {}
  void Oldest(std::size_t /*index*/) override {}
  void Finished(std::size_t index, ProductEnd /*end*/,
                std::chrono::steady_clock::time_point /*returned*/) override {
    workers_->Finish(products_->at(index).counter);
    if (index == 0) {
      first_->Raise();
    }
  }

 private:
  std::deque<Product>* products_;
  AskedWorkers* workers_;
  Signal* first_;
};

// A product is finished, and its counter may be destroyed, while the
// devices render the frame's later products. A device looks, before each
// product, for passes returned to those it has left: it must ask nothing of
// a product once it is finished. The device starts the second product only
// once the first is finished, so that before the third it has left a
// finished product.
TEST(FramePipelineTest, ADeviceAsksNothingOfAProductOnceItIsFinished) {
  std::deque<Product> products = ProductsOf({4, 4, 4}, 2);
  const std::vector<ProductRender> renders = RendersOf(products);
  PassDevice cpu0("cpu0", 2);
  AskedWorkers workers;
  Signal first_finished;
  FinishTelling events(products, workers, first_finished);
  cpu0.BeforeEachRender(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame == &products.at(1).frame) {
          EXPECT_TRUE(first_finished.IsRaisedInTime());
        }
      });
  const std::array<device::Device*, 2> devices{&cpu0, &workers};

  const auto rendered = RenderFrame(devices, renders, nullptr, events);

  ASSERT_TRUE(rendered.has_value());
  EXPECT_FALSE(workers.WasAskedOfAFinishedProduct());
  ExpectEveryPassOnce(products.at(0), 4);
  ExpectEveryPassOnce(products.at(1), 4);
  ExpectEveryPassOnce(products.at(2), 4);
}

// A suspend while one device renders frame 0 and the other frame 1 stops
// both frames' products, whose films keep every pass rendered once.
TEST(FramePipelineTest, AStoppedRunStopsTheProductsOfBothFrames) {
  PassDevice slow("cpu0", 1);
  PassDevice fast("gpu0", 1);
  const std::array<device::Device*, 2> devices{&slow, &fast};
  Frames frames({{1000}, {1000, 8}}, devices.size());
  RunControl control;
  Signal fast_renders_the_next;
  const auto until_stopped = [](const device::PassCounter& counter) {
    const auto deadline = std::chrono::steady_clock::now() + kPatience;
    while (!counter.IsStopped() &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
  };
  std::atomic<bool> asked{false};
  slow.AfterEachBatch(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame == &frames.Of(0, 0) && !asked.exchange(true)) {
          // The fast device takes the rest of frame 0's passes meanwhile.
          static_cast<void>(fast_renders_the_next.IsRaisedInTime());
          control.Request(RunStop::kSuspend);
          until_stopped(frames.products.at(0).at(0).counter);
        }
      });
  // The fast device starts frame 0 once the slow one has a batch of it:
  // else, on a loaded machine, it may take every pass before the slow one
  // takes any, and nothing asks the run to stop.
  fast.BeforeEachRender([&](const device::FrameParameters& frame,
                            device::PassBatch /*batch*/) {
    const device::PassCounter& counter = frames.products.at(0).at(0).counter;
    const auto deadline = std::chrono::steady_clock::now() + kPatience;
    while (&frame == &frames.Of(0, 0) && counter.taken() == 0 &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
  });
  fast.AfterEachBatch(
      [&](const device::FrameParameters& frame, device::PassBatch batch) {
        if (&frame == &frames.Of(1, 0) && batch.first == 0) {
          fast_renders_the_next.Raise();
          until_stopped(frames.products.at(1).at(0).counter);
        }
      });
  FramePipeline pipeline(devices, &control);

  frames.Add(pipeline, 0);
  frames.Add(pipeline, 1);
  const auto first = pipeline.FinishOldest();
  const auto second = pipeline.FinishOldest();

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(frames.events.at(0).end(0), ProductEnd::kRendered);
  EXPECT_EQ(frames.events.at(1).end(0), ProductEnd::kStopped);
  EXPECT_EQ(frames.events.at(1).end(1), ProductEnd::kNotStarted);
  ExpectEveryPassOnce(frames.products.at(0).at(0), 1000);
  const Merged merged = Merge(frames.products.at(1).at(0));
  EXPECT_GE(merged.passes, 1U);
  EXPECT_LT(merged.passes, 1000U);
  EXPECT_EQ(merged.passes, merged.ranges.passes());
}

// The workers of a distributed render, as one device that renders several
// products at once: of the product whose counter is `held`, a worker takes
// `size` passes before any device, raising `took`, and stays on the product,
// rendering nothing, until `released` is raised. Whether a product has
// passes returned is what `returned` answers, on the thread of the device
// that asks and under the pipeline's lock, as the pipeline asks it.
class StayingWorkers final : public device::Device,
                             public device::RemoteWorkers {
 public:
  // What answers HasReturnedPasses.
  using ReturnedHook = std::function<bool(const device::PassCounter&)>;

  StayingWorkers(device::PassCounter& held, std::uint32_t size, Signal& took,
                 Signal& released, ReturnedHook returned)
      : held_(&held),
        size_(size),
        took_(&took),
        released_(&released),
        returned_(std::move(returned)) {}

  [[nodiscard]] std::string_view name() const override { return "workers"; }
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& /*changes*/) override {
    return {};
  }
  [[nodiscard]] device::RemoteWorkers* UMBRA_NULLABLE
  remote_workers() override {
    return this;
  }
  void AwaitRoomFor(const device::PassCounter& passes,
                    std::uint32_t /*frame*/) override {
    if (&passes == held_) {
      taken_ = held_->Take(size_);
      took_->Raise();
    }
  }
  [[nodiscard]] std::vector<device::WorkerFigures> TakeRenderWorkers(
      const device::PassCounter& /*passes*/) override {
    return {};
  }
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& /*frame*/, device::PassCounter& passes,
      device::HostFilm& /*film*/, device::BatchLog& /*batches*/) override {
    if (&passes == held_) {
      EXPECT_TRUE(released_->IsRaisedInTime());
    }
    return {};
  }
  [[nodiscard]] bool HasReturnedPasses(
      const device::PassCounter& passes) override {
    return returned_(passes);
  }
  [[nodiscard]] core::Bell& return_bell() override { return bell_; }
  [[nodiscard]] std::expected<void, Error> RebuildTo(
      const device::PassCounter& /*passes*/, device::Device& /*device*/,
      std::uint32_t /*held*/) override {
    return {};
  }
  [[nodiscard]] std::expected<void, Error> MoveForward(
      device::Device& /*device*/, std::uint32_t /*held*/) override {
    return {};
  }
  void Halt() override {}

  // The passes its worker took, once `took` is raised.
  [[nodiscard]] device::PassBatch taken() const { return taken_; }

 private:
  // What the constructor gave.
  device::PassCounter* held_;
  std::uint32_t size_;
  Signal* took_;
  Signal* released_;
  // See device::RemoteWorkers::return_bell.
  core::Bell bell_;
  ReturnedHook returned_;
  // See taken().
  device::PassBatch taken_{.first = 0, .end = 0};
};

// A device that moves to the next frame as the run is asked to stop may find
// the render halted before the halt has reached that frame: it commits
// nothing of the frame and leaves it, and it must leave every product of it,
// not the first alone, or the frame is never finished.
//
// The halt sets its flag, then waits for the pipeline's lock, then halts
// each frame. The test holds it at the lock. The device, with frame 0 left
// and frame 1 not added yet, comes back to frame 0 for the passes a worker
// returned, and frame 1 is added while it renders them. It then asks the
// workers again, under the pipeline's lock, and the workers hold their
// answer while the run is asked to stop: the halt's flag is set, and the
// halt waits for the lock. Once answered, the device releases the lock and
// takes it again at once to find frame 1, ahead of the halt, which first has
// to wake.
TEST(FramePipelineTest, ADeviceThatFindsTheRenderHaltedLeavesTheWholeFrame) {
  Frames frames({{8}, {4, 4}}, 2);
  Product& first = frames.products.at(0).at(0);
  Returned& returned = first.counter.ContinueWith(std::make_unique<Returned>());
  RunControl control;
  Signal took;
  Signal released;
  Signal revisiting;
  Signal goes_on;
  Signal asked;
  Signal answered;
  std::atomic<bool> holds_the_answer{false};
  PassDevice cpu0("cpu0", 2);
  StayingWorkers workers(first.counter, 2, took, released,
                         [&](const device::PassCounter& passes) {
                           if (&passes != &first.counter) {
                             return false;
                           }
                           if (!holds_the_answer) {
                             return returned.HasAny();
                           }
                           asked.Raise();
                           static_cast<void>(answered.IsRaisedInTime());
                           return false;
                         });
  std::atomic<int> renders_of_the_first{0};
  cpu0.BeforeEachRender(
      [&](const device::FrameParameters& frame, device::PassBatch /*batch*/) {
        if (&frame != &frames.Of(0, 0)) {
          return;
        }
        if (renders_of_the_first.fetch_add(1) == 0) {
          EXPECT_TRUE(took.IsRaisedInTime());
          return;
        }
        // Back for the passes returned: it holds no lock here.
        revisiting.Raise();
        static_cast<void>(goes_on.IsRaisedInTime());
      });
  // Whether `holds` came to hold within kPatience.
  const auto in_time = [](const std::function<bool()>& holds) {
    const auto deadline = std::chrono::steady_clock::now() + kPatience;
    while (!holds() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    return holds();
  };
  const std::array<device::Device*, 2> devices{&cpu0, &workers};
  FramePipeline pipeline(devices, &control);
  frames.Add(pipeline, 0);
  // The device has taken every pass the worker left it: what the worker
  // returns from now on, it comes back for.
  ASSERT_TRUE(in_time([&] { return first.watches.at(0).done.load(); }));
  returned.Return(workers.taken());
  // As Workers does once passes come back: the waiting device looks then.
  workers.return_bell().Ring();
  ASSERT_TRUE(revisiting.IsRaisedInTime());
  frames.Add(pipeline, 1);
  // The workers commit frame 1 before the run is asked to stop.
  ASSERT_TRUE(
      in_time([&] { return !frames.events.at(1).committed().empty(); }));
  holds_the_answer = true;
  goes_on.Raise();
  ASSERT_TRUE(asked.IsRaisedInTime());

  control.Request(RunStop::kSuspend);
  // Several polls of the watch that halts the render: the halt has set its
  // flag and waits for the lock the device holds.
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  answered.Raise();
  released.Raise();
  Signal finished;
  const std::jthread finishing([&] {
    static_cast<void>(pipeline.FinishOldest());
    static_cast<void>(pipeline.FinishOldest());
    finished.Raise();
  });

  EXPECT_TRUE(finished.IsRaisedInTime());
  EXPECT_EQ(frames.events.at(1).finished(), (std::vector<std::size_t>{0, 1}));
  ExpectEveryPassOnce(first, 8);
}

TEST(FramePipelineTest,
     AFailedCommitHaltsTheRenderWithItsErrorNamingTheDevice) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 4);
  const std::array<device::Device*, 2> devices{&cpu0, &gpu0};
  Frames frames({{16}, {16}}, devices.size());
  frames.events.at(1).FailCommitOf("gpu0");
  FramePipeline pipeline(devices, nullptr);

  frames.Add(pipeline, 0);
  const auto first = pipeline.FinishOldest();
  frames.Add(pipeline, 1);
  const auto second = pipeline.FinishOldest();

  ASSERT_TRUE(first.has_value());
  ExpectEveryPassOnce(frames.products.at(0).at(0), 16);
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().message(), "device gpu0: no memory left");
}

// A frame with no product still has every device commit it, for the next
// frame's change set: it is finished only once the slowest has.
TEST(FramePipelineTest, AFrameWithNoProductIsFinishedOnceEveryDeviceCommitted) {
  PassDevice cpu0("cpu0", 1);
  PassDevice gpu0("gpu0", 1);
  const std::array<device::Device*, 2> devices{&cpu0, &gpu0};
  Frames frames({std::initializer_list<std::uint32_t>{}}, devices.size());
  Signal released;
  frames.events.at(0).HoldCommitOf("cpu0", released);
  FramePipeline pipeline(devices, nullptr);
  frames.Add(pipeline, 0);
  Signal finished;
  const std::jthread finishing([&] {
    EXPECT_TRUE(pipeline.FinishOldest().has_value());
    finished.Raise();
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const std::vector<std::string> committed_before =
      frames.events.at(0).committed();

  released.Raise();

  EXPECT_TRUE(finished.IsRaisedInTime());
  EXPECT_EQ(committed_before, (std::vector<std::string>{"gpu0"}));
  EXPECT_EQ(frames.events.at(0).committed(),
            (std::vector<std::string>{"gpu0", "cpu0"}));
}

// A device runs at most one frame ahead only because frame N+2 is added
// once frame N is finished: a third frame added before that is a fault of
// the caller, which ends the process rather than let a device run two
// frames ahead.
TEST(FramePipelineDeathTest, AThirdFrameAddedBeforeTheOldestIsFinishedAborts) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  const std::array<device::Device*, 0> devices{};
  Frames frames({{4}, {4}, {4}}, devices.size());

  EXPECT_DEATH(
      {
        FramePipeline pipeline(devices, nullptr);
        frames.Add(pipeline, 0);
        frames.Add(pipeline, 1);
        frames.Add(pipeline, 2);
      },
      "frame 2 added while 2 frames are not finished");
}

TEST(FramePipelineTest, FinishesEveryProductWithNoDevice) {
  const std::array<device::Device*, 0> devices{};
  std::deque<Product> products = ProductsOf({4, 4}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());

  const auto rendered = RenderFrame(devices, renders, nullptr, events);

  ASSERT_TRUE(rendered.has_value());
  EXPECT_EQ(events.end(0), ProductEnd::kNotStarted);
  EXPECT_EQ(events.end(1), ProductEnd::kNotStarted);
  EXPECT_TRUE(events.oldest().empty());
}

}  // namespace
}  // namespace umbra::delegate::internal
