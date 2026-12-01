// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a run's checkpoints are written while it renders; the thread is
// described in checkpoint_thread.h, the file in checkpoint.h.
//
// 1. A write takes the writing lock, so that the thread's and the
//    suspend's never overlap, then the checkpoint of the frames in progress
//    from the session, which waits for the devices' copies of their films.
// 2. It writes the file (WriteCheckpoint).
// 3. Its time, as its phase measured it, and its bytes add to the figures
//    the frame ending takes; a write slower than 5% of the interval is
//    warned about.
// 4. The thread sleeps an interval between writes, woken at once when it
//    is stopped; a write that fails is logged as an error, and the run
//    renders on, its last checkpoint left as it was.

#include "checkpoint_thread.h"

#include <chrono>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "checkpoint.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/session.h"

namespace umbra {

using ::umbra::core::Error;

Checkpoints::Checkpoints(delegate::Session& session, std::string path,
                         CheckpointIdentity identity,
                         std::chrono::seconds interval)
    : session_(&session),
      path_(std::move(path)),
      identity_(std::move(identity)),
      interval_(interval),
      thread_([this](const std::stop_token& stop) { Run(stop); }) {}

Checkpoints::~Checkpoints() { Stop(); }

void Checkpoints::SetFrame(std::optional<double> frame) {
  const std::scoped_lock lock(mutex_);
  frame_ = frame;
}

void Checkpoints::Stop() {
  thread_.request_stop();
  if (thread_.joinable()) {
    thread_.join();
  }
}

std::expected<bool, Error> Checkpoints::WriteNow() {
  return Write(std::stop_token(), core::ProgressLine::kWritten);
}

delegate::CheckpointStatistics Checkpoints::TakeStatistics() {
  const std::scoped_lock lock(mutex_);
  return std::exchange(statistics_, {});
}

void Checkpoints::Run(const std::stop_token& stop) {
  std::mutex sleeping;
  std::unique_lock lock(sleeping);
  while (!wake_.wait_for(lock, stop, interval_, [] { return false; }) &&
         !stop.stop_requested()) {
    lock.unlock();
    if (auto written = Write(stop, core::ProgressLine::kNone);
        !written.has_value()) {
      UMBRA_LOG_ERROR(kCore, "the checkpoint not written: {}",
                      written.error().message());
    }
    lock.lock();
  }
}

std::expected<bool, Error> Checkpoints::Write(const std::stop_token& stop,
                                              core::ProgressLine line) {
  const std::scoped_lock writing(writing_);
  std::optional<double> frame;
  {
    const std::scoped_lock lock(mutex_);
    frame = frame_;
  }
  // The phase ends, failed, before the error is reported. Its time includes
  // the wait for the devices' copies, which is what the render waits on it.
  core::ProgressPhase phase("Writing checkpoint", "files", 1,
                            core::ProgressRate::kHidden, line);
  const std::vector<delegate::CheckpointFrame> taken =
      session_->Checkpoint(frame, stop);
  if (taken.empty()) {
    return false;
  }
  const auto written = WriteCheckpoint(path_, identity_, taken);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  phase.Add(1);
  const delegate::PhaseTime time = phase.Finish({
      {.value = written->bytes, .noun = "", .unit = core::SizeUnit::kBytes},
  });
  Count(time, written->bytes, line);
  return true;
}

void Checkpoints::Count(delegate::PhaseTime time, std::uint64_t bytes,
                        core::ProgressLine line) {
  {
    const std::scoped_lock lock(mutex_);
    statistics_.time += time;
    ++statistics_.written;
    statistics_.bytes += bytes;
  }
  UMBRA_LOG_DEBUG(kCore, "checkpoint: {}, {}", core::FormatBytes(bytes),
                  core::FormatDuration(time));
  if (line == core::ProgressLine::kNone &&
      time > kSlowCheckpointShare * delegate::PhaseTime(interval_)) {
    UMBRA_LOG_WARNING(kCore,
                      "Writing the checkpoint took {}, more than {:.0f}% of "
                      "its interval of {}; a longer --checkpoint-interval "
                      "costs the render less",
                      core::FormatDuration(time), kSlowCheckpointShare * 100.0,
                      core::FormatDuration(interval_));
  }
}

}  // namespace umbra
