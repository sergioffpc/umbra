// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frames in progress of a session (GLOSSARY.md, "Frame in progress"):
// each is one object, which owns everything the frame holds while it is in
// progress. The session, the render task and the checkpoint reach a frame
// only through it.
//
// The devices run at most one frame ahead
// (docs/adr/0027-devices-run-one-frame-ahead.md; the theory is in
// src/delegate/frame_render.h): the host syncs frame N+1 while the devices
// render frame N, and frame N+2 waits until frame N is written. So at most
// kFramesInProgress frames, two, are in progress, and FramesInProgress
// refuses to begin a third.
//
// What a frame owns, and for how long. The object is made as the session
// starts the frame, before its sync, so that the sync and the commit have it
// to fill, and destroyed once the frame's products are written; what it
// owns lives exactly that long, but for the host copies:
//
// - Its commit (src/delegate/hydra.h): the change set every device commits
//   as it moves to the frame, the commit's phase and figures, and the host
//   copies the change set views. The frame frees the host copies of every
//   prim itself once every device has committed it, on the thread of the
//   last device to commit. When some device never will (the frame was
//   never handed to the devices, its commit failed, or the render halted),
//   it frees them as the next frame begins, before that frame's sync
//   rewrites them, once no device can still be reading them. So no sync
//   ever rewrites the host copies a device reads, and no caller has to
//   remember to free them.
// - The render settings and the frame parameters its commit gave, which
//   its render passes read.
// - Its products (FrameProduct): each one's render pass, render buffers and
//   the render pass state that binds them, which the render task creates for
//   the frame (src/delegate/render_task.h), and how the devices ended it.
//   The frame is what the frame pipeline tells as each device commits it,
//   and as each of its products starts, becomes the oldest and is finished
//   (ProductEvents).
// - Its statistics, when it started and the system's figures since.
// - Its progress, which a checkpoint reads from another thread
//   (src/delegate/frame_progress.h).
//
// The frames are finished, their products merged and denoised, in the order
// they began, and end in that order too, each once its products are
// written.

#ifndef UMBRA_DELEGATE_FRAMES_IN_PROGRESS_H_
#define UMBRA_DELEGATE_FRAMES_IN_PROGRESS_H_

#include <pxr/imaging/hd/renderPassState.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "frame_progress.h"
#include "frame_render.h"
#include "render_pass.h"
#include "umbra/core/error.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/core/system_figures.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/render/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// What makes and owns every frame in progress; below.
class FramesInProgress;

// The commit of one frame on the devices; defined in the source.
class CommitTally;

// The render buffers of a rendered product: one per var, in its order, then
// one per input of its denoise (color, normal, albedo) it has no var of,
// which no file holds.
using ProductBuffers = std::vector<std::unique_ptr<RenderBuffer>>;

// One render product of a frame in progress, as the render task prepares it.
struct FrameProduct {
  // Its render pass, which prepares, merges and denoises it.
  std::shared_ptr<RenderPass> pass;
  // Its render buffers, which the merge writes into, set to 0 as they are
  // created.
  ProductBuffers buffers;
  // The render pass state that binds the buffers to their AOVs.
  std::shared_ptr<pxr::HdRenderPassState> state;
  // How the devices ended it; not started until they tell.
  ProductEnd end = ProductEnd::kNotStarted;
};

// One frame in progress, from the start of its sync to its write; see the
// file's description. FramesInProgress makes it. Its products are prepared
// and finished on the calling thread; the devices' threads tell it of its
// commit and its products through ProductEvents, and a checkpoint's thread
// reads its progress.
class FrameInProgress final : public ProductEvents {
 public:
  // Frame `time`, none for the default time, of `owner`, starting now.
  FrameInProgress(FramesInProgress& owner UMBRA_LIFETIMEBOUND,
                  std::optional<double> time);
  FrameInProgress(const FrameInProgress&) = delete;
  FrameInProgress& operator=(const FrameInProgress&) = delete;
  FrameInProgress(FrameInProgress&&) = delete;
  FrameInProgress& operator=(FrameInProgress&&) = delete;
  // Frees the host copies if it has not: no device holds the frame by then.
  ~FrameInProgress() override;

