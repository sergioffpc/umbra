// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frames in progress of a session (GLOSSARY.md, "Frame in progress").
// Each frame in progress is one object, which owns everything the frame holds
// while it is in progress. The session and the render task reach a frame only
// through that object.
//
// The frames render one after another, and the host syncs one frame ahead
// (docs/adr/0036-frames-render-one-after-another.md). The theory is in
// include/umbra/device/pipeline/frame_render.h. The host syncs frame N+1 while
// the devices render frame N. The host holds frame N+1 from the devices until N
// is finished and the session commits N+1. So at most kFramesInProgress frames,
// two, are in progress. FramesInProgress refuses to begin a third.
//
// What a frame owns, and for how long. The session makes the object as it
// starts the frame, before the sync, so the sync and the commit have it to
// fill. The object is destroyed once the frame is finished. What the object
// owns lives exactly that long, except the host copies. It owns:
//
// - Its commit (include/umbra/render/frontend/delegate/hydra.h). The commit
//   holds the change set that every device commits as it moves to the frame. It
//   holds the commit's phase and figures, and the host copies that the change
//   set views.
// - The render settings and the frame parameters that its commit gave. The
//   frame's render passes read them.
// - Its products (FrameProduct). Each product has its render pass, its render
//   buffers, and the render pass state that binds them. The render task
//   creates them for the frame (src/render/frontend/session/render_task.h).
//   Each product also records how the devices ended it.
// - Its statistics.
//
// The frame itself frees the host copies of every prim:
//
// 1. Once every device has committed the frame, the frame frees them. This
//    runs on the thread of the last device to commit.
// 2. Some device may never commit the frame. The frame may never be handed
//    to the devices, its commit may fail, or the render may halt. Then the
//    frame frees the host copies as the next frame begins. That is before
//    the next frame's sync rewrites them, once no device can still read them.
//
// So no sync ever rewrites the host copies that a device reads. No caller has
// to remember to free them.
//
// The frame pipeline tells the frame as each device commits it. It also
// tells the frame as each product starts, becomes the oldest, and is finished
// (ProductEvents).
//
// The frames are finished in the order they began. Each frame ends as it is
// finished.

#pragma once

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

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/frame_render.h"
#include "umbra/render/frontend/delegate/render_pass.h"
#include "umbra/render/frontend/delegate/render_settings.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

namespace pxr = PXR_NS;

// Makes and owns every frame in progress. It is defined below.
class FramesInProgress;

// The commit of one frame on the devices. It is defined in the source.
class CommitTally;

// The render buffers of a rendered product, which its partial films merge
// into. The product has one buffer per render var, in the vars' order. Then
// it has one buffer per denoise input (color, normal, albedo) that it has no
// var of. The coordinator node denoises from those inputs.
using ProductBuffers = std::vector<std::unique_ptr<delegate::RenderBuffer>>;

// One render product of a frame in progress, as the render task prepares it.
struct FrameProduct {
  // The product's render pass, which prepares it.
  std::shared_ptr<delegate::RenderPass> pass;
  // The product's render buffers, which the partial films' merges write into.
  // They are set to 0 as they are created.
  ProductBuffers buffers;
  // The render pass state that binds the buffers to their render vars.
  std::shared_ptr<pxr::HdRenderPassState> state;
  // How the devices ended the product. It is kNotStarted until they tell.
  device::pipeline::ProductEnd end = device::pipeline::ProductEnd::kNotStarted;
};

