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
// render data (see include/umbra/device/accel_update.h). Then each device
// renders the frame's render products in order, given each product's frame
// parameters: the shutter, the camera, the image, the samples per pixel and
// the render vars to fill. A device that finds no pass of a product left
// moves to the next while the others finish theirs
// (docs/adr/0027-devices-run-one-frame-ahead.md; see
// src/delegate/frame_render.h).
//
// The devices that render the same product work on different samples of
// every pixel. A sample pass is one sample of every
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
// path. So is everything else the devices share while a product renders:
// the counter's stop flag, the product's progress, a checkpoint's copy
// request and the host's film a copy writes, each between two batches.
// Within a batch, a device reads only its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md).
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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <initializer_list>
#include <memory>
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
#include "umbra/device/worker_figures.h"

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

// The passes a film holds: a set of pass numbers, kept as sorted, disjoint
// ranges [first, end). A device takes its passes in batches, and between
// two of its batches other devices take others, so the passes of one film
// are rarely one range: a device's film of a product rendered by three
// devices may hold passes 0 to 3, 12 to 15 and 24 to 27. A checkpoint
// keeps these ranges with each film (docs/adr/0026-a-run-is-suspended-to-a-
// checkpoint.md), since a resumed render must render exactly the passes no
// film holds: two films that held the same pass would weigh its samples
// twice, and a pass none held would be missing from the mean.
class PassRanges {
 public:
  // No pass.
  PassRanges() = default;
  // The passes of `ranges`, in any order, overlapping or not.
  PassRanges(std::initializer_list<PassBatch> ranges);

  // Adds the passes of `batch`; ranges that touch merge into one. It
  // allocates only when the batch touches no range it holds, between two
  // batches, outside the hot path
  // (docs/adr/0003-no-allocations-on-the-hot-path.md).
  void Add(PassBatch batch);
  // Adds every pass of `other`.
  void Add(const PassRanges& other);
  // Makes room for `ranges` ranges, so that adding batches allocates
  // nothing until it holds more.
  void Reserve(std::size_t ranges);

  // Its ranges, sorted by their first pass, none touching another.
  [[nodiscard]] std::span<const PassBatch> ranges() const UMBRA_LIFETIMEBOUND {
    return ranges_;
  }
  // The passes it holds, the sum of its ranges' sizes.
  [[nodiscard]] std::uint64_t passes() const { return passes_; }
  // The ranges it has room for before adding a batch allocates.
  [[nodiscard]] std::size_t capacity() const { return ranges_.capacity(); }

  // Whether both hold the same passes.
  friend bool operator==(const PassRanges& left, const PassRanges& right);

 private:
  // See ranges().
  std::vector<PassBatch> ranges_;
  // See passes().
  std::uint64_t passes_ = 0;
};

// How the host asks the devices for copies of their films while they render
// a product, as a periodic checkpoint does
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md): it raises the
// request, and each device copies its film to the host after the batch it
// is rendering, stamping the copy with the request it answers. The
// devices never wait for the host, and the host never stops them: a
// request costs each device one copy of its film, between two batches.
class CopyRequest {
 public:
  // Asks for a copy of every film, and gives the request's number, which
  // the copies that answer it carry: 1 for the first.
  std::uint64_t Raise() {
    return generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
  }

  // The number of the last request raised: 0 before the first. A device
  // reads it once per batch.
  [[nodiscard]] std::uint64_t generation() const [[clang::nonblocking]] {
    return generation_.load(std::memory_order_acquire);
  }