  // See time_.
  [[nodiscard]] std::optional<double> time() const { return time_; }
  // See start_.
  [[nodiscard]] std::chrono::steady_clock::time_point start() const {
    return start_;
  }
  // See statistics_; the caller fills the products' writes.
  [[nodiscard]] render::FrameStatistics& statistics() { return statistics_; }
  [[nodiscard]] const render::FrameStatistics& statistics() const {
    return statistics_;
  }

  // The frame syncs: the run was not asked to stop before it. Starts
  // reading the system's figures (system_).
  void BeginSync();
  // Whether it synced (BeginSync); a frame that did not renders nothing.
  [[nodiscard]] bool IsSynced() const { return system_.has_value(); }
  // See system_.
  [[nodiscard]] const std::optional<core::SystemMeter>& system() const {
    return system_;
  }

  // Its change set is built, now, in the commit's `phase`, begun as the
  // build began: from here the frame counts each device as it commits it
  // (Commit). The last device to commit ends the phase, on its thread,
  // keeps the commit's figures and logs each device's and each worker's
  // line. Without a phase, it keeps the figures alone.
  void StartCommit(std::unique_ptr<core::ProgressPhase> UMBRA_NULLABLE phase);
  // The commit's figures, once every device has committed or sat the
  // frame out; empty otherwise, as when a commit failed or never started.
  // Take leaves them empty; Read leaves them as they are.
  [[nodiscard]] render::CommitStatistics TakeCommitStatistics();
  [[nodiscard]] render::CommitStatistics ReadCommitStatistics() const;

  // Keeps what its commit gave: settings_, parameters_ and changes_.
  void Adopt(RenderSettings settings, device::FrameParameters parameters,
             std::shared_ptr<const device::ChangeSet> changes);
  // See settings_; empty before Adopt.
  [[nodiscard]] const RenderSettings& settings() const UMBRA_LIFETIMEBOUND {
    return settings_;
  }
  // See parameters_; empty before Adopt.
  [[nodiscard]] const device::FrameParameters& parameters() const
      UMBRA_LIFETIMEBOUND {
    return parameters_;
  }

  // See products_; the render task fills them.
  [[nodiscard]] std::vector<FrameProduct>& products() UMBRA_LIFETIMEBOUND {
    return products_;
  }
  [[nodiscard]] std::span<const FrameProduct> products() const
      UMBRA_LIFETIMEBOUND {
    return products_;
  }

  // Begins its progress, of `products`, in the settings' order, all
  // pending, which a checkpoint reads from then on; they also become the
  // products of the frame begun last (FramesInProgress::Checkpoint).
  void BeginProgress(std::vector<ProgressProduct> products);
  // See progress_; null before BeginProgress. On the calling thread.
  [[nodiscard]] FrameProgress* UMBRA_NULLABLE progress() const {
    return progress_;
  }

  // Hands the frame to the devices: adds it to `pipeline`, which renders
  // `renders`, one per product, in their order, and tells the frame as
  // each device commits it and each product goes (ProductEvents).
  // `pipeline` outlives the frame. Called at most once, after Adopt.
  void HandTo(FramePipeline& pipeline UMBRA_LIFETIME_CAPTURE_BY_THIS,
              std::vector<ProductRender> renders);
  // HandTo in two steps: Hold keeps `renders` for `pipeline`, and Hand
  // adds the frame to it, so that the devices commit the frame only when
  // asked, while the frame before renders. Hand does nothing for a frame
  // not held, or handed already.
  void Hold(FramePipeline& pipeline UMBRA_LIFETIME_CAPTURE_BY_THIS,
            std::vector<ProductRender> renders);
  void Hand();
  // Whether it is handed: the devices commit and render it.
  [[nodiscard]] bool IsHanded() const { return handed_ == Handed::kYes; }
  // Whether it is held and not handed yet.
  [[nodiscard]] bool IsHeld() const {
    return pipeline_ != nullptr && handed_ == Handed::kNo;
  }

