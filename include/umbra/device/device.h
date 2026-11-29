// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The interface every device implements
// (docs/adr/0013-devices-render-from-their-own-memory.md), the frame
// parameters a device receives for each render product besides its render
// data, and the counter devices take the product's tiles from
// (docs/adr/0014-frames-render-in-tiles-from-one-counter.md). This file
// owns the theory of devices, frames and tiles.
//
// A device is what a render runs on: the cores of one NUMA node, or one
// GPU. Reading memory across sockets, or over the PCIe bus, is slower than
// reading local memory, and a path tracer reads its geometry and textures
// at random, billions of times a frame. So every device
// renders as if it were a machine of its own: while it renders, its hot
// path reads only its own memory, its own copy of the render data, built
// from what it was given at the commit. A machine with two NUMA nodes and a
// GPU holds the render data three times, once in each device's memory.
//
// A render goes through two phases each frame. At the commit, the render
// delegate hands every device the change set, the prims added, updated and
// removed since the last commit (see include/umbra/device/change_set.h),
// and each device copies it into its own memory and builds or updates its
// render data (see include/umbra/device/accel_update.h). Then the render
// pass renders the frame's render products one at a time, giving every
// device the product's frame parameters: the shutter, the camera, the
// image, the samples per pixel and the render buffers to fill.
//
// Every device of the render works on the same render product at once, on
// different pixels. The product's data window is cut into tiles of
// kTileSize × kTileSize pixels, numbered row by row, and the devices take
// tiles from one shared atomic counter, the next tile to render. A device
// takes a batch of consecutive tiles with one fetch_add of the batch's
// size, renders them, and comes back for more until the counter passes the
// last tile. This balances the load without measuring anything: a device
// twice as fast comes back twice as often, and so renders twice the tiles,
// and the devices finish within about one batch of each other. A batch
// amortises the one atomic operation over many tiles, so the counter is
// touched once per batch, outside the hot path, and is the only data the
// devices share while a product renders. Each kind of device takes batches
// of its own size, large enough to fill its hardware.
//
// No tile depends on another: each sample counts for its own pixel only,
// with weight 1, since the pixel filter is sampled rather than splatted
// (see include/umbra/device/pixel_filter.h). A tile's pixels are final as
// soon as its device has rendered it, so the device copies the tile from
// its own film (see include/umbra/device/film.h) into the render buffers
// right away, without a lock, since no two devices render the same tile,
// and marks it finished. A display may then show it while the other tiles
// render (docs/adr/0015-tiles-reach-the-render-buffers-as-they-finish.md).
// The order in which tiles render does not change the image.

#ifndef UMBRA_DEVICE_DEVICE_H_
#define UMBRA_DEVICE_DEVICE_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// The interval a frame integrates, in frames relative to the frame: when the
// shutter opens and when it closes. Both are 0 when there is no motion blur.
// The motion samples of a prim that moves are equally spaced over it, the
// first when it opens and the last when it closes; a prim that does not move
// has one sample, at the frame. Each camera ray samples a time within it,
// which is what blurs what moves (see src/delegate/motion.h).
struct Shutter {
  // When the shutter opens, in frames relative to the frame: -0.25 opens a
  // quarter of a frame before it.
  double open = 0.0;
  // When the shutter closes, in frames relative to the frame.
  double close = 0.0;

  friend bool operator==(const Shutter&, const Shutter&) = default;
};

// A render var a device renders, and the render buffer it fills. The
// render buffer is host memory the render pass owns; every device writes
// the tiles it renders into it, and no two devices write the same pixel.
struct FilmVar {
  // The quantity the var holds (see include/umbra/device/image.h).
  VarSource source = VarSource::kColor;
  // The render buffer's pixels, float32: `channels` values per pixel of the
  // data window, the pixels row by row from its top left.
  std::span<float> pixels;
  // The values per pixel of the render buffer, at least 1: its channels in
  // the render product's file, which may be fewer or more than the var's
  // quantity has (see include/umbra/device/film.h).
  std::uint32_t channels = 1;
};

