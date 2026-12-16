// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The checkpoint of a run as a file: `checkpoint` in the run directory
// (include/umbra/resume/run_directory.h), one multipart OpenEXR file
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
// docs/adr/0030-a-run-writes-into-its-own-directory.md). This file owns its
// layout. What a checkpoint holds, and why, is in
// include/umbra/render/checkpoint.h.
//
// The file holds one frame, the frame in progress, since frames render one
// after another (docs/adr/0036-frames-render-one-after-another.md). For each
// product of that frame it has one part of its count plane, each pixel's
// samples, then one part per render var, named "<product>/<var>", the product
// by its index in the render settings ("0/color", and "0/umbra:samples" for the
// counts: kSamplesVar). Each part is a float32 image of the var's channels, or
// of the one channel of the counts, over the product's data window, compressed
// with ZIP. OpenEXR requires the parts of one file to share their display
// window, and the products may each have a resolution of their own: every
// part's display window is the widest width and the tallest height among the
// products, and its product's resolution is an attribute. Every part's header
// carries:
//
//   umbra:frame             the frame's time code (absent at the default
//                           time)
//   umbra:product           the product's index in the render settings
//   umbra:file              its file, once its frame has started
//   umbra:var               the var's name, or kSamplesVar for the counts
//   umbra:value             what its floats are, "CIE XYZ", for a var of
//                           light; a part without it holds its var's own
//                           channels, and a run whose film holds light does
//                           not resume from one of RGB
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
// leaves the previous checkpoint whole. A resumed run reads it back
// (include/umbra/resume/resume.h).

#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::resume {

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
  std::vector<render::LayerDigest> layers;
};

// The scene at `path`, as the command line gives it, by its canonical path:
// absolute, with no "." or "..", and with every symlink that exists on the
// way resolved, so that every spelling of one file, from any working
// directory, gives the same path. A run directory is named after the
// scene's file name only, so two files of one name in two directories share
// it; their canonical paths tell them apart. The path as given when it
// cannot be resolved.
[[nodiscard]] std::string CanonicalScenePath(std::string_view path);

// The umbra:var of the part that holds a product's count plane: a name no
// RenderVar prim, nor AOV, can have, since neither holds a colon.
inline constexpr std::string_view kSamplesVar = "umbra:samples";

// The `umbra:value` of a part of light, render::FilmValue::kXyz.
inline constexpr std::string_view kXyzValue = "CIE XYZ";

// Writes the checkpoint of `frame`, the frame in progress of the run
// `identity`, at `path`, as the file this header describes. Fails when the
// frame has no var, or as ext::oiio::WriteMultipartExr does.
[[nodiscard]] std::expected<ext::oiio::ExrWritten, core::Error> WriteCheckpoint(
    std::string_view path, const CheckpointIdentity& identity,
    const render::CheckpointFrame& frame);

// Removes the checkpoint at `path`, if any, with its temporary file: the
// run has completed or is cancelled. Fails with kUnavailable when a file
// is there and cannot be removed.
[[nodiscard]] std::expected<void, core::Error> RemoveCheckpoint(
    std::string_view path);

}  // namespace umbra::resume

UMBRA_ASSUME_NONNULL_END
