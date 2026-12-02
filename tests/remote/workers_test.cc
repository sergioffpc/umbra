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
//
// A worker that fails (include/umbra/remote/liveness.h), silent or with a
// connection closed, sends no film, so every pass of its blocks must reach
// the merge through the others, exactly once too. A failing worker of the
// test holds one batch it never renders, so it fails holding passes; the
// silence is timed by a clock of the test's, which a thread steps a
// heartbeat at a time, so five seconds of it pass in two: the workers that
// are alive beat at every step, and the failing one, on a clock of its own
// that never moves, never does.
//
// A worker that joins while the run renders, then reads nothing, holds up
// only itself: its data connection's writes block, as a TCP send does to a
// peer that reads nothing, and the coordinator still commits, the other
// workers still render, until its snapshot standing still, or its silence,
// timed from its join, has it held failed. One that renders, keeps its
// heartbeat and stops reading is never silent, so the coordinator watches the
// progress of what it sends: once no byte of a send has left for kSilence, the
// worker is held failed as a silent one is, its passes going to the others, and
// a commit that waited for the send returns. A link that is only slow keeps
// moving, and holds no worker failed, however long the send lasts.
//
// A worker may be held lost while the coordinator's reader holds its leave
// in hand: the leave, handled after the loss, changes nothing, so that the
// film it kept before is never merged with the passes that went back. Its
// connections follow a script, which fixes the order of the events.
//
// Workers answers the render that drives it as the device it is: it
// renders, through its workers, whose figures it gives apart, and answers a
// copy request (tests/remote/checkpoint_copies_test.cc tests its answers).
//
// A product's samples per pixel come to a worker off the network, as any
// value the protocol carries: a worker that receives the most there are
// renders until the coordinator stops the product, its device's memory
// following the passes it renders, and serves on.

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
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/frame.h"
#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/device_threads.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"
#include "umbra/remote/liveness.h"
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

  // Waits up to `wait` until it is open, and says whether it is.
  bool IsOpenWithin(std::chrono::nanoseconds wait) {
    std::unique_lock lock(mutex_);
    return opened_.wait_for(lock, wait,
                            [this] { return state_ == State::kOpen; });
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
  // in the first product, its heartbeats and silence timed by `clock`.
  TestWorker(cluster::InMemoryNetwork& network, std::string host,
             PassTally& tally, Part part = {}, Clock clock = SteadyClock())
      : host_(std::move(host)),
        clock_(std::move(clock)),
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
      end_ = Serve(
          link_, devices, host_, [this] { return leave_.load(); }, clock_);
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
  // What its heartbeats and its coordinator's silence are timed by.
  Clock clock_;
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

// A clock of the test's: it stands still until stepped.
class FakeClock {
 public:
  // It, as a Clock; reads it, which outlives the Clock.
  [[nodiscard]] Clock AsClock() const {
    return [this] {
      return std::chrono::steady_clock::time_point(
          std::chrono::nanoseconds(now_.load()));
    };
  }

  // Moves it on by `step`.
  void Advance(std::chrono::nanoseconds step) { now_.fetch_add(step.count()); }

 private:
  // The time it shows, in nanoseconds since its epoch.
  std::atomic<std::int64_t> now_{0};
};

// How long the stepping thread waits between two steps of a heartbeat
// each: longer than kPoll, at which a heartbeat thread looks at its clock,
// so that every live end beats at every step.
constexpr std::chrono::milliseconds kStepWait{400};

// Steps a FakeClock by a heartbeat every kStepWait, from a thread of its
// own, while it lives.
class ClockStepper {
 public:
  // Steps `clock`, which outlives it.
  explicit ClockStepper(FakeClock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : thread_([&clock](const std::stop_token& stop) {
          while (!stop.stop_requested()) {
            std::this_thread::sleep_for(kStepWait);
            clock.Advance(kHeartbeatInterval);
          }
        }) {}

 private:
  // Steps the clock until stopped, which its destructor does.
  std::jthread thread_;
};

// A device that takes one batch of each product and holds it, unrendered,
// until `release` opens: what a machine that vanished leaves behind.
class StuckDevice final : public device::Device {
 public:
  // Opens `held` once it holds its batch; both outlive it.
  StuckDevice(Gate& held UMBRA_LIFETIME_CAPTURE_BY_THIS,
              Gate& release UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : held_(&held), release_(&release) {}

  [[nodiscard]] std::string_view name() const override { return "stuck-cpu0"; }

  // Commits nothing; counts the commits.
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& /*changes*/) override {
    commits_.fetch_add(1);
    return {};
  }

  // Takes a batch, says so through held_, and waits for release_; renders
  // nothing and writes no film.
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& /*frame*/, device::PassCounter& passes,
      device::HostFilm& /*film*/, device::BatchLog& batches) override {
    return passes.ForEachBatch(
        kBatchSize, batches,
        [this](device::PassBatch /*batch*/) -> std::expected<void, Error> {
          held_->Open();
          release_->Wait();
          return {};
        });
  }

  // The commits it ran.
  [[nodiscard]] int commits() const { return commits_.load(); }

 private:
  // See the constructor; never null.
  Gate* held_;
  Gate* release_;
  // See commits().
  std::atomic<int> commits_{0};
};

// A worker that fails in the middle of the first product, serving the
// coordinator of `network` on a StuckDevice from a thread of its own: its
// clock never moves, unless it is given one, so it sends no heartbeat, and
// nothing else once its device holds its batch.
class FailingWorker {
 public:
  // A worker whose device opens `held` once it holds its batch, its
  // heartbeats timed by `clock`, or by a clock that never moves.
  FailingWorker(cluster::InMemoryNetwork& network,
                Gate& held UMBRA_LIFETIME_CAPTURE_BY_THIS,
                std::optional<Clock> clock = std::nullopt)
      : clock_(clock.has_value() ? std::move(*clock) : frozen_.AsClock()),
        device_(held, release_) {
    auto link = network.Connect({});
    if (!link.has_value()) {
      ADD_FAILURE() << link.error().message();
      return;
    }
    link_ = std::move(*link);
    thread_ = std::jthread([this] {
      std::array<device::Device*, 1> devices = {&device_};
      end_ = Serve(link_, devices, "failing", [] { return false; }, clock_);
    });
  }

  FailingWorker(const FailingWorker&) = delete;
  FailingWorker& operator=(const FailingWorker&) = delete;
  FailingWorker(FailingWorker&&) = delete;
  FailingWorker& operator=(FailingWorker&&) = delete;
  // Lets its device go, so that its thread, joined after, ends.
  ~FailingWorker() { release_.Open(); }

  // Closes its end of its control connection, as a machine whose link
  // fails.
  void CloseControl() const { link_.control->Close(); }

  // Lets its device go, and waits until its service has ended, and gives
  // how.
  ServiceEnd Join() {
    release_.Open();
    if (thread_.joinable()) {
      thread_.join();
    }
    return end_;
  }

  // Its device.
  [[nodiscard]] const StuckDevice& device() const { return device_; }

 private:
  // A clock that never moves.
  FakeClock frozen_;
  // What its heartbeats and its coordinator's silence are timed by: the
  // clock it was given, or frozen_.
  Clock clock_;
  // Opened by Join, to let its device go.
  Gate release_;
  // Its one device.
  StuckDevice device_;
  // Its connections to the coordinator.
  cluster::Link link_;
  // How its service ended, once thread_ has.
  ServiceEnd end_ = ServiceEnd::kRunEnded;
  // Serves the coordinator.
  std::jthread thread_;
};

// A device that renders SampleOf into a film of running means and hands it
// to the host through a device::FilmHandOff, as every device of a machine
// does, and records the most ranges its hand-off had room for.
class HandOffDevice final : public device::Device {
 public:
  [[nodiscard]] std::string_view name() const override {
    return "hand-off-cpu0";
  }

  // Commits nothing; counts the commits.
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& /*changes*/) override {
    commits_.fetch_add(1);
    return {};
  }

  // See device::Device: one plane of one channel, SampleOf per pixel.
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override {
    const std::optional<device::FilmLayout> layout = device::PlanFilm(frame);
    if (!layout.has_value()) {
      return std::unexpected(
          Error(core::ErrorCode::kOutOfRange, "the product has no film"));
    }
    std::vector<float> means(static_cast<std::size_t>(layout->floats), 0.0F);
    const auto copy = [&means](std::span<float> into) {
      std::ranges::copy(means, into.begin());
      return std::expected<void, Error>();
    };
    device::FilmHandOff hand_off(frame, film);
    auto result = passes.ForEachBatch(
        kBatchSize, batches,
        [&](device::PassBatch batch) -> std::expected<void, Error> {
          for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
            const device::PassCounts counts{
                .before = hand_off.passes() + (pass - batch.first),
                .batch = 1,
            };
            for (std::size_t pixel = 0; pixel < means.size(); ++pixel) {
              means.at(pixel) = device::UpdateMean(
                  means.at(pixel),
                  static_cast<float>(
                      SampleOf(pass, static_cast<std::int32_t>(pixel))),
                  counts);
            }
          }
          auto handed = hand_off.AfterBatch(batch, layout->floats, copy);
          room_.store(std::max(room_.load(), hand_off.ranges().capacity()));
          batches_.fetch_add(1);
          std::this_thread::sleep_for(kBatchTime);
          return handed;
        });
    if (!result.has_value()) {
      return result;
    }
    return hand_off.AtTheEnd(layout->floats, copy);
  }

  // The commits it ran.
  [[nodiscard]] int commits() const { return commits_.load(); }
  // The batches it rendered, over every product.
  [[nodiscard]] int batches() const { return batches_.load(); }
  // The most ranges its hand-off had room for, over every product.
  [[nodiscard]] std::size_t room() const { return room_.load(); }

 private:
  // See commits().
  std::atomic<int> commits_{0};
  // See batches().
  std::atomic<int> batches_{0};
  // See room().
  std::atomic<std::size_t> room_{0};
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

