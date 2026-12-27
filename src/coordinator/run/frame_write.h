// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node writes a frame while the next one renders
// (docs/adr/0036-frames-render-one-after-another.md). This file owns that
// overlap, and what happens to the frame when a write fails.
//
// The problem. When every pass of a frame is folded, the frame still has to be
// denoised, which takes the grain out of the image, and written to its files.
// If the render nodes had to wait for that, all their devices would stand still
// between two frames.
//
// The solution. A thread of its own writes the frame, while the coordinator
// node goes on with the next one. It takes the products in turn:
//
// 1. If the product has a denoised var, it denoises the image on the CPU
//    (include/umbra/coordinator/image/denoiser.h).
// 2. It writes the file of the product
//    (include/umbra/coordinator/image/product_file.h).
// 3. It frees the product film.
//
// The product film. Both frames need it: the write reads frame N from it, and
// the films of frame N+1 fold into it. So the write holds each product film
// until the file of that product is written. Until then, the films of N+1 for
// that product wait. FilmRelease says which product films are free. For a frame
// with two products:
//
//   write        │ denoise, write 0 │ denoise, write 1 │
//   film of 0      held by N        │ free for N+1 …
//   film of 1      held by N                           │ free for N+1 …
//
// When a write fails, as on a full disk, the write ends there. The film of that
// product, and those after it, stay held. So the frame is still in memory, and
// the run, if it has checkpoints, writes one of it before it fails
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). A resumed run writes
// the frame from there. It renders again only the products that were already
// written, since their films were free for frame N+1.
//
// An unfinished frame. With --to-pass, a run stops each frame at an earlier
// pass (include/umbra/coordinator/run/coordinator_node.h). The write then saves
// the frame in its checkpoint before it writes the first image. So an image of
// an unfinished frame never lies on the disk without the checkpoint that says
// that it is unfinished.
//
// A crash is another matter. It takes the memory with it. The run then goes on
// from the last checkpoint on the disk, and renders again what came after that.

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

#include "checkpoints.h"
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

// Which product films the write of a frame still holds. One that is free takes
// the films of the next frame. A write that fails frees none that it did not
// write. Thread-safe: the write's thread frees them, and the coordinator node's
// thread asks.
class FilmRelease {
 public:
  // Holds none.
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

  // Frees the product film of the `index`th product, once. It must be held.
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

// Whether the disk holds a checkpoint with every pass that a frame rendered.
enum class Kept : std::uint8_t {
  // It holds none, or one that lacks passes.
  kNo,
  // It does. The images can be written from it again.
  kYes,
};

// Which frame is written, and the times that its files record.
struct WrittenFrame {
  // The frame's number in the run.
  base::quantity::FrameIndex frame;
  // The frame's time code. None for the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // The stage's timeCodesPerSecond.
  base::quantity::TimeCodesPerSecond time_codes_per_second{0.0};
  // Whether the disk holds its passes already, as for a frame that is written
  // from its checkpoint.
  Kept kept = Kept::kNo;
  // Where the write first saves the frame, when it is left unfinished. Null
  // for a frame that needs no checkpoint of its own. It outlives the write.
  Checkpoints* UMBRA_NULLABLE save_in = nullptr;
};

// The denoiser of a run, on the CPU. It is made when a product first needs it,
// and kept, since frames are written one at a time.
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

// Denoises the product of `product_frame` with `denoiser`, if it asks for it,
// and writes its file, with the passes that its product film holds. The file
// records the times of `frame`. Returns the report of the product.
[[nodiscard]] std::expected<ProductReport, base::core::Error> WriteImage(
    ProductFrameState& product_frame, const WrittenFrame& frame,
    RunDenoiser& denoiser);

// The write of one frame, on a thread of its own, as the file's description
// says.
class FrameWrite {
 public:
  // Starts to write `product_frames`, the product frames of `frame`, with every
  // pass folded that the run renders of them. The write calls `writing` first,
  // if it is set, with the frame's number. `denoiser` outlives the object.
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

  // Whether the disk holds a checkpoint with every pass of the frame, once the
  // write has ended.
  [[nodiscard]] Kept kept() const { return kept_; }

  // The frame at `time_code` as a checkpoint holds it, once its write has
  // failed. The product that failed, and those after it, hold all their passes.
  // A resumed run only has to write them. The product films of those written
  // before serve the next frame already. So each of them holds only the passes
  // of the checkpoint that it went on from, or none. A resumed run renders the
  // others again.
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

  // Waits for the write to end. Returns the figures of its products, in order,
  // or the error of the product that failed.
  [[nodiscard]] std::expected<std::vector<ProductFrameFigures>,
                              base::core::Error>
  Join();

 private:
  // Saves `frame` in its checkpoint first, if it asks for it. Then denoises and
  // writes each product, and frees its product film. Stops at the first error,
  // and keeps it.
  void WriteAll(const WrittenFrame& frame, RunDenoiser& denoiser);

  std::vector<std::unique_ptr<ProductFrameState>> product_frames_;
  FilmRelease release_;
  // Written by the write's thread alone, and read once the write is done.
  std::expected<void, base::core::Error> result_;
  // See kept().
  Kept kept_;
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