 private:
  // See generation().
  std::atomic<std::uint64_t> generation_{0};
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
  // What asks it for a copy of its film between two batches, besides
  // `mirroring`; null when nothing does. It outlives the render.
  const CopyRequest* UMBRA_NULLABLE copies = nullptr;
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
// records nothing and reads no clock, for a render nobody traces. A log
// smaller than that keeps the first batches, and still sums the time of
// every batch: what a host that needs only the render's time sizes, when the
// samples per pixel are not its own to trust.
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
  // Allocate. Its time counts into time() either way.
  void Record(const BatchRecord& record) [[clang::nonblocking]] {
    time_ += record.time;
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

  // The time of every batch recorded, those dropped once full included.
  [[nodiscard]] std::chrono::steady_clock::duration time() const {
    return time_;
  }

 private:
  // The batches it has room for: at most the product's samples per pixel.
  std::size_t capacity_ = 0;
  // Every record it has room for, empty until Allocate.
  std::vector<BatchRecord> records_;
  // How many of `records_` are kept.
  std::size_t count_ = 0;
  // See time().
  std::chrono::steady_clock::duration time_{};
};

// Where a counter's devices take passes from other than the counter's own
// atomic: on a worker, instead of it, the blocks of passes its coordinator
// hands it, from the coordinator's own counter, over the network
// (docs/adr/0022-remote-devices-are-reached-over-tcp.md); on a coordinator,
// after it, once its own passes are all taken, those its workers returned
// (include/umbra/remote/returned_passes.h). A block is a range of
// consecutive passes, and blocks follow one another in no order, so a feed
// hands its devices batches from the block it holds, and waits for the next
// when none is at hand.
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

  // The counter this feed follows (PassCounter::ContinueWith) has been
  // stopped: a Take that waits must stop waiting, and give nothing. Callable
  // from any thread. A feed that never waits ignores it.
  virtual void OnCounterStopped() {}
};

// The passes of a render product, and the counter devices take them from
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md): the
// passes numbered from 0 to the product's samples per pixel, which devices
// take in batches, one atomic add per batch, until none is left, counting
// each batch into the product's progress once it is rendered. One counter
// serves one render product: the render pass makes it as the product
// starts and gives it to every device. It takes no lock, and a device that
// finds every pass taken is done with the product.
//
// On a worker, a counter is fed by a PassFeed instead, and its devices take
// their batches from the blocks of the coordinator's counter. On a
// coordinator, a PassFeed may follow the counter, which its devices take
// from once every pass is taken: the passes its workers return unrendered
// as they leave, which the coordinator's side keeps beside the counter
// (include/umbra/remote/returned_passes.h).
//
// A product a resumed run takes up from its checkpoint
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md) holds some of its
// passes already, in the checkpoint's film, and its counter hands out only
// the others, the missing ones, in order. When they are every pass from
// some pass on, as after a suspend, whose devices finished each batch they
// took, the counter starts there and takes them with one add per batch,
// as any counter does. When they have gaps, as after a crash, whose
// periodic checkpoint missed the batches the devices were rendering, each
// Take cuts its batch from the missing range at the counter's next pass,
// with a compare-and-swap instead of an add, so that a batch never spans a
// pass the checkpoint holds and no pass is skipped.
class PassCounter {
 public:
  // The counter of `samples_per_pixel` passes, at least 1, whose devices
  // count the passes they render into `progress`, if any.
  explicit PassCounter(std::uint32_t samples_per_pixel,
                       core::ProgressPhase* UMBRA_NULLABLE progress = nullptr);
  // The counter of a product of `samples_per_pixel` passes, at least 1,
  // whose passes `held`, its checkpoint's, are rendered already: it hands
  // out only the others, and counts `held` into `progress`, if any, at
  // once. It allocates, as the product starts.
  PassCounter(std::uint32_t samples_per_pixel, const PassRanges& held,
              core::ProgressPhase* UMBRA_NULLABLE progress);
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
    // A stopped counter hands out nothing: the devices finish the batch
    // they hold, and take no other.
    if (stopped_.load(std::memory_order_relaxed)) {
      return {.first = count_, .end = count_};
    }
    if (!missing_.empty()) {
      return TakeMissing(size);
    }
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

  // Has the counter count the passes its devices render into `progress`,
  // which outlives it, the passes a resumed product holds already at once:
  // for a counter made before its product's phase, as when the product
  // starts on the first device to reach it, while another product's phase
  // shows its line. Called once, before any device takes a pass, with a
  // happens-before to every device's first Take, as a std::call_once gives.
  void SetProgress(
      core::ProgressPhase& progress UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    progress_ = &progress;
    progress.Add(held_);
  }

