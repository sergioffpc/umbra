// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator writes its checkpoints; why a periodic one is
// written on a thread of its own is in checkpoints.h.
//
// 1. A periodic checkpoint is due once the clock has passed the interval
//    since the last, and none is being written: the thread of the one
//    before is joined, a new one writes the frames handed over, and the
//    next is due an interval from the hand-over.
// 2. A write is a phase whose time, and the bytes of the file, add to the
//    figures; a periodic one slower than 5% of the interval is warned of.
// 3. A checkpoint written at once, and the checkpoint's removal, wait for
//    the periodic write first, so that none writes over the other.

#include "checkpoints.h"

#include <chrono>
#include <expected>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/core/thread_setup.h"
#include "umbra/remote/liveness.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/resume/checkpoint_file.h"

namespace umbra::coordinator {

using ::umbra::core::Error;

Checkpoints::Checkpoints(std::string path, resume::CheckpointIdentity identity,
                         std::chrono::duration<double> interval,
                         const remote::Clock& clock)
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

void Checkpoints::WriteLater(render::CheckpointFrame frame) {
  AwaitWrite();
  due_ = (*clock_)() +
         std::chrono::duration_cast<std::chrono::steady_clock::duration>(
             interval_);
  writing_ = true;
  writer_ = std::jthread([this, frame = std::move(frame)] {
    core::ConfigureThread("checkpoint");
    if (auto written = Write(frame, core::ProgressLine::kNone);
        !written.has_value()) {
      UMBRA_LOG_ERROR(kCluster, "the checkpoint not written: {}",
                      written.error().message());
    }
    writing_ = false;
  });
}

std::expected<void, Error> Checkpoints::WriteNow(
    const render::CheckpointFrame& frame) {
  AwaitWrite();
  return Write(frame, core::ProgressLine::kWritten);
}

std::expected<void, Error> Checkpoints::Remove() {
  AwaitWrite();
  return resume::RemoveCheckpoint(path_);
}

render::CheckpointStatistics Checkpoints::Statistics() {
  AwaitWrite();
  const std::scoped_lock lock(mutex_);
  return statistics_;
}

void Checkpoints::AwaitWrite() {
  if (writer_.joinable()) {
    writer_.join();
  }
}

std::expected<void, Error> Checkpoints::Write(
    const render::CheckpointFrame& frame, core::ProgressLine line) {
  // The phase ends, failed, before the error is reported.
  core::ProgressPhase phase("Writing checkpoint", "files", 1,
                            core::ProgressRate::kHidden, line);
  const auto written = resume::WriteCheckpoint(path_, identity_, frame);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  phase.Add(1);
  const render::PhaseTime time = phase.Finish({
      {.value = written->bytes, .noun = "", .unit = core::SizeUnit::kBytes},
  });
  {
    const std::scoped_lock lock(mutex_);
    statistics_.time += time;
    ++statistics_.written;
    statistics_.bytes += written->bytes;
  }
  UMBRA_LOG_DEBUG(kCluster, "checkpoint: {}, {}",
                  core::FormatBytes(written->bytes),
                  core::FormatDuration(time));
  if (line == core::ProgressLine::kNone &&
      time > kSlowCheckpointShare * interval_) {
    UMBRA_LOG_WARNING(kCluster,
                      "Writing the checkpoint took {}, more than {:.0f}% of "
                      "its interval of {}: the run directory's disk is slow "
                      "for the size of the frame",
                      core::FormatDuration(time), kSlowCheckpointShare * 100.0,
                      core::FormatDuration(interval_));
  }
  return {};
}

}  // namespace umbra::coordinator
