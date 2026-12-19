// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A run's states, and what its checkpoint holds
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). The coordinator node
// of a render keeps the checkpoint, from the partial films it folds. This file
// owns the theory of a run's states and of its checkpoint. The file the
// checkpoint is written to is in
// include/umbra/coordinator/checkpoint/checkpoint_file.h. How the coordinator
// node takes a checkpoint from its product films is in
// include/umbra/coordinator/run/coordinator_node.h.
//
// A run's states. A run is one `umbra render` over its frames:
//
// - pending while it loads the stage;
// - running from its first commit;
// - completed, every frame written;
// - cancelled, nothing of the frame in progress kept;
// - suspended, with a checkpoint to resume from;
// - failed.
//
// Two requests move a run out of running: suspend and cancel. The process's
// signals make them (RunControl). SIGTERM and SIGTSTP suspend at once. SIGINT
// cancels only once a second SIGINT confirms it. Once the run stops, no signal
// changes how it stops.
//
// What a checkpoint holds. A run's work on a frame in progress is the product
// films of its products. A product film holds, for each pixel, the count of
// samples rendered so far. For each render var that a device renders, it
// holds the running mean of those samples. It also holds which passes those
// are (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md,
// docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). Pass s
// draws sample s of every pixel's sequence. So the passes of a film say
// exactly which samples its means average, and a resumed run renders the
// others. The resumed run's images are those of a run that never stopped, up
// to the rounding of the merge. A checkpoint therefore holds the one frame in
// progress of the coordinator node
// (docs/adr/0036-frames-render-one-after-another.md), each product film with
// its pass ranges:
//
// - a product rendered holds all its passes;
// - a product rendering holds the passes rendered so far;
// - a product not started holds none.

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/product/film_value.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::checkpoint {

// What a run is asked to do instead of rendering on.
enum class RunStop : std::uint8_t {
  // Nothing: the run renders on.
  kNone,
  // Stop with a checkpoint, to be resumed. SIGTERM and SIGTSTP ask it.
  kSuspend,
  // Stop and keep nothing of the frame in progress. SIGINT asks it, once a
  // second SIGINT confirms it
  // (include/umbra/coordinator/run/cancel_confirmation.h).
  kCancel,
};

// The signals that stop a run, as RunControl::Signal takes them.
enum class StopSignal : std::uint8_t {
  // SIGINT, Ctrl-C. It asks to cancel, which a second SIGINT confirms.
  kInterrupt,
  // SIGTERM, or SIGTSTP, Ctrl-Z. It suspends the run.
  kSuspend,
};

// What RunControl::Signal did with a signal.
enum class SignalTaken : std::uint8_t {
  // The signal is an interrupt, and is counted. The coordinator node confirms
  // the cancel or lets it lapse.
  kCounted,
  // The run suspends from this signal on.
  kSuspending,
  // Nothing: the run stops already, as requested() says.
  kIgnored,
};

// What asks a run to stop. A signal handler sets it, and the render reads
// it. RunControl keeps its first request. So a run that suspends is not
// cancelled half way, nor the reverse. An interrupt (SIGINT) requests nothing
// by itself: RunControl counts it. The coordinator node alone knows the time.
// It requests the cancel once a second interrupt confirms the first
// (include/umbra/coordinator/run/cancel_confirmation.h).
class RunControl {
 public:
  // Asks the run to stop as `stop` says, unless the run was asked already.
  // Async-signal-safe: one lock-free atomic operation.
  void Request(RunStop stop) {
    RunStop none = RunStop::kNone;
    requested_.compare_exchange_strong(none, stop, std::memory_order_relaxed);
  }

  // Takes `signal`. While the run renders on, an interrupt is counted and a
  // suspend is requested. Once the run stops, suspending or cancelling, a
  // signal changes nothing. So a suspend never becomes a cancel.
  // Async-signal-safe: lock-free atomic operations only.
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

  // The interrupts counted so far, while the run rendered on. The count
  // wraps around, so a reader compares two counts by their difference.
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

// One render var of a product in a checkpoint: the product film's means of
// one var that the devices render.
struct CheckpointVar {
  // The var's name. An input of the denoise that no var of the product
  // holds takes the name of its quantity ("albedo").
  std::string name;
  // The var's values per pixel, 1 to 4.
  std::uint32_t channels = 1;
  // What those values are. A film's values of light are CIE XYZ. A resumed
  // run merges values of no other kind into them.
  contract::product::FilmValue value = contract::product::FilmValue::kAsShown;
  // The running mean of the samples of the product's passes: `channels`
  // values per pixel of the data window. The pixels run row by row from its
  // top left. All are 0 for a product of no pass.
  std::vector<float> means;
};

// One render product of a frame in progress, in a checkpoint.
struct CheckpointProduct {
  // The product's file, its frame expanded. It is empty for a product whose
  // frame has not started, as the file is not known then.
  std::string file;
  // The product's resolution, width then height, and its data window: the
  // window's top left pixel, its width and its height.
  std::array<std::int32_t, 2> resolution{};
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // The product's samples per pixel: the passes it renders in all.
  base::quantity::SampleCount samples_per_pixel;
  // The passes that the product's means average.
  contract::film::PassRanges ranges;
  // The count plane of the product film: each pixel's samples, which weigh
  // its means in a fold (see include/umbra/contract/film/film_layout.h). It
  // holds one float per pixel of the data window, row by row from its top left.
  // All are 0 for a product of no pass.
  std::vector<float> samples;
  // The vars that the devices render, in the order of the product's render
  // buffers.
  std::vector<CheckpointVar> vars;
};

// The size and modification time of a file that a render read besides the
// stage's layers, such as a texture. They tell that the file changed,
// without reading what may be gigabytes.
struct FileStamp {
  // The file's absolute path.
  std::string path;
  // The file's size, and its modification time, in nanoseconds since the
  // epoch. Both are 0 when the file cannot be read, such as a UDIM set's
  // path.
  base::quantity::Bytes bytes{0};
  // NOLINTNEXTLINE(umbra-unit-time): the checkpoint's own form, kept as is.
  std::int64_t modified_ns = 0;
};

// A frame in progress of a run, as a checkpoint holds it.
struct CheckpointFrame {
  // The frame's time code; none for the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // Each product of the render settings committed last, in their order.
  std::vector<CheckpointProduct> products;
  // The files that the devices hold besides the layers: the textures. There
  // are none on a coordinator node, which holds no device.
  std::vector<FileStamp> files;
};

}  // namespace umbra::coordinator::checkpoint

UMBRA_ASSUME_NONNULL_END
