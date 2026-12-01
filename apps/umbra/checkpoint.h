// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The checkpoint of a run as a file: `checkpoint` in the run directory
// (run_directory.h), one multipart OpenEXR file
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
// docs/adr/0030-a-run-writes-into-its-own-directory.md), and the thread that
// writes it while the run renders. What a checkpoint holds, and why, is in
// include/umbra/delegate/checkpoint.h.
//
// The file has one part per render var of each product of the frame in
// progress, named "<product>/<var>", the product by its index in the render
// settings ("0/color"), each a float32 image of the var's channels over the
// product's data window, compressed with ZIP. OpenEXR requires the parts of
// one file to share their display window, and the products may each have a
// resolution of their own: every part's display window is the widest width
// and the tallest height among the products, and its product's resolution
// is an attribute. Every part's header carries:
//
//   umbra:frame             the frame's time code (absent at the default
//                           time)
//   umbra:product           the product's index in the render settings
//   umbra:file              its file, once its frame has started
//   umbra:var               the var's name
//   umbra:resolution        the product's resolution: "1920 1080"; a
//                           checkpoint without it has each part's display
//                           window the product's resolution
//   umbra:samplesPerPixel   the passes the product renders in all
//   umbra:passes            the passes its means average
//   umbra:passRanges        which ones, as half-open ranges: "[0,4) [12,16)"
//   umbra:version           umbra's version, and the commit it was built
//   umbra:commit            from (empty when unknown)
//   umbra:scene             the scene, as the command line gave it
//   umbra:settings          the render settings prim's path
//   umbra:layers            one line per layer of the stage: its SHA-1, two
//                           spaces and its identifier
//   umbra:files             one line per texture the devices hold: its
//                           size in bytes, its modification time in
//                           nanoseconds since the epoch, and its path
//
// The file has no `.exr` suffix, so that a glob of the run's images never
// takes it for a frame; tev and `oiiotool --info` read it by its contents.
// It is written beside the old one, flushed and renamed over it, so a crash
// leaves the previous checkpoint whole. `umbra render --resume` reads it
// back (resume.h).
//
// While the run renders, a thread of its own writes one every interval, 10
// minutes by default: it takes the checkpoint of the frame in progress from the
// session, which asks the devices for copies of their films, and writes it.
// Each write is a phase of the render (docs/adr/0023-phases-are-timed-and-
// reported.md) with no line, whose time and bytes the frame's statistics
// keep; one that takes more than 5% of the interval is warned about, as it
// then costs the render time a user notices. The devices never wait for it.

#ifndef UMBRA_APPS_UMBRA_CHECKPOINT_H_
#define UMBRA_APPS_UMBRA_CHECKPOINT_H_

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/session.h"
#include "umbra/ext/oiio/oiio.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// How often a run writes its checkpoint by default: a crash loses at most
// this much of the render.
inline constexpr std::chrono::seconds kDefaultCheckpointInterval{600};

// The share of the interval a checkpoint may take before it is warned
// about.
inline constexpr double kSlowCheckpointShare = 0.05;

// The interval of `text`, --checkpoint-interval's value: a whole number
// above 0 followed by its unit, "s", "m" or "h" ("90s", "10m", "2h"), or
// alone for seconds. Fails with kInvalidArgument, naming the option, for
// anything else.
[[nodiscard]] std::expected<std::chrono::seconds, core::Error> ParseInterval(
    std::string_view text);

// What a checkpoint says of the run it belongs to, besides its frame: what
// a resumed run must match to continue it.
struct CheckpointIdentity {
  // umbra's version, and the commit it was built from, abbreviated; empty
  // when unknown.
  std::string umbra;
  std::string commit;
  // The scene, as the command line gave it.
  std::string scene;
  // The render settings prim's path.
  std::string settings;
  // A digest of every layer of the stage.
  std::vector<delegate::LayerDigest> layers;
};

// The digests of `layers`: of each one's file, or of its text. Fails when a
// file cannot be read.
[[nodiscard]] std::expected<std::vector<delegate::LayerDigest>, core::Error>
DigestLayers(std::span<const delegate::LayerSource> layers);

// Writes the checkpoint of `frame`, of the run `identity`, at `path`, as
// the file this header describes. Fails when the frame has no product, or
// as ext::oiio::WriteMultipartExr does.
[[nodiscard]] std::expected<ext::oiio::ExrWritten, core::Error> WriteCheckpoint(
    std::string_view path, const CheckpointIdentity& identity,
    const delegate::CheckpointFrame& frame);

// Removes the checkpoint at `path`, if any, with its temporary file: the
// run has completed or is cancelled. Fails with kUnavailable when a file
// is there and cannot be removed.
[[nodiscard]] std::expected<void, core::Error> RemoveCheckpoint(
    std::string_view path);

// The checkpoints of a run: the thread that writes one every interval while
// it renders, and the one written as it suspends. Thread-safe.
class Checkpoints {
 public:
  // Writes the checkpoints of `session`'s run, which `identity` is, at
  // `path`, every `interval` from now; `session` outlives it.
  Checkpoints(delegate::Session& session UMBRA_LIFETIME_CAPTURE_BY_THIS,
              std::string path, CheckpointIdentity identity,
              std::chrono::seconds interval);
  Checkpoints(const Checkpoints&) = delete;
  Checkpoints& operator=(const Checkpoints&) = delete;
  Checkpoints(Checkpoints&&) = delete;
  Checkpoints& operator=(Checkpoints&&) = delete;
  // Stops, as Stop does.
  ~Checkpoints();

  // Makes `frame`, none for the default time, the frame in progress, which
  // the next checkpoint holds: the frame the run renders, or renders next.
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
  // Takes the checkpoint of the frame in progress and writes it, in a phase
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
  CheckpointIdentity identity_;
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

#endif  // UMBRA_APPS_UMBRA_CHECKPOINT_H_
