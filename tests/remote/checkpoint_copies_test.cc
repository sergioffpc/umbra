// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a periodic checkpoint of a distributed render (see
// include/umbra/remote/workers.h and
// docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md), over the transport
// in memory, with no network. A checkpoint raises a copy request of every
// product rendering, and Workers answers it as any device does: it asks
// each worker on the product for its film so far, which the worker sends
// between two batches, with the ranges of passes it holds, and writes the
// merge of those films into its own. The checkpoint is right when that
// film holds exactly the passes the workers' films held as they answered,
// each once: a pass held twice would weigh its samples twice in the
// resumed image, and a run resumed from it renders the passes no film
// holds, so a pass claimed but never rendered would be missing from it.
//
// The coordinator renders on no device of its own (--devices=none), the
// case where a checkpoint without the workers' films holds nothing of the
// products rendering. Each worker's device renders its first batch, then
// waits, before its second, until its worker has been asked for its film,
// so that the copy that answers holds its first two batches, known to the
// test; it then waits before its third until the test has read the copy,
// so that the product is still rendering when it does.
//
// A worker whose device holds its batch and never copies, as one waiting
// for a block does, answers with the film its device last copied; a
// worker lost between the request and its answer is left out of the copy,
// and the passes it held go to the others, each merged once at the
// product's end.

#include <gtest/gtest.h>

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
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/worker.h"
#include "umbra/remote/workers.h"

namespace umbra::remote {
namespace {

using core::Error;

// The pixels of the product's data window, one row.
constexpr std::int32_t kPixels = 4;
// The passes of the product: many batches of every device.
constexpr std::uint32_t kSamplesPerPixel = 3001;
// The passes each device takes per batch, at most.
constexpr std::uint32_t kBatchSize = 4;
// How long a device takes over a batch.
constexpr std::chrono::milliseconds kBatchTime{1};
// How long the test waits for what should come within a few hundred
// milliseconds, or a few seconds, before it fails.
constexpr std::chrono::seconds kWait{20};

// The value sample `pass` of `pixel` draws: a known function of both, so
// that the mean a film holds says which passes it holds.
double SampleOf(std::uint32_t pass, std::int32_t pixel) {
  return static_cast<double>(((pass * 7U) + static_cast<std::uint32_t>(pixel)) %
                             101U);
}

// The mean of SampleOf over the passes of `ranges`, at `pixel`: what a film
// of exactly those passes holds, computed apart from any device.
double MeanOver(const device::PassRanges& ranges, std::int32_t pixel) {
  double sum = 0.0;
  for (const device::PassBatch& range : ranges.ranges()) {
    for (std::uint32_t pass = range.first; pass < range.end; ++pass) {
      sum += SampleOf(pass, pixel);
    }
  }
  return sum / static_cast<double>(ranges.passes());
}

// Every pass of the product.
device::PassRanges AllPasses() {
  return {{.first = 0, .end = kSamplesPerPixel}};
}

// A gate that threads wait at until it opens, once, for good.
class Gate {
 public:
  // Opens it, and lets every waiting thread through.
  void Open() {
    {
      const std::scoped_lock lock(mutex_);
      state_ = State::kOpen;
    }
    opened_.notify_all();
  }

  // Waits until it is open, or kWait has passed.
  void Wait() {
    std::unique_lock lock(mutex_);
    opened_.wait_for(lock, kWait, [this] { return state_ == State::kOpen; });
  }

 private:
  // Whether threads wait at it or pass, for good.
  enum class State : std::uint8_t { kClosed, kOpen };

