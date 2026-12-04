// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the frames in progress begin, commit, render and end.
//
// 1. Begin first settles the frame begun last: it waits until every device
//    has committed it, through the frame pipeline it was handed to, or at
//    once when it was never handed, then frees the host copies, unless the
//    last device to commit has. Then, unless kFramesInProgress frames are
//    in progress, it appends the new frame, under the lock a checkpoint
//    reads the frames under.
// 2. The commit's phase and figures are a CommitTally: each device that
//    commits counts into it, on its own thread, with its figures and its
//    workers', and the last one ends the phase, at the time the change set
//    was built plus the slowest device's commit: the devices commit at
//    different times, as each leaves the frame before, so the span from the
//    build to the last commit would hold the frame before's render. The
//    device that ends it then frees the host copies, under the frame's
//    lock of them, so that Begin's frees, on the calling thread, never
//    overlap it.
// 3. The frame pipeline tells the frame as each product starts, becomes the
//    oldest and is finished; the frame tells the product's render pass,
//    and keeps how the product ended.
// 4. FinishNext marks the oldest frame not finished. End takes the oldest
//    frame, finished, out of the frames, under the lock, ends its progress,
//    so that a checkpoint that still shares it leaves it out, then destroys
//    it. Every frame but the one begun last has freed its host copies as
//    the next began, so a frame destroyed frees none that a later frame's
//    change set views.
// 5. Checkpoint shares, under the lock, the progress of each frame, then
//    waits for the devices' copies holding no lock of the frames', so that
//    frames begin and end meanwhile; then it shares the progress of each
//    frame in progress again, with the products of the frame begun last
//    and the files, and takes the checkpoint from them.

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
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "device_lines.h"
#include "frame_progress.h"
#include "frame_render.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/worker_figures.h"
#include "umbra/render/frame_statistics.h"

namespace umbra::delegate::internal {

// The commit of one frame on the devices, each committing as it moves to
// the frame: its phase, which the last device to commit ends, on its own
// thread, and the figures it keeps. The phase's time is the build's, then
// the slowest device's commit, as if every device had committed at once.
// Thread-safe.
class CommitTally {
 public:
  // Whether a device's commit was the last the frame waits for.
  enum class Count : std::uint8_t {
    // Another device has yet to commit, or the commit was not counted.
    kOthersLeft,
    // Every device has committed: the commit was the last.
    kLast,
  };

  // The commit on `devices`, which outlive it, of the change set built at
  // `built`, timed by `phase`, if any, which counts the devices the frame
  // statistics list by name (IsListedByName).
  CommitTally(std::span<device::Device* const> devices UMBRA_LIFETIMEBOUND,
              std::unique_ptr<core::ProgressPhase> UMBRA_NULLABLE phase,
              std::chrono::steady_clock::time_point built)
      : devices_(devices),
        built_(built),
        phase_(std::move(phase)),
        left_(devices.size()),
        by_device_(devices.size()),
        workers_(devices.size()) {}

  // `device` has committed the frame, in `time`, or sat it out, as `fit`
  // says: counts it into the phase, and keeps its figures and its
  // workers'; the last device ends the phase, keeps the commit's
  // statistics and logs each device's and each worker's line. On the
  // device's thread.
  [[nodiscard]] Count Add(const device::Device& device,
                          std::chrono::steady_clock::duration time,
                          render::CommitFit fit = render::CommitFit::kFits)
      UMBRA_EXCLUDES(mutex_);

  // The commit's statistics, once every device has committed; empty
  // otherwise, as when a commit failed. Take leaves it empty; Read leaves
  // it as it is.
  [[nodiscard]] render::CommitStatistics Take() UMBRA_EXCLUDES(mutex_);
  [[nodiscard]] render::CommitStatistics Read() UMBRA_EXCLUDES(mutex_);

 private:
  // Ends the phase, once every device has committed.
  void End() UMBRA_REQUIRES(mutex_);

