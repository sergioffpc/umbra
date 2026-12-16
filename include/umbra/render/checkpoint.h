// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A run's lifecycle and what its checkpoint holds
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md), which the
// coordinator of a render keeps, from the films it folds of its render
// nodes. This file owns the theory of a run's states and of its
// checkpoint; the file the checkpoint is written to is
// include/umbra/resume/checkpoint_file.h's, and how the coordinator takes
// one from its films include/umbra/coordinator/coordinator.h's.
//
// A run is one `umbra render` over its frames. It is pending while it loads
// the stage, running from its first commit, and ends completed, every frame
// written, or cancelled, nothing of the frame in progress kept; it may also
// stop suspended, with a checkpoint to resume from, or fail. Two requests
// move it from running: suspend and cancel, which the process's signals
// make (RunControl): SIGTERM and SIGTSTP suspend at once, while SIGINT
// cancels only once a second SIGINT confirms it. Once it stops, no signal
// changes how.
//
// What a run has rendered of a frame in progress is the films of its
// products: for each pixel, the samples rendered of it so far, and for each
// render var a device renders, the running mean of those samples, and which
// passes those are
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md,
// docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).
// Pass s draws sample s of every pixel's sequence, so the passes a film
// holds say exactly which samples its means average, and a resumed run
// renders the others: its images are those of a run that never stopped, up
// to the rounding of the merge. A checkpoint is therefore, for the frame in
// progress, the one frame the coordinator renders
// (docs/adr/0036-frames-render-one-after-another.md), each product's film
// with the ranges of its passes: a product rendered holds all its passes, a
// product rendering those rendered so far, and a product not started none.

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/render/film_color.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// What a run is asked to do instead of rendering on.
enum class RunStop : std::uint8_t {
  // Nothing: it renders on.
  kNone,
  // Stop with a checkpoint, to be resumed: SIGTERM, SIGTSTP.
  kSuspend,
  // Stop with nothing of the frame in progress kept: SIGINT, confirmed by
  // a second (include/umbra/coordinator/cancel_confirmation.h).
  kCancel,
};

// The signals that stop a run, as RunControl::Signal takes them.
enum class StopSignal : std::uint8_t {
  // SIGINT, Ctrl-C: asks to cancel, which a second confirms.
  kInterrupt,
  // SIGTERM, or SIGTSTP, Ctrl-Z: suspends.
  kSuspend,
};

// What RunControl::Signal did with a signal.
enum class SignalTaken : std::uint8_t {
  // Counted, an interrupt, for the coordinator to confirm or let lapse.
  kCounted,
  // The run suspends from now on.
  kSuspending,
  // Nothing: the run already stops, as requested() says.
  kIgnored,
};

// What asks a run to stop: set from a signal handler, read by the render.
// Its first request is the one kept: a run that suspends is not cancelled
// half way, nor the reverse. An interrupt (SIGINT) requests nothing by
// itself: it is counted, and the coordinator, which alone knows the time,
// requests the cancel once a second interrupt confirms the first
// (include/umbra/coordinator/cancel_confirmation.h).
class RunControl {
 public:
  // Asks the run to stop as `stop` says, unless it was asked already.
  // Async-signal-safe: one lock-free atomic operation.
  void Request(RunStop stop) {
    RunStop none = RunStop::kNone;
    requested_.compare_exchange_strong(none, stop, std::memory_order_relaxed);
  }

  // Takes `signal`: an interrupt is counted and a suspend requested, while the
  // run renders on; once it stops, suspending or cancelling, a signal changes
  // nothing, and a suspend never becomes a cancel. Async-signal-safe: lock-free
  // atomic operations only.
  SignalTaken Signal(StopSignal signal) {
    if (requested() != RunStop::kNone) {
      return SignalTaken::kIgnored;
    }
    if (signal == StopSignal::kInterrupt) {
      interrupts_.fetch_add(1, std::memory_order_relaxed);
      return SignalTaken::kCounted;
    }
    RunStop none = RunStop::kNone;
    return requested_.compare_exchange_strong(none, RunStop::kSuspend,
                                              std::memory_order_relaxed)
               ? SignalTaken::kSuspending
               : SignalTaken::kIgnored;
  }

  // What the run was asked: kNone until a request.
  [[nodiscard]] RunStop requested() const {
    return requested_.load(std::memory_order_relaxed);
  }

  // The interrupts counted so far, while the run rendered on; it wraps
  // around, so a reader compares two counts by their difference.
  [[nodiscard]] std::uint32_t interrupts() const {
    return interrupts_.load(std::memory_order_relaxed);
  }

 private:
  // A signal handler may touch only a lock-free atomic.
  static_assert(std::atomic<RunStop>::is_always_lock_free);
  static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
  // See requested().
  std::atomic<RunStop> requested_{RunStop::kNone};
  // See interrupts().
  std::atomic<std::uint32_t> interrupts_{0};
};

// One render var of a product in a checkpoint: the film's means of one var
// that the devices render.
struct CheckpointVar {
  // The var's name, or, for an input of the denoise that no var of the
  // product holds, its AOV's ("albedo").
  std::string name;
  // Its values per pixel, 1 to 4.
  std::uint32_t channels = 1;
  // What those values are: a film's of light are CIE XYZ, and a resumed run
  // merges no other into it.
  FilmValue value = FilmValue::kAsShown;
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
  // The count plane of its film: each pixel's samples, the weight of its
  // means in a fold (see include/umbra/device/film_layout.h), one float per
  // pixel of the data window, the pixels row by row from its top left; all 0
  // for a product of no pass.
  std::vector<float> samples;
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
  std::optional<double> time_code;
  // Each product of the render settings committed last, in their order.
  std::vector<CheckpointProduct> products;
  // The files the devices hold besides the layers: the textures; none on a
  // coordinator, which holds no device.
  std::vector<FileStamp> files;
};

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END