  // `device` moves to the frame: it commits the change set, which is
  // timed and counted, or sits the frame out when its render data does not
  // fit it (kResourceExhausted, counted as committed). On the device's
  // thread.
  [[nodiscard]] std::expected<void, core::Error> Commit(
      device::Device& device) override;
  // ProductEvents': each tells the product's render pass. Finished also
  // keeps how the product ended.
  void Started(std::size_t index) override;
  void Oldest(std::size_t index) override;
  void Finished(std::size_t index, ProductEnd end,
                std::chrono::steady_clock::time_point returned) override;

 private:
  friend class FramesInProgress;

  // Whether the host copies the change set views are freed.
  enum class HostCopies : std::uint8_t { kHeld, kFreed };

  // Waits until every device has committed the frame, or never will, then
  // frees the host copies if it has not; does nothing for a frame held and
  // not handed, whose change set no device has yet. Only for the frame
  // begun last: the frame pipeline waits on the frame it was given last.
  void AwaitCommitted();
  // Frees the host copies, once: further calls do nothing.
  void FreeHostCopies() UMBRA_EXCLUDES(host_copies_mutex_);

  // What made it, which outlives it.
  FramesInProgress* owner_;
  // Its time code; none for the default time.
  std::optional<double> time_;
  // When it began: the start of its whole time (FrameStatistics::time).
  std::chrono::steady_clock::time_point start_;
  // Its figures, which its phases fill as each ends; see
  // Session::statistics.
  render::FrameStatistics statistics_;
  // The system's figures since it synced, which the hints read as it ends;
  // none if it did not sync.
  std::optional<core::SystemMeter> system_;
  // See StartCommit; null before.
  std::unique_ptr<CommitTally> commit_;
  // The render settings its commit gave, which stay on the host.
  RenderSettings settings_;
  // The frame parameters its commit gave, which its render passes read.
  device::FrameParameters parameters_;
  // The change set every device commits as it moves to the frame, which
  // views the host copies until they are freed.
  std::shared_ptr<const device::ChangeSet> changes_;
  // Its products, in the settings' order.
  std::vector<FrameProduct> products_;
  // What the frame pipeline renders, one per product; see HandTo.
  std::vector<ProductRender> renders_;
  // Its progress, which a checkpoint reads; the owner holds it, so that
  // a checkpoint shares it under the owner's lock. Null before
  // BeginProgress.
  FrameProgress* UMBRA_NULLABLE progress_ = nullptr;
  // The pipeline it is held for, or handed to; null until then.
  FramePipeline* UMBRA_NULLABLE pipeline_ = nullptr;
  // Whether it is added to pipeline_.
  enum class Handed : std::uint8_t { kNo, kYes };
  Handed handed_ = Handed::kNo;
  // Guards host_copies_: the last device to commit frees the host copies
  // on its thread, the calling thread when no device will.
  std::mutex host_copies_mutex_;
  // See HostCopies.
  HostCopies host_copies_ UMBRA_GUARDED_BY(host_copies_mutex_) =
      HostCopies::kHeld;
};

// The frames in progress of a session, the oldest first: kFramesInProgress at
// most. Each is begun, finished and ended in that order on the calling
// thread, while a checkpoint may be taken from any other.
class FramesInProgress {
 public:
  // Frames rendered on `devices`, which outlive it, whose host copies
  // `free_host_copies` frees: those of every prim
  // (RenderDelegate::FreeHostCopies). It may be called on a device's
  // thread, while the calling thread renders no frame's sync.
  FramesInProgress(std::span<device::Device* const> devices
                       UMBRA_LIFETIME_CAPTURE_BY_THIS,
                   std::function<void()> free_host_copies);
  FramesInProgress(const FramesInProgress&) = delete;
  FramesInProgress& operator=(const FramesInProgress&) = delete;
  FramesInProgress(FramesInProgress&&) = delete;
  FramesInProgress& operator=(FramesInProgress&&) = delete;
  ~FramesInProgress();

