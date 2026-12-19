// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device builds its render data from, as the render delegate hands it
// over at a commit (docs/adr/0013-devices-render-from-their-own-memory.md).
// The views are plain data: spans and string views into the host copies of
// the prims. They are valid only during the commit. They own nothing and
// hold no OpenUSD type. Each device copies what they show into its own
// memory before the commit ends, and renders from that copy alone.
//
// This file fixes the units and conventions in which every device reads
// render data. It includes the views of each kind of prim, each in a header
// of its own: prim_id.h, color.h, primvar.h, instance.h, emission.h,
// prototype.h, texture.h, material_network.h, light.h and camera.h.
//
// Lengths are in meters. A USD stage measures lengths in units of its own
// choosing. The render delegate scales every length by the stage's
// metersPerUnit as it syncs (see
// include/umbra/render/frontend/delegate/meters.h). So a light's radius, a
// camera's focal length and a mesh's points agree, whatever the stage's unit.
//
// Angles are in radians. UsdLux and IES files author degrees, and the
// render delegate converts them as it reads them. Lengths and angles are
// typed by their unit, base::quantity::Meters and base::quantity::Radians
// (include/umbra/base/quantity/quantity.h). The coordinates of points and
// transforms are the exception: they are typed by their space instead.
//
// Times are relative to the frame. The shutter runs from its open to its
// close. A prim that moves gives one value per motion sample, equally spaced
// over the shutter (see include/umbra/render/frontend/delegate/motion.h).
//
// Colors are in ACEScg, the reference color space: linear RGB on the AP1
// primaries, with the D60 white point. The renderer works in ACEScg, and
// the spectral uplift turns its colors into spectra
// (docs/adr/0007-spectral-rendering-from-acescg.md; see
// include/umbra/base/bridge/ocio/ocio.h). Emission is a luminance in nits,
// cd/m² (see include/umbra/render/frontend/delegate/light.h for the units of
// light). An exposure in stops scales it, and a color temperature in
// kelvins may tint it. Each is typed by its unit: base::quantity::Nits,
// Stops and Kelvins. An IES profile's intensities are base::quantity::Candelas.
// Materials are neutral networks
// (docs/adr/0008-materials-cross-as-neutral-networks.md).
//
// Points and transforms are umbra::base::math's, typed by their coordinate
// space (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md). A
// mesh's points are in its object space. Each placement carries an object, a
// light or a camera into world space, in double precision. A device may
// narrow the precision as it copies the placement. Transforms are affine and
// for row vectors. A point p, as the row [p 1], maps to [p 1]·M. So the
// translation, in meters, is the last row, and a chain of transforms reads left
// to right. An object's object-to-world transform is its own times its parent's
// (see include/umbra/base/math/transform.h for the mathematics).
//
// The layout is a structure of arrays. Each attribute is one array, which
// the ray-tracing libraries read in place:
// - Points are Float3 elements at a 16-byte stride, one array per motion
//   sample.
// - Triangles are three uint32 indices each.
// - Every numeric array starts at a multiple of kBufferAlignment, 16 bytes,
//   the alignment of a 128-bit vector load. So Embree takes it as a shared
//   buffer, and OptiX as a vertex or index buffer, with no conversion. See
//   include/umbra/render/frontend/scene/host_copy.h for how the host copies
//   guarantee it.
//
// Each struct lists its members beside its definition. The code that walks
// every member of a prim reads the list, such as the wire and the change
// set check's digest (see include/umbra/contract/prim/members.h).

#pragma once

#include <cstddef>

#include "umbra/base/colorimetry/color.h"  // IWYU pragma: export
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/camera.h"            // IWYU pragma: export
#include "umbra/contract/prim/emission.h"          // IWYU pragma: export
#include "umbra/contract/prim/instance.h"          // IWYU pragma: export
#include "umbra/contract/prim/light.h"             // IWYU pragma: export
#include "umbra/contract/prim/material_network.h"  // IWYU pragma: export
#include "umbra/contract/prim/prim_id.h"           // IWYU pragma: export
#include "umbra/contract/prim/primvar.h"           // IWYU pragma: export
#include "umbra/contract/prim/prototype.h"         // IWYU pragma: export
#include "umbra/contract/prim/texture.h"           // IWYU pragma: export

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// The alignment, in bytes, of the first element of every numeric array a
// view points to. It is the alignment of a 128-bit vector load, which
// Embree and OptiX need to read the array in place.
inline constexpr std::size_t kBufferAlignment = 16;

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
