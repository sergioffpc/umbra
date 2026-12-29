// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// When the coordinator node writes the checkpoints of a run, and on which
// thread. A checkpoint is a file from which the run can go on after its process
// has ended. Three other files own the rest:
//
// - why a run has checkpoints, and when it resumes from one:
//   include/umbra/coordinator/run/coordinator_node.h;
// - what a checkpoint holds: include/umbra/coordinator/checkpoint/checkpoint.h;
// - the file, and why a crash in the middle of a write leaves the last
//   checkpoint whole: include/umbra/coordinator/checkpoint/checkpoint_file.h.
//
// The problem. The coordinator node writes a checkpoint every 15 minutes, while
// the run renders. The file of a large frame may take seconds to write. If the
// coordinator node's thread wrote it, no render node would get an answer for
// that long.
//
// The solution. The coordinator node's thread only makes a copy in memory of
// what the checkpoint needs: each product film, and which passes it holds. It
// does so between two folds, so that the copy is whole. A thread of its own
// then compresses the copy and writes the file, while the render goes on:
//
//   coordinator node   … folds │ copy │ folds …
//   checkpoint thread                 │ compress, write │
//
// There is one such write at a time, so no two write over each other.
//
// When a run suspends, loses its last render node or cannot write a frame,
// there is nothing left to go on with. So the coordinator node's thread writes
// that checkpoint itself. It first waits for a periodic one that is still being
// written. The checkpoint of a frame that stops at the pass of --to-pass is
// written by the thread that writes its images, just before them
// (src/coordinator/run/frame_write.h).
//
// One file per frame. Each frame has a checkpoint of its own in the run
// directory (include/umbra/coordinator/directory/run_directory.h). Once the
// frame is finished, its checkpoint has no more use of its own. But a
// checkpoint also says which run the directory is of, and a run directory with
// images and no checkpoint cannot be resumed. So the checkpoint of a finished
// frame waits until the disk holds that of an unfinished one, which is written
// at once for that, even before the frame has a pass. Say that frame 1 took an
// hour, and frame 2 renders:
//
//   event                              checkpoints on the disk
//   frame 1 is in its images           1
//   frame 2 is saved, with no pass     1, 2
//   that of frame 1 is removed         2
//
// After the last frame, all of them go.
//
// What it measures. Each write is a phase, with its time, its bytes and the
// time that it waited on the disk
// (docs/adr/0023-phases-are-timed-and-reported.md,
// include/umbra/base/machine/io_wait.h). The report of the frame takes these
// figures, for the checkpoint-io hint. A periodic checkpoint has no progress
// line. When it takes more than 5% of the interval, which is 45 s of 15
// minutes, a warning says that the disk is slow.

#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"
#include "umbra/network/protocol/liveness.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The share of the interval a periodic checkpoint may take before the
// coordinator node warns about it.
inline constexpr base::quantity::Fraction kSlowCheckpointShare(0.05F);

// The checkpoints of a run on the coordinator node, as the file description
// says. The coordinator node's thread calls it. The thread that writes a frame
// calls WriteNow, and the coordinator node's thread then asks for no write
// until that thread is done with the frame.
class Checkpoints {
 public:
  // Writes the checkpoints of the run `identity` into `directory`, its run
  // directory. A periodic checkpoint is due every `interval` of `clock`, from
  // now. `clock` outlives the Checkpoints. `found` holds the checkpoints that
  // the run found there and goes on from.
  Checkpoints(
      std::filesystem::path directory, checkpoint::CheckpointIdentity identity,
      std::chrono::duration<double> interval,
      const network::protocol::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::set<std::string> found);
  Checkpoints(const Checkpoints&) = delete;
  Checkpoints& operator=(const Checkpoints&) = delete;
  Checkpoints(Checkpoints&&) = delete;
  Checkpoints& operator=(Checkpoints&&) = delete;
  // Waits for the periodic checkpoint being written, if any.
  ~Checkpoints() = default;

  // The run directory, which holds the checkpoints.
  [[nodiscard]] const std::filesystem::path& directory() const
      UMBRA_LIFETIMEBOUND {
    return directory_;
  }

  // The file of the checkpoint of the frame at `time_code`.
  [[nodiscard]] std::string PathOf(
      std::optional<base::quantity::TimeCode> time_code) const;