// How long a worker of the test is given to commit the first change set,
// which it commits at once, as it has no product yet.
constexpr std::chrono::seconds kCommitWait{5};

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
  const auto deadline = std::chrono::steady_clock::now() + kCommitWait;
  for (const TestWorker* worker : joined) {
    while (worker->device().commits() == 0 &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (worker->device().commits() != 1) {
      return ::testing::AssertionFailure()
             << "a worker joined too late to render";
    }
  }
  return ::testing::AssertionSuccess();
}

// Waits up to kCommitWait until `commits` gives 1, and says whether it
// does.
bool HasCommittedOnce(const std::function<int()>& commits) {
  const auto deadline = std::chrono::steady_clock::now() + kCommitWait;
  while (commits() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return commits() == 1;
}

// Workers renders, through its workers, but the figures it gives are theirs,
// one per worker, so a frame lists them apart and never under its name; and
// it answers a checkpoint's copy request with the workers' films so far, so
// a checkpoint waits for its copy.
TEST(WorkersTest, RendersWithTheWorkersFiguresAndAnswersCopies) {
  cluster::InMemoryNetwork network;
  const auto workers = Workers::Start(network, OwnDevices::kSome);
  EXPECT_FALSE(workers->HasOwnFigures());
  EXPECT_TRUE(workers->CanCopyOnRequest());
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

// The coordinator hears nothing from a worker for kSilence: it holds it
// failed, and the worker alive renders every pass it held, merged once.
TEST(WorkersTest, AWorkerSilentForFiveSecondsHasItsPassesRenderedByTheOthers) {
  cluster::InMemoryNetwork network;
  FakeClock clock;
  PassTally tally;
  auto workers = Workers::Start(network, OwnDevices::kNone, clock.AsClock());
  // The worker alive waits until the failing one holds its batch, so that
  // it fails holding passes.
  Gate held;
  TestWorker alive(network, "alive", tally,
                   {.leave_after = std::nullopt, .gate = &held},
                   clock.AsClock());
  FailingWorker failing(network, held);
  const std::array<TestWorker*, 1> joined = {&alive};
  ASSERT_TRUE(CommitOnceJoined(*workers, joined));
  ASSERT_TRUE(
      HasCommittedOnce([&failing] { return failing.device().commits(); }));
  const std::array<device::Device*, 1> devices = {workers.get()};

  Product product;
  std::uint64_t merged = 0;
  {
    const ClockStepper stepper(clock);
    merged = RenderOn(devices, product);
  }
  ExpectEveryPassOnce(product, tally, merged);

  workers.reset();
  EXPECT_EQ(failing.Join(), ServiceEnd::kCoordinatorLost);
  EXPECT_EQ(alive.Join(), ServiceEnd::kRunEnded);
}

// A connection of a worker closes before it leaves: the coordinator holds
// it failed at once, with no silence at all, its clock never moving.
TEST(WorkersTest, AClosedConnectionFailsAWorkerAtOnce) {
  cluster::InMemoryNetwork network;
  const FakeClock clock;
  PassTally tally;
  auto workers = Workers::Start(network, OwnDevices::kNone, clock.AsClock());
  Gate held;
  TestWorker alive(network, "alive", tally,
                   {.leave_after = std::nullopt, .gate = &held},
                   clock.AsClock());
  FailingWorker failing(network, held);
  const std::array<TestWorker*, 1> joined = {&alive};
  ASSERT_TRUE(CommitOnceJoined(*workers, joined));
  ASSERT_TRUE(
      HasCommittedOnce([&failing] { return failing.device().commits(); }));
  const std::array<device::Device*, 1> devices = {workers.get()};

  Product product;
  // Once the failing worker holds its batch, its control connection
  // closes.
  const std::jthread closer([&held, &failing] {
    held.Wait();
    failing.CloseControl();
  });
  const std::uint64_t merged = RenderOn(devices, product);
  ExpectEveryPassOnce(product, tally, merged);

  workers.reset();
  EXPECT_EQ(failing.Join(), ServiceEnd::kCoordinatorLost);
  EXPECT_EQ(alive.Join(), ServiceEnd::kRunEnded);
}

// How long the test waits for what a stalled worker must not hold up, and
// for the coordinator to hold that worker failed: a few times the two
// seconds kSilence takes on a clock a ClockStepper steps.
constexpr std::chrono::seconds kStallWait{10};

// The state of a data connection that stalls, shared with its test: a
// write to it blocks, as a TCP send does once the peer reads nothing and the
// socket's buffer is full, until the connection is closed.
class Stall {
 public:
  // Blocks a write until End; says first that one began.
  void Block() {
    std::unique_lock lock(mutex_);
    state_ = std::max(state_, State::kBlocking);
    changed_.notify_all();
    changed_.wait(lock, [this] { return state_ == State::kEnded; });
  }

  // Ends the stall, as the connection closes: every write blocked returns.
  void End() {
    {
      const std::scoped_lock lock(mutex_);
      state_ = State::kEnded;
    }
    changed_.notify_all();
  }

  // Waits up to `wait` until it has ended, and says whether it has.
  bool HasEndedWithin(std::chrono::nanoseconds wait) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, wait,
                             [this] { return state_ == State::kEnded; });
  }

  // Waits up to `wait` until a write has blocked, or it has ended, and says
  // whether a write has blocked.
  bool HasBlockedWithin(std::chrono::nanoseconds wait) {
    std::unique_lock lock(mutex_);
    changed_.wait_for(lock, wait, [this] { return state_ != State::kIdle; });
    return state_ != State::kIdle;
  }

 private:
  // Where the stall stands, in the order it moves.
  enum class State : std::uint8_t {
    // No write yet.
    kIdle,
    // A write blocks.
    kBlocking,
    // The connection closed: writes fail.
    kEnded,
  };

  // Guards state_.
  std::mutex mutex_;
  // Woken as state_ changes.
  std::condition_variable changed_;
  // See State.
  State state_ = State::kIdle;
};

