// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The interface every device implements
// (docs/adr/0013-devices-render-from-their-own-memory.md), the frame
// parameters a device receives for each render product besides its render
// data, the counter devices take the product's sample passes from, and the
// films they hand the host
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). This
// file owns the theory of devices, frames and sample passes.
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
// image, the samples per pixel and the render vars to fill.
//
// Every device of the render works on the same render product at once, on
// different samples of every pixel. A sample pass is one sample of every
// pixel of the data window, and pass s draws sample s of each pixel's
// sequence (see include/umbra/device/sampler.h), so a pass computes the
// same whichever device renders it. The devices take passes from one shared
// atomic counter, the next pass to render: a device takes a batch of
// consecutive passes with one fetch_add of the batch's size, renders them,
// and comes back for more until the counter reaches the product's samples
// per pixel; the last batch is cut there, so the product renders exactly
// the samples it asks for. This balances the load without measuring
// anything: a device twice as fast comes back twice as often, and so renders
// twice the passes, and the devices finish within about one batch of each
// other. A batch amortises the one atomic operation over every pixel of
// several passes, so the counter is touched once per batch, outside the hot
// path, and is the only data the devices share while a product renders.
// Each kind of device takes batches of its own size, large enough to fill
// its hardware.
//
// Each sample counts for its own pixel only, with weight 1, since the pixel
// filter is sampled rather than splatted (see
// include/umbra/device/pixel_filter.h). So a pixel's value is the mean of
// its samples, whatever device drew them, and each device's film holds the
// running mean of the samples it has rendered, with its count of passes (see
// include/umbra/device/film.h). Once the counter is exhausted, each device
// hands its film to the host, and the render pass merges the films into the
// render buffers: each value the mean of the devices' means weighted by
// their counts, which is the mean of all the samples. It merges them in a
// fixed order, so the same counts give the same image; one device gives the
// same image bit for bit from run to run. A display, when there is one, has
// each device also copy its film to the host after every batch, and shows
// the merge of those copies while the passes go.

#ifndef UMBRA_DEVICE_DEVICE_H_
#define UMBRA_DEVICE_DEVICE_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <mutex>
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
#include "umbra/device/commit_figures.h"
#include "umbra/device/film.h"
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
// render buffer is host memory the render pass owns, which no device
// writes: the render pass merges the devices' films into it (MergeFilms).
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

// When a device copies its film to the host while it renders a product.
enum class FilmMirroring : std::uint8_t {
  // Once, after its last batch, for the merge: a render without a display
  // copies no film before it.
  kAtTheEnd,
  // After every batch, for a display to show the passes rendered so far;
  // the copy after the last batch is the one the merge reads.
  kEveryBatch,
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
  // The render vars it renders, each a plane of its film.
  std::span<const FilmVar> vars;
  // When it copies its film to the host.
  FilmMirroring mirroring = FilmMirroring::kAtTheEnd;
};

// One batch of passes a device rendered, as it recorded it: what a trace
// of the render lists once the render has returned.
struct BatchRecord {
  // The number of its first pass.
  std::uint32_t first = 0;
  // Its passes.
  std::uint32_t passes = 0;
  // Its time on the device's thread: from taking it to the end of its
  // render, its film's copy for a display included.
  std::chrono::steady_clock::duration time{};
};

// The batches one device renders of a product, recorded into records
// allocated before its first batch, in the device's own memory: a device
// renders at most one batch per pass, since a batch holds at least one, so
// a log as large as the product's samples per pixel never fills. The host
// sizes the log; the device allocates its records, as PassCounter::
// ForEachBatch starts, on the thread that drives it, which on a CPU device
// runs in its arena, so the records lie on its NUMA node
// (docs/adr/0013-devices-render-from-their-own-memory.md). Recording a
// batch is two reads of the clock and a store into those records, which the
// host reads once the device has returned
// (docs/adr/0023-phases-are-timed-and-reported.md); a log of no capacity
// records nothing and reads no clock, for a render nobody traces.
class BatchLog {
 public:
  // A log that records nothing.
  BatchLog() = default;
  // A log of room for `capacity` batches, which Allocate allocates.
  explicit BatchLog(std::size_t capacity) : capacity_(capacity) {}