  // Guards state_.
  std::mutex mutex_;
  // Signalled as it opens.
  std::condition_variable opened_;
  // See State.
  State state_ = State::kClosed;
};

// What a device does once it has rendered its first batch.
enum class Hold : std::uint8_t {
  // Nothing: it renders on.
  kNone,
  // Waits until its worker is asked for its film, renders its second batch,
  // whose copy answers, then waits for the test before its third.
  kAnswers,
  // Waits until its worker is asked for its film, then holds its second
  // batch, unrendered, until the test lets it go, as a device waiting for a
  // block does: it copies nothing while it holds it.
  kStuck,
};

// A device that renders SampleOf into a film of running means and hands it
// to the host through a device::FilmHandOff, as every device of a machine
// does, so that it copies its film between two batches when asked. It
// records the passes it renders, and those of its first two batches.
class CopyingDevice final : public device::Device {
 public:
  // A device called `name` that holds as `hold` says, until `release`,
  // which outlives it, opens.
  CopyingDevice(std::string name, Hold hold,
                Gate& release UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : name_(std::move(name)), hold_(hold), release_(&release) {}

  [[nodiscard]] std::string_view name() const UMBRA_LIFETIMEBOUND override {
    return name_;
  }

  // Commits nothing: the device renders no scene. Counts the commits.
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
    int count = 0;
    auto result = passes.ForEachBatch(
        kBatchSize, batches,
        [&](device::PassBatch batch) -> std::expected<void, Error> {
          ++count;
          BeforeBatch(frame, count);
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
          Record(batch, count);
          std::this_thread::sleep_for(kBatchTime);
          return handed;
        });
    if (!result.has_value()) {
      return result;
    }
    return hand_off.AtTheEnd(layout->floats, copy);
  }

