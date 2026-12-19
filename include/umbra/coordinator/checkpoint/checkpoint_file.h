// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The checkpoint of a run as a file. The file is `checkpoint` in the run
// directory (include/umbra/coordinator/directory/run_directory.h), one
// multipart OpenEXR file (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
// docs/adr/0030-a-run-writes-into-its-own-directory.md). This header owns
// the file's layout. include/umbra/coordinator/checkpoint/checkpoint.h says
// what a checkpoint holds, and why.
//
// The file holds one frame, the frame in progress, since frames render one
// after another (docs/adr/0036-frames-render-one-after-another.md). For each
// product of that frame, the file has these parts:
// 1. one part of the product's count plane, the samples of each pixel;
// 2. one part per render var.
//
// A part is named "<product>/<var>", the product by its index in the render
// settings. Examples are "0/color", and "0/umbra:samples" for the counts
// (kSamplesVar). Each part is a float32 image over the product's data
// window, compressed with ZIP. The image holds the var's channels, or the
// one channel of the counts.
//
// OpenEXR requires the parts of one file to share their display window.
// The products may each have their own resolution. So every part's display
// window takes the widest width and the tallest height among the products.
// An attribute holds the product's own resolution.
//
// Every part's header carries these attributes:
//
//   umbra:frame             the frame's time code (absent at the default
//                           time)
//   umbra:product           the product's index in the render settings
//   umbra:file              the product's file, once its frame has started
//   umbra:var               the var's name, or kSamplesVar for the counts
//   umbra:value             what the part's floats are: "CIE XYZ" for a var
//                           of light
//   umbra:resolution        the product's resolution: "1920 1080"
//   umbra:samplesPerPixel   the passes the product renders in all
//   umbra:passes            the passes the part's means average
//   umbra:passRanges        those passes, as half-open ranges:
//                           "[0,4) [12,16)"
//   umbra:version           umbra's version
//   umbra:commit            the commit umbra was built from, abbreviated
//                           (empty when unknown)
//   umbra:scene             the scene's canonical path (CanonicalScenePath)
//   umbra:settings          the render settings prim's path
//   umbra:layers            one line per layer of the stage: its SHA-1, two
//                           spaces and its identifier
//   umbra:files             one line per texture the devices hold: its
//                           size in bytes, its modification time in
//                           nanoseconds since the epoch, and its path
//
// A part without umbra:value holds its var's own channels. A run whose film
// holds light does not resume from a checkpoint that holds light as RGB. A
// checkpoint without
// umbra:resolution has each part's display window as the product's
// resolution.
//
// The file has no `.exr` suffix, so a glob of the run's images never takes
// it for a frame. tev and `oiiotool --info` read it by its contents.
// WriteCheckpoint writes the new file beside the old one, flushes it and
// renames it over the old one. A crash thus leaves the previous checkpoint
// whole. A resumed run reads the file back
// (include/umbra/coordinator/checkpoint/resume.h).

#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::checkpoint {

// What a checkpoint says of its run, besides the frame. A resumed run must
// match the identity to continue the run.
struct CheckpointIdentity {
  // The build of umbra that renders the run
  // (include/umbra/base/core/build.h). The checkpoint records its version
  // whole and its commit abbreviated, as base::core::Abbreviated gives it.
  // An identity read back from a checkpoint holds the commit so.
  base::core::Build build;
  // The scene's canonical path, as CanonicalScenePath gives it.
  std::string scene;
  // The render settings prim's path.
  std::string settings;
  // A digest of every layer of the stage.
  std::vector<contract::provenance::LayerDigest> layers;
};

// The canonical path of the scene at `path`, as the command line gives it.
// The canonical path is absolute, has no "." or "..", and resolves every
// symlink that exists on the way. So every spelling of one file, from any
// working directory, gives the same path. A run directory takes only the
// scene's file name. Two files of one name in two directories thus share a
// run directory, and their canonical paths tell them apart. Returns the
// path as given when it cannot be resolved.
[[nodiscard]] std::string CanonicalScenePath(std::string_view path);

// The umbra:var of the part that holds a product's count plane. No
// RenderVar prim or AOV can have this name, since neither name holds a
// colon.
inline constexpr std::string_view kSamplesVar = "umbra:samples";

// The `umbra:value` of a part of light, contract::product::FilmValue::kXyz.
inline constexpr std::string_view kXyzValue = "CIE XYZ";

// Writes the checkpoint of `frame` at `path`, as the file this header
// describes. `frame` is the frame in progress of the run `identity`. Fails
// when the frame has no var, or as base::bridge::oiio::WriteMultipartExr does.
[[nodiscard]] std::expected<base::bridge::oiio::ExrWritten, base::core::Error>
WriteCheckpoint(std::string_view path, const CheckpointIdentity& identity,
                const CheckpointFrame& frame);

// Removes the checkpoint at `path`, if any, with its temporary file. The
// run calls it when the run completes or is cancelled. Fails with
// kUnavailable when a file is there and cannot be removed.
[[nodiscard]] std::expected<void, base::core::Error> RemoveCheckpoint(
    std::string_view path);

}  // namespace umbra::coordinator::checkpoint

UMBRA_ASSUME_NONNULL_END
