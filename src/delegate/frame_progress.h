// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a frame in progress has rendered so far, as a checkpoint reads it
// from another thread than the render's: each of its products pending,
// rendering or rendered, and, for each product rendering, its devices'
// films. Several products render at once when a device that finds no pass
// left in one moves to the next, of its frame or of the next frame, while
// the others finish it (src/delegate/frame_render.h). What a checkpoint
// holds, and why, is in include/umbra/delegate/checkpoint.h. Each frame in
// progress owns its progress (src/delegate/frames_in_progress.h).
//
// The render tells a frame's progress as the frame goes: its products as it
// starts, each product as its first device starts it and as it ends, and
// that the frame has ended once its files are written. The checkpoints'
// thread takes one from the progress of every frame in progress: it asks
// the devices of every product rendering for copies of their films, waits
// until each device that renders on this machine has made one, is done
// with the product, or has not started it yet, then merges the copies,
// with the ranges of the passes each holds, and copies the render buffers
// of the products rendered. A copy carries the ranges of the passes it
// holds, so a device that starts the product after the wait adds to the
// checkpoint exactly the passes its copy holds, if it makes one. Neither
// thread waits for the other but for the short spans under a progress's
// lock. The checkpoints' thread waits on the progress's bell
// (include/umbra/core/bell.h), which a device rings as it answers the
// request or returns, and the progress as a product or the frame ends.

#ifndef UMBRA_DELEGATE_FRAME_PROGRESS_H_
#define UMBRA_DELEGATE_FRAME_PROGRESS_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "umbra/core/bell.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/film.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// A var of a product that the devices render, as a checkpoint names it.
struct ProgressVar {
  // See CheckpointVar.
  std::string name;
  std::uint32_t channels = 1;
};

// A product of the frame, as it starts.
struct ProgressProduct {
  // Its file, resolution, data window and samples per pixel, as
  // CheckpointProduct has them.
  std::string file;
  std::array<std::int32_t, 2> resolution{};
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  std::uint32_t samples_per_pixel = 0;
  // The vars the devices render, in the order of its film's planes.
  std::vector<ProgressVar> vars;
};

// Whether a checkpoint waits for a device's copy of its film.
enum class DeviceWait : std::uint8_t {
  // It does not: the device answers no copy request
  // (device::Device::CanCopyOnRequest); it copies its film only at the
  // end of the product, as Workers does for the workers' films, or has none.
  kSkipped,
  // It does: the device answers a copy request, copying its film between
  // two batches when asked.
  kAwaited,
};

// One device of a product rendering, as a checkpoint waits for it.
struct DeviceWatch {
  // See DeviceWait.
  DeviceWait wait = DeviceWait::kSkipped;
  // Whether it has started rendering the product, set by its thread before
  // its first batch: until then its film holds nothing, and a checkpoint
  // does not wait for it.
  std::atomic<bool> begun{false};
  // Whether its render has returned, set by its thread: it copies nothing
  // more.
  std::atomic<bool> done{false};
};

// A product rendering: what a checkpoint reads of its devices. Everything
// it views outlives the render of the product, which ends it
// (FrameProgress::EndProduct) before any of it is destroyed.
struct RenderingProduct {
  // The devices' films, in their order, and how they lay out their planes.
  std::span<const device::HostFilm> films;
  const device::FilmLayout* layout;
  // What asks the devices for copies of their films.
  device::CopyRequest* copies;
  // Each device, in their order.
  std::span<const DeviceWatch> devices;
};

// What one frame in progress has rendered so far, shared between the
// render and a checkpoint's thread. Thread-safe.
class FrameProgress {
 public:
  // The request a checkpoint raised of one product rendering, which it
  // waits on.
  struct Raised {
    // The product's index, and the serial it started rendering with, so
    // that the wait tells it has ended.
    std::size_t index = 0;
    std::uint64_t serial = 0;
    // The request's number.
    std::uint64_t request = 0;
  };

  // The frame `frame`, none for the default time, of `products`, in the
  // settings' order, all pending.
  FrameProgress(std::optional<double> frame,
                std::vector<ProgressProduct> products);

  // Starts rendering the `index`th product, from `rendering`, while other
  // products may render too.
  void BeginProduct(std::size_t index, const RenderingProduct& rendering)
      UMBRA_EXCLUDES(mutex_);

  // Ends the render of the `index`th product: its render buffers,
  // `buffers`, in the order of its vars, hold the mean of the passes of
  // `ranges`; or, with no ranges, it failed, and holds none. The buffers
  // stay valid until the frame ends (End).
  void EndProduct(std::size_t index, std::optional<device::PassRanges> ranges,
                  std::vector<std::span<const float>> buffers)
      UMBRA_EXCLUDES(mutex_);