// How the coordinator's end of a worker's data connection lets out the
// messages it writes once the first ones have gone (PacedConnection).
enum class Pace : std::uint8_t {
  // Every write blocks until the connection closes, as a TCP send does once
  // the peer reads nothing and the socket's buffer is full (Stall).
  kStall,
  // The first kTrickledBytes bytes of what follows leave one at a time,
  // each after the test's clock has moved on a heartbeat, then the rest at
  // once: a slow link that keeps moving, for longer than kSilence.
  kTrickle,
};

// How many bytes a connection that trickles lets out one at a time: twice
// the steps of kSilence, so that the send outlasts it.
constexpr int kTrickledBytes =
    2 * static_cast<int>(kSilence / kHeartbeatInterval);

// The coordinator's end of a worker's data connection, relayed through the
// end in memory it stands for: its first `unpaced` messages go through as
// they are written, the rest at its Pace; what the worker sends arrives as
// it does. Closing it ends a Stall, and closes the end it stands for.
class PacedConnection final : public cluster::Connection {
 public:
  // Stands for `kept`, sharing `stall` and `clock`, which a trickle steps;
  // both outlive it.
  PacedConnection(std::unique_ptr<cluster::Connection> kept,
                  Stall& stall UMBRA_LIFETIME_CAPTURE_BY_THIS,
                  FakeClock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS, Pace pace,
                  int unpaced)
      : kept_(std::move(kept)),
        stall_(&stall),
        clock_(&clock),
        pace_(pace),
        unpaced_(unpaced) {}

 private:
  // See Connection: rebuilds each message from the bytes written, and sends
  // it on the end it stands for once it is whole.
  std::expected<std::size_t, Error> WriteSome(std::span<const std::byte> bytes,
                                              Flush /*flush*/) override {
    if (relayed_ >= unpaced_) {
      if (pace_ == Pace::kStall) {
        stall_->Block();
        return std::unexpected(
            Error(core::ErrorCode::kUnavailable, "the connection is closed"));
      }
      if (trickled_ < kTrickledBytes) {
        // A heartbeat of the clock per byte, whatever the scheduling, and
        // a kStepWait for the ends to beat at it.
        ++trickled_;
        clock_->Advance(kHeartbeatInterval);
        std::this_thread::sleep_for(kStepWait);
        bytes = bytes.first(1);
      }
    }
    const std::size_t count = std::min(bytes.size(), message_.Space().size());
    std::ranges::copy(bytes.first(count), message_.Space().begin());
    if (auto advanced = message_.Advance(count); !advanced.has_value()) {
      return std::unexpected(advanced.error());
    }
    if (message_.IsComplete()) {
      ++relayed_;
      auto sent = kept_->Send(message_.kind(), message_.payload());
      message_.Next();
      if (!sent.has_value()) {
        return std::unexpected(sent.error());
      }
    }
    return count;
  }