  // Counts `passes` that a worker rendered into the progress, if any: the
  // coordinator counts a worker's passes as the worker reports them, since
  // its devices take no batch from this counter.
  void Count(std::uint64_t passes) {
    if (progress_ != nullptr) {
      progress_->Add(passes);
    }
  }

  // Hands out no pass any more, as a run that suspends or is cancelled
  // asks (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md): every
  // device finishes the batch it renders and takes no other, and what
  // follows the counter, if anything, is told, so that a device waiting
  // there stops waiting. Callable from any thread, once or more.
  void Stop();

  // Whether Stop was called.
  [[nodiscard]] bool IsStopped() const [[clang::nonblocking]] {
    return stopped_.load(std::memory_order_relaxed);
  }

  // Has ForEachBatch take its batches, once every pass of the counter is
  // taken, from `rest`, never null, which the counter keeps for as long as
  // it lives, and gives it back to whoever made it: on a coordinator, the
  // passes its workers return. A device may take from `rest` until it has
  // left the product, which may be after whoever made `rest` is done with
  // it; kept by the counter, `rest` is there for every device's last look
  // and gone with the product. Callable once, from any thread, while the
  // devices take their batches, as long as only devices have taken passes
  // so far: a device that then finds every pass taken without seeing `rest`
  // found them all rendered by devices, and none can come back to `rest`.
  template <std::derived_from<PassFeed> Feed>
  Feed& ContinueWith(std::unique_ptr<Feed> rest) UMBRA_LIFETIMEBOUND {
    Feed* const feed = rest.release();
    Keep(std::unique_ptr<PassFeed>(feed));
    return *feed;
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
  // Keeps `rest`, and has the devices see it: see ContinueWith.
  void Keep(std::unique_ptr<PassFeed> rest);

  // The next batch of `size` passes, from the feed when there is one, else
  // from the counter itself, then from what follows it, if anything.
  [[nodiscard]] PassBatch Next(std::uint32_t size) {
    if (feed_ != nullptr) {
      return feed_->Take(size);
    }
    const PassBatch batch = Take(size);
    return batch.IsEmpty() ? TakeRest(size) : batch;
  }

  // A batch of `size` passes from what follows the counter, once every pass
  // of it is taken; none when nothing follows it. Out of the hot path: a
  // device calls it for each batch it takes once the counter is exhausted,
  // which on a local render is once, to end the product.
  [[nodiscard]] PassBatch TakeRest(std::uint32_t size);

  // The next `size` passes of a resumed counter with gaps: from the missing
  // range at or after next_, fewer at that range's end, none once no
  // missing pass is left, next_ then set to count_ so that every pass reads
  // as taken.
  [[nodiscard]] PassBatch TakeMissing(std::uint32_t size)
      [[clang::nonblocking]];

  // The next pass to take, on a cache line of its own with rest_: every
  // device's thread writes it, and sharing its line with count_, progress_
  // and feed_, which the devices read with every batch, would make each of
  // those reads miss the cache after every Take (false sharing).
  alignas(std::hardware_destructive_interference_size)
      std::atomic<std::uint64_t> next_{0};
  // What follows the counter, which the devices take from once next_
  // reaches count_; null until ContinueWith, and for good on a local
  // render. Written once, and read only for the batches taken once the
  // counter is exhausted, so it sits on next_'s line, which the devices
  // write anyway. It views kept_rest_.
  std::atomic<PassFeed * UMBRA_NULLABLE> rest_{nullptr};
  // The passes of the product; with progress_ and feed_, only read once
  // the counter is made, so their cache line stays in every device's
  // cache.
  alignas(std::hardware_destructive_interference_size) std::uint32_t count_;
  // The passes a resumed counter hands out, sorted and disjoint, when they
  // have gaps; empty for every other counter, which takes its passes with
  // one add. Read-only once the counter is made.
  std::vector<PassBatch> missing_;
  // What ForEachBatch counts each batch into; null when nothing shows
  // progress. Not owned: it outlives the counter.
  core::ProgressPhase* UMBRA_NULLABLE progress_ = nullptr;
  // The passes a resumed product's checkpoint holds, which SetProgress
  // counts; 0 for every other counter.
  std::uint64_t held_ = 0;
  // Where ForEachBatch takes its batches from on a worker; null on the
  // coordinator, whose devices take them from next_. Not owned.
  PassFeed* UMBRA_NULLABLE feed_ = nullptr;
  // What rest_ views, kept from ContinueWith until the counter is
  // destroyed; null until then. Written once, before rest_ is.
  std::unique_ptr<PassFeed> kept_rest_;
  // See Stop. Written once, when the run stops, so its line stays in every
  // device's cache until then.
  std::atomic<bool> stopped_{false};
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
  // Which passes they are: `passes` passes in all. Null for a film read
  // from elsewhere than a HostFilm, whose passes are not known one by one.
  const PassRanges* UMBRA_NULLABLE ranges = nullptr;
};

// A device's film in host memory, which the device writes from its own
// thread and the render pass, or the display's thread, reads: a GPU's
// through a device-to-host copy. A lock guards it, which a device takes
// once per copy of its film, outside the hot path, so a reader never sees
// half a copy. One serves one device for one render product.
class HostFilm {
 public:
  // Replaces what it holds with a film of `floats` floats averaging the
  // passes of `ranges`, which `copy`, callable as
  // std::expected<void, core::Error>(std::span<float>), writes into the
  // span of `floats` floats it is given, under the lock, as the answer to
  // copy request `request` (CopyRequest), 0 for none. When `copy` fails it
  // holds no pass, and the failure is returned. It allocates when it
  // grows, on the device's thread.
  template <typename Copier>
  [[nodiscard]] std::expected<void, core::Error> Write(
      std::uint64_t floats, const PassRanges& ranges, const Copier& copy,
      std::uint64_t request = 0) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    means_.resize(static_cast<std::size_t>(floats));
    std::expected<void, core::Error> copied = copy(std::span<float>(means_));
    ranges_ = copied.has_value() ? ranges : PassRanges();
    request_ = std::max(request_, request);
    return copied;
  }

