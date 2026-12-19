// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinate spaces of umbra's points, vectors and normals, as types.
// Each value names its space in its type. So a value used in the wrong
// space does not compile
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md). This
// file owns what a coordinate space is.
//
// A coordinate space is a frame: an origin and three axes. A point is given
// by its three coordinates in a frame. The same point of a scene has other
// coordinates in another frame. A transform carries the coordinates from
// one frame to the other (see include/umbra/base/math/transform.h). umbra's
// frames are right-handed, and measure lengths in meters.
//
// - World space is the frame of the stage once its units are meters. Every
//   prim is placed in world space, and every ray of a render travels in it.
// - Object space is a prototype's own frame, in which its points are
//   authored. Each instance places the prototype in the world by its
//   object-to-world transform.
// - Camera space is the camera's frame. Its origin is at the center of the
//   lens, and the camera looks down its -Z axis. +X points to the right of
//   the image and +Y up (see
//   include/umbra/render/backend/camera/camera_rays.h).
// - Light space is a light's own frame. The light's shape is centered at
//   its origin (see include/umbra/render/backend/light/light_shapes.h).
// - Dome space is the frame of a dome light's texture, with the texture's
//   top pole along +Y. The directions that look up the texture are given in
//   dome space. A texture maps in a frame of its own, with its pole fixed.
//   The stage aligns that pole with its up axis. The dome's orientation
//   then carries dome space into the dome's light space
//   (see include/umbra/contract/prim/light.h).
// - Shading space is the frame of a surface at a point, with the normal
//   along one axis. A BSDF is written in shading space. Shading space has
//   no tag.
//
// Five more frames serve the camera, its projection and its samples
// (include/umbra/render/backend/camera/camera_rays.h):
//
// - NDC (normalized device coordinates) is the frame a projection gives
//   (include/umbra/base/math/projection.h). It follows OpenEXR's worldToNDC.
//   The image's screen window runs from (0, 0) at its top left to (1, 1) at its
//   bottom right. The clipping range runs from 0 to 1 in z. The camera's
//   projection divides by the depth, which no affine transform does. So no
//   Transform reaches NDC, only a Projection.
// - Screen space is the plane of the screen window, in camera space. For a
//   perspective camera, the plane lies at a distance of 1 in front of the
//   lens, and is unitless. For an orthographic camera, the plane passes
//   through the camera's origin, in meters. x points right and y up. It
//   is 2D.
// - Raster space holds the image's pixels, x to the right and y down, in
//   pixels. The center of the pixel at column c and row r lies at
//   (c + ½, r + ½). It is 2D.
// - Lens space is the unit disk of the lens, centered at the origin. The
//   lens's radius scales it into camera space. It is 2D.
// - The unit square is [0, 1)². A uniform sample of two numbers lies there
//   before a mapping moves it into another space. The concentric mapping
//   takes it to a point of the lens. The pixel filter takes it to an
//   offset in raster space. It is 2D.
//
// A tag is an empty type. It costs nothing at run time and exists only for
// the compiler. Values of two spaces have different types. So adding them
// is a compile error. Applying a transform to a value outside the space it
// starts from is a compile error too. Without tags, a mix-up of spaces
// would render a plausible but wrong image.

#pragma once

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// World space: the stage's frame, in meters.
struct World {};

// Object space: a prototype's own frame.
struct Object {};

// Camera space: the camera's frame, looking down its -Z axis.
struct Camera {};

// Light space: a light's own frame, its shape centered at the origin.
struct Light {};

// Dome space: the frame of a dome light's texture, its top pole along +Y.
struct Dome {};

// NDC: the frame a camera's projection gives. The screen window runs from
// 0 to 1 in x and y, and the clipping range from 0 to 1 in z.
struct Ndc {};

// Screen space: the plane of a camera's screen window, y up.
struct Screen {};

// Raster space: an image's pixels, y down, in pixels.
struct Raster {};

// Lens space: the unit disk of a camera's lens.
struct Lens {};

// The unit square, [0, 1)², of a uniform sample of two numbers.
struct UnitSquare {};

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
