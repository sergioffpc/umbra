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
// written.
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
#include <expected>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/fraction.h"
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
// says. Only the coordinator node's thread calls it.
class Checkpoints {
 public:
  // Writes the checkpoints of the run `identity` at `path`. A periodic
  // checkpoint is due every `interval` of `clock`, from now. `clock`
  // outlives the Checkpoints.
  Checkpoints(std::string path, checkpoint::CheckpointIdentity identity,
              std::chrono::duration<double> interval,
              const network::protocol::Clock& clock
                  UMBRA_LIFETIME_CAPTURE_BY_THIS);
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

  // Whether a periodic checkpoint is due. It is due when an interval has
  // passed since the last one, and none is being written.
  [[nodiscard]] bool IsDue() const;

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

  // Removes the checkpoint, when the run completes or is cancelled. It first
  // waits for any periodic checkpoint being written. Fails as
  // checkpoint::RemoveCheckpoint does.
  [[nodiscard]] std::expected<void, base::core::Error> Remove();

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

  // See path().
  std::string path_;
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
  // Guards the figures.
  std::mutex mutex_;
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