  // See Connection: the bytes of each message that arrives on the end it
  // stands for, framed again.
  std::expected<Chunk, Error> ReadSome(std::span<std::byte> into,
                                       std::chrono::nanoseconds wait) override {
    if (arrived_.empty()) {
      const auto received = kept_->Receive(
          std::chrono::duration_cast<std::chrono::milliseconds>(wait));
      if (!received.has_value()) {
        return std::unexpected(received.error());
      }
      if (received->status != cluster::ReceiveStatus::kMessage) {
        return Chunk{
            .stream = received->status == cluster::ReceiveStatus::kClosed
                          ? Stream::kEnded
                          : Stream::kQuiet,
            .bytes = 0,
        };
      }
      std::ranges::copy(
          cluster::EncodeFrameHeader(received->kind, received->payload.size()),
          std::back_inserter(arrived_));
      std::ranges::copy(received->payload, std::back_inserter(arrived_));
    }
    const std::size_t count = std::min(into.size(), arrived_.size());
    std::ranges::copy(std::span(arrived_).first(count), into.begin());
    arrived_.erase(arrived_.begin(),
                   arrived_.begin() + static_cast<std::ptrdiff_t>(count));
    return Chunk{.stream = Stream::kBytes, .bytes = count};
  }

  // See Connection: ends the stall, and closes the end it stands for.
  void Shut() override {
    stall_->End();
    kept_->Close();
  }

  // The end in memory it stands for.
  std::unique_ptr<cluster::Connection> kept_;
  // See the constructor; never null.
  Stall* stall_;
  FakeClock* clock_;
  // See Pace.
  Pace pace_;
  // How many messages go through before its pace applies.
  int unpaced_;
  // The messages it has sent on, whole; written by the sender alone.
  int relayed_ = 0;
  // The bytes it has let out one at a time.
  int trickled_ = 0;
  // The message being written, rebuilt from its bytes.
  cluster::FrameReader message_;
  // What arrived from the worker and is still to be read, framed again.
  std::vector<std::byte> arrived_;
};

// The coordinator's side of an InMemoryNetwork whose worker of one session
// has its data connection paced (PacedConnection).
class PacingListener final : public cluster::Listener {
 public:
  // Accepts from `network`, pacing the data connection of session
  // `session` at `pace` after its first `unpaced` messages, through `stall`
  // and `clock`; all three outlive it.
  PacingListener(
      cluster::InMemoryNetwork& network UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::uint32_t session, Stall& stall UMBRA_LIFETIME_CAPTURE_BY_THIS,
      FakeClock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS, Pace pace = Pace::kStall,
      int unpaced = 0)
      : network_(&network),
        session_(session),
        stall_(&stall),
        clock_(&clock),
        pace_(pace),
        unpaced_(unpaced) {}

  // See Listener.
  std::expected<std::optional<cluster::Link>, Error> Accept(
      std::chrono::milliseconds timeout) override {
    auto accepted = network_->Accept(timeout);
    if (accepted.has_value() && accepted->has_value() &&
        (*accepted)->session == session_) {
      cluster::Link& link = **accepted;
      link.data = std::make_unique<PacedConnection>(
          std::move(link.data), *stall_, *clock_, pace_, unpaced_);
    }
    return accepted;
  }

 private:
  // Where the workers connect; never null.
  cluster::InMemoryNetwork* network_;
  // The session whose data connection is paced.
  std::uint32_t session_;
  // What its stall, and the clock its trickle steps, share with the test;
  // never null.
  Stall* stall_;
  FakeClock* clock_;
  // See PacedConnection.
  Pace pace_;
  // The messages that go through before pace_ applies.
  int unpaced_;
};

// A worker joins while the run renders and reads nothing of its snapshot.
// While the clock stands still, so that no silence can end the stall, the
// commit after it goes out and the worker that renders renders that
// frame's product whole. Once the clock moves, the coordinator holds the
// stalled one failed, nothing of its snapshot gone out and nothing heard
// from it for kSilence since its join, closing its connections, which ends
// the stall.
TEST(WorkersTest, AWorkerStalledInItsSnapshotHoldsUpOnlyItself) {
  cluster::InMemoryNetwork network;
  Stall stall;
  FakeClock clock;
  // The worker that renders is session 1, the late one session 2.
  PacingListener listener(network, 2, stall, clock);
  PassTally tally;
  auto workers = Workers::Start(listener, OwnDevices::kNone, clock.AsClock());
  TestWorker alive(network, "alive", tally, {}, clock.AsClock());
  const std::array<TestWorker*, 1> joined = {&alive};
  ASSERT_TRUE(CommitOnceJoined(*workers, joined));

  // It never sends a heartbeat, its clock frozen, and its snapshot never
  // leaves the coordinator.
  Gate unused;
  FailingWorker stalled(network, unused);
  ASSERT_TRUE(stall.HasBlockedWithin(kStallWait))
      << "the snapshot never went out";

  auto committed = std::async(std::launch::async, [&workers] {
    return workers->Commit(device::ChangeSet{});
  });
  if (committed.wait_for(kStallWait) == std::future_status::timeout) {
    ADD_FAILURE() << "the commit waited for the stalled worker";
    // Lets the commit through, so that the test ends.
    stall.End();
  }
  const auto commit = committed.get();
  ASSERT_TRUE(commit.has_value()) << commit.error().message();

  Product product;
  const std::array<device::Device*, 1> devices = {workers.get()};
  const std::uint64_t merged = RenderOn(devices, product);
  ExpectEveryPassOnce(product, tally, merged);
  EXPECT_FALSE(stall.HasEndedWithin(std::chrono::seconds(0)))
      << "the stall ended before the clock moved";

  const ClockStepper stepper(clock);
  EXPECT_TRUE(stall.HasEndedWithin(kStallWait))
      << "the stalled worker was never held failed";
  EXPECT_EQ(stalled.Join(), ServiceEnd::kCoordinatorLost);
  workers.reset();
  EXPECT_EQ(alive.Join(), ServiceEnd::kRunEnded);
}

