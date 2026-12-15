// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device builds its render data from, as the render delegate hands it
// over at a commit (docs/adr/0013-devices-render-from-their-own-memory.md):
// views of plain data, spans and string views into the host copies of the
// prims, valid only during the commit. They own nothing and hold no OpenUSD
// type. Each device copies what they show into its own memory before the
// commit ends, and renders from that copy alone. This file fixes the units
// and conventions every device reads render data in, and includes the views
// of each kind of prim, each in a header of its own: prim_id.h, color.h,
// primvar.h, instance.h, emission.h, prototype.h, texture.h,
// material_network.h, light.h and camera.h.
//
// Lengths are in meters. A USD stage measures lengths in units of its own
// choosing; the render delegate scales every length by the stage's
// metersPerUnit as it syncs (see src/delegate/meters.h), so that a light's
// radius, a camera's focal length and a mesh's points agree whatever the
// stage's unit. Angles are in radians: the delegate converts the degrees
// UsdLux and IES files author as it reads them. Both are typed by their
// unit, core::Meters and core::Radians (include/umbra/core/quantity.h), but
// for the coordinates of points and transforms, typed by their space. Times are
// relative to the frame: the shutter runs from its open to its close, and a
// prim that moves gives one value per motion sample, equally spaced over the
// shutter (see src/delegate/motion.h).
//
// Colors are in ACEScg, the reference color space: linear RGB on the AP1
// primaries with the D60 white point, in which the renderer works and
// which the spectral uplift turns into spectra
// (docs/adr/0007-spectral-rendering-from-acescg.md; see
// include/umbra/ext/ocio/ocio.h). Emission is a luminance in nits, cd/m²
// (see src/delegate/light.h for the units of light). Materials are neutral
// networks (docs/adr/0008-materials-cross-as-neutral-networks.md).
//
// Points and transforms are umbra::math's, typed by their coordinate space
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md): a
// mesh's points are in its object space, and each placement carries an
// object, a light or a camera into the world, in double precision, which a
// device narrows as it copies. Transforms are affine and for row vectors: a
// point p, a row [p 1], maps to [p 1]·M, so the translation, in meters, is
// the last row and a chain of transforms reads left to right: an object's
// object-to-world transform is its own times its parent's (see
// include/umbra/math/transform.h for the mathematics).
//
// The layout is a structure of arrays: each attribute is one array, read in
// place by the ray-tracing libraries. Points are Float3 elements at a
// 16-byte stride, one array per motion sample, and triangles three uint32
// indices each. Every numeric array starts at a multiple of
// kBufferAlignment, 16 bytes, the alignment of a 128-bit vector load, so
// that Embree takes it as a shared buffer and OptiX as a vertex or index
// buffer with no conversion (see src/delegate/host_copy.h for how the host
// copies guarantee it).
//
// Each struct lists its members beside its definition, for the code that
// walks every member of a prim, the wire and the change set check's digest
// among them (see include/umbra/device/members.h).

#pragma once

#include <cstddef>

#include "umbra/core/safety.h"
#include "umbra/device/camera.h"            // IWYU pragma: export
#include "umbra/device/color.h"             // IWYU pragma: export
#include "umbra/device/emission.h"          // IWYU pragma: export
#include "umbra/device/instance.h"          // IWYU pragma: export
#include "umbra/device/light.h"             // IWYU pragma: export
#include "umbra/device/material_network.h"  // IWYU pragma: export
#include "umbra/device/prim_id.h"           // IWYU pragma: export
#include "umbra/device/primvar.h"           // IWYU pragma: export
#include "umbra/device/prototype.h"         // IWYU pragma: export
#include "umbra/device/texture.h"           // IWYU pragma: export

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// The alignment, in bytes, of the first element of every numeric array a
// view points to: that of a 128-bit vector load, which Embree and OptiX
// need to read the array in place.
inline constexpr std::size_t kBufferAlignment = 16;

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