  // Whether it has rendered its first batch and waits for its worker to be
  // asked for its film.
  [[nodiscard]] bool IsWaitingForTheRequest() const { return waiting_.load(); }
  // Waits until its worker has been asked for its film, or kWait has
  // passed; gives whether it was.
  [[nodiscard]] bool AwaitAsked() const {
    const auto deadline = std::chrono::steady_clock::now() + kWait;
    while (!asked_.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return asked_.load();
  }
  // The passes of its first two batches: those of the copy that answers.
  [[nodiscard]] device::PassRanges copied() const {
    const std::scoped_lock lock(mutex_);
    return copied_;
  }
  // The passes it rendered.
  [[nodiscard]] device::PassRanges rendered() const {
    const std::scoped_lock lock(mutex_);
    return rendered_;
  }
  // The commits it ran.
  [[nodiscard]] int commits() const { return commits_.load(); }

 private:
  // Holds before batch `count` of `frame`, as hold_ says.
  void BeforeBatch(const device::FrameParameters& frame, int count) {
    if (hold_ == Hold::kNone || count < 2) {
      return;
    }
    if (count == 2) {
      waiting_.store(true);
      AwaitRequest(frame);
      asked_.store(true);
      if (hold_ == Hold::kAnswers) {
        return;
      }
    }
    release_->Wait();
  }

  // Waits until `frame`'s copy request, its worker's, has been raised, or
  // kWait has passed.
  static void AwaitRequest(const device::FrameParameters& frame) {
    const auto deadline = std::chrono::steady_clock::now() + kWait;
    while ((frame.copies == nullptr || frame.copies->generation() == 0) &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  // Records `batch`, its `count`th, as rendered.
  void Record(device::PassBatch batch, int count) {
    const std::scoped_lock lock(mutex_);
    rendered_.Add(batch);
    if (count <= 2) {
      copied_.Add(batch);
    }
  }

  // See name().
  std::string name_;
  // See Hold.
  Hold hold_;
  // Opened by the test, to let it go on; never null.
  Gate* release_;
  // See IsWaitingForTheRequest().
  std::atomic<bool> waiting_{false};
  // See AwaitAsked().
  std::atomic<bool> asked_{false};
  // Guards copied_ and rendered_.
  mutable std::mutex mutex_;
  // See copied() and rendered().
  device::PassRanges copied_;
  device::PassRanges rendered_;
  // See commits().
  std::atomic<int> commits_{0};
};

// One worker of the test, serving the coordinator of `network` on one
// device, from a thread of its own, until the run ends or its coordinator
// is lost.
class TestWorker {
 public:
  // A worker called `host`, rendering on `device`, which outlives it, its
  // heartbeats and silence timed by `clock`.
  TestWorker(cluster::InMemoryNetwork& network, std::string host,
             CopyingDevice& device UMBRA_LIFETIME_CAPTURE_BY_THIS,
             Clock clock = SteadyClock())
      : host_(std::move(host)), clock_(std::move(clock)), device_(&device) {
    auto link = network.Connect({});
    if (!link.has_value()) {
      ADD_FAILURE() << link.error().message();
      return;
    }
    link_ = std::move(*link);
    thread_ = std::jthread([this] {
      std::array<device::Device*, 1> devices = {device_};
      end_ = Serve(link_, devices, host_, [] { return false; }, clock_);
    });
  }

  // Closes its connections, as a machine that crashes does.
  void Cut() {
    link_.control->Close();
    link_.data->Close();
  }

  // Waits until its service has ended, and gives how.
  ServiceEnd Join() {
    if (thread_.joinable()) {
      thread_.join();
    }
    return end_;
  }

 private:
  // Its machine's name.
  std::string host_;
  // What its heartbeats and its coordinator's silence are timed by.
  Clock clock_;
  // Its one device; never null.
  CopyingDevice* device_;
  // Its connections to the coordinator.
  cluster::Link link_;
  // How its service ended, once thread_ has.
  ServiceEnd end_ = ServiceEnd::kRunEnded;
  // Serves the coordinator.
  std::jthread thread_;
};

// A render product of kPixels × 1 pixels and one var of color, as the
// render pass prepares it: its frame asks for copies through `copies`,
// `held`'s passes, a checkpoint's, are rendered already, and its films are
// Workers', then the checkpoint's.
struct Product {
  // The render buffer of its var: one value per pixel.
  std::vector<float> pixels = std::vector<float>(kPixels, 0.0F);
  // Its var.
  std::array<device::FilmVar, 1> vars{};
  // What a checkpoint asks Workers for a copy of its film with.
  device::CopyRequest copies;
  // Its frame parameters.
  device::FrameParameters frame;
  // Its counter.
  device::PassCounter passes;
  // Workers' film, then the checkpoint's, which holds no pass when the
  // product starts afresh.
  std::array<device::HostFilm, 2> films;

  // A product whose passes `held` are rendered already.
  explicit Product(const device::PassRanges& held = {})
      : passes(kSamplesPerPixel, held, nullptr) {
    vars.at(0) = {
        .source = device::VarSource::kColor,
        .pixels = pixels,
        .channels = 1,
    };
    frame.image.resolution = {kPixels, 1};
    frame.image.window = {.x_min = 0, .y_min = 0, .x_end = kPixels, .y_end = 1};
    frame.samples_per_pixel = kSamplesPerPixel;
    frame.vars = vars;
    frame.copies = &copies;
  }

  // Its film's layout: one plane of one float per pixel.
  [[nodiscard]] device::FilmLayout layout() const {
    return device::PlanFilm(frame).value_or(device::FilmLayout());
  }
};

// A film as a checkpoint holds it: its means and the passes they average.
struct HeldFilm {
  // One mean per pixel.
  std::vector<float> means;
  // Its passes.
  device::PassRanges ranges;
};

// What `film` holds now.
HeldFilm Read(const device::HostFilm& film) {
  HeldFilm held;
  film.Read([&held](const device::FilmView& view) {
    held.means.assign(view.means.begin(), view.means.end());
    if (view.ranges != nullptr) {
      held.ranges = *view.ranges;
    }
  });
  return held;
}

// Renders `product` on `workers`, as the render pass does with Workers as
// its one device, from a thread of its own, while it lives.
class Render {
 public:
  // Starts the render; `workers` and `product` outlive it.
  Render(Workers& workers UMBRA_LIFETIME_CAPTURE_BY_THIS,
         Product& product UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : thread_([&workers, &product, this] {
          core::ConfigureThread();
          device::BatchLog log;
          result_ = workers.Render(product.frame, product.passes,
                                   product.films.at(0), log);
        }) {}

  // Waits until it has returned, and gives what it returned.
  std::expected<void, Error> Join() {
    if (thread_.joinable()) {
      thread_.join();
    }
    return result_;
  }

 private:
  // What Render returned, once thread_ has.
  std::expected<void, Error> result_;
  // Calls Workers::Render, and keeps what it returns in result_.
  std::jthread thread_;
};

// Waits until a worker's join has reached `workers`, then commits the run's
// first frame, and waits until each of `devices` has committed it.
::testing::AssertionResult CommitOnceJoined(
    Workers& workers, std::span<const CopyingDevice* const> devices) {
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  if (!workers.Commit(device::ChangeSet{}).has_value()) {
    return ::testing::AssertionFailure() << "the first commit failed";
  }
  const auto deadline = std::chrono::steady_clock::now() + kWait;
  for (const CopyingDevice* device : devices) {
    while (device->commits() == 0 &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (device->commits() != 1) {
      return ::testing::AssertionFailure()
             << device->name() << " joined too late to render";
    }
  }
  return ::testing::AssertionSuccess();
}

// Waits until each of `devices` has rendered its first batch and waits for
// its worker to be asked for its film.
::testing::AssertionResult AwaitFirstBatches(
    std::span<const CopyingDevice* const> devices) {
  const auto deadline = std::chrono::steady_clock::now() + kWait;
  for (const CopyingDevice* device : devices) {
    while (!device->IsWaitingForTheRequest() &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!device->IsWaitingForTheRequest()) {
      return ::testing::AssertionFailure()
             << device->name() << " rendered no batch of the product";
    }
  }
  return ::testing::AssertionSuccess();
}

// Waits until `film`, Workers', answers copy request `request`.
::testing::AssertionResult AwaitCopy(const device::HostFilm& film,
                                     std::uint64_t request) {
  const auto deadline = std::chrono::steady_clock::now() + kWait;
  while (film.request() < request &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (film.request() < request) {
    return ::testing::AssertionFailure()
           << "Workers answered no checkpoint's copy request";
  }
  return ::testing::AssertionSuccess();
}

// Raises a checkpoint's copy request of `product`, and waits until Workers'
// film answers it.
::testing::AssertionResult CopyForACheckpoint(Product& product) {
  return AwaitCopy(product.films.at(0),
                   product.copies.Raise(device::CopyAsker::kCheckpoint));
}

// Checks that `film` holds exactly the passes of `expected`, and their
// mean, up to the rounding of float32 merges.
void ExpectFilmOf(const HeldFilm& film, const device::PassRanges& expected) {
  EXPECT_EQ(film.ranges, expected);
  ASSERT_EQ(film.means.size(), static_cast<std::size_t>(kPixels));
  for (std::int32_t pixel = 0; pixel < kPixels; ++pixel) {
    const double mean = MeanOver(expected, pixel);
    EXPECT_NEAR(film.means.at(static_cast<std::size_t>(pixel)), mean,
                (mean * 1e-5) + 1e-5)
        << "pixel " << pixel;
  }
}

// Merges `product`'s films into its render buffer, as the render pass does
// once every device has returned, and checks that every pass reached the
// merge exactly once and the buffer holds the mean of every sample.
void ExpectEveryPassMergedOnce(Product& product) {
  device::PassRanges merged;
  const std::uint64_t passes = device::MergeFilms(
      product.films, product.layout(), product.vars, &merged);
  EXPECT_EQ(passes, kSamplesPerPixel);
  EXPECT_EQ(merged, AllPasses());
  for (std::int32_t pixel = 0; pixel < kPixels; ++pixel) {
    const double mean = MeanOver(AllPasses(), pixel);
    EXPECT_NEAR(product.pixels.at(static_cast<std::size_t>(pixel)), mean,
                mean * 1e-5)
        << "pixel " << pixel;
  }
}

// The union of the passes of `first` and `second`, which share none.
device::PassRanges Union(const device::PassRanges& first,
                         const device::PassRanges& second) {
  device::PassRanges both = first;
  both.Add(second);
  EXPECT_EQ(both.passes(), first.passes() + second.passes())
      << "two films hold the same pass";
  return both;
}

// Renders a product on two workers, for a coordinator with no device of its
// own, and takes a checkpoint's copy of it while both render; gives the
// copy, and checks it holds the passes both workers' copies held, each
// once. The product then renders to its end, every pass merged once.
HeldFilm CopyWhileTwoWorkersRender() {
  cluster::InMemoryNetwork network;
  Gate release;
  CopyingDevice first_device("first-cpu0", Hold::kAnswers, release);
  CopyingDevice second_device("second-cpu0", Hold::kAnswers, release);
  auto workers = Workers::Start(network, OwnDevices::kNone);
  TestWorker first(network, "first", first_device);
  TestWorker second(network, "second", second_device);
  const std::array<const CopyingDevice*, 2> devices = {&first_device,
                                                       &second_device};
  EXPECT_TRUE(CommitOnceJoined(*workers, devices));
  Product product;
  Render render(*workers, product);
  EXPECT_TRUE(AwaitFirstBatches(devices));

  const ::testing::AssertionResult copied = CopyForACheckpoint(product);
  HeldFilm copy = Read(product.films.at(0));
  release.Open();

  EXPECT_TRUE(copied);
  ExpectFilmOf(copy, Union(first_device.copied(), second_device.copied()));
  const auto rendered = render.Join();
  EXPECT_TRUE(rendered.has_value())
      << (rendered.has_value() ? "" : rendered.error().message());
  ExpectEveryPassMergedOnce(product);
  workers.reset();
  EXPECT_EQ(first.Join(), ServiceEnd::kRunEnded);
  EXPECT_EQ(second.Join(), ServiceEnd::kRunEnded);
  return copy;
}

// A checkpoint while two workers render a product holds the passes each
// had rendered as it answered, with their ranges, each once: what a crash
// of the coordinator would otherwise lose of the product.
TEST(CheckpointCopiesTest, HoldsThePassesEveryWorkerRenderedEachOnce) {
  const HeldFilm copy = CopyWhileTwoWorkersRender();
  EXPECT_GT(copy.ranges.passes(), 0U);
}

// A run resumed from such a checkpoint renders only the passes its film
// does not hold, each once, and the merge of the two holds every pass of
// the product once: the image of a run that never stopped.
TEST(CheckpointCopiesTest, AResumedRunMergesEveryPassOnce) {
  const HeldFilm copy = CopyWhileTwoWorkersRender();
  ASSERT_GT(copy.ranges.passes(), 0U);

  cluster::InMemoryNetwork network;
  Gate release;
  CopyingDevice first_device("first-cpu0", Hold::kNone, release);
  CopyingDevice second_device("second-cpu0", Hold::kNone, release);
  auto workers = Workers::Start(network, OwnDevices::kNone);
  TestWorker first(network, "first", first_device);
  TestWorker second(network, "second", second_device);
  const std::array<const CopyingDevice*, 2> devices = {&first_device,
                                                       &second_device};
  ASSERT_TRUE(CommitOnceJoined(*workers, devices));
  // The checkpoint's film, as the render pass seeds a resumed product.
  Product product(copy.ranges);
  ASSERT_TRUE(product.films.at(1)
                  .Write(kPixels, copy.ranges,
                         [&copy](std::span<float> into) {
                           std::ranges::copy(copy.means, into.begin());
                           return std::expected<void, Error>();
                         })
                  .has_value());

  const auto rendered = Render(*workers, product).Join();

  ASSERT_TRUE(rendered.has_value()) << rendered.error().message();
  device::PassRanges resumed =
      Union(first_device.rendered(), second_device.rendered());
  EXPECT_EQ(Union(resumed, copy.ranges), AllPasses());
  ExpectEveryPassMergedOnce(product);
  workers.reset();
  EXPECT_EQ(first.Join(), ServiceEnd::kRunEnded);
  EXPECT_EQ(second.Join(), ServiceEnd::kRunEnded);
}

// A worker whose device does not copy, holding a batch as one waiting for
// a block in a product's tail does, answers within kCopyWait with its last
// copy, here none: it is not held failed, the copy holds the other's
// passes, and every pass is merged once at the product's end.
TEST(CheckpointCopiesTest, AWorkerWhoseDeviceDoesNotCopyAnswersWithoutIt) {
  cluster::InMemoryNetwork network;
  Gate release;
  CopyingDevice answering_device("answering-cpu0", Hold::kAnswers, release);
  CopyingDevice stuck_device("stuck-cpu0", Hold::kStuck, release);
  auto workers = Workers::Start(network, OwnDevices::kNone);
  TestWorker answering(network, "answering", answering_device);
  TestWorker stuck(network, "stuck", stuck_device);
  const std::array<const CopyingDevice*, 2> devices = {&answering_device,
                                                       &stuck_device};
  ASSERT_TRUE(CommitOnceJoined(*workers, devices));
  Product product;
  Render render(*workers, product);
  EXPECT_TRUE(AwaitFirstBatches(devices));

  const ::testing::AssertionResult copied = CopyForACheckpoint(product);
  const HeldFilm copy = Read(product.films.at(0));
  release.Open();

  EXPECT_TRUE(copied);
  ExpectFilmOf(copy, answering_device.copied());
  const auto rendered = render.Join();
  EXPECT_TRUE(rendered.has_value())
      << (rendered.has_value() ? "" : rendered.error().message());
  ExpectEveryPassMergedOnce(product);
  workers.reset();
  EXPECT_EQ(answering.Join(), ServiceEnd::kRunEnded);
  EXPECT_EQ(stuck.Join(), ServiceEnd::kRunEnded);
}

// A worker lost between the request and its answer, its connections cut
// once it has been asked: the copy is written without it, holding the
// other's passes, its passes go to the other as any loss's, and every pass
// is merged once at the product's end.
TEST(CheckpointCopiesTest, AWorkerLostBeforeItAnswersIsLeftOut) {
  cluster::InMemoryNetwork network;
  Gate release;
  CopyingDevice answering_device("answering-cpu0", Hold::kAnswers, release);
  CopyingDevice lost_device("lost-cpu0", Hold::kStuck, release);
  auto workers = Workers::Start(network, OwnDevices::kNone);
  TestWorker answering(network, "answering", answering_device);
  TestWorker lost(network, "lost", lost_device);
  const std::array<const CopyingDevice*, 2> devices = {&answering_device,
                                                       &lost_device};
  ASSERT_TRUE(CommitOnceJoined(*workers, devices));
  Product product;
  Render render(*workers, product);
  EXPECT_TRUE(AwaitFirstBatches(devices));

  const std::uint64_t request =
      product.copies.Raise(device::CopyAsker::kCheckpoint);
  // Its device sees the worker's own request once the coordinator's has
  // reached it, kCopyWait before the worker answers.
  EXPECT_TRUE(lost_device.AwaitAsked());
  lost.Cut();
  const ::testing::AssertionResult copied =
      AwaitCopy(product.films.at(0), request);
  const HeldFilm copy = Read(product.films.at(0));
  release.Open();

  EXPECT_TRUE(copied);
  ExpectFilmOf(copy, answering_device.copied());
  const auto rendered = render.Join();
  EXPECT_TRUE(rendered.has_value())
      << (rendered.has_value() ? "" : rendered.error().message());
  ExpectEveryPassMergedOnce(product);
  workers.reset();
  EXPECT_EQ(answering.Join(), ServiceEnd::kRunEnded);
  EXPECT_EQ(lost.Join(), ServiceEnd::kCoordinatorLost);
}

}  // namespace
}  // namespace umbra::remote