  // What the constructor gave.
  std::span<device::Device* const> devices_;
  std::chrono::steady_clock::time_point built_;
  // Guards everything below.
  std::mutex mutex_;
  std::unique_ptr<core::ProgressPhase> UMBRA_NULLABLE phase_
      UMBRA_GUARDED_BY(mutex_);
  // The devices that have not committed yet.
  std::size_t left_ UMBRA_GUARDED_BY(mutex_);
  // The slowest commit so far.
  std::chrono::steady_clock::duration slowest_ UMBRA_GUARDED_BY(mutex_){};
  // The figures of each device listed by name (IsListedByName), and each
  // device's workers', in the devices' order, as they commit.
  std::vector<std::optional<render::DeviceCommitStatistics>> by_device_
      UMBRA_GUARDED_BY(mutex_);
  std::vector<std::vector<device::WorkerFigures>> workers_
      UMBRA_GUARDED_BY(mutex_);
  // The commit's statistics, once every device has committed.
  render::CommitStatistics statistics_ UMBRA_GUARDED_BY(mutex_);
};

namespace {

// Ends the commit's `phase`, as its work ended at `end`, with the bytes the
// devices listed by name (IsListedByName) hold after it, and, when remote
// workers took part, the bytes sent to them; gives its time.
std::chrono::duration<double> FinishCommit(
    core::ProgressPhase& phase, std::chrono::steady_clock::time_point end,
    std::span<const render::DeviceCommitStatistics> devices,
    std::span<const device::WorkerFigures> workers) {
  std::uint64_t held_bytes = 0;
  for (const render::DeviceCommitStatistics& commit : devices) {
    held_bytes += commit.figures.held_bytes;
  }
  const core::PhaseSize held{
      .value = held_bytes,
      .noun = {},
      .unit = core::SizeUnit::kBytes,
  };
  if (workers.empty()) {
    return phase.FinishAt(end, {held});
  }
  std::uint64_t sent_bytes = 0;
  for (const device::WorkerFigures& worker : workers) {
    sent_bytes += worker.sent_bytes;
  }
  const core::PhaseSize sent{
      .value = sent_bytes,
      .noun = "sent",
      .unit = core::SizeUnit::kBytes,
  };
  return phase.FinishAt(end, {held, sent});
}

}  // namespace

CommitTally::Count CommitTally::Add(const device::Device& device,
                                    std::chrono::steady_clock::duration time,
                                    render::CommitFit fit) {
  const auto index = static_cast<std::size_t>(std::ranges::distance(
      devices_.begin(), std::ranges::find(devices_, &device)));
  const std::scoped_lock lock(mutex_);
  if (index >= by_device_.size() || left_ == 0) {
    return Count::kOthersLeft;
  }
  if (IsListedByName(device)) {
    by_device_.at(index) = render::DeviceCommitStatistics{
        .name = std::string(device.name()),
        .figures = device.last_commit(),
        .fit = fit,
    };
    if (phase_ != nullptr) {
      phase_->Add(1);
    }
  }
  workers_.at(index) = device.last_commit_workers();
  slowest_ = std::max(slowest_, time);
  --left_;
  if (left_ != 0) {
    return Count::kOthersLeft;
  }
  End();
  return Count::kLast;
}

void CommitTally::End() {
  render::CommitStatistics statistics;
  for (std::optional<render::DeviceCommitStatistics>& commit : by_device_) {
    if (commit.has_value()) {
      statistics.by_device.push_back(*std::move(commit));
    }
  }
  for (std::vector<device::WorkerFigures>& workers : workers_) {
    std::ranges::move(workers, std::back_inserter(statistics.workers));
  }
  statistics.devices = statistics.by_device.size();
  if (phase_ != nullptr) {
    statistics.time = FinishCommit(*phase_, built_ + slowest_,
                                   statistics.by_device, statistics.workers);
  }
  for (const render::DeviceCommitStatistics& commit : statistics.by_device) {
    UMBRA_LOG_DEBUG(kDevice, "{}", DeviceCommitLine(commit));
  }
  for (const device::WorkerFigures& worker : statistics.workers) {
    UMBRA_LOG_DEBUG(kDevice, "{}", WorkerCommitLine(worker));
  }
  statistics_ = std::move(statistics);
}

render::CommitStatistics CommitTally::Take() {
  const std::scoped_lock lock(mutex_);
  return std::exchange(statistics_, {});
}

render::CommitStatistics CommitTally::Read() {
  const std::scoped_lock lock(mutex_);
  return statistics_;
}

FrameInProgress::FrameInProgress(FramesInProgress& owner,
                                 std::optional<double> time)
    : owner_(&owner), time_(time), start_(std::chrono::steady_clock::now()) {
  statistics_.frame = time;
}

// FreeHostCopies calls the function only when it is not empty, so it never
// throws bad_function_call.
// NOLINTNEXTLINE(bugprone-exception-escape): never throws, see above.
FrameInProgress::~FrameInProgress() { FreeHostCopies(); }

void FrameInProgress::BeginSync() { system_.emplace(); }

void FrameInProgress::StartCommit(
    std::unique_ptr<core::ProgressPhase> UMBRA_NULLABLE phase) {
  commit_ = std::make_unique<CommitTally>(owner_->devices_, std::move(phase),
                                          std::chrono::steady_clock::now());
}

render::CommitStatistics FrameInProgress::TakeCommitStatistics() {
  return commit_ != nullptr ? commit_->Take() : render::CommitStatistics();
}

render::CommitStatistics FrameInProgress::ReadCommitStatistics() const {
  return commit_ != nullptr ? commit_->Read() : render::CommitStatistics();
}

void FrameInProgress::Adopt(RenderSettings settings,
                            device::FrameParameters parameters,
                            std::shared_ptr<const device::ChangeSet> changes) {
  settings_ = std::move(settings);
  parameters_ = parameters;
  changes_ = std::move(changes);
}

void FrameInProgress::BeginProgress(std::vector<ProgressProduct> products) {
  auto progress = std::make_shared<FrameProgress>(time_, products);
  progress_ = progress.get();
  owner_->BeginProgress(*this, std::move(progress), std::move(products));
}

void FrameInProgress::HandTo(FramePipeline& pipeline,
                             std::vector<ProductRender> renders) {
  Hold(pipeline, std::move(renders));
  Hand();
}

void FrameInProgress::Hold(FramePipeline& pipeline,
                           std::vector<ProductRender> renders) {
  renders_ = std::move(renders);
  pipeline_ = &pipeline;
}

void FrameInProgress::Hand() {
  if (pipeline_ == nullptr || handed_ == Handed::kYes) {
    return;
  }
  handed_ = Handed::kYes;
  // A frame with no product is handed on too: the devices still commit it,
  // so that the next frame's change set finds them holding it.
  pipeline_->Add(renders_, *this);
}

std::expected<void, core::Error> FrameInProgress::Commit(
    device::Device& device) {
  if (changes_ == nullptr) {
    return std::unexpected(
        core::Error(core::ErrorCode::kInternal, "the frame has no change set"));
  }
  const auto start = std::chrono::steady_clock::now();
  auto committed = device.Commit(*changes_);
  const auto time = std::chrono::steady_clock::now() - start;
  // A device the frame does not fit sits it out: it counts as committed.
  const bool sits_out =
      !committed.has_value() &&
      committed.error().code() == core::ErrorCode::kResourceExhausted;
  // The last device to commit frees the host copies: nothing reads them
  // from then on.
  if ((committed.has_value() || sits_out) && commit_ != nullptr &&
      commit_->Add(
          device, time,
          sits_out ? render::CommitFit::kSatOut : render::CommitFit::kFits) ==
          CommitTally::Count::kLast) {
    FreeHostCopies();
  }
  return committed;
}

void FrameInProgress::Started(std::size_t index) {
  products_.at(index).pass->Start();
}

void FrameInProgress::Oldest(std::size_t index) {
  products_.at(index).pass->Show();
}

void FrameInProgress::Finished(std::size_t index, ProductEnd end,
                               std::chrono::steady_clock::time_point returned) {
  FrameProduct& product = products_.at(index);
  product.end = end;
  product.pass->Finish(end, returned);
}

void FrameInProgress::AwaitCommitted() {
  if (pipeline_ != nullptr && handed_ == Handed::kNo) {
    // Held: no device has its change set yet, which views the host copies.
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

FramesInProgress::FramesInProgress(std::span<device::Device* const> devices,
                                   std::function<void()> free_host_copies)
    : devices_(devices), free_host_copies_(std::move(free_host_copies)) {}

FramesInProgress::~FramesInProgress() = default;

std::expected<FrameInProgress*, core::Error> FramesInProgress::Begin(
    std::optional<double> time) {
  // The frame before's change set views the host copies the sync rewrites.
  if (FrameInProgress* const UMBRA_NULLABLE newest = Newest();
      newest != nullptr) {
    if (newest->IsHeld()) {
      return std::unexpected(core::Error(
          core::ErrorCode::kInternal,
          "a frame begun while the frame before is held from the devices"));
    }
    newest->AwaitCommitted();
  }
  const std::scoped_lock lock(mutex_);
  if (frames_.size() >= kFramesInProgress) {
    return std::unexpected(core::Error(
        core::ErrorCode::kInternal,
        std::format("a frame begun while {} frames are in progress: the "
                    "next frame waits until the oldest is written",
                    frames_.size())));
  }
  Entry& begun = frames_.emplace_back();
  begun.frame = std::make_unique<FrameInProgress>(*this, time);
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

FrameInProgress* UMBRA_NULLABLE FramesInProgress::Finished() const {
  const std::scoped_lock lock(mutex_);
  if (frames_.empty() || frames_.front().stage != Stage::kFinished) {
    return nullptr;
  }
  return frames_.front().frame.get();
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
  // Its progress ends before what it views goes, so that a checkpoint that
  // shares it leaves it out; the frame is destroyed outside the lock.
  if (ended.progress != nullptr) {
    ended.progress->End();
  }
  ended.frame.reset();
}

void FramesInProgress::SetFiles(std::vector<std::string> files) {
  const std::scoped_lock lock(mutex_);
  files_ = std::move(files);
}

void FramesInProgress::BeginProgress(const FrameInProgress& frame,
                                     std::shared_ptr<FrameProgress> progress,
                                     std::vector<ProgressProduct> products) {
  const std::scoped_lock lock(mutex_);
  last_ = std::move(products);
  const auto entry = std::ranges::find(
      frames_, &frame, [](const Entry& each) -> const FrameInProgress* {
        return each.frame.get();
      });
  if (entry != frames_.end()) {
    entry->progress = std::move(progress);
  }
}

std::vector<std::shared_ptr<FrameProgress>> FramesInProgress::ProgressOfEach()
    const {
  const std::scoped_lock lock(mutex_);
  std::vector<std::shared_ptr<FrameProgress>> progress;
  for (const Entry& entry : frames_) {
    if (entry.progress != nullptr) {
      progress.push_back(entry.progress);
    }
  }
  return progress;
}

std::vector<CheckpointFrame> FramesInProgress::Checkpoint(
    std::optional<double> frame, const std::stop_token& stop) {
  AwaitCopies(ProgressOfEach(), stop);
  // A frame may have begun, or ended, during the wait.
  const std::vector<std::shared_ptr<FrameProgress>> progress = ProgressOfEach();
  std::optional<std::vector<ProgressProduct>> last;
  std::vector<std::string> files;
  {
    const std::scoped_lock lock(mutex_);
    last = last_;
    files = files_;
  }
  return CheckpointOf(progress, last.has_value() ? &*last : nullptr, files,
                      frame);
}

}  // namespace umbra::delegate::internal
