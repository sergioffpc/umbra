// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The checkpoint of a run as a file: `checkpoint` in the run directory
// (run_directory.h), one multipart OpenEXR file
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
// docs/adr/0030-a-run-writes-into-its-own-directory.md). What a checkpoint
// holds, and why, is in include/umbra/delegate/checkpoint.h; the thread that
// writes one while the run renders is in checkpoint_thread.h.
//
// The file has one part per render var of each product of each frame in
// progress, at most two (docs/adr/0027-devices-run-one-frame-ahead.md),
// named "<product>/<var>" for the oldest frame and "next/<product>/<var>"
// for the one after it, the product by its index in the render settings
// ("0/color"), each a float32 image of the var's channels over the
// product's data window, compressed with ZIP. OpenEXR requires the parts of
// one file to share their display window, and the products may each have a
// resolution of their own: every part's display window is the widest width
// and the tallest height among the products, and its product's resolution
// is an attribute. Every part's header carries:
//
//   umbra:frame             the frame's time code (absent at the default
//                           time)
//   umbra:frameInProgress   1 for the frame after the oldest; absent for
//                           the oldest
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
//   umbra:scene             the scene's canonical path (CanonicalScenePath)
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
// The thread that writes one every interval while the run renders is in
// checkpoint_thread.h.

#ifndef UMBRA_APPS_UMBRA_CHECKPOINT_H_
#define UMBRA_APPS_UMBRA_CHECKPOINT_H_

#include <chrono>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/session.h"
#include "umbra/ext/oiio/oiio.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// How often a run writes its checkpoint by default: a crash loses at most
// this much of the render.
inline constexpr std::chrono::seconds kDefaultCheckpointInterval{600};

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
  // The scene's canonical path, as CanonicalScenePath gives it.
  std::string scene;
  // The render settings prim's path.
  std::string settings;
  // A digest of every layer of the stage.
  std::vector<delegate::LayerDigest> layers;
};

// The scene at `path`, as the command line gives it, by its canonical path:
// absolute, with no "." or "..", and with every symlink that exists on the
// way resolved, so that every spelling of one file, from any working
// directory, gives the same path. A run directory is named after the
// scene's file name only, so two files of one name in two directories share
// it; their canonical paths tell them apart. The path as given when it
// cannot be resolved.
[[nodiscard]] std::string CanonicalScenePath(std::string_view path);

// The digests of `layers`: of each one's file, or of its text. Fails when a
// file cannot be read.
[[nodiscard]] std::expected<std::vector<delegate::LayerDigest>, core::Error>
DigestLayers(std::span<const delegate::LayerSource> layers);

// The frames in progress a checkpoint holds at most.
inline constexpr std::int32_t kMostFramesInProgress = 2;

// Writes the checkpoint of `frames`, the frames in progress of the run
// `identity`, the oldest first, at most kMostFramesInProgress, at `path`, as
// the file this header describes; the textures are the first frame's.
// Fails when the frames have no var, or more than two, or as
// ext::oiio::WriteMultipartExr does.
[[nodiscard]] std::expected<ext::oiio::ExrWritten, core::Error> WriteCheckpoint(
    std::string_view path, const CheckpointIdentity& identity,
    std::span<const delegate::CheckpointFrame> frames);

// Removes the checkpoint at `path`, if any, with its temporary file: the
// run has completed or is cancelled. Fails with kUnavailable when a file
// is there and cannot be removed.
[[nodiscard]] std::expected<void, core::Error> RemoveCheckpoint(
    std::string_view path);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_CHECKPOINT_H_