// What a device renders a render product with, besides its render data:
// everything that may change from one product to the next while the
// render data stays committed. It is valid during Device::Render only.
struct FrameParameters {
  // The interval the product integrates.
  Shutter shutter;
  // The camera it sees through: a camera the devices hold from the commits
  // (see include/umbra/device/camera_rays.h).
  CameraId camera{};
  // Its resolution, data window and how the aperture conforms to it (see
  // include/umbra/device/image.h).
  Image image;
  // Whether camera rays sample times within the shutter, or all take the
  // frame's instant.
  MotionBlur motion_blur = MotionBlur::kEnabled;
  // Whether camera rays sample the lens, or all leave from a pinhole.
  DepthOfField depth_of_field = DepthOfField::kEnabled;
  // The samples each pixel takes, at least 1: the number of camera rays
  // whose Monte Carlo estimate is the pixel's value (see
  // include/umbra/device/sampler.h).
  std::uint32_t samples_per_pixel = 1;
  // The render vars it renders, each into its render buffer.
  std::span<const FilmVar> vars;
};

// The width and height of a tile, in pixels: the tiles on the right and
// bottom edges of a data window that is not a multiple of it are smaller.
inline constexpr std::int32_t kTileSize = 64;

// The tiles of a render product's data window, and the counter devices take
// them from (docs/adr/0014-frames-render-in-tiles-from-one-counter.md): the
// window cut into tiles of kTileSize pixels, smaller on its right and bottom
// edges, numbered row by row from its top left. Devices take tiles in
// batches, one atomic add per batch, until none is left, and finish each
// tile once its pixels are in the render buffers, which counts it into the
// product's progress. One queue serves one render product: the render pass
// makes it as the product starts and gives it to every device.
class TileQueue {
 public:
  // The first tile of a batch, and the tile after its last: the half-open
  // range [first, end) of tile numbers.
  struct Batch {
    // The number of its first tile.
    std::uint64_t first = 0;
    // The number after its last tile, at most count().
    std::uint64_t end = 0;

    // Whether it holds no tile, which Take returns once the queue is
    // exhausted.
    [[nodiscard]] bool IsEmpty() const { return end <= first; }
  };

  // The queue of the tiles of `window`, whose devices count the tiles they
  // finish into `progress`, if any.
  //
  // Each device copies each tile it renders into the render buffers as soon
  // as the tile is rendered, then calls Finish: a tile IsFinished once its
  // pixels in the render buffers are final, which a display may read while
  // the other tiles render
  // (docs/adr/0015-tiles-reach-the-render-buffers-as-they-finish.md).
  explicit TileQueue(const PixelWindow& window,
                     core::ProgressPhase* UMBRA_NULLABLE progress = nullptr);

  // The number of tiles.
  [[nodiscard]] std::uint64_t count() const { return count_; }

  // The tiles taken: at most count(). It may grow while it is read, as
  // other threads take tiles.
  [[nodiscard]] std::uint64_t taken() const;

  // Takes the next `size` tiles, fewer at the end, none once every tile is
  // taken. Callable from any thread: no two calls return the same tile.
  [[nodiscard]] Batch Take(std::uint64_t size) [[clang::nonblocking]] {
    // Relaxed: the counter only hands out tile numbers, and publishes no
    // data another thread reads. Once it passes count(), later calls keep
    // adding to it and get nothing.
    const std::uint64_t first =
        next_.fetch_add(size, std::memory_order_relaxed);
    if (first >= count_) {
      return {.first = count_, .end = count_};
    }
    return {
        .first = first,
        .end = first + size < count_ ? first + size : count_,
    };
  }

  // The pixels of tile `tile`. Callable on the hot path: it neither
  // allocates nor locks.
  [[nodiscard]] PixelWindow TileWindow(std::uint64_t tile) const
      [[clang::nonblocking]];

  // Marks tile `tile` finished, its pixels in the render buffers final, and
  // counts it into the progress. Callable from any thread, once per tile, on
  // the hot path: it neither allocates nor locks.
  void Finish(std::uint64_t tile) [[clang::nonblocking]] {
    // Release: the tile's pixels, written into the render buffers before
    // it, are visible to any thread whose acquire load in IsFinished sees
    // the flag.
    std::span(finished_).subspan(tile, 1).front().store(
        1, std::memory_order_release);
    if (progress_ != nullptr) {
      progress_->Add(1);
    }
  }

