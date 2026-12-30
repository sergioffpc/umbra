// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The checkpoint of a run as a file: its layout, and how it is written and
// removed. This file owns the layout. What a checkpoint is, what it holds and
// why is in include/umbra/coordinator/checkpoint/checkpoint.h.
//
// Each file holds one frame. It is named `checkpoint.<frame>`, or `checkpoint`
// at the default time, in the run directory
// (include/umbra/coordinator/directory/run_directory.h,
// docs/adr/0030-a-run-writes-into-its-own-directory.md).
//
// Why OpenEXR. A checkpoint is mostly images: for each quantity of a product, a
// few floats per pixel. OpenEXR is a file format for such images
// (include/umbra/base/bridge/oiio/oiio.h). It keeps 32-bit floats exactly. One
// file may hold several images, its parts, and each part has a header, a list
// of named values called attributes. So umbra needs no format of its own, and
// people can look at how far a stopped run had come with the tools they have:
// tev shows the images, and `oiiotool --info -v` lists the headers.
//
// Parts. Each product of the frame in progress has these parts, in this order:
// 1. its counts: how many samples each pixel has;
// 2. one part per render var: the means of that var.
//
// A part's name is the product's index in the render settings, then the var's
// name. For example, a first product with a color and an albedo, and a second
// one with a depth, give five parts:
//
//   part              channels   holds
//   0/umbra:samples   1          the counts of product 0
//   0/color           4          its color, as CIE XYZ and alpha
//   0/albedo          3          its albedo
//   1/umbra:samples   1          the counts of product 1
//   1/depth           1          its depth
//
// Each part covers its product's data window, the rectangle of pixels that is
// rendered. The pixels are compressed with ZIP, which loses nothing.
//
// Display window. A part's display window is the size of its whole image.
// OpenEXR requires all parts of one file to have the same one, but products may
// have different resolutions. So every part takes the widest width and the
// tallest height among the products. For example, products of 1920 × 1080 and
// 1080 × 1920 give a display window of 1920 × 1920. An attribute holds each
// product's own resolution.
//
// Attributes. Every part's header says what the part holds:
//
//   umbra:frame             the frame's time code (absent at the default
//                           time)
//   umbra:product           the product's index in the render settings
//   umbra:file              the product's file (absent when the frame names
//                           none)
//   umbra:var               the var's name, or kSamplesVar for the counts
//   umbra:value             "CIE XYZ" for a var of light, whose part holds
//                           that instead of red, green and blue
//                           (absent for any other part)
//   umbra:resolution        the product's resolution: "1920 1080"
//   umbra:samplesPerPixel   the passes the product renders in all
//   umbra:passes            the fewest passes that a pixel's means average
//   umbra:zonePasses        how many passes each zone holds, one line per
//                           zone: its first image tile and its end, then its
//                           passes. "0 510: 48" is the first 48 passes of the
//                           image tiles 0 to 509
//   umbra:worldToCamera     how the product's camera sees the frame: the 16
//   umbra:worldToNDC        numbers of each matrix, row by row, in text, so
//                           that no digit is lost
//   umbra:pixelAspectRatio  the width of a pixel over its height
//
// The header also says which run the checkpoint is of. These attributes are the
// same in every part:
//
//   software                "umbra" and its version
//   umbra:version           umbra's version
//   umbra:commit            the commit umbra was built from, abbreviated
//                           (empty when unknown)
//   umbra:scene             the scene's canonical path (CanonicalScenePath)
//   umbra:settings          the render settings prim's path
//   umbra:deviceKind        the kind of device that the run renders on: "cpu"
//                           or "gpu"
//   umbra:layers            one line per layer of the stage: its SHA-1, two
//                           spaces and its identifier
//   umbra:colorConfig       the OpenColorIO config that the scene's colors
//                           are converted with: its SHA-1, two spaces and
//                           where it was read from
//   umbra:files             one line per texture the devices hold: its size
//                           in bytes, its modification time in nanoseconds
//                           since 1970, and its path. It is empty in the
//                           checkpoints of a coordinator node, which holds
//                           no texture
//
// A reader takes five absences as follows. A part without umbra:value holds
// its var's own channels. A part without umbra:resolution has its display
// window as the product's resolution. A file without umbra:colorConfig is of
// another build, and its color configuration is empty. A file without
// umbra:deviceKind is of another build too, and its kind is unknown. So is one
// without the camera's attributes, and its camera is the default one. The file
// still reads, so the refusal to resume from it names that build.
//
// The name. The file has no `.exr` suffix, so `*.exr` finds the images of a run
// and not its checkpoint. The tools above know the format by the file's
// contents.
//
// What a crash leaves. A new checkpoint of a frame replaces the last one. The
// process may end while it writes, and the last checkpoint must not be lost
// with the new one. So WriteCheckpoint writes the new one into a second file.
// For frame 7, that is `checkpoint.0007.tmp`. It waits until the disk has all
// of it, and only then renames it over `checkpoint.0007`. Then it waits until
// the disk has the new name too (include/umbra/base/bridge/oiio/oiio.h):
//
//   crash                        checkpoint.0007  checkpoint.0007.tmp
//   while it writes              the last one     part of the new one
//   after the write, before
//   the rename                   the last one     the new one
//   after the rename             the new one      none
//
// A power cut just after the rename, before the disk has the new name, may
// bring back the last checkpoint. So `checkpoint.0007` is always a whole one,
// also after a power cut. No resumed run reads the `.tmp` file. The next write
// starts it over, and RemoveCheckpoint deletes it.

