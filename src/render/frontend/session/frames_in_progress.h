// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frames in progress of a session: the frame that the devices render, and
// the one that the host syncs ahead (GLOSSARY.md, "Frame in progress"). Each is
// one object, which owns everything that the frame holds until it ends.
//
// The problem. A frame passes through many hands. The host syncs it. Each
// device commits it, on a thread of its own. Later the devices render it, and
// the host finishes it. Meanwhile the host already syncs the next frame, which
// needs some of the same memory. Something has to know what belongs to which
// frame, and when each part may go.
//
// The memory shared from frame to frame is the host copies: what the prims of
// the stage converted themselves into at the sync
// (include/umbra/render/frontend/scene/host_copy.h). Each prim has one, and the
// next sync writes over it. The change set, the list of what a commit changes,
// does not copy that data. It holds views, which point into the host copies. If
// the next sync began while a device was still committing, that device could
// read half of one frame and half of the other.
//
// The solution. Each frame is one object, a FrameInProgress. The session and
// the render task reach a frame only through it. It owns:
//
// - its commit: the change set, and the phase and the figures of the commit
//   (include/umbra/render/frontend/delegate/hydra.h);
// - the render settings and the frame parameters that its commit gave. The
//   frame's render passes read them;
// - its products (FrameProduct). Each has its render pass, its render buffers,
//   and the render pass state that binds the two. The render task creates them
//   for the frame (src/render/frontend/session/render_task.h). Each product
//   also records how the devices ended it;
// - its statistics.
//
// The session makes the object before the sync, so that the sync and the
// commit can fill it. It destroys the object once the frame is finished. All
// that the object owns lives until then. The host copies go sooner:
//
//                 Begin sync   Hand   commits    render      End
//   the frame     ├──────────────────────────────────────────┤
//   change set               ├───────────────────────────────┤
//   host copies         ├────────────────────┤
//                                            ▲
//                              the last device has committed
//
// Who frees the host copies. The frame itself does, so no caller has to
// remember it:
//
// 1. Most often, every device commits the frame. The last one to do so frees
//    the host copies, on its own thread.
// 2. Sometimes a device never commits the frame. The frame may never be handed
//    to the devices, its commit may fail, or the render may halt. Then the
//    frame frees the host copies as the next frame begins, once no device can
//    still read them. That is before the next sync writes over them.
//
// At most two frames. The devices render frame N while the host syncs frame
// N+1 (docs/adr/0036-frames-render-one-after-another.md). The host holds frame
// N+1 from the devices until N is finished and the session commits N+1. So no
// more than kFramesInProgress frames, two, are in progress. FramesInProgress
// refuses to begin a third. The frames are finished in the order they began.
//
// How a frame learns what the devices do. The frame pipeline drives the devices
// (include/umbra/device/pipeline/frame_render.h). It tells the frame as each
// device commits it. It also tells the frame as each product starts, becomes
// the oldest one not finished, and is finished (ProductEvents).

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

#include "learning_render.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/learning.h"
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

// Counts the devices that have committed one frame, and keeps the figures of
// their commits. It is defined in the source.
class CommitTally;

// The render buffers of a rendered product, which its partial films merge
// into. The product has one buffer per render var, in the vars' order. A
// product to be denoised then has one more buffer for each input of the
// denoiser (color, normal, albedo) that it has no var of. The coordinator node
// denoises from those inputs.
using ProductBuffers = std::vector<std::unique_ptr<delegate::RenderBuffer>>;

// One render product of a frame in progress, as the render task prepares it.
struct FrameProduct {
  // The product's render pass, which prepares it.
  std::shared_ptr<delegate::RenderPass> pass;
  // The product's render buffers, which the partial films' merges write into.
  // They are set to 0 as they are created.
  ProductBuffers buffers;
  // The render pass state, Hydra's list that says which buffer holds which
  // render var.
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
  // TakeCommitStatistics moves them out, and leaves them empty.
  // ReadCommitStatistics copies them.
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

  // Two steps give the frame to the devices, because the frame is ready while
  // they still render the one before:
  //
  // 1. Hold keeps what the devices will render: `renders`, one per product in
  //    the products' order. It also keeps `pipeline`, which outlives the
  //    frame, and `guidance`, which directs the frame's learning phase
  //    (src/render/frontend/session/learning_render.h) and outlives the
  //    frame's render, or null for a frame that renders with no field. The
  //    devices know nothing of the frame yet. Hold is called at most once,
  //    after Adopt.
  // 2. Hand adds the frame to the pipeline, once the frame before is finished.
  //    The devices then commit it and render it. Hand does nothing for a frame
  //    not held, or already handed.
  void Hold(device::pipeline::FramePipeline& pipeline
                UMBRA_LIFETIME_CAPTURE_BY_THIS,
            std::vector<device::pipeline::ProductRender> renders,
            contract::pass::FrameGuidance* UMBRA_NULLABLE guidance
                UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void Hand();
  // Whether the frame is handed, so the devices commit and render it.
  [[nodiscard]] bool IsHanded() const { return handed_ == Handed::kYes; }
  // Whether the frame is held and not handed yet.
  [[nodiscard]] bool IsHeld() const {
    return pipeline_ != nullptr && handed_ == Handed::kNo;
  }

  // Moves `device` to the frame, on the device's thread. The device commits
  // the change set, and the commit is timed and counted. A device that runs
  // out of memory as it commits (kResourceExhausted) sits the frame out, and
  // counts as committed. The frames also retire it, for the reasons that
  // FramesInProgress gives. A retired device gets no later change set: its
  // Commit fails with kResourceExhausted at once.
  [[nodiscard]] std::expected<void, base::core::Error> Commit(
      device::pipeline::Device& device) override;
  // Records that `device` sits the frame out without a commit: it failed as
  // it rendered an earlier frame. It counts as committed, and as sitting
  // out.
  void SitsOut(device::pipeline::Device& device) override;
  // Has `device` take part in the frame's learning phase, then hands it the
  // field of the render (LearningRender::Guide). A frame with no guidance
  // hands no field. Fails as the learning phase fails on the device.
  [[nodiscard]] std::expected<void, base::core::Error> Guide(
      device::pipeline::Device& device) override;
  // Stops the learning phase, so that no device waits in Guide.
  void Halted() override;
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
  // for a frame held and not handed, because the devices have yet to read
  // them. It works only for the frame begun last, because the frame pipeline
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
  // The frame's learning phase, which views renders_, or null for a frame
  // that renders with no field. See Hold.
  std::unique_ptr<LearningRender> learning_;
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
// order.
//
// Retired devices. The object also remembers, for the whole run, which devices
// ran out of memory as they committed a frame (FrameInProgress::Commit). Such a
// device is retired: it renders nothing more in the run. It cannot come back at
// the next frame, for these reasons:
//
// 1. Its commit stopped halfway. So it holds only a part of the frame. Say it
//    has the floor, and had no room for the trees.
// 2. The next change set gives only what changed since that frame. The trees
//    stand still, so they are not in it.
// 3. Nothing else could give the device the trees. The host copies are freed
//    once the other devices have committed
//    (docs/adr/0013-devices-render-from-their-own-memory.md), and the next sync
//    converts only the prims that changed.
//
// It would gain little anyway. A device that is too small for one frame is
// likely too small for the next frame of the same scene.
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
  // may then write over them. Begin fails with kInternal in two cases:
  //
  // - the frame begun last is held from the devices;
  // - kFramesInProgress frames are in progress. The oldest has to end first
  //   (End).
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

  // A frame in progress, with its stage.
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