  // Whether it records the batches: whether it has room for any.
  [[nodiscard]] bool IsRecording() const [[clang::nonblocking]] {
    return capacity_ > 0;
  }

  // Allocates and first touches its records on the calling thread, once,
  // before the device's first batch: what the thread first touches lies in
  // the memory the thread is bound to. Does nothing once they are
  // allocated, or for a log that records nothing.
  void Allocate() {
    if (records_.size() < capacity_) {
      records_.resize(capacity_);
    }
  }

  // Keeps `record` after those already kept; drops it once full, or before
  // Allocate.
  void Record(const BatchRecord& record) [[clang::nonblocking]] {
    if (count_ < records_.size()) {
      std::span(records_).subspan(count_, 1).front() = record;
      ++count_;
    }
  }

  // The batches recorded, in the order the device rendered them.
  [[nodiscard]] std::span<const BatchRecord> records() const
      UMBRA_LIFETIMEBOUND {
    return std::span(records_).first(count_);
  }

 private:
  // The batches it has room for: the product's samples per pixel, or 0.
  std::size_t capacity_ = 0;
  // Every record it has room for, empty until Allocate.
  std::vector<BatchRecord> records_;
  // How many of `records_` are kept.
  std::size_t count_ = 0;
};

// Where a worker's devices take their passes from: the blocks of passes its
// coordinator hands it, from the coordinator's own counter, over the
// network (docs/adr/0022-remote-devices-are-reached-over-tcp.md). A block
// is a range of consecutive passes, and blocks follow one another in no
// order, so a feed hands its devices batches from the block it holds, and
// waits for the next when none is at hand.
class PassFeed {
 public:
  PassFeed() = default;
  PassFeed(const PassFeed&) = delete;
  PassFeed& operator=(const PassFeed&) = delete;
  PassFeed(PassFeed&&) = delete;
  PassFeed& operator=(PassFeed&&) = delete;
  virtual ~PassFeed() = default;

  // The next `size` consecutive passes, fewer at the end of a block, none
  // once the product has no pass left for this feed. It may wait for a
  // block to arrive, between two batches, outside the hot path. Callable
  // from any thread: no two calls return the same pass.
  [[nodiscard]] virtual PassBatch Take(std::uint32_t size) = 0;
};

// What waits for a coordinator's counter to be spent (PassCounter::IsSpent)
// and is told when a device of the coordinator's may have spent it: having
// found no new pass to take, it has taken its batch from the returned ranges,
// or found none. Every other change of the counter's, a block taken, counted
// or returned, is made by whoever waits, which then needs no telling. On a
// coordinator, Workers is the one (include/umbra/remote/workers.h).
class PassWatcher {
 public:
  PassWatcher() = default;
  PassWatcher(const PassWatcher&) = delete;
  PassWatcher& operator=(const PassWatcher&) = delete;
  PassWatcher(PassWatcher&&) = delete;
  PassWatcher& operator=(PassWatcher&&) = delete;
  virtual ~PassWatcher() = default;

  // The counter may now be spent. Called on the thread of the device,
  // outside the hot path, with no lock of the counter's held, so that it
  // may take a lock of its own and call the counter under it.
  virtual void OnCounterChanged() = 0;
};

