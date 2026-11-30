// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a distributed render whose worker leaves in the middle of a
// render product (see include/umbra/remote/workers.h and
// include/umbra/remote/worker.h), over the transport in memory, with no
// network. A worker that leaves sends the film of the passes it rendered
// and returns the rest of its blocks, which the coordinator's counter hands
// out again (docs/adr/0024-workers-find-their-coordinator-by-mdns.md). The
// leave is right when every pass of the product reaches the merge exactly
// once: none lost with the worker, none rendered twice, so the merged
// image is the mean of every sample, up to the rounding of the merge,
// and its count of passes is the product's samples per pixel.
//
// The leave must fall in the middle of the product on every run, whatever
// the scheduling: the other devices take no batch of the first product
// until the leaving worker has asked to leave, so passes are always left
// when it goes.

#include "umbra/remote/workers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/device_threads.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"
#include "umbra/remote/worker.h"

namespace umbra::remote {
namespace {

using core::Error;

// The pixels of the products' data window, one row.
constexpr std::int32_t kPixels = 4;
// The passes of each product: many batches of every device.
constexpr std::uint32_t kSamplesPerPixel = 3001;
// The passes each fake device takes per batch.
constexpr std::uint32_t kBatchSize = 4;
// How long a fake device takes over a batch: slow enough that a block,
// sized for half a second of a device's work, is a fraction of a product,
// so that a worker still holds passes when it leaves.
constexpr std::chrono::milliseconds kBatchTime{1};
// How many batches the leaving worker's device renders before it asks its
// worker to leave: past its first requests, so that it holds a block sized
// from its rate.
constexpr int kBatchesBeforeLeaving = 5;

// The value sample `pass` of `pixel` draws: a known function of both, so
// that the mean of the passes each device rendered says which it rendered.
double SampleOf(std::uint32_t pass, std::int32_t pixel) {
  return static_cast<double>(((pass * 7U) + static_cast<std::uint32_t>(pixel)) %
                             101U);
}

// How often each pass of a product was rendered, by any device of any
// machine.
class PassTally {
 public:
  // A tally of no pass rendered.
  PassTally() : counts_(kSamplesPerPixel, 0) {}

  // Counts the passes of `batch`.
  void Add(device::PassBatch batch) {
    const std::scoped_lock lock(mutex_);
    for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
      ++counts_.at(pass);
    }
  }

  // Forgets every pass, for the next product.
  void Clear() {
    const std::scoped_lock lock(mutex_);
    counts_.assign(kSamplesPerPixel, 0);
  }

  // The count of each pass.
  [[nodiscard]] std::vector<int> counts() const {
    const std::scoped_lock lock(mutex_);
    return counts_;
  }

 private:
  // Guards counts_, which every device's thread writes.
  mutable std::mutex mutex_;
  // How often each pass was rendered, by pass number.
  std::vector<int> counts_;
};

// A gate that devices wait at until it opens, once, for good.
class Gate {
 public:
  // Opens it, and lets every waiting device through.
  void Open() {
    {
      const std::scoped_lock lock(mutex_);
      state_ = State::kOpen;
    }
    opened_.notify_all();
  }

  // Waits until it is open.
  void Wait() {
    std::unique_lock lock(mutex_);
    opened_.wait(lock, [this] { return state_ == State::kOpen; });
  }

 private:
  // Whether devices wait at it or pass.
  enum class State : std::uint8_t {
    // They wait.
    kClosed,
    // They pass, for good.
    kOpen,
  };