  // Whether a periodic checkpoint is due, while none is being written. It is
  // due when an interval has passed since the last one. It is also due once
  // every checkpoint on the disk is of a finished frame, so that those can go.
  [[nodiscard]] bool IsDue() const UMBRA_EXCLUDES(mutex_);

  // Writes `frame`, the frame in progress, as the periodic checkpoint, on a
  // thread of its own. The next one is due an interval from now. When the write
  // fails, it logs an error, the last checkpoint stays as it was, and the run
  // goes on.
  void WriteLater(checkpoint::CheckpointFrame frame);

  // Writes `frame` now, as a phase with the line "Writing checkpoint". It
  // first waits for any periodic checkpoint being written. Fails as
  // checkpoint::WriteCheckpoint does.
  [[nodiscard]] std::expected<void, base::core::Error> WriteNow(
      const checkpoint::CheckpointFrame& frame);

  // Takes note that the frame at `time_code` is finished: its images are on the
  // disk, and it is reported. Its checkpoint, if there is one, goes as soon as
  // the disk holds that of an unfinished frame, as the file description says.
  void Finished(std::optional<base::quantity::TimeCode> time_code)
      UMBRA_EXCLUDES(mutex_);

  // Removes the checkpoints of the finished frames that are left, once no frame
  // is left to render. It first waits for any periodic checkpoint being
  // written. Fails as checkpoint::RemoveCheckpoint does.
  [[nodiscard]] std::expected<void, base::core::Error> RemoveFinished()
      UMBRA_EXCLUDES(mutex_);

  // The figures of the checkpoints written so far. It first waits for any
  // periodic checkpoint being written.
  [[nodiscard]] contract::metric::CheckpointStatistics Statistics();

  // The writes that ended since the last call, in the order in which they
  // ended. It does not wait for one still being written, which comes with the
  // next call.
  [[nodiscard]] std::vector<contract::metric::CheckpointWriteStatistics>
  TakeWrites();

 private:
  // Writes `frame` in a phase, with the line `line`. Counts the write into
  // the figures.
  [[nodiscard]] std::expected<void, base::core::Error> Write(
      const checkpoint::CheckpointFrame& frame,
      base::diagnostic::ProgressLine line) UMBRA_EXCLUDES(mutex_);
  // Waits for the periodic checkpoint being written, if any.
  void AwaitWrite();
  // Removes the checkpoints of the finished frames, if the disk holds that of
  // an unfinished one. Warns of one that cannot be removed, which
  // RemoveFinished then tries again.
  void RemoveReplaced() UMBRA_EXCLUDES(mutex_);
  // Whether the disk holds the checkpoint of an unfinished frame.
  [[nodiscard]] bool HasUnfinished() const UMBRA_REQUIRES(mutex_);

  // See directory().
  std::filesystem::path directory_;
  // The run's identity, which every checkpoint records.
  checkpoint::CheckpointIdentity identity_;
  // The time between two periodic checkpoints.
  std::chrono::duration<double> interval_;
  // The clock that times the interval. It outlives the Checkpoints.
  const network::protocol::Clock* clock_;
  // When the next periodic checkpoint is due.
  std::chrono::steady_clock::time_point due_;
  // Whether a periodic checkpoint is being written.
  std::atomic<bool> writing_{false};
  // Guards what follows, up to the thread. A warning is logged under it, so
  // it comes before the log sink's (include/umbra/base/diagnostic/log.h).
  mutable std::mutex mutex_;
  // The files of the checkpoints on the disk, and those that the finished
  // frames have or would have.
  std::set<std::string> on_disk_ UMBRA_GUARDED_BY(mutex_);
  std::set<std::string> finished_ UMBRA_GUARDED_BY(mutex_);
  // How many frames were finished when the last periodic checkpoint was handed
  // over. One that could not be written is then not tried again at once.
  std::size_t finished_then_ UMBRA_GUARDED_BY(mutex_) = 0;
  // See Statistics.
  contract::metric::CheckpointStatistics statistics_ UMBRA_GUARDED_BY(mutex_);
  // See TakeWrites.
  std::vector<contract::metric::CheckpointWriteStatistics> writes_
      UMBRA_GUARDED_BY(mutex_);
  // The thread that writes the periodic checkpoint. It is declared last, so
  // that it is joined before the members it uses are destroyed.
  std::jthread writer_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