// A worker that renders, a batch of the product in hand, keeps its
// heartbeat and stops reading its data connection: the change set of the
// next frame, committed while the product renders, as the render delegate
// commits one frame ahead, makes no progress. Nothing of it leaves for
// kSilence, and the coordinator holds the worker failed, as it does one
// silent: the commit returns, its figures without the worker, every pass
// the worker held goes to the other, so the product merges each pass once,
// and the other worker's next frame goes through.
TEST(WorkersTest, AWorkerThatHeartbeatsAndStopsReadingIsHeldFailed) {
  cluster::InMemoryNetwork network;
  Stall stall;
  FakeClock clock;
  // The worker that renders on is session 1; the data connection of
  // session 2 takes the first change set, then nothing.
  PacingListener listener(network, 2, stall, clock, Pace::kStall, 1);
  PassTally tally;
  auto workers = Workers::Start(listener, OwnDevices::kNone, clock.AsClock());
  // The worker alive waits until the stalled one holds its batch, so that
  // it stops reading holding passes.
  Gate held;
  TestWorker alive(network, "alive", tally,
                   {.leave_after = std::nullopt, .gate = &held},
                   clock.AsClock());
  FailingWorker stalled(network, held, clock.AsClock());
  const std::array<TestWorker*, 1> joined = {&alive};
  ASSERT_TRUE(CommitOnceJoined(*workers, joined));
  ASSERT_TRUE(
      HasCommittedOnce([&stalled] { return stalled.device().commits(); }));
  const std::array<device::Device*, 1> devices = {workers.get()};

  // Both workers beat at every step: neither is ever silent.
  const ClockStepper stepper(clock);
  Product product;
  auto rendered = std::async(std::launch::async, [&devices, &product] {
    return RenderOn(devices, product);
  });
  held.Wait();
  auto committed = std::async(std::launch::async, [&workers] {
    return workers->Commit(device::ChangeSet{});
  });
  if (committed.wait_for(kStallWait) == std::future_status::timeout) {
    ADD_FAILURE() << "the commit waited for the worker that reads nothing";
    // Lets the send fail, so that the test ends.
    stall.End();
  }
  const auto commit = committed.get();
  ASSERT_TRUE(commit.has_value()) << commit.error().message();
  EXPECT_EQ(workers->last_commit_workers().size(), 1U)
      << "the commit's figures hold the worker that reads nothing";
  ExpectEveryPassOnce(product, tally, rendered.get());
  EXPECT_TRUE(stall.HasEndedWithin(kStallWait))
      << "the connections of the worker that reads nothing stay open";

  tally.Clear();
  Product next;
  const std::uint64_t next_merged = RenderOn(devices, next);
  ExpectEveryPassOnce(next, tally, next_merged);

  workers.reset();
  EXPECT_EQ(stalled.Join(), ServiceEnd::kCoordinatorLost);
  EXPECT_EQ(alive.Join(), ServiceEnd::kRunEnded);
}

// The change set of a commit leaves a worker's data connection a byte at a
// time, for twice kSilence: progress, not completion, is what the
// coordinator watches, so a send that keeps moving holds no worker failed,
// however long it lasts. The commit's figures hold the worker, and it
// renders the next product whole.
TEST(WorkersTest, ASlowSendThatKeepsMovingHoldsNoWorkerFailed) {
  cluster::InMemoryNetwork network;
  // Never blocks: the connection trickles.
  Stall unused;
  // The trickle steps it: each byte leaves a heartbeat after the last.
  FakeClock clock;
  // The first change set goes at once, the second trickles.
  PacingListener listener(network, 1, unused, clock, Pace::kTrickle, 1);
  PassTally tally;
  auto workers = Workers::Start(listener, OwnDevices::kNone, clock.AsClock());
  TestWorker slow(network, "slow", tally, {}, clock.AsClock());
  const std::array<TestWorker*, 1> joined = {&slow};
  ASSERT_TRUE(CommitOnceJoined(*workers, joined));

  const auto commit = workers->Commit(device::ChangeSet{});
  ASSERT_TRUE(commit.has_value()) << commit.error().message();
  EXPECT_EQ(workers->last_commit_workers().size(), 1U)
      << "the worker whose send kept moving was held failed";

  Product product;
  const std::array<device::Device*, 1> devices = {workers.get()};
  const std::uint64_t merged = RenderOn(devices, product);
  ExpectEveryPassOnce(product, tally, merged);

  workers.reset();
  EXPECT_EQ(slow.Join(), ServiceEnd::kRunEnded);
}

// A worker's silence is timed from its join, not from the coordinator's
// start: one that joins once the coordinator's clock has moved on for
// longer than kSilence, then sends nothing, not even a heartbeat, is held
// failed only once kSilence has passed since its join.
TEST(WorkersTest, AWorkersSilenceIsTimedFromItsJoin) {
  cluster::InMemoryNetwork network;
  FakeClock clock;
  PassTally tally;
  FakeDevice device("cpu0", tally);
  auto workers = Workers::Start(network, OwnDevices::kNone, clock.AsClock());
  clock.Advance(2 * kSilence);
  // Its clock never moves: it sends no heartbeat, and never finds its
  // coordinator silent.
  const FakeClock frozen;
  const Clock serving_clock = frozen.AsClock();
  auto link = network.Connect({});
  ASSERT_TRUE(link.has_value()) << link.error().message();
  std::array<device::Device*, 1> devices = {&device};
  auto served = std::async(std::launch::async, [&] {
    return Serve(*link, devices, "silent", [] { return false; }, serving_clock);
  });
  // Without devices of its own, the first commit waits for its join. The
  // clock stands still until the worker's answer to it is in, its last
  // message, so its silence runs from the time of its join.
  const auto commit = workers->Commit(device::ChangeSet{});
  EXPECT_TRUE(commit.has_value()) << commit.error().message();
  EXPECT_TRUE(HasCommittedOnce([&device] { return device.commits(); }));
  std::this_thread::sleep_for(kStepWait);

  clock.Advance(kSilence - kHeartbeatInterval);
  EXPECT_EQ(served.wait_for(kStepWait), std::future_status::timeout)
      << "the worker was held failed before kSilence from its join";
  clock.Advance(2 * kHeartbeatInterval);
  EXPECT_EQ(served.wait_for(kStallWait), std::future_status::ready)
      << "the worker silent for kSilence from its join was never held failed";
  // The end of the run ends its service, should it still serve.
  workers.reset();
  EXPECT_EQ(served.get(), ServiceEnd::kCoordinatorLost);
}

