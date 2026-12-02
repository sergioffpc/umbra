// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a run's checkpoints are written while it renders, and how the
// interval of --checkpoint-interval is read; the thread is described in
// checkpoint_thread.h, the file in include/umbra/resume/checkpoint_file.h.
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
// 5. ParseInterval reads the count, then its unit, and refuses an interval
//    beyond a year, far longer than any render, so that the seconds never
//    overflow.

#include "checkpoint_thread.h"

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/core/thread_setup.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/session.h"
#include "umbra/resume/checkpoint_file.h"

namespace umbra {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

Checkpoints::Checkpoints(delegate::Session& session, std::string path,
                         resume::CheckpointIdentity identity,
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
  core::ConfigureThread("checkpoint");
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
  const auto written = resume::WriteCheckpoint(path_, identity_, taken);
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

std::expected<std::chrono::seconds, Error> ParseInterval(
    std::string_view text) {
  const auto invalid = [text] {
    return Error(ErrorCode::kInvalidArgument,
                 std::format("render: --checkpoint-interval: '{}' is no "
                             "interval: a whole number above 0, then s, m or "
                             "h (10m)",
                             text));
  };
  std::uint64_t count = 0;
  const char* const begin = std::to_address(text.begin());
  const auto [end, error] =
      std::from_chars(begin, std::to_address(text.end()), count);
  if (error != std::errc() || end == begin || count == 0) {
    return std::unexpected(invalid());
  }
  const std::string_view unit =
      text.substr(static_cast<std::size_t>(std::distance(begin, end)));
  constexpr std::uint64_t kSecondsPerMinute = 60;
  constexpr std::uint64_t kSecondsPerHour = 3600;
  std::uint64_t scale = 0;
  if (unit.empty() || unit == "s") {
    scale = 1;
  } else if (unit == "m") {
    scale = kSecondsPerMinute;
  } else if (unit == "h") {
    scale = kSecondsPerHour;
  } else {
    return std::unexpected(invalid());
  }
  // A year of seconds is far beyond any render, and far within the type.
  constexpr std::uint64_t kLongest = 366ULL * 24 * kSecondsPerHour;
  if (count > kLongest / scale) {
    return std::unexpected(invalid());
  }
  return std::chrono::seconds(static_cast<std::int64_t>(count * scale));
}

}  // namespace umbra
