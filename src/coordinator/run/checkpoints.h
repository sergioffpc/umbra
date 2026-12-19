// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node writes its run's checkpoint. It writes from the
// product films it holds, never from a render node. Three other files own
// the rest:
//
// - what a checkpoint holds: include/umbra/coordinator/checkpoint/checkpoint.h;
// - the file: include/umbra/coordinator/checkpoint/checkpoint_file.h;
// - when the coordinator node takes one:
//   include/umbra/coordinator/run/coordinator_node.h.
//
// The coordinator node's thread takes the checkpoint between two folds. It
// copies each product film's current buffer, with the passes it holds, into the
// checkpoint's frame. That copy of floats is short next to the fold of a film.
//
// Writing the compressed file may take seconds. So a periodic checkpoint is
// written on a thread of its own, while the coordinator node goes on answering
// its render nodes. Only one is written at a time, so two never write over
// each other.
//
// A run may stop: it suspends, or no render node is left. Then its
// checkpoint is written at once, on the coordinator node's thread. That write
// first waits for any periodic checkpoint still being written.
//
// Each write is a phase (docs/adr/0023-phases-are-timed-and-reported.md). A
// periodic write logs no line. It logs a warning when it takes more than 5%
// of the interval. Each write also measures its IO, as a product's write
// does (include/umbra/base/machine/io_wait.h). The frame's report takes the
// writes that ended since the report before, for the checkpoint-io hint.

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
  // thread of its own. The next is due an interval from now. A failed write
  // is logged as an error, and the last checkpoint stays as it was.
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

  // The writes that ended since the last call, in the order they ended. A
  // periodic checkpoint still being written is not waited for. It comes at
  // the next call.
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
