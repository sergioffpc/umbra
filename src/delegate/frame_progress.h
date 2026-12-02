// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the frames in progress have rendered so far, as a checkpoint reads
// it from another thread than the render's: up to two frames, each of
// their products pending, rendering or rendered, and, for each product
// rendering, its devices' films. Several products render at once when a
// device that finds no pass left in one moves to the next, of its frame or
// of the next frame, while the others finish it
// (src/delegate/frame_render.h). What a checkpoint holds, and why, is in
// include/umbra/delegate/checkpoint.h.
//
// The render tells the progress as the frames go: a frame's products as it
// starts, each product as its first device starts it and as it ends, and
// the oldest frame as its files are written. The checkpoints' thread takes
// one: it asks the devices of every product rendering for copies of their
// films,
// waits until each device that renders on this machine has made one, is
// done with the product, or has not started it yet, then merges the
// copies, with the ranges of the passes each holds, and copies the render
// buffers of the products rendered. A copy carries the ranges of the
// passes it holds, so a device that starts the product after the wait adds
// to the checkpoint exactly the passes its copy holds, if it makes one.
// Neither thread waits for the other but for the short spans under the
// progress's lock.

#ifndef UMBRA_DELEGATE_FRAME_PROGRESS_H_
#define UMBRA_DELEGATE_FRAME_PROGRESS_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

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
  // It does not: the device copies its film only at the end of the product,
  // as Workers does for the workers' films.
  kSkipped,
  // It does: the device renders on this machine (device::Device::IsCounted),
  // so it copies its film when asked.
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

// What the frames in progress have rendered so far, shared between the
// render and a checkpoint's thread. Thread-safe.
class FrameProgress {
 public:
  // Starts the frame `frame`, none for the default time, of `products`, in
  // the settings' order, all pending, after the frames in progress, at most
  // one. Gives its number, counted from 0 in the order the frames begin,
  // by which its products are told.
  std::uint64_t BeginFrame(std::optional<double> frame,
                           std::vector<ProgressProduct> products)
      UMBRA_EXCLUDES(mutex_);

  // Starts rendering the `index`th product of the frame numbered `frame`,
  // from `rendering`, while other products may render too.
  void BeginProduct(std::uint64_t frame, std::size_t index,
                    const RenderingProduct& rendering) UMBRA_EXCLUDES(mutex_);

  // Ends the render of the `index`th product of the frame numbered `frame`:
  // its render buffers, `buffers`, in the order of its vars, hold the mean
  // of the passes of `ranges`; or, with no ranges, it failed, and holds
  // none. The buffers stay valid until the frame ends (EndFrame).
  void EndProduct(std::uint64_t frame, std::size_t index,
                  std::optional<device::PassRanges> ranges,
                  std::vector<std::span<const float>> buffers)
      UMBRA_EXCLUDES(mutex_);

  // Ends the oldest frame in progress: its files are written, and nothing
  // of it is in progress any more. The products of the frame begun last
  // stay known, for a checkpoint of the next frame before it starts.
  void EndFrame() UMBRA_EXCLUDES(mutex_);

  // Keeps `files`, the files the devices hold besides the stage's layers,
  // for the checkpoints after it.
  void SetFiles(std::vector<std::string> files) UMBRA_EXCLUDES(mutex_);

  // The checkpoint of the run, whose oldest frame not written is `frame`:
  // each frame in progress, the oldest first, with its products rendered
  // with their passes, each product rendering with the passes its devices'
  // copies hold, and the others with none; with no frame in progress,
  // `frame` alone, with the products of the frame begun last, with none.
  // It waits, without the lock, for the copies of the devices rendering,
  // until each device to wait for has made one, returned or not begun, or
  // until `stop`. Empty before any frame has begun.
  [[nodiscard]] std::vector<CheckpointFrame> Checkpoint(
      std::optional<double> frame, const std::stop_token& stop)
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

  // A frame in progress.
  struct InProgress {
    // Its number, as BeginFrame gave it.
    std::uint64_t number = 0;
    // Its time code.
    std::optional<double> frame;
    // Its products, in the settings' order.
    std::vector<Entry> entries;
  };

  // The request a checkpoint raised of a product rendering.
  struct Raised {
    // The product's frame's number, its index and its serial.
    std::uint64_t frame = 0;
    std::size_t index = 0;
    std::uint64_t serial = 0;
    // The request's number.
    std::uint64_t request = 0;
  };

  // Raises a copy request of every product rendering, if any.
  [[nodiscard]] std::vector<Raised> Raise() UMBRA_EXCLUDES(mutex_);
  // Raises a copy request of every product rendering of `in_progress`.
  [[nodiscard]] static std::vector<Raised> RaiseIn(
      const InProgress& in_progress);
  // The checkpoint of `in_progress` as it is now, without its files.
  [[nodiscard]] static CheckpointFrame CheckpointOf(
      const InProgress& in_progress);
  // The `index`th product of the frame numbered `frame`, if it is in
  // progress.
  [[nodiscard]] Entry* UMBRA_NULLABLE Find(std::uint64_t frame,
                                           std::size_t index)
      UMBRA_REQUIRES(mutex_);
  // Whether the wait for every one of `raised` is over: the product it was
  // raised of has ended, or each device to wait for has made its copy,
  // returned or not begun.
  [[nodiscard]] bool IsAnswered(std::span<const Raised> raised)
      UMBRA_EXCLUDES(mutex_);
  // Whether each device of `rendering` to wait for has made its copy for
  // request `request`, returned or not begun.
  [[nodiscard]] static bool IsAnswered(const RenderingProduct& rendering,
                                       std::uint64_t request);
  // The checkpoint as it is now, of the run whose oldest frame not written
  // is `frame`.
  [[nodiscard]] std::vector<CheckpointFrame> Build(std::optional<double> frame)
      UMBRA_EXCLUDES(mutex_);

  // Guards everything below.
  std::mutex mutex_;
  // The frames begun so far.
  std::uint64_t begun_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The frames in progress, the oldest first, at most two.
  std::deque<InProgress> frames_ UMBRA_GUARDED_BY(mutex_);
  // The products of the frame begun last, in the settings' order.
  std::vector<ProgressProduct> last_ UMBRA_GUARDED_BY(mutex_);
  // Counts the products started, so that a product rendering is told from
  // a later one of the same index.
  std::uint64_t serial_ UMBRA_GUARDED_BY(mutex_) = 0;
  // See SetFiles.
  std::vector<std::string> files_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_FRAME_PROGRESS_H_