// How long a commit waits for a worker that nothing ends, before the test
// halts the render: long enough that a wait that would end on its own has.
constexpr std::chrono::milliseconds kHaltAfter{200};

// The first commit of a coordinator with no device of its own waits for a
// worker, and none comes: a halt, as of a run asked to stop, ends the wait,
// and the commit returns.
TEST(WorkersTest, AHaltEndsTheFirstCommitsWaitForAWorker) {
  cluster::InMemoryNetwork network;
  // Joins only when the halt fails, to end the wait; destroyed after the
  // coordinator, whose end of the run ends its service.
  Gate unused;
  std::optional<FailingWorker> rescue;
  auto workers = Workers::Start(network, OwnDevices::kNone);
  auto committed = std::async(std::launch::async, [&workers] {
    return workers->Commit(device::ChangeSet{});
  });
  ASSERT_EQ(committed.wait_for(kHaltAfter), std::future_status::timeout)
      << "the commit waited for no worker";

  workers->Halt();

  if (committed.wait_for(kStallWait) == std::future_status::timeout) {
    ADD_FAILURE() << "the halt did not end the commit's wait";
    // A worker that joins ends the wait, so that the test ends.
    rescue.emplace(network, unused);
  }
  const auto commit = committed.get();
  EXPECT_TRUE(commit.has_value()) << commit.error().message();
}

// A worker that renders reads nothing of the change set of a commit, and
// nothing holds it failed, its clock frozen: a halt ends the commit's wait
// for the change set to go out.
TEST(WorkersTest, AHaltEndsACommitsWaitForAWorkerThatReadsNothing) {
  cluster::InMemoryNetwork network;
  Stall stall;
  FakeClock clock;
  PacingListener listener(network, 1, stall, clock);
  auto workers = Workers::Start(listener, OwnDevices::kNone, clock.AsClock());
  // The first commit waits for it, so that it renders.
  Gate unused;
  FailingWorker stalled(network, unused);
  auto committed = std::async(std::launch::async, [&workers] {
    return workers->Commit(device::ChangeSet{});
  });
  ASSERT_TRUE(stall.HasBlockedWithin(kStallWait))
      << "the change set never went out";
  ASSERT_EQ(committed.wait_for(kHaltAfter), std::future_status::timeout)
      << "the commit did not wait for the worker that reads nothing";

  workers->Halt();

  if (committed.wait_for(kStallWait) == std::future_status::timeout) {
    ADD_FAILURE() << "the halt did not end the commit's wait";
    // Lets the send fail, so that the test ends.
    stall.End();
  }
  const auto commit = committed.get();
  EXPECT_TRUE(commit.has_value()) << commit.error().message();
  // The end of the run ends its service.
  workers.reset();
  static_cast<void>(stalled.Join());
}

// How long the test of a leave read after a loss waits for each step of
// it: far longer than any takes.
constexpr std::chrono::seconds kScriptWait{10};

// What a ScriptedConnection does to the messages crossing it, shared with
// its test, which it outlives.
struct Script {
  // A message of this kind from the worker is held back once whole, until
  // the coordinator closes the connection, and only then reaches the
  // coordinator's reader: as a message its reader held in hand as the
  // connection closed.
  cluster::MessageKind held = cluster::MessageKind::kNone;
  // Raised once the message held back is whole.
  std::atomic<bool> holding{false};
  // Once a message of this kind from the worker has been read, and
  // `ends_when` is raised, the stream from the worker ends, as a
  // connection the worker's machine closed.
  cluster::MessageKind ends_after = cluster::MessageKind::kNone;
  // See ends_after; never null when ends_after is not kNone.
  const std::atomic<bool>* UMBRA_NULLABLE ends_when = nullptr;
  // A message of this kind to the worker waits until `released` opens
  // before it goes.
  cluster::MessageKind stalled = cluster::MessageKind::kNone;
  // See stalled.
  Gate released;
  // Opened once the coordinator has read the stream to its end after
  // closing the connection: the message held back, if any, is handled.
  Gate read_out;
};

