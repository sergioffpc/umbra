// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node writes its checkpoints. Why a periodic checkpoint is
// written on a thread of its own is in src/coordinator/run/checkpoints.h.
//
// 1. A periodic checkpoint is due once the clock passes the interval since
//    the last one, and none is being written. Then:
//    a. the thread of the checkpoint before is joined;
//    b. a new thread writes the frame handed over;
//    c. the next checkpoint is due an interval after the hand-over.
// 2. A write is a phase. Its time and the bytes of the file add to the
//    figures. It is kept too with its IO, until the frame's report takes
//    it. A periodic write slower than 5% of the interval logs a warning.
// 3. A checkpoint written at once, and the checkpoint's removal, wait for
//    the periodic write first. So no write overwrites another.

#include "checkpoints.h"

#include <chrono>
#include <expected>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"
#include "umbra/network/protocol/liveness.h"

namespace umbra::coordinator::run {

using ::umbra::base::core::Error;
using ::umbra::base::diagnostic::FormatBytes;
using ::umbra::base::diagnostic::FormatDuration;
using ::umbra::base::diagnostic::ProgressLine;
using ::umbra::base::diagnostic::ProgressPhase;
using ::umbra::base::diagnostic::ProgressRate;

Checkpoints::Checkpoints(std::string path,
                         checkpoint::CheckpointIdentity identity,
                         std::chrono::duration<double> interval,
                         const network::protocol::Clock& clock)
    : path_(std::move(path)),
      identity_(std::move(identity)),
      interval_(interval),
      clock_(&clock),
      due_(clock() +
           std::chrono::duration_cast<std::chrono::steady_clock::duration>(
               interval)) {}

bool Checkpoints::IsDue() const {
  return !writing_.load() && (*clock_)() >= due_;
}

void Checkpoints::WriteLater(checkpoint::CheckpointFrame frame) {
  AwaitWrite();
  due_ = (*clock_)() +
         std::chrono::duration_cast<std::chrono::steady_clock::duration>(
             interval_);
  writing_ = true;
  writer_ = std::jthread([this, frame = std::move(frame)] {
    base::thread::ConfigureThread("checkpoint");
    if (auto written = Write(frame, ProgressLine::kNone);
        !written.has_value()) {
      UMBRA_LOG_ERROR(kCluster, "the checkpoint not written: {}",
                      written.error().message());
    }
    writing_ = false;
  });
}

std::expected<void, Error> Checkpoints::WriteNow(
    const checkpoint::CheckpointFrame& frame) {
  AwaitWrite();
  return Write(frame, ProgressLine::kWritten);
}

std::expected<void, Error> Checkpoints::Remove() {
  AwaitWrite();
  return checkpoint::RemoveCheckpoint(path_);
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
  const auto written = checkpoint::WriteCheckpoint(path_, identity_, frame);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  const base::machine::IoFigures io_figures = meter.Read();
  phase.Add(1);
  const contract::metric::PhaseTime time = phase.Finish({
      {
          .value = written->bytes,
          .noun = "",
          .unit = base::diagnostic::SizeUnit::kBytes,
      },
  });
  {
    const std::scoped_lock lock(mutex_);
    statistics_.time += time;
    ++statistics_.written;
    statistics_.bytes += written->bytes;
    writes_.push_back(
        {.time = time, .bytes = written->bytes, .io = io_figures});
  }
  UMBRA_LOG_DEBUG(kCluster, "checkpoint: {}, {}", FormatBytes(written->bytes),
                  FormatDuration(time));
  if (line == ProgressLine::kNone && time > kSlowCheckpointShare * interval_) {
    UMBRA_LOG_WARNING(kCluster,
                      "Writing the checkpoint took {}, more than {:.0f}% of "
                      "its interval of {}: the run directory's disk is slow "
                      "for the size of the frame",
                      FormatDuration(time), kSlowCheckpointShare * 100.0,
                      FormatDuration(interval_));
  }
  return {};
}

}  // namespace umbra::coordinator::run
