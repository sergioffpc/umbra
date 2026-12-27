// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node writes its checkpoints.
// src/coordinator/run/checkpoints.h says which thread writes each, and why.
//
// 1. A periodic checkpoint is due once the interval has passed since the last
//    one was handed over, and none is being written. It is due sooner when the
//    disk holds only checkpoints of finished frames. Then the thread of the
//    last one is joined, and a new thread writes the frame handed over.
// 2. A checkpoint written at once, and the removal of all that are left, first
//    wait for the periodic one. So neither runs into it.
// 3. A write is timed as a phase. Its time, its bytes and its IO add to the
//    figures of the run, and are kept for the next report of a frame.

#include "checkpoints.h"

#include <algorithm>
#include <chrono>
#include <expected>
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/quantity/time_code.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/network/protocol/liveness.h"

namespace umbra::coordinator::run {

using ::umbra::base::core::Error;
using ::umbra::base::diagnostic::FormatDuration;
using ::umbra::base::diagnostic::ProgressLine;
using ::umbra::base::diagnostic::ProgressPhase;
using ::umbra::base::diagnostic::ProgressRate;

Checkpoints::Checkpoints(std::filesystem::path directory,
                         checkpoint::CheckpointIdentity identity,
                         std::chrono::duration<double> interval,
                         const network::protocol::Clock& clock,
                         std::set<std::string> found)
    : directory_(std::move(directory)),
      identity_(std::move(identity)),
      interval_(interval),
      clock_(&clock),
      due_(clock() +
           std::chrono::duration_cast<std::chrono::steady_clock::duration>(
               interval)),
      on_disk_(std::move(found)) {}

std::string Checkpoints::PathOf(
    std::optional<base::quantity::TimeCode> time_code) const {
  return (directory_ / directory::CheckpointFileName(time_code)).string();
}

bool Checkpoints::IsDue() const {
  if (writing_.load()) {
    return false;
  }
  if ((*clock_)() >= due_) {
    return true;
  }
  const std::scoped_lock lock(mutex_);
  return !on_disk_.empty() && !HasUnfinished() &&
         finished_then_ != finished_.size();
}

void Checkpoints::WriteLater(checkpoint::CheckpointFrame frame) {
  AwaitWrite();
  due_ = (*clock_)() +
         std::chrono::duration_cast<std::chrono::steady_clock::duration>(
             interval_);
  {
    const std::scoped_lock lock(mutex_);
    finished_then_ = finished_.size();
  }
  writing_ = true;
  writer_ = std::jthread([this, frame = std::move(frame)] {
    base::thread::ConfigureThread("checkpoint");
    if (auto written = Write(frame, ProgressLine::kNone);
        !written.has_value()) {
      UMBRA_LOG_ERROR(kCluster, "the checkpoint not written: {}",
                      written.error().message());
    }
    RemoveReplaced();
    writing_ = false;
  });
}

std::expected<void, Error> Checkpoints::WriteNow(
    const checkpoint::CheckpointFrame& frame) {
  AwaitWrite();
  auto written = Write(frame, ProgressLine::kWritten);
  if (written.has_value()) {
    RemoveReplaced();
  }
  return written;
}

void Checkpoints::Finished(std::optional<base::quantity::TimeCode> time_code) {
  {
    const std::scoped_lock lock(mutex_);
    finished_.insert(PathOf(time_code));
  }
  // The periodic checkpoint being written may be of this very frame. Its thread
  // then removes the file, once it is whole.
  if (!writing_.load()) {
    RemoveReplaced();
  }
}

std::expected<void, Error> Checkpoints::RemoveFinished() {
  AwaitWrite();
  const std::scoped_lock lock(mutex_);
  for (const std::string& path : finished_) {
    if (auto removed = checkpoint::RemoveCheckpoint(path);
        !removed.has_value()) {
      return removed;
    }
    on_disk_.erase(path);
  }
  return {};
}

bool Checkpoints::HasUnfinished() const {
  // Both sets are sorted, and std::ranges::includes says whether the second is
  // a part of the first.
  return !std::ranges::includes(finished_, on_disk_);
}

void Checkpoints::RemoveReplaced() {
  const std::scoped_lock lock(mutex_);
  if (!HasUnfinished()) {
    return;
  }
  for (const std::string& path : finished_) {
    if (!on_disk_.contains(path)) {
      continue;
    }
    if (auto removed = checkpoint::RemoveCheckpoint(path);
        !removed.has_value()) {
      UMBRA_LOG_WARNING(kCluster, "{}", removed.error().message());
      continue;
    }
    on_disk_.erase(path);
  }
}

contract::metric::CheckpointStatistics Checkpoints::Statistics() {
  AwaitWrite();
  const std::scoped_lock lock(mutex_);
  return statistics_;
}

std::vector<contract::metric::CheckpointWriteStatistics>
Checkpoints::TakeWrites() {
  const std::scoped_lock lock(mutex_);
  return std::exchange(writes_, {});
}

void Checkpoints::AwaitWrite() {
  if (writer_.joinable()) {
    writer_.join();
  }
}

std::expected<void, Error> Checkpoints::Write(
    const checkpoint::CheckpointFrame& frame, ProgressLine line) {
  // The phase ends as failed before the error is reported.
  ProgressPhase phase("Writing checkpoint", "files", 1, ProgressRate::kHidden,
                      line);
  const base::machine::IoMeter meter;
  const std::string path = PathOf(frame.time_code);
  const auto written = checkpoint::WriteCheckpoint(path, identity_, frame);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  const base::machine::IoFigures io_figures = meter.Read();
  phase.Add(1);
  const contract::metric::PhaseTime time =
      phase.Finish({{.value = written->bytes, .noun = ""}});
  {
    const std::scoped_lock lock(mutex_);
    on_disk_.insert(path);
    statistics_.time += time;
    statistics_.written += contract::metric::CheckpointCount(1);
    statistics_.bytes += written->bytes;
    writes_.push_back(
        {.time = time, .bytes = written->bytes, .io = io_figures});
  }
  UMBRA_LOG_DEBUG(kCluster, "checkpoint: {}, {}", written->bytes,
                  FormatDuration(time));
  if (line == ProgressLine::kNone &&
      time > double{kSlowCheckpointShare.Value()} * interval_) {
    UMBRA_LOG_WARNING(kCluster,
                      "Writing the checkpoint took {}, more than {:.0} of "
                      "its interval of {}: the run directory's disk is slow "
                      "for the size of the frame",
                      FormatDuration(time), kSlowCheckpointShare,
                      FormatDuration(interval_));
  }
  return {};
}

}  // namespace umbra::coordinator::run