  // Guards state_.
  std::mutex mutex_;
  // Signalled when state_ becomes kOpen.
  std::condition_variable opened_;
  // See State.
  State state_ = State::kClosed;
};

// A device that renders SampleOf for every pixel of every pass it takes,
// as the running mean a film holds, records its passes into a tally, and
// calls `on_batch` after each batch with the batches rendered so far.
class FakeDevice final : public device::Device {
 public:
  // A device called `name`, counting into `tally`, that renders each batch
  // only once `gate`, if any, is open.
  FakeDevice(std::string name, PassTally& tally UMBRA_LIFETIME_CAPTURE_BY_THIS,
             std::function<void(int)> on_batch = {},
             Gate* UMBRA_NULLABLE gate UMBRA_LIFETIME_CAPTURE_BY_THIS = nullptr)
      : name_(std::move(name)),
        tally_(&tally),
        on_batch_(std::move(on_batch)),
        gate_(gate) {}

  [[nodiscard]] std::string_view name() const UMBRA_LIFETIMEBOUND override {
    return name_;
  }

  // Commits nothing: the fake device renders no scene. Counts the commits.
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& /*changes*/) override {
    commits_.fetch_add(1);
    return {};
  }

  // See device::Device: one plane of one channel, SampleOf per pixel.
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override {
    std::vector<double> sums(kPixels, 0.0);
    std::uint64_t rendered = 0;
    device::PassRanges ranges;
    int count = 0;
    auto result = passes.ForEachBatch(
        kBatchSize, batches,
        [&](device::PassBatch batch) -> std::expected<void, Error> {
          if (gate_ != nullptr) {
            gate_->Wait();
          }
          for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
            for (std::int32_t pixel = 0; pixel < kPixels; ++pixel) {
              sums.at(static_cast<std::size_t>(pixel)) += SampleOf(pass, pixel);
            }
          }
          rendered += batch.size();
          ranges.Add(batch);
          tally_->Add(batch);
          std::this_thread::sleep_for(kBatchTime);
          if (on_batch_) {
            on_batch_(++count);
          }
          return {};
        });
    if (!result.has_value() || rendered == 0) {
      return result;
    }
    const std::optional<device::FilmLayout> layout = device::PlanFilm(frame);
    if (!layout.has_value()) {
      return std::unexpected(
          Error(core::ErrorCode::kOutOfRange, "the product has no film"));
    }
    return film.Write(layout->floats, ranges, [&](std::span<float> means) {
      // One channel per pixel: the film's floats are the pixels' means.
      std::ranges::transform(sums, means.begin(), [rendered](double sum) {
        return static_cast<float>(sum / static_cast<double>(rendered));
      });
      return std::expected<void, Error>();
    });
  }

  // The commits it ran.
  [[nodiscard]] int commits() const { return commits_.load(); }

 private:
  // See name().
  std::string name_;
  // Where its passes are counted; outlives it.
  PassTally* tally_;
  // Called after each batch with the batches rendered so far, if set.
  std::function<void(int)> on_batch_;
  // Opens before it renders a batch, if set; outlives it.
  Gate* UMBRA_NULLABLE gate_;
  // See commits().
  std::atomic<int> commits_{0};
};

// How a worker of the test takes part in the first product.
struct Part {
  // The batches of a product its device renders before it asks the worker
  // to leave, if it leaves.
  std::optional<int> leave_after;
  // The gate its device waits at before each batch, if any; one that
  // leaves opens it instead, as it asks to leave.
  Gate* UMBRA_NULLABLE gate = nullptr;
};

// One worker of the test, serving the coordinator of `network` on one
// fake device, from a thread of its own, until it leaves or the run ends.
class TestWorker {
 public:
  // A worker called `host`, counting its passes into `tally`, taking `part`
  // in the first product.
  TestWorker(cluster::InMemoryNetwork& network, std::string host,
             PassTally& tally, Part part = {})
      : host_(std::move(host)),
        device_(
            host_ + "-cpu0", tally,
            [this, part](int batches) {
              if (part.leave_after.has_value() &&
                  batches == *part.leave_after) {
                left_mid_product_.store(true);
                Leave();
                if (part.gate != nullptr) {
                  part.gate->Open();
                }
              }
            },
            part.leave_after.has_value() ? nullptr : part.gate) {
    auto link = network.Connect({});
    if (!link.has_value()) {
      ADD_FAILURE() << link.error().message();
      return;
    }
    link_ = std::move(*link);
    thread_ = std::jthread([this] {
      std::array<device::Device*, 1> devices = {&device_};
      end_ = Serve(link_, devices, host_, [this] { return leave_.load(); });
    });
  }

