// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A run's lifecycle and what its checkpoint holds
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). This file owns the
// theory of a run's states and of its checkpoint; the file the checkpoint
// is written to is include/umbra/resume/checkpoint_file.h's.
//
// A run is one `umbra render` over its frames. It is pending while it loads
// the stage, running from its first commit, and ends completed, every frame
// written, or cancelled, nothing of the frames in progress kept; it may also
// stop suspended, with a checkpoint to resume from, or fail. Two requests
// move it from running: suspend and cancel, which the process's signals
// make (RunControl). Either stops the counters of the products rendering
// (device::PassCounter::Stop), several when a device has moved on to the
// next product, or the next frame, while others finish one: every device
// finishes the batch it holds and takes no other, so the run stops within one
// batch, without losing a pass a device has rendered.
//
// At most two frames are in progress
// (docs/adr/0027-devices-run-one-frame-ahead.md): the oldest frame not
// written, and the next, which the devices that found no pass left in the
// oldest have moved to. What a run has rendered of a frame in progress is
// the films of its
// products: for each render var a device renders, the running mean of the
// samples of the passes rendered so far, and which passes those are
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
// Pass s draws sample s of every pixel's sequence, so the passes a film
// holds say exactly which samples its means average, and a resumed run
// renders the others: its images are those of a run that never stopped, up
// to the rounding of the merge. A checkpoint is therefore, for each frame in
// progress, the oldest first, each product's merged films with the ranges of
// their passes: a product rendered holds all its passes, a product rendering
// those its devices had rendered when their films were copied, and a product
// not started none.
//
// While the run renders, a checkpoint is taken from copies of the devices'
// films, which each device makes on its own thread between two batches
// when asked (device::CopyRequest), with the ranges of passes the copy
// holds (device::FilmHandOff). A thread of the checkpoint's own merges the
// copies; the devices never wait for it.

#ifndef UMBRA_DELEGATE_CHECKPOINT_H_
#define UMBRA_DELEGATE_CHECKPOINT_H_

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate {

// What a run is asked to do instead of rendering on.
enum class RunStop : std::uint8_t {
  // Nothing: it renders on.
  kNone,
  // Stop with a checkpoint, to be resumed: SIGTERM, SIGTSTP.
  kSuspend,
  // Stop with nothing of the frames in progress kept: SIGINT.
  kCancel,
};

// What asks a run to stop: set from a signal handler, read by the render.
// Its first request is the one kept: a run that suspends is not cancelled
// half way, nor the reverse.
class RunControl {
 public:
  // Asks the run to stop as `stop` says, unless it was asked already.
  // Async-signal-safe: one lock-free atomic operation.
  void Request(RunStop stop) {
    RunStop none = RunStop::kNone;
    requested_.compare_exchange_strong(none, stop, std::memory_order_relaxed);
  }

  // What the run was asked: kNone until a request.
  [[nodiscard]] RunStop requested() const {
    return requested_.load(std::memory_order_relaxed);
  }

 private:
  // A signal handler may touch only a lock-free atomic.
  static_assert(std::atomic<RunStop>::is_always_lock_free);
  // See requested().
  std::atomic<RunStop> requested_{RunStop::kNone};
};

// How a frame's render ended, when it did not fail.
enum class FrameEnd : std::uint8_t {
  // Every product rendered: its files can be written.
  kRendered,
  // The run was asked to stop (RunControl): the products not rendered whole
  // must not be written.
  kStopped,
};

// One render var of a product in a checkpoint: the merged films' means of
// one var that the devices render.
struct CheckpointVar {
  // The var's name, or, for an input of the denoise that no var of the
  // product holds, its AOV's ("albedo").
  std::string name;
  // Its values per pixel, 1 to 4.
  std::uint32_t channels = 1;
  // The running mean of the samples of the product's passes, `channels`
  // values per pixel of the data window, the pixels row by row from its
  // top left; all 0 for a product of no pass.
  std::vector<float> means;
};

// One render product of a frame in progress, in a checkpoint.
struct CheckpointProduct {
  // Its file, its frame expanded; empty for a product whose frame has not
  // started, which is not known yet.
  std::string file;
  // Its resolution, width then height, and its data window: its top left
  // pixel, its width and its height.
  std::array<std::int32_t, 2> resolution{};
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // Its samples per pixel: the passes it renders in all.
  std::uint32_t samples_per_pixel = 0;
  // The passes its means average.
  device::PassRanges ranges;
  // The vars the devices render, in the order of its render buffers.
  std::vector<CheckpointVar> vars;
};

// The size and modification time of a file a render read besides the
// stage's layers, such as a texture: what tells that it changed, without
// reading what may be gigabytes.
struct FileStamp {
  // Its absolute path.
  std::string path;
  // Its size, in bytes, and its modification time, in nanoseconds since
  // the epoch; both 0 when it cannot be read, such as a UDIM set's path.
  std::uint64_t bytes = 0;
  std::int64_t modified_ns = 0;
};

// A frame in progress of a run, as a checkpoint holds it.
struct CheckpointFrame {
  // The frame's time code; none for the default time.
  std::optional<double> frame;
  // Each product of the render settings committed last, in their order.
  std::vector<CheckpointProduct> products;
  // The files the devices hold besides the layers: the textures.
  std::vector<FileStamp> files;
};

// A digest of one layer of the stage.
struct LayerDigest {
  // The layer's identifier: its path, or an anonymous layer's tag.
  std::string identifier;
  // The SHA-1 of its contents, in hex: of its file's bytes, or of its text
  // when no file backs it.
  std::string sha1;
};

}  // namespace umbra::delegate

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_CHECKPOINT_H_
