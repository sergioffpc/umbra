// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a frame has rendered so far, as a checkpoint reads it from another
// thread than the render's: the frame in progress, each of its products
// pending, rendering or rendered, and, for the product rendering, its
// devices' films. What a checkpoint holds, and why, is in
// include/umbra/delegate/checkpoint.h.
//
// The render's thread tells the progress as the frame goes: its products
// as it starts, each product as it starts and ends rendering, and the
// frame as its files are written. The checkpoints' thread takes one: it
// asks the devices rendering for copies of their films, waits until each
// device that renders on this machine has made one or is done, then merges
// the copies, with the ranges of the passes each holds, and copies the
// render buffers of the products rendered. Neither thread waits for the
// other but for the short spans under the progress's lock.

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

#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"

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

// One device of the product rendering, as a checkpoint waits for it.
struct DeviceWatch {
  // See DeviceWait.
  DeviceWait wait = DeviceWait::kSkipped;
  // Whether its render has returned, set by its thread: it copies nothing
  // more.
  std::atomic<bool> done{false};
};

// The product rendering: what a checkpoint reads of its devices. Everything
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

// What a frame has rendered so far, shared between the render and a
// checkpoint's thread. Thread-safe.
class FrameProgress {
 public:
  // Starts the frame `frame`, none for the default time, of `products`, in
  // the settings' order, all pending.
  void BeginFrame(std::optional<double> frame,
                  std::vector<ProgressProduct> products) UMBRA_EXCLUDES(mutex_);

  // Starts rendering the `index`th product, from `rendering`.
  void BeginProduct(std::size_t index, const RenderingProduct& rendering)
      UMBRA_EXCLUDES(mutex_);

  // Ends the render of the `index`th product: its render buffers, `buffers`,
  // in the order of its vars, hold the mean of the passes of `ranges`; or,
  // with no ranges, it failed, and holds none. The buffers stay valid until
  // the next BeginFrame or EndFrame.
  void EndProduct(std::size_t index, std::optional<device::PassRanges> ranges,
                  std::vector<std::span<const float>> buffers)
      UMBRA_EXCLUDES(mutex_);

  // Ends the frame: its files are written, and nothing of it is in
  // progress any more. Its products stay known, for a checkpoint of the next
  // frame before it starts.
  void EndFrame() UMBRA_EXCLUDES(mutex_);

  // Keeps `files`, the files the devices hold besides the stage's layers,
  // for the checkpoints after it.
  void SetFiles(std::vector<std::string> files) UMBRA_EXCLUDES(mutex_);

  // The checkpoint of frame `frame`, the frame in progress of the run: when it
  // has started, the products rendered with their passes, the product
  // rendering with the passes its devices' copies hold, the others with
  // none; otherwise, every product of the frame before, with none. It waits,
  // without the lock, for the copies of the devices rendering, until each
  // device to wait for has made one or returned, or until `stop`. None
  // before any frame has started.
  [[nodiscard]] std::optional<CheckpointFrame> Checkpoint(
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
  };

  // The request a checkpoint raised of the product rendering.
  struct Raised {
    // The product's serial (serial_), so a wait can tell it has ended.
    std::uint64_t serial = 0;
    // The request's number.
    std::uint64_t request = 0;
  };

  // Raises a copy request of the product rendering, if any.
  [[nodiscard]] std::optional<Raised> Raise(std::optional<double> frame)
      UMBRA_EXCLUDES(mutex_);
  // Whether the wait for `raised` is over: the product it was raised of has
  // ended, or every device to wait for has made its copy or returned.
  [[nodiscard]] bool IsAnswered(const Raised& raised) UMBRA_EXCLUDES(mutex_);
  // The checkpoint of frame `frame` as it is now.
  [[nodiscard]] CheckpointFrame Build(std::optional<double> frame)
      UMBRA_EXCLUDES(mutex_);

  // Guards everything below.
  std::mutex mutex_;
  // Whether a frame has started and its files are not written yet.
  enum class FrameState : std::uint8_t { kEnded, kStarted };
  FrameState state_ UMBRA_GUARDED_BY(mutex_) = FrameState::kEnded;
  // The frame started last.
  std::optional<double> frame_ UMBRA_GUARDED_BY(mutex_);
  // Its products, in the settings' order; empty before the first frame.
  std::vector<Entry> entries_ UMBRA_GUARDED_BY(mutex_);
  // The product rendering, by its index, and what its devices give.
  std::optional<std::size_t> rendering_index_ UMBRA_GUARDED_BY(mutex_);
  std::optional<RenderingProduct> rendering_ UMBRA_GUARDED_BY(mutex_);
  // Counts the products started, so that a product rendering is told from
  // the next.
  std::uint64_t serial_ UMBRA_GUARDED_BY(mutex_) = 0;
  // See SetFiles.
  std::vector<std::string> files_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_FRAME_PROGRESS_H_
