// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the frames in progress begin, commit, render and end.
// src/render/frontend/session/frames_in_progress.h says what a frame owns, and
// who frees the host copies.
//
// Two kinds of thread work here. The calling thread begins, hands over,
// finishes and ends the frames. Each device's thread commits a frame, and tells
// it that a product starts.
//
// 1. Begin first settles the frame begun last:
//    a. It refuses to go on when that frame is still held.
//    b. It waits until every device has committed that frame, through the frame
//       pipeline that has it. A frame that no pipeline has needs no wait.
//    c. It frees the host copies, unless the last device to commit has done so.
//    Then it appends the new frame, unless kFramesInProgress frames are in
//    progress.
// 2. A CommitTally counts the devices as they commit, and holds the commit's
//    phase and figures:
//    a. Each device adds itself on its own thread, with its figures.
//    b. The last device ends the phase. The phase ends as if every device had
//       begun its commit the moment the change set was built: at that moment,
//       plus the slowest device's commit. The frame may in fact have been held
//       for a while, as the frame before rendered. That wait is no work, so the
//       phase leaves it out.
//    c. The last device also reads the process's RSS, the memory that the
//       process has in RAM (include/umbra/contract/metric/peak_rss.h). It does
//       so while the host copies are still held, so the RSS counts them. Then
//       it frees them.
//    d. The frame frees them under a lock and remembers it. So the last device
//       and Begin, on two threads, never both free them.
// 3. Two kinds of device sit a frame out, and count as committed:
//    a. A device whose commit fails with kResourceExhausted ran out of memory.
//       The frames retire it, under a lock of their own. Every later frame
//       counts it as sitting out, without calling its Commit. So the device
//       gets no change set, and no pass, for the rest of the run.
//    b. A GPU may fail as it renders. The frame pipeline then keeps it from
//       every later frame, and calls SitsOut in place of Commit.
// 4. The frame pipeline tells the frame as each product starts, becomes the
//    oldest, and is finished. The frame tells the product's render pass, and
//    keeps how the product ended.
// 5. FinishNext marks the oldest frame not finished. End takes the oldest
//    frame out of the list, under the lock, if it is finished. It then destroys
//    the frame. Frame N may end after the sync of N+1, which has filled the
//    host copies again. So N must not free them then, and it does not: it has
//    done so before, at the latest as N+1 began.

#include "frames_in_progress.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "device_lines.h"
#include "learning_render.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/peak_rss.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/frame_render.h"
#include "umbra/render/frontend/delegate/render_settings.h"

namespace umbra::render::frontend::session {

// Counts the devices that have committed one frame, each on its own thread. It
// holds the commit's phase and the figures it keeps. The last device to commit
// ends the phase, on its own thread. The phase's time is the time that the
// build of the change set took, plus the slowest device's commit. For a build
// of 10 ms and commits of 30 ms and 50 ms, it is 60 ms. The class is
// thread-safe.
class CommitTally {
 public:
  // Whether a device's commit was the last the frame waits for.
  enum class Count : std::uint8_t {
    // Another device has yet to commit, or the commit was not counted.
    kOthersLeft,
    // Every device has committed, so the commit was the last.
    kLast,
  };

  // The commit on `devices` of the change set built at `built`. The devices
  // outlive the tally. `phase`, if any, times the commit and counts the
  // devices.
  CommitTally(
      std::span<device::pipeline::Device* const> devices UMBRA_LIFETIMEBOUND,
      std::unique_ptr<base::diagnostic::ProgressPhase> UMBRA_NULLABLE phase,
      std::chrono::steady_clock::time_point built)
      : devices_(devices),
        built_(built),
        phase_(std::move(phase)),
        left_(devices.size()),
        by_device_(devices.size()) {}

  // Records that `device` has committed the frame in `time`, or sat it out,
  // as `fit` says. It runs on the device's thread. It counts the device into
  // the phase and keeps its figures. The last device ends the phase, keeps
  // the commit's statistics, and logs each device's line.
  [[nodiscard]] Count Add(
      const device::pipeline::Device& device,
      std::chrono::steady_clock::duration time,
      contract::metric::CommitFit fit = contract::metric::CommitFit::kFits)
      UMBRA_EXCLUDES(mutex_);

  // The commit's statistics, once every device has committed. They are empty
  // otherwise, as when a commit failed. Take moves them out, and leaves them
  // empty. Read copies them.
  [[nodiscard]] contract::metric::CommitStatistics Take()
      UMBRA_EXCLUDES(mutex_);
  [[nodiscard]] contract::metric::CommitStatistics Read()
      UMBRA_EXCLUDES(mutex_);

