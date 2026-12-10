// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinate spaces umbra's points, vectors and normals are in, as
// types: each value names its space in its type, so that a value used in
// the wrong space does not compile
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md). This
// file owns what a coordinate space is.
//
// A coordinate space is a frame: an origin and three axes, in which a
// point is given by its three coordinates. The same point of a scene has
// other coordinates in another frame, and a transform carries them from
// one to the other (see include/umbra/math/transform.h). umbra's frames
// are right-handed and measure lengths in meters.
//
//   - World space: the frame of the stage once its units are meters, in
//     which every prim is placed and every ray of a render travels.
//   - Object space: a prototype's own frame, in which its points are
//     authored; each instance places it in the world by its
//     object-to-world transform.
//   - Camera space: the camera's frame, its origin at the center of the
//     lens, looking down its -Z axis, +X to the right of the image and +Y
//     up (see include/umbra/device/camera_rays.h).
//   - Light space: a light's own frame, in which its shape is centered at
//     the origin (see include/umbra/device/light_shapes.h).
//   - Dome space: the frame of a dome light's texture, its top pole along
//     +Y, in which the directions its texture is looked up with are given.
//     A texture maps in a frame of its own, with its pole fixed; the
//     stage aligns that pole with its up axis, and the dome's orientation
//     carries this frame into the dome's light space
//     (see include/umbra/device/light.h).
//   - Shading space: the frame of a surface at a point, its normal along
//     an axis, in which a BSDF is written. It arrives with the path
//     tracer, and has no tag yet.
//
// NDC is not one of them: the camera's projection onto its image divides
// by the depth, which no affine transform does, and so it has no tag.
//
// A tag is an empty type: it costs nothing at run time and exists only for
// the compiler. A value of one space and a value of another are of
// different types, so adding them, or applying a transform to a value
// outside the space it starts from, is a compile error, where a mix-up of
// spaces would otherwise render a plausible wrong image.

#pragma once

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::math {

// World space: the stage's frame, in meters.
struct World {};

// Object space: a prototype's own frame.
struct Object {};

// Camera space: the camera's frame, looking down its -Z axis.
struct Camera {};

// Light space: a light's own frame, its shape centered at the origin.
struct Light {};

// Dome space: a dome light's texture's frame, its top pole along +Y.
struct Dome {};

}  // namespace umbra::math

UMBRA_ASSUME_NONNULL_END