  // Whether tile `tile` is finished: once it is, the pixels of its window in
  // the render buffers are final, and the thread that saw it may read them.
  [[nodiscard]] bool IsFinished(std::uint64_t tile) const {
    return std::span(finished_).subspan(tile, 1).front().load(
               std::memory_order_acquire) != 0;
  }

  // Takes batches of `size` tiles until none is left, and has `render`
  // render each, a Batch, into a std::expected<void, E>: it stops at the
  // first batch `render` fails to render, and returns its failure. It is the
  // loop every device renders a product with, on the thread that drives it;
  // `size` is that kind of device's batch size.
  template <typename Render>
  [[nodiscard]] std::invoke_result_t<const Render&, Batch> ForEachBatch(
      std::uint64_t size, const Render& render) {
    for (Batch batch = Take(size); !batch.IsEmpty(); batch = Take(size)) {
      if (auto rendered = render(batch); !rendered.has_value()) {
        return rendered;
      }
    }
    return {};
  }

 private:
  // The next tile to take, on a cache line of its own: every device's
  // thread writes it, and sharing its line with the fields below, which
  // are only read, would make each of those reads miss the cache after
  // every Take (false sharing).
  alignas(std::hardware_destructive_interference_size)
      std::atomic<std::uint64_t> next_{0};
  // The data window the tiles cut, in pixel coordinates.
  alignas(std::hardware_destructive_interference_size) PixelWindow window_;
  // The tiles in each row of tiles: the window's width over kTileSize,
  // rounded up.
  std::uint64_t columns_ = 0;
  // The tiles of the window, columns_ times the rows of tiles.
  std::uint64_t count_ = 0;
  // What Finish counts each tile into; null when nothing shows progress.
  // Not owned: it outlives the queue.
  core::ProgressPhase* UMBRA_NULLABLE progress_;
  // Whether each tile is finished, by tile number: 0 until Finish stores 1.
  // One byte per tile, allocated when the queue is made, outside the hot
  // path.
  std::vector<std::atomic<std::uint8_t>> finished_;
};

// What a device runs on, which its name starts with.
enum class DeviceKind : std::uint8_t {
  // A NUMA node's cores, rendering from that node's memory (see
  // include/umbra/core/cpu_topology.h).
  kCpu,
  // A GPU, rendering from its own memory.
  kGpu,
};

// The name of a device: "cpu<index>" for the CPU device of NUMA node
// `index`, "gpu<index>" for the device of the GPU of CUDA ordinal `index`.
[[nodiscard]] inline std::string DeviceName(DeviceKind kind, int index) {
  return std::format("{}{}", kind == DeviceKind::kCpu ? "cpu" : "gpu", index);
}

// A device: what a render runs on, which renders from its own memory only.
// The render pass calls Commit, then Render for each render product of the
// frame, never both at once; Render runs on every device at the same time,
// each on a host thread of its own.
class Device {
 public:
  Device() = default;
  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;
  Device(Device&&) = delete;
  Device& operator=(Device&&) = delete;
  virtual ~Device();

  // Its name ("cpu0", "gpu0"), as DeviceName makes it; messages and logs
  // name the device by it. It never changes.
  [[nodiscard]] virtual std::string_view name() const UMBRA_LIFETIMEBOUND = 0;

  // Copies what `changes` gives into its own memory and builds or updates
  // its render data from it, dropping what it built from the prims removed.
  // It reads `changes` only during the call. Fails with the cause when it
  // cannot: the render then stops.
  [[nodiscard]] virtual std::expected<void, core::Error> Commit(
      const ChangeSet& changes) = 0;

  // Renders the render product `frame` describes, from what it committed:
  // takes batches of tiles from `tiles` until none is left, renders them
  // into its own film, copies each tile into the render buffers of
  // `frame`'s vars as soon as it is rendered, and finishes it in `tiles`
  // (docs/adr/0015-tiles-reach-the-render-buffers-as-they-finish.md). Other
  // devices take the other tiles at the same time. Fails with the cause when
  // it cannot: the render then stops.
  [[nodiscard]] virtual std::expected<void, core::Error> Render(
      const FrameParameters& frame, TileQueue& tiles) = 0;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_DEVICE_H_