 private:
  // Ends the phase, once every device has committed.
  void End() UMBRA_REQUIRES(mutex_);

  // The devices, and the time at which the change set was built. See the
  // constructor.
  std::span<device::pipeline::Device* const> devices_;
  std::chrono::steady_clock::time_point built_;
  // Guards everything below. The tally counts on its progress phase, ends it
  // and logs under it. So it comes before the locks of the progress sink
  // (include/umbra/base/diagnostic/progress.h) and of the log sink
  // (include/umbra/base/diagnostic/log.h).
  std::mutex mutex_;
  std::unique_ptr<base::diagnostic::ProgressPhase> UMBRA_NULLABLE phase_
      UMBRA_GUARDED_BY(mutex_);
  // The devices that have not committed yet.
  std::size_t left_ UMBRA_GUARDED_BY(mutex_);
  // The slowest commit so far.
  std::chrono::steady_clock::duration slowest_ UMBRA_GUARDED_BY(mutex_){};
  // The figures of each device, in the devices' order, as they commit.
  std::vector<std::optional<contract::metric::DeviceCommitStatistics>>
      by_device_ UMBRA_GUARDED_BY(mutex_);
  // The commit's statistics, once every device has committed.
  contract::metric::CommitStatistics statistics_ UMBRA_GUARDED_BY(mutex_);
};

namespace {

// The position of `device` among `devices`. It is the count of `devices`
// when `device` is not one of them.
std::size_t IndexOf(std::span<device::pipeline::Device* const> devices,
                    const device::pipeline::Device& device) {
  return static_cast<std::size_t>(std::ranges::distance(
      devices.begin(), std::ranges::find(devices, &device)));
}

// Whether `committed` failed as the device ran out of memory.
bool IsOutOfMemory(const std::expected<void, base::core::Error>& committed) {
  return !committed.has_value() &&
         committed.error().code() == base::core::ErrorCode::kResourceExhausted;
}

// Ends the commit's `phase` at `end`, when its work ended, and returns the
// phase's time. The phase reports the bytes that the devices hold after the
// commit.
std::chrono::duration<double> FinishCommit(
    base::diagnostic::ProgressPhase& phase,
    std::chrono::steady_clock::time_point end,
    std::span<const contract::metric::DeviceCommitStatistics> devices) {
  base::quantity::Bytes held_bytes;
  for (const contract::metric::DeviceCommitStatistics& commit : devices) {
    held_bytes += commit.figures.held_bytes;
  }
  const base::diagnostic::PhaseSize held{.value = held_bytes, .noun = {}};
  return phase.FinishAt(end, {held});
}

}  // namespace

CommitTally::Count CommitTally::Add(const device::pipeline::Device& device,
                                    std::chrono::steady_clock::duration time,
                                    contract::metric::CommitFit fit) {
  const std::size_t index = IndexOf(devices_, device);
  const std::scoped_lock lock(mutex_);
  if (index >= by_device_.size() || left_ == 0) {
    return Count::kOthersLeft;
  }
  by_device_.at(index) = contract::metric::DeviceCommitStatistics{
      .name = std::string(device.name()),
      .figures = device.last_commit(),
      .fit = fit,
  };
  if (phase_ != nullptr) {
    phase_->Add(1);
  }
  slowest_ = std::max(slowest_, time);
  --left_;
  if (left_ != 0) {
    return Count::kOthersLeft;
  }
  End();
  return Count::kLast;
}

void CommitTally::End() {
  contract::metric::CommitStatistics statistics;
  for (std::optional<contract::metric::DeviceCommitStatistics>& commit :
       by_device_) {
    if (commit.has_value()) {
      statistics.by_device.push_back(*std::move(commit));
    }
  }
  statistics.devices = base::quantity::DeviceCount(
      static_cast<std::uint32_t>(statistics.by_device.size()));
  statistics.rss_bytes = contract::metric::RssBytes();
  if (phase_ != nullptr) {
    statistics.time =
        FinishCommit(*phase_, built_ + slowest_, statistics.by_device);
  }
  for (const contract::metric::DeviceCommitStatistics& commit :
       statistics.by_device) {
    UMBRA_LOG_DEBUG(kDevice, "{}", DeviceCommitLine(commit));
  }
  statistics_ = std::move(statistics);
}

contract::metric::CommitStatistics CommitTally::Take() {
  const std::scoped_lock lock(mutex_);
  return std::exchange(statistics_, {});
}

contract::metric::CommitStatistics CommitTally::Read() {
  const std::scoped_lock lock(mutex_);
  return statistics_;
}

FrameInProgress::FrameInProgress(
    FramesInProgress& owner, std::optional<base::quantity::TimeCode> time_code)
    : owner_(&owner) {
  statistics_.time_code = time_code;
}

// FreeHostCopies calls the function only when it is not empty. So it never
// throws bad_function_call.
// NOLINTNEXTLINE(bugprone-exception-escape): never throws, see above.
FrameInProgress::~FrameInProgress() { FreeHostCopies(); }

void FrameInProgress::StartCommit(
    std::unique_ptr<base::diagnostic::ProgressPhase> UMBRA_NULLABLE phase) {
  commit_ = std::make_unique<CommitTally>(owner_->devices_, std::move(phase),
                                          std::chrono::steady_clock::now());
}

contract::metric::CommitStatistics FrameInProgress::TakeCommitStatistics() {
  return commit_ != nullptr ? commit_->Take()
                            : contract::metric::CommitStatistics();
}

contract::metric::CommitStatistics FrameInProgress::ReadCommitStatistics()
    const {
  return commit_ != nullptr ? commit_->Read()
                            : contract::metric::CommitStatistics();
}

void FrameInProgress::Adopt(
    delegate::RenderSettings settings,
    contract::product::FrameParameters parameters,
    std::shared_ptr<const contract::prim::ChangeSet> changes) {
  settings_ = std::move(settings);
  parameters_ = parameters;
  changes_ = std::move(changes);
}

void FrameInProgress::Hold(device::pipeline::FramePipeline& pipeline,
                           std::vector<device::pipeline::ProductRender> renders,
                           contract::pass::FrameGuidance* UMBRA_NULLABLE
                               guidance) {
  renders_ = std::move(renders);
  pipeline_ = &pipeline;
  if (guidance != nullptr) {
    learning_ = std::make_unique<LearningRender>(*guidance, renders_);
  }
}

std::expected<void, base::core::Error> FrameInProgress::Guide(
    device::pipeline::Device& device) {
  if (learning_ == nullptr) {
    return device.Guide(nullptr);
  }
  return learning_->Guide(device);
}

void FrameInProgress::Halted() {
  if (learning_ != nullptr) {
    learning_->Halt();
  }
}

void FrameInProgress::Hand() {
  if (pipeline_ == nullptr || handed_ == Handed::kYes) {
    return;
  }
  handed_ = Handed::kYes;
  // A frame with no product is handed on too. The devices still commit it,
  // so the next frame's change set finds them holding it.
  pipeline_->Add(renders_, *this);
}

std::expected<void, base::core::Error> FrameInProgress::Commit(
    device::pipeline::Device& device) {
  if (changes_ == nullptr) {
    return std::unexpected(base::core::Error(base::core::ErrorCode::kInternal,
                                             "the frame has no change set"));
  }
  std::expected<void, base::core::Error> committed;
  std::chrono::steady_clock::duration time{};
  if (owner_->IsRetired(device)) {
    committed = std::unexpected(
        base::core::Error(base::core::ErrorCode::kResourceExhausted,
                          "it ran out of memory at an earlier frame"));
  } else {
    const auto start = std::chrono::steady_clock::now();
    committed = device.Commit(*changes_);
    time = std::chrono::steady_clock::now() - start;
    if (IsOutOfMemory(committed)) {
      owner_->Retire(device);
      UMBRA_LOG_WARNING(kDevice,
                        "{} ran out of memory: {}; it sits out the rest of "
                        "the run",
                        device.name(), committed.error().message());
    }
  }
  // A device that ran out of memory sits the frame out. It counts as
  // committed.
  const bool sits_out = IsOutOfMemory(committed);
  // The last device to commit frees the host copies. Nothing reads them
  // from then on.
  if ((committed.has_value() || sits_out) && commit_ != nullptr &&
      commit_->Add(device, time,
                   sits_out ? contract::metric::CommitFit::kSatOut
                            : contract::metric::CommitFit::kFits) ==
          CommitTally::Count::kLast) {
    FreeHostCopies();
  }
  return committed;
}

void FrameInProgress::SitsOut(device::pipeline::Device& device) {
  // The last device to count frees the host copies. Nothing reads them from
  // then on.
  if (commit_ != nullptr &&
      commit_->Add(device, {}, contract::metric::CommitFit::kSatOut) ==
          CommitTally::Count::kLast) {
    FreeHostCopies();
  }
}

void FrameInProgress::Started(base::quantity::ProductIndex product) {
  products_.at(product.Position()).pass->Start();
}

void FrameInProgress::Oldest(base::quantity::ProductIndex product) {
  products_.at(product.Position()).pass->Show();
}

void FrameInProgress::Finished(base::quantity::ProductIndex product,
                               device::pipeline::ProductEnd end,
                               std::chrono::steady_clock::time_point returned) {
  FrameProduct& finished = products_.at(product.Position());
  finished.end = end;
  finished.pass->Finish(end, returned);
}

void FrameInProgress::AwaitCommitted() {
  if (pipeline_ != nullptr && handed_ == Handed::kNo) {
    // The frame is held. The devices have yet to read its host copies, through
    // the change set.
    return;
  }
  if (pipeline_ != nullptr) {
    pipeline_->AwaitCommitted();
  }
  FreeHostCopies();
}

void FramesInProgress::AwaitNewestCommitted() {
  if (FrameInProgress* const UMBRA_NULLABLE newest = Newest();
      newest != nullptr) {
    newest->AwaitCommitted();
  }
}

void FrameInProgress::FreeHostCopies() {
  const std::scoped_lock lock(host_copies_mutex_);
  if (host_copies_ == HostCopies::kFreed) {
    return;
  }
  host_copies_ = HostCopies::kFreed;
  if (owner_->free_host_copies_) {
    owner_->free_host_copies_();
  }
}

FramesInProgress::FramesInProgress(
    std::span<device::pipeline::Device* const> devices,
    std::function<void()> free_host_copies)
    : devices_(devices),
      free_host_copies_(std::move(free_host_copies)),
      standings_(devices.size(), Standing::kInRun) {}

void FramesInProgress::Retire(const device::pipeline::Device& device) {
  const std::size_t index = IndexOf(devices_, device);
  const std::scoped_lock lock(standings_mutex_);
  if (index < standings_.size()) {
    standings_.at(index) = Standing::kRetired;
  }
}

bool FramesInProgress::IsRetired(const device::pipeline::Device& device) const {
  const std::size_t index = IndexOf(devices_, device);
  const std::scoped_lock lock(standings_mutex_);
  return index < standings_.size() &&
         standings_.at(index) == Standing::kRetired;
}

FramesInProgress::~FramesInProgress() = default;

std::expected<FrameInProgress*, base::core::Error> FramesInProgress::Begin(
    std::optional<base::quantity::TimeCode> time_code) {
  // The change set of the frame before views the host copies, and the sync
  // writes over them.
  if (FrameInProgress* const UMBRA_NULLABLE newest = Newest();
      newest != nullptr) {
    if (newest->IsHeld()) {
      return std::unexpected(base::core::Error(
          base::core::ErrorCode::kInternal,
          "a frame begun while the frame before is held from the devices"));
    }
    newest->AwaitCommitted();
  }
  const std::scoped_lock lock(mutex_);
  if (frames_.size() >= kFramesInProgress) {
    return std::unexpected(base::core::Error(
        base::core::ErrorCode::kInternal,
        std::format("a frame begun while {} frames are in progress: the "
                    "next frame waits until the oldest is finished",
                    frames_.size())));
  }
  Entry& begun = frames_.emplace_back();
  begun.frame = std::make_unique<FrameInProgress>(*this, time_code);
  return begun.frame.get();
}

FrameInProgress* UMBRA_NULLABLE FramesInProgress::Newest() {
  const std::scoped_lock lock(mutex_);
  return frames_.empty() ? nullptr : frames_.back().frame.get();
}

std::size_t FramesInProgress::Unfinished() const {
  const std::scoped_lock lock(mutex_);
  return static_cast<std::size_t>(
      std::ranges::count(frames_, Stage::kRendering, &Entry::stage));
}

FrameInProgress* UMBRA_NULLABLE FramesInProgress::FinishNext() {
  const std::scoped_lock lock(mutex_);
  const auto next =
      std::ranges::find(frames_, Stage::kRendering, &Entry::stage);
  if (next == frames_.end()) {
    return nullptr;
  }
  next->stage = Stage::kFinished;
  return next->frame.get();
}

void FramesInProgress::End() {
  Entry ended;
  {
    const std::scoped_lock lock(mutex_);
    if (frames_.empty() || frames_.front().stage != Stage::kFinished) {
      return;
    }
    ended = std::move(frames_.front());
    frames_.pop_front();
  }
  // The frame is destroyed outside the lock.
  ended.frame.reset();
}

}  // namespace umbra::render::frontend::session
