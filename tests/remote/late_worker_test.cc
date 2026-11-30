// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a worker that joins a distributed render in progress (see
// include/umbra/remote/workers.h). A late worker missed the change sets
// before it, so it renders right only if the coordinator hands it the whole
// stage as of the last commit, a snapshot, and every later change set in
// order; and the product stays whole only if the passes it takes come from
// the same counter as everyone else's, so that each is merged exactly once.
// The run goes over the in-memory transport, the coordinator's Workers and
// each worker's Serve as umbra runs them, with devices of the test's own
// whose every pass depends on the camera they hold: a worker that renders
// from a stage other than the coordinator's gives other values.

#include <Imath/ImathMatrix.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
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

// A prime, so that no block divides it.
constexpr std::uint32_t kSamplesPerPixel = 61;
// The image: few pixels, since only the passes matter.
constexpr std::int32_t kWidth = 8;
constexpr std::int32_t kHeight = 4;
// How long the early worker waits for the late one to render a pass before
// it renders on without it, and the test fails.
constexpr std::chrono::seconds kGateWait{20};

// The value pass `pass` gives pixel `pixel` through a camera of
// `focal_length`: different for every pass, so that the merge of a product
// split in other ways rounds differently, and for every focal length, so
// that a device holding another camera than the coordinator's gives other
// values.
float Sample(double focal_length, std::uint32_t pass, std::size_t pixel) {
  return static_cast<float>(focal_length) + (0.37F * static_cast<float>(pass)) +
         (0.011F * static_cast<float>(pixel));
}

// Which device rendered each pass of the product rendering, shared by
// every device of a test.
class Journal {
 public:
  // Forgets the product before: a new one starts.
  void Begin() {
    const std::scoped_lock lock(mutex_);
    renders_.clear();
    by_device_.clear();
  }

  // Records that `device` rendered `pass`.
  void Record(const std::string& device, std::uint32_t pass) {
    {
      const std::scoped_lock lock(mutex_);
      ++renders_[pass];
      ++by_device_[device];
    }
    rendered_.notify_all();
  }

  // Waits up to `wait` until `device` has rendered a pass of the product,
  // and says whether it has.
  bool HasRenderedWithin(const std::string& device, std::chrono::seconds wait) {
    std::unique_lock lock(mutex_);
    return rendered_.wait_for(lock, wait,
                              [&] { return by_device_.contains(device); });
  }

  // The times each pass was rendered, by pass.
  std::map<std::uint32_t, int> renders() const {
    const std::scoped_lock lock(mutex_);
    return renders_;
  }

  // The passes `device` rendered.
  int PassesOf(const std::string& device) const {
    const std::scoped_lock lock(mutex_);
    const auto found = by_device_.find(device);
    return found == by_device_.end() ? 0 : found->second;
  }

 private:
  // Guards the counts.
  mutable std::mutex mutex_;
  // Woken at each pass rendered.
  std::condition_variable rendered_;
  // The times each pass was rendered.
  std::map<std::uint32_t, int> renders_;
  // The passes each device rendered.
  std::map<std::string, int> by_device_;
};

// A device that holds the focal length of each camera committed to it, and
// renders each pixel of pass s as Sample does through the frame's camera,
// one pass per batch. It fails a commit that adds a camera it holds, or
// updates or removes one it does not, and a render through a camera it does
// not hold.
class CameraDevice final : public device::Device {
 public:
  // A device named `name`, recording its passes into `journal`, which
  // outlives it. When `waits_for` names another device, it waits, after its
  // first pass of the first product it renders, until that one has
  // rendered a pass too.
  CameraDevice(std::string name, Journal& journal,
               std::optional<std::string> waits_for = std::nullopt)
      : name_(std::move(name)),
        journal_(&journal),
        waits_for_(std::move(waits_for)) {}

  // See the constructor.
  [[nodiscard]] std::string_view name() const override { return name_; }