// The coordinator's end of a worker's connection, standing for the end in
// memory and carrying its messages whole, as its Script has them.
class ScriptedConnection final : public cluster::Connection {
 public:
  // Stands for `kept`, following `script`, which outlives it.
  ScriptedConnection(std::unique_ptr<cluster::Connection> kept,
                     Script& script UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : kept_(std::move(kept)), script_(&script) {}

 private:
  // See Connection: takes every byte, gathers a message's bytes, and sends
  // it whole once its last arrive, after `released` when it is of the
  // stalled kind.
  std::expected<std::size_t, Error> WriteSome(std::span<const std::byte> bytes,
                                              Flush flush) override {
    written_.insert(written_.end(), bytes.begin(), bytes.end());
    if (flush == Flush::kMore) {
      return bytes.size();
    }
    cluster::FrameReader frame;
    std::span<const std::byte> rest = written_;
    while (!frame.IsComplete()) {
      const std::span<std::byte> space = frame.Space();
      const std::size_t count = std::min(space.size(), rest.size());
      if (count == 0) {
        return std::unexpected(
            Error(core::ErrorCode::kOutOfRange, "a message ends short"));
      }
      std::ranges::copy(rest.first(count), space.begin());
      if (auto advanced = frame.Advance(count); !advanced.has_value()) {
        return std::unexpected(advanced.error());
      }
      rest = rest.subspan(count);
    }
    written_.clear();
    if (frame.kind() == script_->stalled) {
      static_cast<void>(script_->released.IsOpenWithin(kScriptWait));
    }
    if (auto sent = kept_->Send(frame.kind(), frame.payload());
        !sent.has_value()) {
      return std::unexpected(sent.error());
    }
    return bytes.size();
  }

  // See Connection: never waits, as the end in memory.
  std::expected<Chunk, Error> ReadSome(
      std::span<std::byte> into, std::chrono::nanoseconds /*wait*/) override {
    if (read_ == unread_.size()) {
      unread_.clear();
      read_ = 0;
      const auto stream = TakeNext();
      if (!stream.has_value()) {
        return std::unexpected(stream.error());
      }
      if (*stream != Stream::kBytes) {
        return Chunk{.stream = *stream, .bytes = 0};
      }
    }
    const std::size_t count = std::min(into.size(), unread_.size() - read_);
    std::ranges::copy(std::span(unread_).subspan(read_, count), into.begin());
    read_ += count;
    return Chunk{.stream = Stream::kBytes, .bytes = count};
  }

  // See Connection: closes the end it stands for, keeping the message held
  // back.
  void Shut() override {
    // Before the end closes: a read that finds it closed knows why.
    shut_.store(true);
    kept_->Close();
  }

  // Takes the next message from the worker into unread_, or says why there
  // is none.
  std::expected<Stream, Error> TakeNext() {
    if (shut_.load()) {
      return AfterShut();
    }
    if (script_->ends_after != cluster::MessageKind::kNone &&
        last_ == Last::kRead && script_->ends_when->load()) {
      return Stream::kEnded;
    }
    const auto received = kept_->Receive(std::chrono::milliseconds(0));
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      if (shut_.load()) {
        return AfterShut();
      }
      if (!received.has_value()) {
        return std::unexpected(received.error());
      }
      return Stream::kEnded;
    }
    if (received->status == cluster::ReceiveStatus::kTimedOut) {
      return Stream::kQuiet;
    }
    if (received->kind == script_->held) {
      held_ = Framed(received->kind, received->payload);
      script_->holding.store(true);
      return Stream::kQuiet;
    }
    if (received->kind == script_->ends_after) {
      last_ = Last::kRead;
    }
    unread_ = Framed(received->kind, received->payload);
    return Stream::kBytes;
  }

  // Once closed: the message held back, then the end of the stream.
  Stream AfterShut() {
    if (!held_.empty()) {
      unread_ = std::move(held_);
      held_.clear();
      return Stream::kBytes;
    }
    script_->read_out.Open();
    return Stream::kEnded;
  }

  // A message of `kind` and `payload` as it crosses a connection.
  static std::vector<std::byte> Framed(cluster::MessageKind kind,
                                       std::span<const std::byte> payload) {
    const cluster::FrameHeader header =
        cluster::EncodeFrameHeader(kind, payload.size());
    std::vector<std::byte> framed(header.begin(), header.end());
    framed.insert(framed.end(), payload.begin(), payload.end());
    return framed;
  }

  // The end in memory it stands for.
  std::unique_ptr<cluster::Connection> kept_;
  // See the constructor; never null.
  Script* script_;
  // The bytes of the message being written, until it is whole.
  std::vector<std::byte> written_;
  // The message from the worker being read, framed.
  std::vector<std::byte> unread_;
  // How many bytes of unread_ have been read.
  std::size_t read_ = 0;
  // The message held back, framed; empty when none is.
  std::vector<std::byte> held_;
  // Whether the message after which the stream ends has been read.
  enum class Last : std::uint8_t {
    // Not yet.
    kNotRead,
    // Read: the stream ends once ends_when is raised.
    kRead,
  };

  // See Last.
  Last last_ = Last::kNotRead;
  // Raised as the connection closes.
  std::atomic<bool> shut_{false};
};

// The scripts of one worker's connections; a connection with none is left
// as it is.
struct Scripts {
  // What its control connection carries: block requests, leaves, blocks.
  Script* UMBRA_NULLABLE control = nullptr;
  // What its data connection carries: change sets, films.
  Script* UMBRA_NULLABLE data = nullptr;
};

// The coordinator's side of an InMemoryNetwork whose workers' connections
// follow scripts, by session.
class ScriptedListener final : public cluster::Listener {
 public:
  // Accepts from `network`, which outlives it, the connections of each
  // session of `scripts` following theirs, which outlive it.
  ScriptedListener(cluster::InMemoryNetwork& network
                       UMBRA_LIFETIME_CAPTURE_BY_THIS,
                   std::map<std::uint32_t, Scripts> scripts)
      : network_(&network), scripts_(std::move(scripts)) {}

  // See Listener.
  std::expected<std::optional<cluster::Link>, Error> Accept(
      std::chrono::milliseconds timeout) override {
    auto accepted = network_->Accept(timeout);
    if (!accepted.has_value() || !accepted->has_value()) {
      return accepted;
    }
    cluster::Link& link = **accepted;
    const auto scripts = scripts_.find(link.session);
    if (scripts == scripts_.end()) {
      return accepted;
    }
    if (scripts->second.control != nullptr) {
      link.control = std::make_unique<ScriptedConnection>(
          std::move(link.control), *scripts->second.control);
    }
    if (scripts->second.data != nullptr) {
      link.data = std::make_unique<ScriptedConnection>(std::move(link.data),
                                                       *scripts->second.data);
    }
    return accepted;
  }

 private:
  // Where the workers connect; never null.
  cluster::InMemoryNetwork* network_;
  // See the constructor.
  std::map<std::uint32_t, Scripts> scripts_;
};

