// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frames in progress of a session (GLOSSARY.md, "Frame in progress"):
// each is one object, which owns everything the frame holds while it is in
// progress. The session and the render task reach a frame only through
// it.
//
// The frames render one after another, and the host syncs one ahead
// (docs/adr/0036-frames-render-one-after-another.md; the theory is in
// src/delegate/frame_render.h): the host syncs frame N+1 while the devices
// render frame N, and holds it from the devices until the session commits
// it, once N is finished. So at most kFramesInProgress frames, two, are in
// progress, and FramesInProgress refuses to begin a third.
//
// What a frame owns, and for how long. The object is made as the session
// starts the frame, before its sync, so that the sync and the commit have it
// to fill, and destroyed once the frame is finished; what it owns lives
// exactly that long, but for the host copies:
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
// - Its statistics.
//
// The frames are finished in the order they began, each ending as it is
// finished.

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
#include <vector>

#include "frame_render.h"
#include "render_pass.h"
#include "umbra/core/error.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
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

// The render buffers of a rendered product, which its partial films are
// merged into: one per var, in its order, then one per input of its
// denoise (color, normal, albedo) it has no var of, which the coordinator
// denoises from.
using ProductBuffers = std::vector<std::unique_ptr<RenderBuffer>>;

// One render product of a frame in progress, as the render task prepares it.
struct FrameProduct {
  // Its render pass, which prepares it.
  std::shared_ptr<RenderPass> pass;
  // Its render buffers, which the partial films' merges write into, set to
  // 0 as they are created.
  ProductBuffers buffers;
  // The render pass state that binds the buffers to their AOVs.
  std::shared_ptr<pxr::HdRenderPassState> state;
  // How the devices ended it; not started until they tell.
  ProductEnd end = ProductEnd::kNotStarted;
};

// One frame in progress, from the start of its sync to its finish; see the
// file's description. FramesInProgress makes it. Its products are prepared
// and finished on the calling thread; the devices' threads tell it of its
// commit and its products through ProductEvents.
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
  // See statistics_.
  [[nodiscard]] render::FrameStatistics& statistics() { return statistics_; }
  [[nodiscard]] const render::FrameStatistics& statistics() const {
    return statistics_;
  }

  // Its change set is built, now, in the commit's `phase`, begun as the
  // build began: from here the frame counts each device as it commits it
  // (Commit). The last device to commit ends the phase, on its thread,
  // keeps the commit's figures and logs each device's line. Without a
  // phase, it keeps the figures alone.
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

  // Holds the frame from the devices: keeps `renders`, one per product, in
  // their order, for `pipeline`, which outlives the frame. Hand then adds
  // the frame to it, once the frame before is finished, so that the
  // devices commit the frame only when asked, while the frame before
  // renders; the pipeline tells the frame as each device commits it and
  // each product goes (ProductEvents). Hand does nothing for a frame not
  // held, or handed already. Hold is called at most once, after Adopt.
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
  // timed and counted, or sits the frame out, counted as committed, when it
  // runs out of memory as it commits it (kResourceExhausted). A device that
  // ran out sits out the rest of the run: it is retired, and every later
  // frame fails its commit with kResourceExhausted at once, without giving
  // it the change set. On the device's thread.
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
  // Its figures, which its phases fill as each ends; see
  // Session::statistics.
  render::FrameStatistics statistics_;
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
  // What the frame pipeline renders, one per product; see Hold.
  std::vector<ProductRender> renders_;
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

// The frames in progress at most: the one the devices render, and the one
// the host syncs ahead, held from the devices until the first is finished.
inline constexpr std::size_t kFramesInProgress = 2;

// The frames in progress of a session, the oldest first: kFramesInProgress at
// most. Each is begun, finished and ended in that order on the calling
// thread. They keep, for the whole run, which devices ran out of memory
// as they committed a frame (FrameInProgress::Commit).
//
// Why such a device sits out the rest of the run, rather than the one frame.
// Its commit stopped halfway: it holds a part of the frame's render data,
// and the next frame's change set gives only what changed since the frame it
// missed. To render again it would need every prim whole, as on a first
// frame, which nothing on the host holds by then: the host copies are freed
// once every device has committed a frame, a device that sat it out
// counted (docs/adr/0013-devices-render-from-their-own-memory.md), and the
// next sync converts only the prims that changed. With the same scene, a
// device that did not fit one frame is likely not to fit the next either.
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
  // until the oldest has ended (End), and while the frame begun last is
  // held from the devices.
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
  // Ends the oldest frame, once finished: destroys it, and everything it
  // owns. Does nothing when the oldest frame is not finished.
  void End() UMBRA_EXCLUDES(mutex_);

 private:
  friend class FrameInProgress;

  // Whether a frame's products are finished.
  enum class Stage : std::uint8_t { kRendering, kFinished };

  // A frame in progress and what the frames keep of it under the lock.
  struct Entry {
    // See Stage.
    Stage stage = Stage::kRendering;
    // The frame; never null.
    std::unique_ptr<FrameInProgress> frame;
  };

  // Whether a device takes the frames' change sets, or ran out of memory
  // as it committed one and sits out the rest of the run.
  enum class Standing : std::uint8_t { kInRun, kRetired };

  // Retires `device`, one of devices_, for the rest of the run.
  void Retire(const device::Device& device) UMBRA_EXCLUDES(standings_mutex_);
  // Whether `device`, one of devices_, is retired.
  [[nodiscard]] bool IsRetired(const device::Device& device) const
      UMBRA_EXCLUDES(standings_mutex_);

  // The devices every frame commits to and renders on.
  std::span<device::Device* const> devices_;
  // See the constructor.
  std::function<void()> free_host_copies_;
  // Guards standings_: each device's thread reads and writes its own, but
  // the vector is one.
  mutable std::mutex standings_mutex_;
  // The standing of each device, in the devices' order.
  std::vector<Standing> standings_ UMBRA_GUARDED_BY(standings_mutex_);
  // Guards everything below.
  mutable std::mutex mutex_;
  // The frames in progress, the oldest first.
  std::deque<Entry> frames_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_FRAMES_IN_PROGRESS_H_