  // Has `read`, callable as void(const FilmView&), read what it holds,
  // under the lock: the view, its ranges included, is valid during the
  // call only.
  template <typename Reader>
  void Read(const Reader& read) const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    read(FilmView{
        .means = means_,
        .passes = ranges_.passes(),
        .ranges = &ranges_,
    });
  }

  // The last copy request a copy answered; 0 before one did.
  [[nodiscard]] std::uint64_t request() const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return request_;
  }

 private:
  // Held while the film is written or read.
  mutable std::mutex mutex_;
  // The film's means, as large as its layout's floats.
  std::vector<float> means_ UMBRA_GUARDED_BY(mutex_);
  // The passes they average.
  PassRanges ranges_ UMBRA_GUARDED_BY(mutex_);
  // See request().
  std::uint64_t request_ UMBRA_GUARDED_BY(mutex_) = 0;
};

// What a device's loop over its batches hands the host: it keeps the
// passes the device's film holds, batch after batch, and copies the film
// into the HostFilm after a batch whenever the frame mirrors every batch
// or a copy request (CopyRequest) is new, and after the last batch when
// no copy holds it yet. Every device that renders on this machine drives
// it the same way:
//
//   FilmHandOff hand_off(frame, host);
//   passes.ForEachBatch(size, log, [&](PassBatch batch) {
//     render batch into the film, a running mean over hand_off.passes();
//     return hand_off.AfterBatch(batch, floats, copy);
//   });
//   hand_off.AtTheEnd(floats, copy);
//
// where `copy`, callable as std::expected<void, core::Error>(std::span<
// float>), copies the device's film into the span it is given. Each copy
// carries the ranges of the passes it holds, so a copy taken at any moment
// says exactly which passes its means average.
class FilmHandOff {
 public:
  // Hands `host`, which outlives it, the film of a product rendered with
  // `frame`, which outlives it too. It makes room for kStartRanges ranges,
  // never for one per pass the frame asks for, which may be more than the
  // machine's memory holds: the ranges grow in AfterBatch, between two
  // batches, as the film gains them
  // (docs/adr/0003-no-allocations-on-the-hot-path.md).
  FilmHandOff(const FrameParameters& frame UMBRA_LIFETIME_CAPTURE_BY_THIS,
              HostFilm& host UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(&frame), host_(&host) {
    held_.Reserve(kStartRanges);
  }

  // The passes the device's film holds: n of its running means.
  [[nodiscard]] std::uint64_t passes() const { return held_.passes(); }
  // Which passes they are.
  [[nodiscard]] const PassRanges& ranges() const UMBRA_LIFETIMEBOUND {
    return held_;
  }

  // `batch` has been rendered into the device's film, of `floats` floats:
  // counts its passes, and copies the film with `copy` when the frame
  // mirrors every batch or a new copy request has been raised. Between two
  // batches, off the hot path: counting a batch that touches no range held
  // may allocate.
  template <typename Copier>
  [[nodiscard]] std::expected<void, core::Error> AfterBatch(
      PassBatch batch, std::uint64_t floats, const Copier& copy) {
    held_.Add(batch);
    const std::uint64_t request =
        frame_->copies != nullptr ? frame_->copies->generation() : 0;
    last_ =
        frame_->mirroring == FilmMirroring::kEveryBatch || request != served_
            ? LastBatch::kCopied
            : LastBatch::kKept;
    if (last_ == LastBatch::kKept) {
      return {};
    }
    served_ = request;
    return host_->Write(floats, held_, copy, request);
  }

  // The device has rendered its last batch: copies the film with `copy`,
  // unless the copy after the last batch holds it already, or the device
  // took no pass, which leaves the HostFilm with none.
  template <typename Copier>
  [[nodiscard]] std::expected<void, core::Error> AtTheEnd(std::uint64_t floats,
                                                          const Copier& copy) {
    if (last_ == LastBatch::kCopied || held_.passes() == 0) {
      return {};
    }
    last_ = LastBatch::kCopied;
    return host_->Write(floats, held_, copy, served_);
  }

 private:
  // The ranges it has room for before the first batch, a fixed few: a
  // device alone on a fresh counter holds one, but one that shares it gains
  // a range whenever another took passes between two of its batches, and
  // one that renders the gaps a resumed checkpoint left gains one per gap,
  // so the rest grow, between batches, as the film gains them.
  static constexpr std::size_t kStartRanges = 16;

  // What the device renders, and the host's film.
  const FrameParameters* frame_;
  HostFilm* host_;
  // The passes the device's film holds.
  PassRanges held_;
  // The last copy request answered.
  std::uint64_t served_ = 0;
  // Whether the film after the last batch was copied to the host.
  enum class LastBatch : std::uint8_t { kKept, kCopied };
  LastBatch last_ = LastBatch::kKept;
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

// The means of `first` and `second`, two films of one product, as one film
// of both their passes, as a device that rendered the product twice holds
// it: each value the mean of theirs weighted by their passes, as MergeFilm
// takes a film into a render buffer. A film of no pass weighs nothing, and
// its means may be empty. Host code, outside the hot path.
[[nodiscard]] std::vector<float> CombineFilms(const FilmView& first,
                                              const FilmView& second);

// Takes `again`, a device's film of more passes of the product of `film`,
// into `film`, as one film of both their passes (CombineFilms); a film
// `again` of no pass leaves it as it was. Fails as HostFilm::Write. Host
// code, outside the hot path.
[[nodiscard]] std::expected<void, core::Error> AddFilm(HostFilm& film,
                                                       const HostFilm& again);

// Merges `films`, the devices' films of a product laid out as `layout`, in
// their order, into the render buffers of `vars`, in the order of the
// layout's planes: each value the mean of the films' means weighted by
// their passes, which is the mean of every sample they hold. A film of no
// pass is left out, and the first film taken in is copied as it is, so one
// device gives its own film bit for bit. Returns the passes merged; when
// none, the render buffers are left as they were. When `ranges` is not
// null, the passes of every film taken in are added to it, each read under
// the film's lock with its means, so they are exactly the passes merged.
// Host code, outside the hot path.
std::uint64_t MergeFilms(std::span<const HostFilm> films,
                         const FilmLayout& layout,
                         std::span<const FilmVar> vars,
                         PassRanges* UMBRA_NULLABLE ranges = nullptr);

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

class Device;

// What a render needs, besides a Device, of the device that drives the
// workers of a distributed render (include/umbra/remote/workers.h), which
// renders several products at once, each on a host thread of its own (see
// src/delegate/frame_render.h).
class RemoteWorkers {
 public:
  RemoteWorkers() = default;
  RemoteWorkers(const RemoteWorkers&) = delete;
  RemoteWorkers& operator=(const RemoteWorkers&) = delete;
  RemoteWorkers(RemoteWorkers&&) = delete;
  RemoteWorkers& operator=(RemoteWorkers&&) = delete;
  virtual ~RemoteWorkers() = default;

  // Called on the thread that drives the device, in the order of the
  // render, before its Render of the product whose counter is `passes`, of
  // frame `frame`, numbered from 0 in the order of the commits: waits until
  // the device has room for that product, as when a worker has no pass left
  // of the products it renders, or until every product it renders is
  // stopped. The device may have committed the next frame already.
  virtual void AwaitRoomFor(const PassCounter& passes, std::uint32_t frame) = 0;

  // What each worker did in the device's render of the product whose
  // counter is `passes`, in the order of their session ids, taken once that
  // Render has returned, so that the Renders running at once keep their
  // figures apart.
  [[nodiscard]] virtual std::vector<WorkerFigures> TakeRenderWorkers(
      const PassCounter& passes) = 0;

  // Whether passes of the product whose counter is `passes` came back from
  // a worker that left or failed, every pass of the counter taken, for a
  // device of this machine to render: a device that has left the product
  // must come back to it for them, since the workers render none of them
  // (docs/adr/0027-devices-run-one-frame-ahead.md). Callable from any
  // thread; it takes a lock, outside the hot path.
  [[nodiscard]] virtual bool HasReturnedPasses(const PassCounter& passes) = 0;

  // Rebuilds the render data of `device`, a device of this machine that
  // has committed frame `held`, numbered as AwaitRoomFor numbers it, to the
  // earlier frame of the product whose counter is `passes`, which no device
  // holds any more, so that it renders the passes returned to it: commits
  // the snapshot of that frame, with the removal of every prim the device
  // holds, on the calling thread, the device's. That frame stays the one a
  // snapshot holds until MoveForward. Fails when the device's commit fails,
  // or when that frame is no longer the oldest the device of remote
  // workers holds a snapshot of.
  [[nodiscard]] virtual std::expected<void, core::Error> RebuildTo(
      const PassCounter& passes, Device& device, std::uint32_t held) = 0;

  // Moves `device`, rebuilt by RebuildTo, forward again to frame `held`:
  // commits the change sets after the frame it was rebuilt to, up to
  // `held`, in order, on the calling thread, the device's. Fails when the
  // device's commit fails.
  [[nodiscard]] virtual std::expected<void, core::Error> MoveForward(
      Device& device, std::uint32_t held) = 0;
};

// A device: what a render runs on, which renders from its own memory only.
// The render calls Commit, then Render for each render product of the
// frame, in order, then the same for the next frame, never two at once on
// one device, but on the device of remote workers (RemoteWorkers), whose
// Renders of the products of up to two frames may run at once, each
// started, in order, once RemoteWorkers::AwaitRoomFor has returned for it,
// and whose Commit of the next frame may come before the products of the
// frame before have room; every device commits and renders on host threads
// of its own at the same time, not always the same product nor the same
// frame.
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

  // What each remote worker it drives did in its last commit, in the order
  // of their session ids (see
  // include/umbra/device/worker_figures.h): read once Commit has returned,
  // never while it runs. Empty by default, for a device of this machine.
  [[nodiscard]] virtual std::vector<WorkerFigures> last_commit_workers() const;

  // The remote workers it drives, when it stands for those of a distributed
  // render, which has it render several products at once; null by default,
  // for a device of this machine. It never changes, and is cheap.
  [[nodiscard]] virtual RemoteWorkers* UMBRA_NULLABLE remote_workers();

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
