// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The thread that writes a run's checkpoint while it renders, and the one
// written as it suspends, with the interval of --checkpoint-interval; the
// file itself is described in include/umbra/resume/checkpoint_file.h.
//
// While the run renders, the thread writes one every interval, 10 minutes by
// default: it takes the checkpoint of the frames in progress from the
// session, which asks the devices for copies of their films, and writes it.
// Each write is a phase of the render
// (docs/adr/0023-phases-are-timed-and-reported.md) with no line, whose time
// and bytes the frame's statistics keep; one that takes more than 5% of the
// interval is warned about, as it then costs the render time a user notices.
// The devices never wait for it.
//
// It is apart from the module resume so that what writes and reads the file
// needs no session: only this reaches into the render delegate.

#ifndef UMBRA_APPS_UMBRA_CHECKPOINT_THREAD_H_
#define UMBRA_APPS_UMBRA_CHECKPOINT_THREAD_H_

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

#include "umbra/core/error.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/session.h"
#include "umbra/resume/checkpoint_file.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// How often a run writes its checkpoint by default: a crash loses at most
// this much of the render.
inline constexpr std::chrono::seconds kDefaultCheckpointInterval{600};

// The interval of `text`, --checkpoint-interval's value: a whole number
// above 0 followed by its unit, "s", "m" or "h" ("90s", "10m", "2h"), or
// alone for seconds, at most a year. Fails with kInvalidArgument, naming
// the option, for anything else.
[[nodiscard]] std::expected<std::chrono::seconds, core::Error> ParseInterval(
    std::string_view text);

// The share of the interval a checkpoint may take before it is warned
// about.
inline constexpr double kSlowCheckpointShare = 0.05;

// The checkpoints of a run: the thread that writes one every interval while
// it renders, and the one written as it suspends. Thread-safe.
class Checkpoints {
 public:
  // Writes the checkpoints of `session`'s run, which `identity` is, at
  // `path`, every `interval` from now; `session` outlives it.
  Checkpoints(delegate::Session& session UMBRA_LIFETIME_CAPTURE_BY_THIS,
              std::string path, resume::CheckpointIdentity identity,
              std::chrono::seconds interval);
  Checkpoints(const Checkpoints&) = delete;
  Checkpoints& operator=(const Checkpoints&) = delete;
  Checkpoints(Checkpoints&&) = delete;
  Checkpoints& operator=(Checkpoints&&) = delete;
  // Stops, as Stop does.
  ~Checkpoints();

  // Makes `frame`, none for the default time, the oldest frame not
  // written, which the next checkpoint holds when no frame is in progress:
  // the frame the run renders, or renders next.
  void SetFrame(std::optional<double> frame) UMBRA_EXCLUDES(mutex_);

  // Stops writing checkpoints every interval, once the one being written,
  // if any, is.
  void Stop();

  // Writes a checkpoint now, as a phase with a line, "Writing checkpoint":
  // the run suspends, its devices stopped. Gives whether one was written:
  // none is when no frame has started. Fails as WriteCheckpoint does.
  [[nodiscard]] std::expected<bool, core::Error> WriteNow()
      UMBRA_EXCLUDES(mutex_);

  // The figures of the checkpoints written since the last call, which the
  // frame ending keeps in its statistics.
  [[nodiscard]] delegate::CheckpointStatistics TakeStatistics()
      UMBRA_EXCLUDES(mutex_);

 private:
  // Writes one every interval_ until `stop`.
  void Run(const std::stop_token& stop) UMBRA_EXCLUDES(mutex_);
  // Takes the checkpoint of the frames in progress and writes it, in a phase
  // whose line `line` says; counts it into the figures. Gives whether one
  // was written.
  [[nodiscard]] std::expected<bool, core::Error> Write(
      const std::stop_token& stop, core::ProgressLine line)
      UMBRA_EXCLUDES(mutex_);
  // Counts a checkpoint written in `time`, of `bytes` bytes, into the
  // figures, and warns when one written every interval, with no line, took
  // too long of it.
  void Count(delegate::PhaseTime time, std::uint64_t bytes,
             core::ProgressLine line) UMBRA_EXCLUDES(mutex_);

  // The session whose progress it reads.
  delegate::Session* session_;
  // Where it writes, and what it says of the run.
  std::string path_;
  resume::CheckpointIdentity identity_;
  // How often it writes.
  std::chrono::seconds interval_;
  // Held while a checkpoint is written, so that two never overlap.
  std::mutex writing_;
  // Guards the frame and the figures.
  std::mutex mutex_;
  // See SetFrame.
  std::optional<double> frame_ UMBRA_GUARDED_BY(mutex_);
  // See TakeStatistics.
  delegate::CheckpointStatistics statistics_ UMBRA_GUARDED_BY(mutex_);
  // Wakes the thread when it is stopped.
  std::condition_variable_any wake_;
  // Writes every interval; declared last, so that it stops first.
  std::jthread thread_;
};

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_CHECKPOINT_THREAD_H_