  // See the class.

  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& changes) override {
    for (const device::CameraId removed : changes.cameras.removed) {
      if (focal_lengths_.erase(removed) == 0) {
        return Refused("removes", removed);
      }
    }
    for (const device::Camera& updated : changes.cameras.updated) {
      if (!focal_lengths_.contains(updated.id)) {
        return Refused("updates", updated.id);
      }
      focal_lengths_[updated.id] = updated.focal_length;
    }
    for (const device::Camera& added : changes.cameras.added) {
      if (!focal_lengths_.emplace(added.id, added.focal_length).second) {
        return Refused("adds", added.id);
      }
    }
    return {};
  }

  // See the class.
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override {
    const auto camera = focal_lengths_.find(frame.camera);
    if (camera == focal_lengths_.end()) {
      return std::unexpected(Error(
          ErrorCode::kNotFound, std::format("{} holds no camera {}", name_,
                                            std::to_underlying(frame.camera))));
    }
    const std::optional<device::FilmLayout> layout = device::PlanFilm(frame);
    if (!layout.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument, "too many vars for a film"));
    }
    std::vector<float> means(static_cast<std::size_t>(layout->floats));
    std::uint64_t rendered = 0;
    device::PassRanges ranges;
    auto done = passes.ForEachBatch(
        1, batches, [&](device::PassBatch batch) -> std::expected<void, Error> {
          for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
            for (std::size_t pixel = 0; pixel < means.size(); ++pixel) {
              means.at(pixel) = device::UpdateMean(
                  means.at(pixel), Sample(camera->second, pass, pixel),
                  {.before = rendered, .batch = 1});
            }
            ++rendered;
            ranges.Add({.first = pass, .end = pass + 1});
            journal_->Record(name_, pass);
            if (rendered == 1 && waits_for_.has_value()) {
              static_cast<void>(
                  journal_->HasRenderedWithin(*waits_for_, kGateWait));
              waits_for_.reset();
            }
          }
          return {};
        });
    if (!done.has_value()) {
      return done;
    }
    return film.Write(layout->floats, ranges, [&](std::span<float> into) {
      std::ranges::copy(means, into.begin());
      return std::expected<void, Error>();
    });
  }

 private:
  // The failure of a commit that `does` `camera` wrongly.
  [[nodiscard]] std::expected<void, Error> Refused(
      std::string_view does, device::CameraId camera) const {
    return std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("{}: the change set {} camera {}", name_, does,
                          std::to_underlying(camera))));
  }

  // See the constructor; waits_for_ is reset once waited for.
  std::string name_;
  Journal* journal_;
  std::optional<std::string> waits_for_;
  // The focal length of each camera held, by id.
  std::map<device::CameraId, double> focal_lengths_;
};

// A worker process of the test: its device, and a thread that connects to
// the coordinator of `network` and serves it until the run ends.
class Worker {
 public:
  // Connects at once, with a device named `name` that records into
  // `journal` and waits, as CameraDevice does, for `waits_for`.
  Worker(cluster::InMemoryNetwork& network, std::string name, Journal& journal,
         std::optional<std::string> waits_for = std::nullopt)
      : device_(std::move(name), journal, std::move(waits_for)) {
    thread_ = std::jthread([this, &network] {
      auto link = network.Connect(cluster::Endpoint{});
      if (!link.has_value()) {
        return;
      }
      const std::array<device::Device*, 1> devices = {&device_};
      static_cast<void>(Serve(*link, devices, device_.name(),
                              [this] { return stop_.load(); }));
    });
  }
  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;
  Worker(Worker&&) = delete;
  Worker& operator=(Worker&&) = delete;
  // Stops serving, if the run has not ended it.
  ~Worker() {
    stop_ = true;
    thread_.join();
  }

 private:
  // Its one device.
  CameraDevice device_;
  // Set to stop serving.
  std::atomic<bool> stop_{false};
  // Connects and serves.
  std::jthread thread_;
};

// The cameras of the test's commits, and the change sets that commit them.
class Stage {
 public:
  // Commit 1: cameras 0, of focal length 0.05, and 1.
  device::ChangeSet First() {
    added_ = {Camera(kCam0, 0.05), Camera(kCam1, 0.024)};
    updated_.clear();
    removed_.clear();
    return Changes();
  }
  // Commit 2: camera 0 at 0.035, camera 1 removed.
  device::ChangeSet Second() {
    added_.clear();
    updated_ = {Camera(kCam0, 0.035)};
    removed_ = {kCam1};
    return Changes();
  }
  // Commit 3: camera 0 at 0.085, camera 1 added again, at 0.1.
  device::ChangeSet Third() {
    added_ = {Camera(kCam1, 0.1)};
    updated_ = {Camera(kCam0, 0.085)};
    removed_.clear();
    return Changes();
  }

 private:
  // The two cameras' ids.
  static constexpr device::CameraId kCam0{0};
  static constexpr device::CameraId kCam1{1};

  // The change set of added_, updated_ and removed_.
  [[nodiscard]] device::ChangeSet Changes() const {
    device::ChangeSet changes;
    changes.ids.cameras = 2;
    changes.cameras.added = added_;
    changes.cameras.updated = updated_;
    changes.cameras.removed = removed_;
    return changes;
  }

  // A camera of id `camera_id` and `focal_length`, placed at the origin.
  [[nodiscard]] device::Camera Camera(device::CameraId camera_id,
                                      double focal_length) const {
    device::Camera camera;
    camera.id = camera_id;
    camera.path = camera_id == kCam0 ? "/cam0" : "/cam1";
    camera.camera_to_world = placement_;
    camera.focal_length = focal_length;
    return camera;
  }

  // The cameras' one motion sample.
  std::array<Imath::M44d, 1> placement_{};
  // The cameras the next change set adds, updates and removes.
  std::vector<device::Camera> added_;
  std::vector<device::Camera> updated_;
  std::vector<device::CameraId> removed_;
};

// The film of one product, as the coordinator's Workers merged it.
struct Merged {
  // Its pixels' means, one channel each.
  std::vector<float> means;
  // The passes they average.
  std::uint64_t passes = 0;
};

// The coordinator of a test: Workers over an in-memory network, with no
// device of its own, so that its first commit waits for a worker.
class Coordinator {
 public:
  Coordinator() : workers_(Workers::Start(network_, OwnDevices::kNone)) {}