#pragma once

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/stage_identity/stage_identity.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::checkpoint {

// What a checkpoint says of its run, besides the frame: with which program, and
// of which scene, the run renders. A run goes on from the checkpoint only when
// its own identity is the same
// (include/umbra/coordinator/checkpoint/resume.h).
struct CheckpointIdentity {
  // The build of umbra that renders the run
  // (include/umbra/base/core/build.h). The checkpoint records its version
  // whole and its commit abbreviated, as base::core::Abbreviated gives it.
  // An identity read back from a checkpoint holds the commit so.
  base::core::Build build;
  // The scene's canonical path, as CanonicalScenePath gives it.
  std::string scene;
  // The path, inside the scene, of the render settings prim: the object that
  // says which images to render, and how.
  std::string settings;
  // The kind of device that the run renders on. The two kinds do not render
  // quite alike (include/umbra/contract/metric/device_kind.h). A run always has
  // one. It is none in an identity read from a checkpoint that does not say.
  std::optional<contract::metric::DeviceKind> kind;
  // A digest of every layer of the stage. A layer is one of the files that make
  // up the scene, and a digest is a short text that changes with the file's
  // contents (include/umbra/contract/stage_identity/stage_identity.h).
  std::vector<contract::stage_identity::LayerDigest> layers;
  // The OpenColorIO config that the scene's colors are converted with: its
  // digest, and where it was read from
  // (include/umbra/contract/stage_identity/stage_identity.h).
  contract::stage_identity::ColorConfig color_config;
};

// Returns the one path that stands for the scene at `path`, however the command
// line spells it. The canonical path is absolute, has no "." or "..", and
// follows every symlink that exists on the way. For example, "shot.usda" and
// "../shots/shot.usda", both given in the directory /shots, are
// "/shots/shot.usda".
//
// The checkpoint needs it because the name of a run directory holds only the
// scene's file name. Two scenes of the same name in two directories share a run
// directory, and their canonical paths tell them apart.
//
// Returns the path as given when the system cannot resolve it.
[[nodiscard]] std::string CanonicalScenePath(std::string_view path);

// The umbra:var of the part that holds a product's count plane. No
// RenderVar prim or AOV can have this name, since neither name holds a
// colon.
inline constexpr std::string_view kSamplesVar = "umbra:samples";

// The `umbra:value` of a part of light, contract::product::FilmValue::kXyz.
inline constexpr std::string_view kXyzValue = "CIE XYZ";

// Writes the checkpoint of `frame` at `path`, as the file this header
// describes. `frame` is the frame in progress of the run `identity`. Returns
// once the file is on the disk, with its size. Fails with kInternal when the
// frame has no product, or as base::bridge::oiio::WriteMultipartExr does. The
// last checkpoint then stays as it was.
[[nodiscard]] std::expected<base::bridge::oiio::ExrWritten, base::core::Error>
WriteCheckpoint(std::string_view path, const CheckpointIdentity& identity,
                const CheckpointFrame& frame);

// Removes the checkpoint at `path`, if any, with its temporary file. The
// run calls it once the frame is finished. Fails with kUnavailable when a file
// is there and cannot be removed.
[[nodiscard]] std::expected<void, base::core::Error> RemoveCheckpoint(
    std::string_view path);

}  // namespace umbra::coordinator::checkpoint

UMBRA_ASSUME_NONNULL_END
