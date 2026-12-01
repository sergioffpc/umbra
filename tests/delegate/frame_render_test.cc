// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of RenderProducts, which renders every product of a frame on every
// device at once, each device moving to the next product as soon as it
// finds no pass left in its own (docs/adr/0027-devices-run-one-frame-
// ahead.md). Its correctness is that of the merge: every pass of every
// product reaches the product's merge exactly once, whichever device
// renders it and whenever, so that the image is the mean of every sample,
// as with every device on one product. Beyond that: a device does move on
// while another still renders the product before, so that the tail of a
// product no longer idles the devices; the products are finished in their
// order; and a run asked to stop, or a device that fails, halts the frame,
// starting no product no device has started.
//
// The devices here render no image: pass s of a product writes s into the
// film's one value, so a film holds the mean of the pass numbers it
// rendered, and the merge of a product of n passes, each once, is the mean
// of 0 to n − 1, (n − 1) / 2.

#include "frame_render.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "frame_progress.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"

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

// A device that renders each pass s as the value s, in batches of its own
// size, into a film of one value, calling a hook after each batch, and
// failing the product whose frame parameters are `fails`, if any.
class PassDevice final : public device::Device {
 public:
  PassDevice(std::string name, std::uint32_t batch)
      : name_(std::move(name)), batch_(batch) {}

  [[nodiscard]] std::string_view name() const UMBRA_LIFETIMEBOUND override {
    return name_;
  }

  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& /*changes*/) override {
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

 private:
  std::string name_;
  std::uint32_t batch_;
  BatchHook before_;
  BatchHook after_;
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

  // What RenderProducts reads.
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

// The renders of `products`, for RenderProducts.
std::vector<ProductRender> RendersOf(std::deque<Product>& products) {
  std::vector<ProductRender> renders;
  renders.reserve(products.size());
  for (Product& product : products) {
    renders.push_back(product.Render());
  }
  return renders;
}

// What the events said, in the order said.
class RecordedEvents final : public ProductEvents {
 public:
  explicit RecordedEvents(std::size_t products)
      : ends_(products, std::nullopt) {}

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

TEST(RenderProductsTest, MergesEveryPassOfEveryProductExactlyOnce) {
  PassDevice cpu0("cpu0", 1);
  PassDevice cpu1("cpu1", 2);
  PassDevice gpu0("gpu0", 5);
  const std::array<device::Device*, 3> devices{&cpu0, &cpu1, &gpu0};
  std::deque<Product> products = ProductsOf({7, 64, 1, 33}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());

  const auto rendered = RenderProducts(devices, renders, nullptr, events);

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
TEST(RenderProductsTest, ADeviceStartsTheNextProductWhileAnotherFinishesOne) {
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

  const auto rendered = RenderProducts(devices, renders, nullptr, events);

  ASSERT_TRUE(rendered.has_value());
  EXPECT_TRUE(overlapped);
  ExpectEveryPassOnce(products.at(0), 4);
  ExpectEveryPassOnce(products.at(1), 8);
}

TEST(RenderProductsTest, AStoppedRunStopsTheProductRenderingAndStartsNoOther) {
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

  const auto rendered = RenderProducts(devices, renders, &control, events);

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

// gpu0 fails product 1 once cpu0 has left product 0 too, which is then
// whole; cpu0 waits in product 1 until the failure has stopped its counter,
// so that it cannot reach product 2 first.
TEST(RenderProductsTest, AFailingDeviceHaltsTheFrameWithItsErrorNamingIt) {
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

  const auto rendered = RenderProducts(devices, renders, nullptr, events);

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
TEST(RenderProductsTest, ResumesProductsFromTheirCheckpointsFilms) {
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

  const auto rendered = RenderProducts(devices, renders, nullptr, events);

  ASSERT_TRUE(rendered.has_value());
  ExpectEveryPassOnce(products.at(0), 32);
  ExpectEveryPassOnce(products.at(1), 16);
  ExpectEveryPassOnce(products.at(2), 8);
}

TEST(RenderProductsTest, FinishesEveryProductWithNoDevice) {
  const std::array<device::Device*, 0> devices{};
  std::deque<Product> products = ProductsOf({4, 4}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());

  const auto rendered = RenderProducts(devices, renders, nullptr, events);

  ASSERT_TRUE(rendered.has_value());
  EXPECT_EQ(events.end(0), ProductEnd::kNotStarted);
  EXPECT_EQ(events.end(1), ProductEnd::kNotStarted);
  EXPECT_TRUE(events.oldest().empty());
}

}  // namespace
}  // namespace umbra::delegate::internal