// One frame in progress, from the start of its sync to its finish. The file
// description says what it owns. FramesInProgress makes it. The calling
// thread prepares and finishes its products. The devices' threads tell it of
// its commit and its products through ProductEvents.
class FrameInProgress final : public device::pipeline::ProductEvents {
 public:
  // The frame of `owner` at `time_code`, starting now. An empty `time_code`
  // is the default time.
  FrameInProgress(FramesInProgress& owner UMBRA_LIFETIMEBOUND,
                  std::optional<base::quantity::TimeCode> time_code);
  FrameInProgress(const FrameInProgress&) = delete;
  FrameInProgress& operator=(const FrameInProgress&) = delete;
  FrameInProgress(FrameInProgress&&) = delete;
  FrameInProgress& operator=(FrameInProgress&&) = delete;
  // Frees the host copies if the frame has not freed them yet. No device
  // holds the frame by then.
  ~FrameInProgress() override;

  // See statistics_.
  [[nodiscard]] contract::metric::FrameStatistics& statistics() {
    return statistics_;
  }
  [[nodiscard]] const contract::metric::FrameStatistics& statistics() const {
    return statistics_;
  }

  // Records that the frame's change set is built, in the commit's `phase`.
  // The phase began as the build began. From here, the frame counts each
  // device as it commits the frame (Commit). The last device to commit ends
  // the phase on its own thread. It keeps the commit's figures and logs each
  // device's line. Without a phase, it keeps only the figures.
  void StartCommit(
      std::unique_ptr<base::diagnostic::ProgressPhase> UMBRA_NULLABLE phase);
  // The commit's figures, once every device has committed or sat the frame
  // out. They are empty otherwise, as when a commit failed or never started.
  // Take leaves them empty. Read leaves them as they are.
  [[nodiscard]] contract::metric::CommitStatistics TakeCommitStatistics();
  [[nodiscard]] contract::metric::CommitStatistics ReadCommitStatistics() const;

  // Keeps what the frame's commit gave: settings_, parameters_ and changes_.
  void Adopt(delegate::RenderSettings settings,
             contract::product::FrameParameters parameters,
             std::shared_ptr<const contract::prim::ChangeSet> changes);
  // See settings_. It is empty before Adopt.
  [[nodiscard]] const delegate::RenderSettings& settings() const
      UMBRA_LIFETIMEBOUND {
    return settings_;
  }
  // See parameters_. It is empty before Adopt.
  [[nodiscard]] const contract::product::FrameParameters& parameters() const
      UMBRA_LIFETIMEBOUND {
    return parameters_;
  }

  // See products_. The render task fills them.
  [[nodiscard]] std::vector<FrameProduct>& products() UMBRA_LIFETIMEBOUND {
    return products_;
  }
  [[nodiscard]] std::span<const FrameProduct> products() const
      UMBRA_LIFETIMEBOUND {
    return products_;
  }

  // Hold holds the frame from the devices. It keeps `renders`, one per
  // product in the products' order, for `pipeline`, which outlives the frame.
  // Hand then adds the frame to the pipeline, once the frame before is
  // finished. So the devices commit the frame only when asked, while the
  // frame before renders. The pipeline tells the frame as each device commits
  // it and as each product moves on (ProductEvents). Hand does nothing for a
  // frame not held, or already handed. Hold is called at most once, after
  // Adopt.
  void Hold(device::pipeline::FramePipeline& pipeline
                UMBRA_LIFETIME_CAPTURE_BY_THIS,
            std::vector<device::pipeline::ProductRender> renders);
  void Hand();
  // Whether the frame is handed, so the devices commit and render it.
  [[nodiscard]] bool IsHanded() const { return handed_ == Handed::kYes; }
  // Whether the frame is held and not handed yet.
  [[nodiscard]] bool IsHeld() const {
    return pipeline_ != nullptr && handed_ == Handed::kNo;
  }

