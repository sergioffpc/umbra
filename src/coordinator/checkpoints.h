// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator of a distributed render writes its run's checkpoint:
// from the films it holds, never from a render node. What a checkpoint
// holds is include/umbra/render/checkpoint.h's, the file
// include/umbra/resume/checkpoint_file.h's, and when the coordinator takes
// one include/umbra/coordinator/coordinator.h's.
//
// The coordinator's thread takes the checkpoint between two folds: it
// copies each product's current film, with the passes it holds, into the
// checkpoint's frame, a copy of floats, short against the fold of a film.
// Writing the file, compressed, may take seconds, so a periodic checkpoint
// is written on a thread of its own, while the coordinator goes on
// answering its render nodes; one at a time, so that two never write over
// each other. The checkpoint of a run that stops, suspended or without a
// render node left, is written at once, on the coordinator's thread, once
// the periodic one being written, if any, is.
//
// Each write is a phase (docs/adr/0023-phases-are-timed-and-reported.md),
// with no line for a periodic one, which is warned about when it takes
// more than 5% of the interval, as the local render's are
// (apps/umbra/checkpoint_thread.h).

#ifndef UMBRA_SRC_COORDINATOR_CHECKPOINTS_H_
#define UMBRA_SRC_COORDINATOR_CHECKPOINTS_H_

#include <atomic>
#include <chrono>
#include <expected>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/remote/liveness.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/resume/checkpoint_file.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// The share of the interval a periodic checkpoint may take before it is
// warned about: the local render's.
inline constexpr double kSlowCheckpointShare = 0.05;

// The checkpoints of a run on the coordinator, as above. Called from the
// coordinator's thread alone.
class Checkpoints {
 public:
  // Writes the checkpoints of the run `identity` at `path`, a periodic one
  // every `interval` of `clock` from now; `clock` outlives it.
  Checkpoints(std::string path, resume::CheckpointIdentity identity,
              std::chrono::duration<double> interval,
              const remote::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS);
  Checkpoints(const Checkpoints&) = delete;
  Checkpoints& operator=(const Checkpoints&) = delete;
  Checkpoints(Checkpoints&&) = delete;
  Checkpoints& operator=(Checkpoints&&) = delete;
  // Waits for the periodic checkpoint being written, if any.
  ~Checkpoints() = default;

  // The checkpoint's file.
  [[nodiscard]] const std::string& path() const UMBRA_LIFETIMEBOUND {
    return path_;
  }

  // Whether a periodic checkpoint is due: an interval has passed since the
  // last, and none is being written.
  [[nodiscard]] bool IsDue() const;

  // Writes `frames`, the frames in progress, as the periodic checkpoint,
  // on a thread of its own; the next is due an interval from now. A write
  // that fails is logged as an error, the last checkpoint left as it was.
  void WriteLater(std::vector<render::CheckpointFrame> frames);

  // Writes `frames` now, as a phase with a line, "Writing checkpoint",
  // once the periodic one being written, if any, is. Fails as
  // resume::WriteCheckpoint does.
  [[nodiscard]] std::expected<void, core::Error> WriteNow(
      const std::vector<render::CheckpointFrame>& frames);

  // Removes the checkpoint, once the periodic one being written, if any,
  // is: the run completed, or is cancelled. Fails as
  // resume::RemoveCheckpoint does.
  [[nodiscard]] std::expected<void, core::Error> Remove();

  // The figures of the checkpoints written so far, once the periodic one
  // being written, if any, is.
  [[nodiscard]] render::CheckpointStatistics Statistics();

 private:
  // Writes `frames`, in a phase whose line `line` says, and counts it into
  // the figures.
  [[nodiscard]] std::expected<void, core::Error> Write(
      const std::vector<render::CheckpointFrame>& frames,
      core::ProgressLine line) UMBRA_EXCLUDES(mutex_);
  // Waits for the periodic checkpoint being written, if any.
  void AwaitWrite();

  std::string path_;
  resume::CheckpointIdentity identity_;
  std::chrono::duration<double> interval_;
  const remote::Clock* clock_;
  // When the next periodic checkpoint is due.
  std::chrono::steady_clock::time_point due_;
  // Whether a periodic checkpoint is being written.
  std::atomic<bool> writing_{false};
  // Guards the figures.
  std::mutex mutex_;
  // See Statistics.
  render::CheckpointStatistics statistics_ UMBRA_GUARDED_BY(mutex_);
  // Writes the periodic checkpoint; declared last, so that it is joined
  // before what it uses goes.
  std::jthread writer_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_SRC_COORDINATOR_CHECKPOINTS_H_
