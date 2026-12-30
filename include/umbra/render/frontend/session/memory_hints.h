// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The hints of `umbra check`: what to cut when a frame does not fit a device
// (docs/adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md).
// This file owns the rules of these hints.
//
// The problem. The tree of a check
// (include/umbra/device/pipeline/memory_check.h) says where in the scene the
// memory lies. It does not say what to change. A user who sees 12 GiB under
// /World/Trees still has to guess whether the meshes are diced too finely, or
// are large by their nature.
//
// The solution. Two rules read the figures of the check, as the run's hints
// read the figures of a run (docs/adr/0025-a-run-ends-with-measured-hints.md).
// Each gives a hint only when its figures point at one cause, and the hint
// says what the check measures, what explains it, and the remedy
// (include/umbra/contract/metric/hints.h). Both read a frame that a device
// may not fit: its maximum is above the device's capacity. Of a frame that
// fits, they say nothing.
//
//   dicing-rate    a mesh diced in the sync takes a quarter of the frame's
//                  maximum or more, and a coarser dicing rate, at most four
//                  times the one in use, would save the bytes too many
//   texture-size   a texture takes a tenth of the frame's maximum or more,
//                  has four texels or more across for each pixel across that
//                  its prims cover, and a texture as large as those pixels
//                  would save the bytes too many
//
// The dicing rate. A diced mesh has its edges cut until each spans the dicing
// rate in pixels (include/umbra/render/frontend/subdivision/dicing.h). Its
// triangles fill an area, so a rate twice as large leaves a quarter of them:
// the triangles fall with the square of the rate. A mesh of b bytes that has
// to lose e of them keeps (b − e) / b of its triangles at the rate
//
//   r' = r · √(b / (b − e))
//
// rounded up to a tenth of a pixel. Its bytes fall as its triangles do, up to
// the parts that do not grow with them. umbra:dicingRate is one setting for
// every diced mesh, so the other diced meshes save bytes too.
//
// The size of a texture. A texture whose prims cover 300 pixels across shows
// no more detail with more than about 300 texels across: each pixel averages
// the texels it covers. A texture of T texels across, at the power of two T'
// at or above the pixels, keeps (T' / T)² of its texels, and of its bytes.

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/metric/hints.h"
#include "umbra/device/pipeline/memory_check.h"
#include "umbra/render/frontend/session/frame_estimate.h"
#include "umbra/render/frontend/subdivision/dicing.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

// A frame that the devices of a group may not fit, as the rules read it.
struct MemoryShortfall {
  // The devices, by their names, joined by commas ("gpu0, gpu1").
  std::string devices;
  // The frame's whole estimate on each of them.
  contract::metric::ByteRange bytes;
  // The bytes of each one's memory.
  base::quantity::Bytes capacity{0};
  // The name of the frame ("frame 1001").
  std::string label;
};

// A mesh that the sync diced, as the dicing rule reads it.
struct DicedMesh {
  // Its path in the memory tree.
  std::string path;
  // Its bytes on the devices, every kind summed.
  contract::metric::ByteRange bytes;
  // Its triangles after dicing.
  contract::metric::TriangleCount triangles;
};

// The tag of a texture's texels, the pixels of its image.
struct Texel {
  // Texels are counted in 32 bits.
  using Rep = std::uint32_t;
};
// How many texels there are.
using TexelCount = base::quantity::Count<Texel>;

// A texture, as the texture rule reads it.
struct TextureFigures {
  // Its path in the memory tree, its file's.
  std::string path;
  // Its bytes on the devices.
  contract::metric::ByteRange bytes;
  // Its texels across, along its longer side.
  TexelCount texels;
  // The pixels across that the prims which read it cover in the frame, the
  // largest of them.
  subdivision::Pixels<double> covered{0.0};
};

// The share of the frame's maximum that a diced mesh takes to be the cause.
inline constexpr base::quantity::Fraction kDicedShare{0.25F};
// The most that the dicing rule multiplies the dicing rate by.
inline constexpr double kMostRateFactor = 4.0;
// The share of the frame's maximum that a texture takes to be the cause.
inline constexpr base::quantity::Fraction kTextureShare{0.1F};
// The texels across, for each pixel across, from which a texture is far
// larger than its pixels.
inline constexpr double kTexelsPerPixel = 4.0;

// The dicing-rate hint of `frame`, whose diced meshes are `meshes`, diced at
// `rate` (see the top of this file). It reads the largest mesh. None when the
// frame fits, when that mesh takes less than kDicedShare of the frame, or
// when a rate kMostRateFactor times `rate` would not save the bytes too many.
[[nodiscard]] std::optional<contract::metric::Hint> DicingHint(
    const MemoryShortfall& frame, std::span<const DicedMesh> meshes,
    subdivision::Pixels<double> rate);

// The texture-size hint of `frame`, whose textures are `textures` (see the top
// of this file). Of the textures that the rule finds, it names the one whose
// smaller texture saves the most. None when it finds none, or the frame fits.
[[nodiscard]] std::optional<contract::metric::Hint> TextureSizeHint(
    const MemoryShortfall& frame, std::span<const TextureFigures> textures);

// The hints of a check: those of each group of `groups` that may not fit,
// read from the tree of its first device among `devices` in the frame that
// decides its verdict. `frames` holds what the session found of each frame
// checked, and `names` their names ("frame 1001"). The dicing rule reads the
// meshes of that tree that the frame diced. A hint that two groups share
// appears once. A device estimates no texels, so the texture rule has no
// texture to read here.
[[nodiscard]] std::vector<contract::metric::Hint> CheckHints(
    std::span<const device::pipeline::DeviceGroup> groups,
    std::span<const device::pipeline::CheckedDevice> devices,
    std::span<const FrameEstimate> frames, std::span<const std::string> names);

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