  // Asks the worker to leave, as SIGINT does; again, it does nothing.
  void Leave() { leave_.store(true); }

  // Whether its device asked it to leave in the middle of a product.
  [[nodiscard]] bool HasLeftMidProduct() const {
    return left_mid_product_.load();
  }

  // Waits until its service has ended, and gives how.
  ServiceEnd Join() {
    if (thread_.joinable()) {
      thread_.join();
    }
    return end_;
  }

  // Its device.
  [[nodiscard]] const FakeDevice& device() const { return device_; }

 private:
  // Its machine's name.
  std::string host_;
  // Its one device.
  FakeDevice device_;
  // Its connections to the coordinator.
  cluster::Link link_;
  // Set to have it leave.
  std::atomic<bool> leave_{false};
  // See HasLeftMidProduct().
  std::atomic<bool> left_mid_product_{false};
  // How its service ended, once thread_ has.
  ServiceEnd end_ = ServiceEnd::kCoordinatorLost;
  // Serves the coordinator.
  std::jthread thread_;
};

// A render product of kPixels × 1 pixels and one var of color, its render
// buffer `pixels`.
struct Product {
  // The render buffer of its var: one value per pixel.
  std::vector<float> pixels = std::vector<float>(kPixels, 0.0F);
  // Its var.
  std::array<device::FilmVar, 1> vars{};
  // Its frame parameters.
  device::FrameParameters frame;

  // Points the var at `pixels`, and the frame at the var.
  Product() {
    vars.at(0) = {
        .source = device::VarSource::kColor,
        .pixels = pixels,
        .channels = 1,
    };
    frame.image.resolution = {kPixels, 1};
    frame.image.window = {.x_min = 0, .y_min = 0, .x_end = kPixels, .y_end = 1};
    frame.samples_per_pixel = kSamplesPerPixel;
    frame.vars = vars;
  }
};

// Renders `product` on `devices`, the coordinator's, as the render pass
// does: every device at once from one counter, then the merge of their
// films in their order. Gives the passes merged.
std::uint64_t RenderOn(std::span<device::Device* const> devices,
                       Product& product) {
  device::PassCounter passes(kSamplesPerPixel);
  std::vector<device::HostFilm> films(devices.size());
  std::vector<device::BatchLog> logs(devices.size());
  const auto rendered =
      device::OnEachDevice(devices, [&](device::Device& device) {
        const auto index = static_cast<std::size_t>(std::ranges::distance(
            devices.begin(), std::ranges::find(devices, &device)));
        return device.Render(product.frame, passes, films.at(index),
                             logs.at(index));
      });
  EXPECT_TRUE(rendered.has_value())
      << (rendered.has_value() ? "" : rendered.error().message());
  const std::optional<device::FilmLayout> layout =
      device::PlanFilm(product.frame);
  if (!layout.has_value()) {
    ADD_FAILURE() << "the product has no film";
    return 0;
  }
  return device::MergeFilms(films, *layout, product.vars);
}

// The mean of SampleOf over every pass of a product, at `pixel`: what the
// merge must give, computed apart from any device.
double ExpectedMean(std::int32_t pixel) {
  double sum = 0.0;
  for (std::uint32_t pass = 0; pass < kSamplesPerPixel; ++pass) {
    sum += SampleOf(pass, pixel);
  }
  return sum / kSamplesPerPixel;
}