  // Ends the frame: its files are written, or it is destroyed. It views
  // nothing from then on, and a checkpoint leaves it out.
  void End() UMBRA_EXCLUDES(mutex_);

  // See answers_; it lasts as long as the progress.
  [[nodiscard]] core::Bell& answers() UMBRA_LIFETIMEBOUND { return answers_; }

  // Raises a copy request of every product rendering, for a checkpoint;
  // none once the frame has ended.
  [[nodiscard]] std::vector<Raised> Raise() UMBRA_EXCLUDES(mutex_);

  // Whether the wait for every one of `raised`, which Raise gave, is over:
  // the frame or the product it was raised of has ended, or each device to
  // wait for has made its copy, returned or not begun.
  [[nodiscard]] bool IsAnswered(std::span<const Raised> raised)
      UMBRA_EXCLUDES(mutex_);

  // The frame as a checkpoint holds it now, without the files the devices
  // hold: its products rendered with their passes, each product rendering
  // with the passes its devices' copies hold, and the others with none.
  // None once the frame has ended.
  [[nodiscard]] std::optional<CheckpointFrame> Checkpoint() const
      UMBRA_EXCLUDES(mutex_);

 private:
  // Where a product is in the frame.
  enum class Stage : std::uint8_t {
    // Not started, or failed: it holds no pass.
    kPending,
    // Its devices render it.
    kRendering,
    // Its render buffers hold its passes.
    kRendered,
  };

  // A product and where it is.
  struct Entry {
    // As BeginFrame gave it.
    ProgressProduct product;
    // See Stage.
    Stage stage = Stage::kPending;
    // Rendered: the passes its buffers hold, and the buffers.
    device::PassRanges ranges;
    std::vector<std::span<const float>> buffers;
    // Rendering: what its devices give.
    std::optional<RenderingProduct> rendering;
    // The serial (serial_) it started rendering with, so a wait can tell it
    // has ended.
    std::uint64_t serial = 0;
  };

  // The `index`th product, if there is one and the frame has not ended.
  [[nodiscard]] Entry* UMBRA_NULLABLE Find(std::size_t index)
      UMBRA_REQUIRES(mutex_);
  // Whether each device of `rendering` to wait for has made its copy for
  // request `request`, returned or not begun.
  [[nodiscard]] static bool IsAnswered(const RenderingProduct& rendering,
                                       std::uint64_t request);

  // The frame's time code.
  std::optional<double> frame_;
  // What every copy request of the frame's products rings as a device
  // answers it (device::CopyRequest), and the progress as a product or the
  // frame ends: what a checkpoint waits on.
  core::Bell answers_;
  // Guards everything below.
  mutable std::mutex mutex_;
  // Its products, in the settings' order.
  std::vector<Entry> entries_ UMBRA_GUARDED_BY(mutex_);
  // Counts the products started, so that a product rendering is told from
  // a later one of the same index.
  std::uint64_t serial_ UMBRA_GUARDED_BY(mutex_) = 0;
  // Whether the frame is in progress, or has ended (End).
  enum class FrameStage : std::uint8_t { kInProgress, kEnded };
  // See FrameStage.
  FrameStage frame_stage_ UMBRA_GUARDED_BY(mutex_) = FrameStage::kInProgress;
};

// Waits, holding no lock, for the copies of the films of every product
// rendering of `frames`, the progress of each frame in progress: raises a
// copy request of each, then waits until each device to wait for has made
// one, returned or not begun, or its product or frame has ended, or until
// `stop`; woken by each frame's bell (FrameProgress::answers).
void AwaitCopies(std::span<const std::shared_ptr<FrameProgress>> frames,
                 const std::stop_token& stop);

// The checkpoint of the run whose oldest frame not written is `frame`, from
// `frames`, the progress of each frame in progress, the oldest first: each
// frame that has not ended, as FrameProgress::Checkpoint gives it; with
// none, `frame` alone, with the products of `last`, those of the frame
// begun last, with no pass and no file. Every frame holds the size and
// modification time of `files`, the files the devices hold besides the
// stage's layers, read last. Empty when `last` is null: no frame has begun.
// AwaitCopies first, so that the products rendering hold the passes their
// devices have rendered by then.
[[nodiscard]] std::vector<CheckpointFrame> CheckpointOf(
    std::span<const std::shared_ptr<FrameProgress>> frames,
    const std::vector<ProgressProduct>* UMBRA_NULLABLE last,
    std::span<const std::string> files, std::optional<double> frame);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_FRAME_PROGRESS_H_