// The passes of a render product, and the counter devices take them from
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md): the
// passes numbered from 0 to the product's samples per pixel, which devices
// take in batches, one atomic add per batch, until none is left, counting
// each batch into the product's progress once it is rendered. One counter
// serves one render product: the render pass makes it as the product
// starts and gives it to every device. On a worker, a counter is fed by a
// PassFeed instead, and its devices take their batches from the blocks of
// the coordinator's counter.
//
// On a coordinator, the counter also hands out blocks for its workers
// (include/umbra/remote/blocks.h), and keeps a list of returned ranges:
// passes of blocks that a worker that left did not render. A block is
// held from the moment it is taken until the coordinator has counted its
// passes as rendered or returned, since until then any of them may come
// back. A block takes a returned range before new passes; a device of the
// coordinator takes new passes first, then returned ranges once the
// counter is exhausted, and waits there while a block is held, so that a
// range returned after its last batch is still rendered. So every pass is
// rendered once: taken once from the counter, and once more only after
// being returned unrendered.
//
// Its fields fall in three groups, each starting a cache line, against
// false sharing (see next_): the padding that leaves is deliberate.
// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding): see above.
class PassCounter {
 public:
  // The counter of `samples_per_pixel` passes, at least 1, whose devices
  // count the passes they render into `progress`, if any.
  explicit PassCounter(std::uint32_t samples_per_pixel,
                       core::ProgressPhase* UMBRA_NULLABLE progress = nullptr);
  // The counter of a worker's devices, whose batches ForEachBatch takes
  // from `feed`, which outlives it, rather than from its own count of
  // `samples_per_pixel` passes, which then stays untaken.
  PassCounter(std::uint32_t samples_per_pixel,
              PassFeed& feed UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // The number of passes: the product's samples per pixel.
  [[nodiscard]] std::uint32_t count() const { return count_; }

  // The passes taken: at most count(). It may grow while it is read, as
  // other threads take passes.
  [[nodiscard]] std::uint32_t taken() const;

  // Takes the next `size` passes, fewer at the end, none once every pass
  // is taken. Callable from any thread: no two calls return the same pass.
  [[nodiscard]] PassBatch Take(std::uint32_t size) [[clang::nonblocking]] {
    // Relaxed: the counter only hands out pass numbers, and publishes no
    // data another thread reads. Once it passes count(), later calls keep
    // adding to it and get nothing; 64 bits keep it from wrapping around.
    const std::uint64_t first =
        next_.fetch_add(size, std::memory_order_relaxed);
    if (first >= count_) {
      return {.first = count_, .end = count_};
    }
    const std::uint64_t end = first + size;
    return {
        .first = static_cast<std::uint32_t>(first),
        .end = end < count_ ? static_cast<std::uint32_t>(end) : count_,
    };
  }

  // Takes a block of `size` passes, at least 1, for a worker: the first
  // passes of a returned range when there is one, else new passes, as Take
  // cuts them. The block is held until Count and Return account for all
  // of its passes. Empty when no pass is at hand, which leaves the counter
  // spent only when IsSpent says so: a block held may still come back.
  // Callable from any thread, outside the hot path: it takes a lock.
  [[nodiscard]] PassBatch TakeBlock(std::uint32_t size)
      UMBRA_EXCLUDES(returns_mutex_);

  // Gives back `range`, passes of a held block that its worker did not
  // render and returned, for the next block or device to take. They are
  // held no more; returning more passes than are held ends the process, as
  // Count. It allocates, outside the hot path.
  void Return(PassBatch range) UMBRA_EXCLUDES(returns_mutex_);

  // Counts `passes` that a worker rendered into the progress, if any, and
  // as held no more: the coordinator counts a worker's passes as the
  // worker reports them, since its devices take no batch from this
  // counter. Counting more passes than are held is a fault of the caller's
  // accounting, which ends the process with a fatal message.
  void Count(std::uint64_t passes) UMBRA_EXCLUDES(returns_mutex_);

  // Whether no pass is left to hand out, now or later: every pass taken,
  // none returned, and no block held. It may stop being so only through
  // TakeBlock and Return, which a spent counter gives nothing to.
  [[nodiscard]] bool IsSpent() const UMBRA_EXCLUDES(returns_mutex_);

  // Holds no block any more: no pass held will come back, as when the
  // workers' render has stopped, so no device waits for one.
  void ForgetHeld() UMBRA_EXCLUDES(returns_mutex_);

  // Tells `watcher`, which outlives the counter, whenever a device of the
  // counter's may have spent it, from then on. Callable from any thread,
  // while the devices take their batches.
  void Watch(PassWatcher& watcher UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    // Release, so that a device that sees the watcher sees it whole.
    watcher_.store(&watcher, std::memory_order_release);
  }

  // Allocates `log`'s records, then takes batches of `size` passes until
  // none is left, from its feed when it has one, and has `render` render
  // each, a PassBatch, into a std::expected<void, E>, then records it into
  // `log`, when it records, and counts it into the progress: it stops at
  // the first batch `render` fails to render, and returns its failure. It is
  // the loop every device renders a product with, on the thread that drives
  // it, in the device's own memory; `size` is that kind of device's batch
  // size.
  template <typename Render>
  [[nodiscard]] std::invoke_result_t<const Render&, PassBatch> ForEachBatch(
      std::uint32_t size, BatchLog& log, const Render& render) {
    log.Allocate();
    const bool recording = log.IsRecording();
    for (PassBatch batch = Next(size); !batch.IsEmpty(); batch = Next(size)) {
      const auto start = recording ? std::chrono::steady_clock::now()
                                   : std::chrono::steady_clock::time_point();
      if (auto rendered = render(batch); !rendered.has_value()) {
        return rendered;
      }
      if (recording) {
        log.Record({
            .first = batch.first,
            .passes = batch.size(),
            .time = std::chrono::steady_clock::now() - start,
        });
      }
      if (progress_ != nullptr) {
        progress_->Add(batch.size());
      }
    }
    return {};
  }

 private:
  // The next batch of `size` passes, from the feed when there is one, else
  // from the counter itself, then from its returned ranges.
  [[nodiscard]] PassBatch Next(std::uint32_t size) {
    if (feed_ != nullptr) {
      return feed_->Take(size);
    }
    const PassBatch batch = Take(size);
    return batch.IsEmpty() ? TakeReturned(size) : batch;
  }

  // A batch of `size` passes from the returned ranges, once every pass of
  // the counter is taken: waits while none is returned and a block is
  // held, and is empty once none is held. Tells the watcher, if any, once
  // it has the batch.
  [[nodiscard]] PassBatch TakeReturned(std::uint32_t size)
      UMBRA_EXCLUDES(returns_mutex_);
  // Takes `passes` off those held, ending the process with a fatal message
  // naming `what` when fewer are held: the accounting has gone wrong, and
  // a pass would be rendered twice or never.
  void Release(std::uint64_t passes, std::string_view what)
      UMBRA_REQUIRES(returns_mutex_);
  // Cuts the first `size` passes, at least 1, from the last returned range,
  // which there is.
  [[nodiscard]] PassBatch CutReturned(std::uint32_t size)
      UMBRA_REQUIRES(returns_mutex_);

  // The next pass to take, on a cache line of its own: every device's
  // thread writes it, and sharing its line with count_, progress_ and
  // feed_, which the devices read with every batch, would make each of
  // those reads miss the cache after every Take (false sharing).
  alignas(std::hardware_destructive_interference_size)
      std::atomic<std::uint64_t> next_{0};
  // The passes of the product; with progress_ and feed_, only read once
  // the counter is made, so their cache line stays in every device's
  // cache.
  alignas(std::hardware_destructive_interference_size) std::uint32_t count_;
  // What ForEachBatch counts each batch into; null when nothing shows
  // progress. Not owned: it outlives the counter.
  core::ProgressPhase* UMBRA_NULLABLE progress_ = nullptr;
  // Where ForEachBatch takes its batches from on a worker; null on the
  // coordinator, whose devices take them from next_. Not owned.
  PassFeed* UMBRA_NULLABLE feed_ = nullptr;
  // Guards the returned ranges and the passes held. It and the fields
  // after it change with every block and leave, so they start a cache line
  // of their own, away from the fields the devices read with every batch.
  alignas(std::hardware_destructive_interference_size) mutable std::mutex
      returns_mutex_;
  // Woken when a range is returned or passes stop being held; waits on
  // returns_mutex_ itself.
  std::condition_variable_any returns_changed_;
  // The ranges returned and not yet taken again, in no order.
  std::vector<PassBatch> returned_ UMBRA_GUARDED_BY(returns_mutex_);
  // The passes of the blocks taken that are neither counted nor returned:
  // those that may still come back.
  std::uint64_t held_ UMBRA_GUARDED_BY(returns_mutex_) = 0;
  // What TakeReturned tells once it has a batch or none; null until Watch.
  // Not owned.
  std::atomic<PassWatcher * UMBRA_NULLABLE> watcher_{nullptr};
};

// A film as the host reads it, from a HostFilm: the running mean of every
// render var, laid out as the product's FilmLayout, and the passes they
// average.
struct FilmView {
  // The means, plane after plane (see include/umbra/device/film.h).
  std::span<const float> means;
  // The passes they average; 0 when the device rendered none, and its
  // means are then meaningless.
  std::uint64_t passes = 0;
};

// A device's film in host memory, which the device writes from its own
// thread and the render pass, or the display's thread, reads: a GPU's
// through a device-to-host copy. A lock guards it, which a device takes
// once per copy of its film, outside the hot path, so a reader never sees
// half a copy. One serves one device for one render product.
class HostFilm {
 public:
  // Replaces what it holds with a film of `floats` floats averaging
  // `passes` passes, which `copy`, callable as
  // std::expected<void, core::Error>(std::span<float>), writes into the
  // span of `floats` floats it is given, under the lock. When `copy` fails
  // it holds no pass, and the failure is returned. It allocates when it
  // grows, on the device's thread.
  template <typename Copier>
  [[nodiscard]] std::expected<void, core::Error> Write(std::uint64_t floats,
                                                       std::uint64_t passes,
                                                       const Copier& copy)
      UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    means_.resize(static_cast<std::size_t>(floats));
    std::expected<void, core::Error> copied = copy(std::span<float>(means_));
    passes_ = copied.has_value() ? passes : 0;
    return copied;
  }