  // Moves `device` to the frame, on the device's thread. The device commits
  // the change set, and the commit is timed and counted. A device that runs
  // out of memory as it commits (kResourceExhausted) sits the frame out. It
  // counts as committed. Such a device sits out the rest of the run too. It
  // is retired, and every later frame fails its commit with
  // kResourceExhausted at once, without giving it the change set.
  [[nodiscard]] std::expected<void, base::core::Error> Commit(
      device::pipeline::Device& device) override;
  // Records that `device` sits the frame out without a commit: it failed as
  // it rendered an earlier frame. It counts as committed, and as sitting
  // out.
  void SitsOut(device::pipeline::Device& device) override;
  // The ProductEvents overrides. Each tells the product's render pass.
  // Finished also keeps how the product ended.
  void Started(base::quantity::ProductIndex product) override;
  void Oldest(base::quantity::ProductIndex product) override;
  void Finished(base::quantity::ProductIndex product,
                device::pipeline::ProductEnd end,
                std::chrono::steady_clock::time_point returned) override;

 private:
  friend class FramesInProgress;

  // Whether the host copies that the change set views are freed.
  enum class HostCopies : std::uint8_t { kHeld, kFreed };

  // Waits until every device has committed the frame, or never will. Then it
  // frees the host copies, if the frame has not freed them. It does nothing
  // for a frame held and not handed, because no device has its change set
  // yet. It works only for the frame begun last, because the frame pipeline
  // waits on the frame it was given last.
  void AwaitCommitted();
  // Frees the host copies once. Further calls do nothing.
  void FreeHostCopies() UMBRA_EXCLUDES(host_copies_mutex_);

  // The object that made the frame, which outlives it.
  FramesInProgress* owner_;
  // The frame's figures. Its phases fill them as each phase ends. See
  // Session::statistics.
  contract::metric::FrameStatistics statistics_;
  // See StartCommit. It is null before StartCommit.
  std::unique_ptr<CommitTally> commit_;
  // The render settings that the frame's commit gave. They stay on the host.
  delegate::RenderSettings settings_;
  // The frame parameters that the frame's commit gave. Its render passes read
  // them.
  contract::product::FrameParameters parameters_;
  // The change set that every device commits as it moves to the frame. It
  // views the host copies until they are freed.
  std::shared_ptr<const contract::prim::ChangeSet> changes_;
  // The frame's products, in the render settings' order.
  std::vector<FrameProduct> products_;
  // What the frame pipeline renders, one per product. See Hold.
  std::vector<device::pipeline::ProductRender> renders_;
  // The pipeline that the frame is held for, or handed to. It is null until
  // Hold.
  device::pipeline::FramePipeline* UMBRA_NULLABLE pipeline_ = nullptr;
  // Whether the frame is added to pipeline_.
  enum class Handed : std::uint8_t { kNo, kYes };
  Handed handed_ = Handed::kNo;
  // Guards host_copies_. The last device to commit frees the host copies on
  // its thread. The calling thread frees them when no device will.
  std::mutex host_copies_mutex_;
  // See HostCopies.
  HostCopies host_copies_ UMBRA_GUARDED_BY(host_copies_mutex_) =
      HostCopies::kHeld;
};

// The most frames in progress at once. One is the frame the devices render.
// The other is the frame the host syncs ahead, held from the devices until
// the first is finished.
inline constexpr std::size_t kFramesInProgress = 2;

// The frames in progress of a session, the oldest first, kFramesInProgress
// at most. The calling thread begins, finishes and ends each frame, in that
// order. For the whole run, the frames keep which devices ran out of memory
// as they committed a frame (FrameInProgress::Commit).
//
// Such a device sits out the rest of the run, not only the one frame:
//
// - Its commit stopped halfway, so it holds a part of the frame's render
//   data.
// - The next frame's change set gives only what changed since the frame that
//   the device missed.
// - To render again, the device would need every prim whole, as on a first
//   frame. Nothing on the host holds that by then. The host copies are freed
//   once every device has committed a frame, a device that sat it out
//   counted (docs/adr/0013-devices-render-from-their-own-memory.md). The next
//   sync converts only the prims that changed.
// - With the same scene, a device that did not fit one frame is likely not
//   to fit the next either.
class FramesInProgress {
 public:
  // Frames rendered on `devices`, which outlive the object.
  // `free_host_copies` frees the host copies of every prim
  // (RenderDelegate::FreeHostCopies). It may run on a device's thread, while
  // the calling thread runs no frame's sync.
  FramesInProgress(std::span<device::pipeline::Device* const> devices
                       UMBRA_LIFETIME_CAPTURE_BY_THIS,
                   std::function<void()> free_host_copies);
  FramesInProgress(const FramesInProgress&) = delete;
  FramesInProgress& operator=(const FramesInProgress&) = delete;
  FramesInProgress(FramesInProgress&&) = delete;
  FramesInProgress& operator=(FramesInProgress&&) = delete;
  ~FramesInProgress();

