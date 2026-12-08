// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator writes a frame once every product of it holds every
// pass: on a thread of its own, while the next frame renders
// (docs/adr/0036-frames-render-one-after-another.md), one write at a time.
// Each product with a denoised var is denoised on the host, from the color,
// albedo and normal planes of its film (include/umbra/render/denoiser.h);
// its file is written from its film's planes where they lie
// (include/umbra/render/product_file.h), and its films are freed for the
// next frame's folds (FilmRelease). A product that cannot be written ends
// the write: its films and those of the products after it stay held, so
// that the frame is in its files or in the run's checkpoint, never lost
// between them.

#ifndef UMBRA_COORDINATOR_FRAME_WRITE_H_
#define UMBRA_COORDINATOR_FRAME_WRITE_H_

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "product_film.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/denoiser.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// Which products' films a frame being written still holds: the films of
// a product are free for the next frame's folds once its frame's film is in
// its file. A write that fails frees no film it did not write, so that the
// frame stays in the run's films, for its checkpoint. Thread-safe.
class FilmRelease {
 public:
  // Nothing held.
  FilmRelease() = default;
  // The films of `products` products held until released.
  explicit FilmRelease(std::size_t products) : held_(products, Films::kHeld) {}

  // Whether the films of the `index`th product are free.
  [[nodiscard]] bool IsFree(std::size_t index) const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return index >= held_.size() || held_.at(index) == Films::kFree;
  }

  // Whether every product's films are free: every product of its frame is
  // in its file. Never, once the write has failed.
  [[nodiscard]] bool IsAllFree() const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return std::ranges::all_of(
        held_, [](Films films) { return films == Films::kFree; });
  }

  // Frees the films of the `index`th product, one of the frame's, held.
  void Free(std::size_t index) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    UMBRA_ASSERT(index < held_.size(),
                 "a write frees the films of its own frame's products only");
    UMBRA_ASSERT(held_.at(index) == Films::kHeld,
                 "a write frees a product's films once, as its file is "
                 "written: freed before, the next frame would fold into "
                 "films not yet in their file");
    held_.at(index) = Films::kFree;
  }

 private:
  // Whether a product's films are held.
  enum class Films : std::uint8_t { kHeld, kFree };
  mutable std::mutex mutex_;
  // One per product, by index.
  std::vector<Films> held_ UMBRA_GUARDED_BY(mutex_);
};

// Which frame a write writes, and how its files are stamped.
struct WrittenFrame {
  // Its number in the run.
  std::uint32_t frame = 0;
  // Its time code; none for the default time.
  std::optional<double> time_code;
  // The stage's timeCodesPerSecond.
  double time_codes_per_second = 0.0;
};

// The denoiser of a run, created on the host's CPU the first time a
// product needs it, and kept for the run; used by one write at a time.
class RunDenoiser {
 public:
  // The denoiser; fails as render::Denoiser::Create does.
  [[nodiscard]] std::expected<render::Denoiser*, core::Error> Get() {
    if (denoiser_ == nullptr) {
      auto created = render::Denoiser::Create(render::DenoiseDeviceOf({}));
      if (!created.has_value()) {
        return std::unexpected(created.error());
      }
      denoiser_ = *std::move(created);
    }
    return denoiser_.get();
  }

 private:
  // Null until a product with a denoised var is written.
  std::unique_ptr<render::Denoiser> denoiser_;
};

// The write of one frame, folded whole, on a thread of its own, while the
// next frame renders: denoises and writes each product in turn from its
// current film, then frees the product's films for the next frame. When a
// product cannot be written, the write ends there, failed: that product's
// films and those after it stay the frame's, which a checkpoint then holds
// (CheckpointOfFailed), since a frame is in its files or in the
// checkpoint, never lost between them
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
class FrameWrite {
 public:
  // Writes `films`, of `frame`, with `denoiser`, after calling `writing`,
  // if any, with the frame's number; `denoiser` outlives it.
  FrameWrite(const WrittenFrame& frame,
             std::vector<std::unique_ptr<ProductFilm>> films,
             RunDenoiser& denoiser UMBRA_LIFETIME_CAPTURE_BY_THIS,
             const FrameWriting& writing);
  FrameWrite(const FrameWrite&) = delete;
  FrameWrite& operator=(const FrameWrite&) = delete;
  FrameWrite(FrameWrite&&) = delete;
  FrameWrite& operator=(FrameWrite&&) = delete;
  ~FrameWrite() = default;

  // Which products' films the write still holds.
  [[nodiscard]] const FilmRelease& release() const UMBRA_LIFETIMEBOUND {
    return release_;
  }

  // Whether the write has ended: Join then returns at once.
  [[nodiscard]] bool IsDone() const {
    return done_.load(std::memory_order_acquire);
  }

  // Once it has ended: why a product could not be written; none when every
  // product is in its file.
  [[nodiscard]] std::optional<core::Error> failure() const {
    return result_.has_value() ? std::nullopt
                               : std::optional<core::Error>(result_.error());
  }

  // Once it has ended, failed: the frame, at `time_code`, as a checkpoint
  // holds it. The products written before the failure hold no pass, since
  // their films are the next frame's by now, and a resumed run renders them
  // again; the product that failed and those after it hold their films,
  // folded whole, which a resumed run only writes.
  [[nodiscard]] render::CheckpointFrame CheckpointOfFailed(
      std::optional<double> time_code);

  // Once it has ended: when, and each product's report, in order; those
  // written before an error only.
  [[nodiscard]] std::chrono::steady_clock::time_point ended() const {
    return ended_;
  }
  [[nodiscard]] const std::vector<ProductReport>& reports() const
      UMBRA_LIFETIMEBOUND {
    return reports_;
  }

  // Waits for the write to end, and gives its products' figures, in
  // order; fails with the first product's error.
  [[nodiscard]] std::expected<std::vector<ProductFrameFigures>, core::Error>
  Join();

 private:
  // Denoises and writes each product of `frame` in turn with `denoiser`,
  // freeing its films once written; stops at the first error, kept, with
  // the films of that product and of those after it still held.
  void WriteAll(const WrittenFrame& frame, RunDenoiser& denoiser);

  std::vector<std::unique_ptr<ProductFilm>> films_;
  FilmRelease release_;
  // Written by the write's thread alone, read once it is done.
  std::expected<void, core::Error> result_;
  std::vector<ProductFrameFigures> figures_;
  std::vector<ProductReport> reports_;
  std::chrono::steady_clock::time_point ended_;
  // Set once the rest is written.
  std::atomic<bool> done_{false};
  // Declared last, so that it is joined before what it writes goes.
  std::jthread thread_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_FRAME_WRITE_H_