// A worker leaving in the middle of the product sends its film and its
// leave; its data connection then closes while the coordinator's reader
// holds the leave in hand, so the worker is held lost, its passes given
// back, before the leave is read. It stays lost: the film kept
// before the loss holds passes that went back, and is never merged. The
// render looks at the films only once the leave has been read, the message
// that moves the other worker to the product stalled until then, so the
// order is the same on every run.
TEST(WorkersTest, ALeaveReadAfterALossLeavesTheWorkerLostAndItsFilmUnmerged) {
  cluster::InMemoryNetwork network;
  Script leaving_control;
  leaving_control.held = cluster::MessageKind::kLeave;
  Script leaving_data;
  leaving_data.ends_after = cluster::MessageKind::kFilm;
  leaving_data.ends_when = &leaving_control.holding;
  Script staying_control;
  staying_control.stalled = cluster::MessageKind::kProduct;
  // The leaving worker is session 1, the staying one session 2.
  ScriptedListener listener(
      network, {{1, {.control = &leaving_control, .data = &leaving_data}},
                {2, {.control = &staying_control}}});
  PassTally tally;
  // The coordinator's device waits until the leaving worker asks to leave,
  // so that it leaves in the middle of the product.
  Gate left;
  FakeDevice local("cpu0", tally, {}, &left);
  auto workers = Workers::Start(listener, OwnDevices::kSome);
  TestWorker leaving(network, "leaving", tally,
                     {.leave_after = kBatchesBeforeLeaving, .gate = &left});
  TestWorker staying(network, "staying", tally);
  const std::array<TestWorker*, 2> joined = {&leaving, &staying};
  ASSERT_TRUE(CommitOnceJoined(*workers, joined));
  const std::array<device::Device*, 2> devices = {&local, workers.get()};

  const std::jthread releaser([&] {
    EXPECT_TRUE(leaving_control.read_out.IsOpenWithin(kScriptWait))
        << "the leave was never read after the loss";
    staying_control.released.Open();
  });
  Product product;
  const std::uint64_t merged = RenderOn(devices, product);
  EXPECT_TRUE(leaving.HasLeftMidProduct());
  // The leaving worker's passes that went back are rendered again: the
  // merge, not the tally, says each is merged once.
  EXPECT_EQ(merged, kSamplesPerPixel);
  for (std::int32_t pixel = 0; pixel < kPixels; ++pixel) {
    const double expected = ExpectedMean(pixel);
    EXPECT_NEAR(product.pixels.at(static_cast<std::size_t>(pixel)), expected,
                expected * 1e-5)
        << "pixel " << pixel;
  }

  workers.reset();
  EXPECT_EQ(leaving.Join(), ServiceEnd::kLeft);
  EXPECT_EQ(staying.Join(), ServiceEnd::kRunEnded);
}

// A worker hears nothing from its coordinator: it serves on until kSilence
// has passed, then its service ends, as of a coordinator lost, and its
// caller goes back to discovery.
TEST(WorkerTest, AWorkerWhoseCoordinatorFallsSilentReturnsToDiscovery) {
  cluster::InMemoryNetwork network;
  FakeClock clock;
  const Clock serving_clock = clock.AsClock();
  PassTally tally;
  FakeDevice device("cpu0", tally);
  auto link = network.Connect({});
  ASSERT_TRUE(link.has_value()) << link.error().message();
  // The coordinator's end stays open, and says nothing.
  auto accepted = network.Accept(std::chrono::milliseconds(0));
  if (!accepted.has_value() || !accepted->has_value()) {
    FAIL() << "the worker's connections were not accepted";
  }
  const cluster::Link coordinator = std::move(**accepted);
  std::array<device::Device*, 1> devices = {&device};
  auto served = std::async(std::launch::async, [&] {
    return Serve(*link, devices, "worker", [] { return false; }, serving_clock);
  });
  // Its silence counts from before the join: once the join is in, the
  // clock may move.
  while (true) {
    const auto received =
        coordinator.control->Receive(std::chrono::milliseconds(1));
    ASSERT_TRUE(received.has_value()) << received.error().message();
    if (received->status == cluster::ReceiveStatus::kMessage) {
      break;
    }
  }

  clock.Advance(kSilence - kHeartbeatInterval);
  EXPECT_EQ(served.wait_for(kStepWait), std::future_status::timeout)
      << "the worker gave up before kSilence";
  clock.Advance(2 * kHeartbeatInterval);
  EXPECT_EQ(served.get(), ServiceEnd::kCoordinatorLost);
}

// A product may ask for the most samples per pixel the protocol carries,
// far more passes than a machine could hold a range for each: the worker
// renders it until the coordinator stops it, its device's memory following
// the ranges its film gains, not the passes asked for, and serves on.
TEST(WorkerTest, RendersAProductOfTheMostSamplesPerPixelUntilStopped) {
  cluster::InMemoryNetwork network;
  auto workers = Workers::Start(network, OwnDevices::kNone);
  HandOffDevice device;
  auto link = network.Connect({});
  ASSERT_TRUE(link.has_value()) << link.error().message();
  std::array<device::Device*, 1> served_devices = {&device};
  auto served = std::async(std::launch::async, [&] {
    return Serve(*link, served_devices, "worker", [] { return false; });
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  ASSERT_TRUE(workers->Commit(device::ChangeSet{}).has_value());
  ASSERT_TRUE(HasCommittedOnce([&device] { return device.commits(); }))
      << "the worker joined too late to render";
  const std::array<device::Device*, 1> devices = {workers.get()};

  Product huge;
  huge.frame.samples_per_pixel = 0xFFFFFFFFU;
  device::PassCounter passes(huge.frame.samples_per_pixel);
  std::array<device::HostFilm, 1> films;
  device::BatchLog log;
  {
    // Stops the product once the worker has rendered a few batches.
    // Stops waiting too when the render ends first, so a failed render
    // fails the test rather than hang it.
    const std::jthread stopper([&](const std::stop_token& ended) {
      while (!ended.stop_requested() &&
             device.batches() < kBatchesBeforeLeaving) {
        std::this_thread::sleep_for(kBatchTime);
      }
      passes.Stop();
    });
    const auto rendered = workers->Render(huge.frame, passes, films.at(0), log);
    ASSERT_TRUE(rendered.has_value()) << rendered.error().message();
  }
  const std::optional<device::FilmLayout> layout = device::PlanFilm(huge.frame);
  ASSERT_TRUE(layout.has_value());
  const std::uint64_t merged = device::MergeFilms(films, *layout, huge.vars);
  EXPECT_GT(merged, 0U);
  EXPECT_LT(merged, huge.frame.samples_per_pixel);
  EXPECT_LE(device.room(), 64U);

  // It serves on: the next product renders whole.
  Product next;
  EXPECT_EQ(RenderOn(devices, next), kSamplesPerPixel);

  workers.reset();
  EXPECT_EQ(served.get(), ServiceEnd::kRunEnded);
}

}  // namespace
}  // namespace umbra::remote
