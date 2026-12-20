// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node writes a frame once every product of it holds every
// pass. The write runs on a thread of its own while the next frame renders
// (docs/adr/0036-frames-render-one-after-another.md). One write runs at a
// time.
//
// The write takes each product in turn:
// 1. When the product has a denoised var, the host denoises it from the
//    color, albedo and normal planes of its film
//    (include/umbra/coordinator/image/denoiser.h).
// 2. The write writes the product's file from its film's planes, where they
//    lie (include/umbra/coordinator/image/product_file.h).
// 3. The write frees the product film for the next frame's folds
//    (FilmRelease).
// A product that cannot be written ends the write. Its product film, and
// those of the products after it, stay held. So the frame is in its files
// or in the run's checkpoint, never lost between them.

#pragma once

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

#include "product_frame_state.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/image/denoiser.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// Which product films the write of a frame still holds. A product film is
// free for the next frame's folds once the frame's film is in its file. A
// write that fails frees no film it did not write. So the frame stays in
// the run's product films, for its checkpoint. Thread-safe.
class FilmRelease {
 public:
  // Nothing held.
  FilmRelease() = default;
  // The product films of `products` products, held until freed.
  explicit FilmRelease(base::quantity::ProductCount products)
      : held_(products.Value(), Films::kHeld) {}

  // Whether the product film of the `index`th product is free.
  [[nodiscard]] bool IsFree(base::quantity::ProductIndex index) const
      UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return index.Position() >= held_.size() ||
           held_.at(index.Position()) == Films::kFree;
  }

  // Whether every product film is free, so every product of the frame is
  // in its file. Never true once the write has failed.
  [[nodiscard]] bool IsAllFree() const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return std::ranges::all_of(
        held_, [](Films films) { return films == Films::kFree; });
  }

  // Frees the product film of the `index`th product of the frame, which
  // must be held.
  void Free(base::quantity::ProductIndex index) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    UMBRA_ASSERT(index.Position() < held_.size(),
                 "a write frees the films of its own frame's products only");
    UMBRA_ASSERT(held_.at(index.Position()) == Films::kHeld,
                 "a write frees a product film once, as its file is "
                 "written: freed before, the next frame would fold into "
                 "films not yet in their file");
    held_.at(index.Position()) = Films::kFree;
  }

 private:
  // Whether a product film is held.
  enum class Films : std::uint8_t { kHeld, kFree };
  mutable std::mutex mutex_;
  // One entry per product, by index.
  std::vector<Films> held_ UMBRA_GUARDED_BY(mutex_);
};

// Which frame a write writes, and how its files are stamped.
struct WrittenFrame {
  // The frame's number in the run.
  base::quantity::FrameIndex frame;
  // The frame's time code. None for the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // The stage's timeCodesPerSecond.
  base::quantity::TimeCodesPerSecond time_codes_per_second{0.0};
};

// The denoiser of a run. It is created on the host's CPU the first time a
// product needs it, and kept for the run. One write at a time uses it.
class RunDenoiser {
 public:
  // The denoiser. Fails as image::Denoiser::Create does.
  [[nodiscard]] std::expected<image::Denoiser*, base::core::Error> Get() {
    if (denoiser_ == nullptr) {
      auto created = image::Denoiser::Create(image::DenoiseDeviceOf({}));
      if (!created.has_value()) {
        return std::unexpected(created.error());
      }
      denoiser_ = *std::move(created);
    }
    return denoiser_.get();
  }

 private:
  // Null until a product with a denoised var is written.
  std::unique_ptr<image::Denoiser> denoiser_;
};

// The write of one frame, folded whole, on a thread of its own while the
// next frame renders. It denoises and writes each product in turn from its
// current buffer. Then it frees the product film for the next frame. When a
// product cannot be written, the write ends there and fails. The product
// films of that product and of those after it stay the frame's. A
// checkpoint then holds them (CheckpointOfFailed). So a frame is in its
// files or in the checkpoint, never lost between them
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
class FrameWrite {
 public:
  // Writes `product_frames`, the product frames of `frame`, with `denoiser`.
  // First calls `writing`, if any, with the frame's number. `denoiser` outlives
  // the object.
  FrameWrite(const WrittenFrame& frame,
             std::vector<std::unique_ptr<ProductFrameState>> product_frames,
             RunDenoiser& denoiser UMBRA_LIFETIME_CAPTURE_BY_THIS,
             const FrameWriting& writing);
  FrameWrite(const FrameWrite&) = delete;
  FrameWrite& operator=(const FrameWrite&) = delete;
  FrameWrite(FrameWrite&&) = delete;
  FrameWrite& operator=(FrameWrite&&) = delete;
  ~FrameWrite() = default;

  // Which product films the write still holds.
  [[nodiscard]] const FilmRelease& release() const UMBRA_LIFETIMEBOUND {
    return release_;
  }

  // Whether the write has ended. Join then returns at once.
  [[nodiscard]] bool IsDone() const {
    return done_.load(std::memory_order_acquire);
  }

  // Why a product could not be written, once the write has ended. None
  // when every product is in its file.
  [[nodiscard]] std::optional<base::core::Error> failure() const {
    return result_.has_value()
               ? std::nullopt
               : std::optional<base::core::Error>(result_.error());
  }

  // The frame at `time_code` as a checkpoint holds it, once the write has
  // ended and failed. The products written before the failure hold no
  // pass. Their product films belong to the next frame by now, and a
  // resumed run renders them again. The product that failed, and those
  // after it, hold their films folded whole. A resumed run only writes
  // them.
  [[nodiscard]] checkpoint::CheckpointFrame CheckpointOfFailed(
      std::optional<base::quantity::TimeCode> time_code);

  // Once the write has ended: when it ended, and the report of each
  // product, in order. Only the products written before an error have a
  // report.
  [[nodiscard]] std::chrono::steady_clock::time_point ended() const {
    return ended_;
  }
  [[nodiscard]] const std::vector<ProductReport>& reports() const
      UMBRA_LIFETIMEBOUND {
    return reports_;
  }

  // Waits for the write to end, and gives its products' figures, in order.
  // Fails with the error of the product that failed.
  [[nodiscard]] std::expected<std::vector<ProductFrameFigures>,
                              base::core::Error>
  Join();

 private:
  // Denoises and writes each product of `frame` in turn with `denoiser`.
  // Frees each product film once its file is written. Stops at the first
  // error and keeps it. The product films of that product, and of those
  // after it, stay held.
  void WriteAll(const WrittenFrame& frame, RunDenoiser& denoiser);

  std::vector<std::unique_ptr<ProductFrameState>> product_frames_;
  FilmRelease release_;
  // Written by the write's thread alone, and read once the write is done.
  std::expected<void, base::core::Error> result_;
  std::vector<ProductFrameFigures> figures_;
  std::vector<ProductReport> reports_;
  std::chrono::steady_clock::time_point ended_;
  // Set once the other fields are written.
  std::atomic<bool> done_{false};
  // Declared last, so the destructor joins the thread before it destroys
  // the fields the thread writes.
  std::jthread thread_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