  // Has `read`, callable as void(const FilmView&), read what it holds,
  // under the lock: the view is valid during the call only.
  template <typename Reader>
  void Read(const Reader& read) const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    read(FilmView{.means = means_, .passes = passes_});
  }

 private:
  // Held while the film is written or read.
  mutable std::mutex mutex_;
  // The film's means, as large as its layout's floats.
  std::vector<float> means_ UMBRA_GUARDED_BY(mutex_);
  // The passes they average.
  std::uint64_t passes_ UMBRA_GUARDED_BY(mutex_) = 0;
};

// Takes `film`, laid out as `layout`, into the render buffers of `vars`,
// which hold the mean of `merged` passes, as a batch of its passes taken
// into a running mean (see include/umbra/device/film.h), and returns the
// passes it took in: none for a film of no pass, which is left out, and
// with `merged` 0 the film is copied as it is. A plane the film or the
// buffer is too small for is left as it was. Host code, outside the hot
// path.
std::uint64_t MergeFilm(const FilmView& film, std::uint64_t merged,
                        const FilmLayout& layout,
                        std::span<const FilmVar> vars);

// Merges `films`, the devices' films of a product laid out as `layout`, in
// their order, into the render buffers of `vars`, in the order of the
// layout's planes: each value the mean of the films' means weighted by
// their passes, which is the mean of every sample they hold. A film of no
// pass is left out, and the first film taken in is copied as it is, so one
// device gives its own film bit for bit. Returns the passes merged; when
// none, the render buffers are left as they were. Host code, outside the
// hot path.
std::uint64_t MergeFilms(std::span<const HostFilm> films,
                         const FilmLayout& layout,
                         std::span<const FilmVar> vars);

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

  // What its last commit did, as it counted it while it committed (see
  // include/umbra/device/commit_figures.h): read once Commit has returned,
  // never while it renders. Zeros by default, for a device that counts
  // nothing.
  [[nodiscard]] virtual CommitFigures last_commit() const;

  // Whether a frame's figures count it: true for every device that
  // renders. A device that renders nothing and is added only at some log
  // levels, as the diagnostic device is, is not counted, so that the
  // figures, a property of umbra's work alone, do not change with the log
  // level (docs/adr/0023-phases-are-timed-and-reported.md). It never
  // changes, and is cheap.
  [[nodiscard]] virtual bool IsCounted() const;

  // Renders the render product `frame` describes, from what it committed:
  // takes batches of passes from `passes` until none is left and renders
  // each into its own film, as a running mean over the passes it renders,
  // then writes its film and its count of passes into `film`, once after
  // its last batch or, as `frame` asks for a display, after every batch
  // (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
  // Other devices take the other passes at the same time. A device that
  // takes no pass leaves `film` with none. Each batch it renders goes into
  // `batches`, when it records, as PassCounter::ForEachBatch records it.
  // Fails with the cause when it cannot: the render then stops.
  [[nodiscard]] virtual std::expected<void, core::Error> Render(
      const FrameParameters& frame, PassCounter& passes, HostFilm& film,
      BatchLog& batches) = 0;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_DEVICE_H_