  // Where its workers connect.
  [[nodiscard]] cluster::InMemoryNetwork& network() { return network_; }

  // Commits `changes` to the workers.
  void Commit(const device::ChangeSet& changes) {
    const auto committed = workers_->Commit(changes);
    ASSERT_TRUE(committed.has_value()) << committed.error().message();
  }

  // Renders a product through camera 0, and gives the merged film.
  std::expected<Merged, Error> Render() {
    std::vector<float> pixels(static_cast<std::size_t>(kWidth * kHeight));
    const std::array<device::FilmVar, 1> vars = {
        device::FilmVar{
            .source = device::VarSource::kColor,
            .pixels = pixels,
            .channels = 1,
        },
    };
    device::FrameParameters frame;
    frame.camera = device::CameraId{0};
    frame.image.resolution = {kWidth, kHeight};
    frame.image.window = {
        .x_min = 0,
        .y_min = 0,
        .x_end = kWidth,
        .y_end = kHeight,
    };
    frame.samples_per_pixel = kSamplesPerPixel;
    frame.vars = vars;
    device::PassCounter passes(kSamplesPerPixel);
    device::HostFilm film;
    device::BatchLog batches;
    if (auto rendered = workers_->Render(frame, passes, film, batches);
        !rendered.has_value()) {
      return std::unexpected(rendered.error());
    }
    Merged merged;
    film.Read([&](const device::FilmView& view) {
      merged.means.assign(view.means.begin(), view.means.end());
      merged.passes = view.passes;
    });
    return merged;
  }

  // Ends the run: the workers' services return.
  void End() { workers_.reset(); }

 private:
  // See network().
  cluster::InMemoryNetwork network_;
  // Its one device; null once the run has ended.
  std::unique_ptr<Workers> workers_;
};

// Expects `actual` to be `expected` up to the rounding of the merge.
void ExpectSameImage(const Merged& actual, const Merged& expected) {
  ASSERT_EQ(actual.passes, expected.passes);
  ASSERT_EQ(actual.means.size(), expected.means.size());
  for (std::size_t pixel = 0; pixel < actual.means.size(); ++pixel) {
    EXPECT_NEAR(actual.means.at(pixel), expected.means.at(pixel),
                1e-5F * std::abs(expected.means.at(pixel)))
        << "pixel " << pixel;
  }
}

// Expects every pass of the product the journal recorded to have been
// rendered exactly once.
void ExpectEveryPassOnce(const Journal& journal) {
  const std::map<std::uint32_t, int> renders = journal.renders();
  EXPECT_EQ(renders.size(), kSamplesPerPixel);
  for (const auto& [pass, times] : renders) {
    EXPECT_EQ(times, 1) << "pass " << pass;
  }
}

// The two products of a run with one worker from its start, between three
// commits: the images the late worker must not change.
std::vector<Merged> RenderWithOneWorker() {
  Journal journal;
  Coordinator coordinator;
  const Worker early(coordinator.network(), "early", journal);
  Stage stage;
  std::vector<Merged> products;
  coordinator.Commit(stage.First());
  coordinator.Commit(stage.Second());
  journal.Begin();
  products.push_back(coordinator.Render().value());
  coordinator.Commit(stage.Third());
  journal.Begin();
  products.push_back(coordinator.Render().value());
  coordinator.End();
  return products;
}

TEST(LateWorkerTest, JoinsAProductInProgressFromASnapshotOfTheStage) {
  const std::vector<Merged> reference = RenderWithOneWorker();

  Journal journal;
  Coordinator coordinator;
  // The early worker waits, after its first pass, for the late one to
  // render a pass too: the late one joins the first product while it
  // renders, from a snapshot of the stage of the second commit.
  const Worker early(coordinator.network(), "early", journal, "late");
  Stage stage;
  coordinator.Commit(stage.First());
  coordinator.Commit(stage.Second());

  journal.Begin();
  std::expected<Merged, Error> first =
      std::unexpected(Error(ErrorCode::kInternal, "not rendered"));
  std::optional<Worker> late;
  {
    const std::jthread rendering([&] { first = coordinator.Render(); });
    ASSERT_TRUE(journal.HasRenderedWithin("early", kGateWait));
    late.emplace(coordinator.network(), "late", journal);
  }
  ASSERT_TRUE(first.has_value()) << first.error().message();
  EXPECT_GT(journal.PassesOf("late"), 0);
  ExpectEveryPassOnce(journal);
  ExpectSameImage(*first, reference.at(0));

  // The change set after the snapshot reaches the late worker too, which
  // commits it, as it renders: the commit waits for its answer, and its
  // device refuses a change set that does not follow what it holds.
  coordinator.Commit(stage.Third());
  journal.Begin();
  const std::expected<Merged, Error> second = coordinator.Render();
  ASSERT_TRUE(second.has_value()) << second.error().message();
  ExpectEveryPassOnce(journal);
  ExpectSameImage(*second, reference.at(1));
  coordinator.End();
}

}  // namespace
}  // namespace umbra::remote