// Checks that `product` holds the mean of every sample, up to the
// rounding of float32 merges, and that `tally` saw every pass once.
void ExpectEveryPassOnce(const Product& product, const PassTally& tally,
                         std::uint64_t merged) {
  EXPECT_EQ(merged, kSamplesPerPixel);
  EXPECT_EQ(tally.counts(), std::vector<int>(kSamplesPerPixel, 1));
  for (std::int32_t pixel = 0; pixel < kPixels; ++pixel) {
    const double expected = ExpectedMean(pixel);
    EXPECT_NEAR(product.pixels.at(static_cast<std::size_t>(pixel)), expected,
                expected * 1e-5)
        << "pixel " << pixel;
  }
}

// Waits until every worker's join has reached the coordinator, which the
// test sees as their devices committing the first change set; the commit
// waits for the joins on their way, but a link not yet accepted is not
// on its way.
::testing::AssertionResult CommitOnceJoined(
    Workers& workers, std::span<TestWorker* const> joined) {
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  if (!workers.Commit(device::ChangeSet{}).has_value()) {
    return ::testing::AssertionFailure() << "the first commit failed";
  }
  for (const TestWorker* worker : joined) {
    if (worker->device().commits() != 1) {
      return ::testing::AssertionFailure()
             << "a worker joined too late to render";
    }
  }
  return ::testing::AssertionSuccess();
}

TEST(WorkersTest, AWorkerThatLeavesMidProductLeavesEveryPassOnceInTheMerge) {
  cluster::InMemoryNetwork network;
  PassTally tally;
  // The other devices wait until the leaving worker asks to leave, so that
  // it leaves in the middle of the first product.
  Gate left;
  FakeDevice local("cpu0", tally, {}, &left);
  auto workers = Workers::Start(network, OwnDevices::kSome);
  TestWorker staying(network, "staying", tally,
                     {.leave_after = std::nullopt, .gate = &left});
  // The leaving worker's device asks it to leave after a few batches.
  TestWorker leaving(network, "leaving", tally,
                     {.leave_after = kBatchesBeforeLeaving, .gate = &left});
  const std::array<TestWorker*, 2> joined = {&staying, &leaving};
  ASSERT_TRUE(CommitOnceJoined(*workers, joined));
  const std::array<device::Device*, 2> devices = {&local, workers.get()};

  Product first;
  const std::uint64_t first_merged = RenderOn(devices, first);
  ExpectEveryPassOnce(first, tally, first_merged);
  EXPECT_TRUE(leaving.HasLeftMidProduct());
  EXPECT_EQ(leaving.Join(), ServiceEnd::kLeft);

  // The next product renders without the worker that left.
  tally.Clear();
  Product second;
  const std::uint64_t second_merged = RenderOn(devices, second);
  ExpectEveryPassOnce(second, tally, second_merged);

  workers.reset();
  EXPECT_EQ(staying.Join(), ServiceEnd::kRunEnded);
}

// Without devices of its own, the coordinator relies on the worker that
// stays to render what the one that leaves returns.
TEST(WorkersTest, AStayingWorkerRendersWhatALeavingOneReturns) {
  cluster::InMemoryNetwork network;
  PassTally tally;
  auto workers = Workers::Start(network, OwnDevices::kNone);
  // The staying worker waits until the leaving one asks to leave, so that
  // it leaves in the middle of the product.
  Gate left;
  TestWorker staying(network, "staying", tally,
                     {.leave_after = std::nullopt, .gate = &left});
  TestWorker leaving(network, "leaving", tally,
                     {.leave_after = kBatchesBeforeLeaving, .gate = &left});
  const std::array<TestWorker*, 2> joined = {&staying, &leaving};
  ASSERT_TRUE(CommitOnceJoined(*workers, joined));
  const std::array<device::Device*, 1> devices = {workers.get()};

  Product product;
  const std::uint64_t merged = RenderOn(devices, product);
  ExpectEveryPassOnce(product, tally, merged);
  EXPECT_TRUE(leaving.HasLeftMidProduct());
  EXPECT_EQ(leaving.Join(), ServiceEnd::kLeft);

  workers.reset();
  EXPECT_EQ(staying.Join(), ServiceEnd::kRunEnded);
}

}  // namespace
}  // namespace umbra::remote