  // Begins the frame at `time_code` before its sync. An empty `time_code` is
  // the default time. Begin first waits until every device has committed the
  // frame begun last, if any, or never will. Then it frees the host copies
  // that the frame's change set views, if they are not freed yet. The sync
  // may then rewrite them. Begin fails with kInternal in two cases:
  //
  // - kFramesInProgress frames are in progress, so the next frame waits
  //   until the oldest has ended (End);
  // - the frame begun last is held from the devices.
  [[nodiscard]] std::expected<FrameInProgress*, base::core::Error> Begin(
      std::optional<base::quantity::TimeCode> time_code) UMBRA_EXCLUDES(mutex_);

  // The frame begun last. It is null when no frame is in progress.
  [[nodiscard]] FrameInProgress* UMBRA_NULLABLE Newest() UMBRA_EXCLUDES(mutex_);
  // Waits until every device has committed the frame begun last, or never
  // will. Then it frees the host copies that the frame's change set views.
  // It returns at once when no frame is in progress.
  void AwaitNewestCommitted() UMBRA_EXCLUDES(mutex_);
  // How many frames in progress are not finished.
  [[nodiscard]] std::size_t Unfinished() const UMBRA_EXCLUDES(mutex_);
  // Finishes the oldest frame not finished, and returns it so that its
  // products can be finished. It returns null when every frame in progress
  // is finished.
  [[nodiscard]] FrameInProgress* UMBRA_NULLABLE FinishNext()
      UMBRA_EXCLUDES(mutex_);
  // Ends the oldest frame, once it is finished. End destroys the frame and
  // everything it owns. It does nothing when the oldest frame is not
  // finished.
  void End() UMBRA_EXCLUDES(mutex_);

 private:
  friend class FrameInProgress;

  // Whether a frame's products are finished.
  enum class Stage : std::uint8_t { kRendering, kFinished };

  // A frame in progress, and what the frames keep of it under the lock.
  struct Entry {
    // See Stage.
    Stage stage = Stage::kRendering;
    // The frame. It is never null.
    std::unique_ptr<FrameInProgress> frame;
  };

  // Whether a device takes the frames' change sets. A retired device ran out
  // of memory as it committed one, and sits out the rest of the run.
  enum class Standing : std::uint8_t { kInRun, kRetired };

  // Retires `device`, one of devices_, for the rest of the run.
  void Retire(const device::pipeline::Device& device)
      UMBRA_EXCLUDES(standings_mutex_);
  // Whether `device`, one of devices_, is retired.
  [[nodiscard]] bool IsRetired(const device::pipeline::Device& device) const
      UMBRA_EXCLUDES(standings_mutex_);

  // The devices every frame commits to and renders on.
  std::span<device::pipeline::Device* const> devices_;
  // See the constructor.
  std::function<void()> free_host_copies_;
  // Guards standings_. Each device's thread reads and writes only its own
  // standing, but the devices share one vector.
  mutable std::mutex standings_mutex_;
  // The standing of each device, in the devices' order.
  std::vector<Standing> standings_ UMBRA_GUARDED_BY(standings_mutex_);
  // Guards everything below.
  mutable std::mutex mutex_;
  // The frames in progress, the oldest first.
  std::deque<Entry> frames_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