  // Begins frame `time`, none for the default time, before its sync: first
  // waits until every device has committed the frame begun last, if any, or
  // never will, and frees the host copies its change set views, if they
  // are not yet, so that the sync may rewrite them. Fails with kInternal
  // while kFramesInProgress frames are in progress: the next frame waits
  // until the oldest has ended (End).
  [[nodiscard]] std::expected<FrameInProgress*, core::Error> Begin(
      std::optional<double> time) UMBRA_EXCLUDES(mutex_);

  // The frame begun last; null when no frame is in progress.
  [[nodiscard]] FrameInProgress* UMBRA_NULLABLE Newest() UMBRA_EXCLUDES(mutex_);
  // Waits until every device has committed the frame begun last, or never
  // will, and frees the host copies its change set views; returns at once
  // with no frame in progress.
  void AwaitNewestCommitted() UMBRA_EXCLUDES(mutex_);
  // How many frames in progress are not finished.
  [[nodiscard]] std::size_t Unfinished() const UMBRA_EXCLUDES(mutex_);
  // Finishes the oldest frame not finished, and gives it, for its products
  // to be finished; null when every frame in progress is finished.
  [[nodiscard]] FrameInProgress* UMBRA_NULLABLE FinishNext()
      UMBRA_EXCLUDES(mutex_);
  // The oldest frame, once finished: the next whose products are written;
  // null when there is none.
  [[nodiscard]] FrameInProgress* UMBRA_NULLABLE Finished() const
      UMBRA_EXCLUDES(mutex_);
  // Ends the oldest frame, once finished and its products written (see
  // Finished): ends its progress, so that a checkpoint leaves it out, then
  // destroys it, and everything it owns. Does nothing when the oldest frame
  // is not finished.
  void End() UMBRA_EXCLUDES(mutex_);

  // Keeps `files`, the files the devices hold besides the stage's layers,
  // for the checkpoints after it.
  void SetFiles(std::vector<std::string> files) UMBRA_EXCLUDES(mutex_);

  // The checkpoint of the run whose oldest frame not written is `frame`,
  // from the progress of each frame in progress: waits for the copies of
  // the devices of the frames in progress (AwaitCopies), then takes it from
  // the frames in progress then (CheckpointOf). Empty before any frame has
  // begun its progress. Callable from any thread; the frames may begin and
  // end meanwhile.
  [[nodiscard]] std::vector<CheckpointFrame> Checkpoint(
      std::optional<double> frame, const std::stop_token& stop)
      UMBRA_EXCLUDES(mutex_);

 private:
  friend class FrameInProgress;

  // Whether a frame's products are finished.
  enum class Stage : std::uint8_t { kRendering, kFinished };

  // A frame in progress and what the frames keep of it under the lock.
  struct Entry {
    // Its progress, once begun, shared with a checkpoint while it reads it.
    std::shared_ptr<FrameProgress> progress;
    // See Stage.
    Stage stage = Stage::kRendering;
    // The frame; never null.
    std::unique_ptr<FrameInProgress> frame;
  };

  // Keeps `progress`, of `frame`'s `products`, under the lock.
  void BeginProgress(const FrameInProgress& frame,
                     std::shared_ptr<FrameProgress> progress,
                     std::vector<ProgressProduct> products)
      UMBRA_EXCLUDES(mutex_);
  // The progress of each frame in progress, the oldest first, those begun.
  [[nodiscard]] std::vector<std::shared_ptr<FrameProgress>> ProgressOfEach()
      const UMBRA_EXCLUDES(mutex_);

  // The devices every frame commits to and renders on.
  std::span<device::Device* const> devices_;
  // See the constructor.
  std::function<void()> free_host_copies_;
  // Guards everything below.
  mutable std::mutex mutex_;
  // The frames in progress, the oldest first.
  std::deque<Entry> frames_ UMBRA_GUARDED_BY(mutex_);
  // The products of the frame whose progress began last, in the settings'
  // order; none before any.
  std::optional<std::vector<ProgressProduct>> last_ UMBRA_GUARDED_BY(mutex_);
  // See SetFiles.
  std::vector<std::string> files_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_FRAMES_IN_PROGRESS_H_
