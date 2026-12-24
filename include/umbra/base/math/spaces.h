// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinate spaces that umbra measures positions in, as types. This file
// owns what a coordinate space is, and what each of umbra's spaces is.
//
// Coordinates. A program knows a place only as numbers. "3 m to the right and
// 2 m up" is a place, once it is known where to start, and which way is right
// and which is up. A coordinate space, or frame, fixes both:
//
// - the origin is the place that the measuring starts from;
// - the axes are three straight lines through the origin, named x, y and z.
//   Each is at a right angle to the other two, and has a positive side.
//
// Three numbers then say where a point is. They are its coordinates: how far to
// go from the origin along x, then along y, then along z. A negative number
// goes the other way along its axis. umbra measures in meters. The point
// (3, 2, 0) is here:
//
//      y
//      ▲
//      │
//    2 ┤ · · · · · · ● (3, 2, 0)
//      │             ·
//    1 ┤             ·
//      │             ·
//      ●───┬────┬────┬────▶ x
//   origin 1    2    3
//
// The third axis, z, is at a right angle to the page. It could point out of the
// page, toward the reader, or into it. In every frame of umbra it points out,
// when x points right and y points up. Such a frame is called right-handed.
//
// One point, two frames. A scene has many frames, each with its own origin.
// Take an object whose frame has its origin 10 m to the right of the world's
// origin, with its axes the same way round. One corner of the object is at
// (1, 2, 0) in the object's frame. The same corner is at (11, 2, 0) in the
// world's frame:
//
//      ▲                               ▲
//      │                               │   ● the corner:
//      │                               │     (1, 2, 0) in the object's frame,
//      │                               │     (11, 2, 0) in the world's frame
//      ●─────────── · · · ─────────────●─────────▶ x
//   the world's                   the object's
//   origin                        origin
//
// The corner did not move. Only the place it is measured from differs. A
// transform turns the coordinates in one frame into the coordinates in another
// (include/umbra/base/math/transform.h).
//
// Why there are many frames. Each task is easy in a frame of its own. Whoever
// models a wheel gives its points around the center of the wheel, wherever the
// car stands. What a camera sees is easy to find when the camera sits at the
// origin and looks along an axis.
//
// The problem. Three numbers do not say which frame they belong to. Code that
// takes the corner's (1, 2, 0) for world coordinates puts the corner 10 m away
// from where it is. Nothing crashes. The image is wrong, and may look right.
//
// The solution. The type of each value names its space, as Pointf<World> and
// Pointf<Object> do. Adding two values of different spaces does not compile.
// Neither does using a transform on a value that is not in the space the
// transform starts from
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md). The names
// World, Object and the others are tags: empty types, which only the compiler
// reads. They cost nothing as the program runs.
//
// The spaces of a scene. Each has three dimensions:
//
// - World space is the frame of the stage, which is the whole scene, once its
//   units are meters. Every prim, which is a thing of the scene such as a mesh
//   or a light, is placed in it. Every ray of a render travels in it.
// - Object space is the own frame of a prototype, which is a piece of geometry
//   that the scene may show many times. The prototype's points are given in
//   object space, once. Each instance is one showing of the prototype. Its
//   transform from object space to world space says where it stands
//   (include/umbra/render/frontend/delegate/instancer.h).
// - Camera space is the camera's frame. Its origin is the center of the lens.
//   +X points to the right of the image, and +Y points up. The camera looks
//   along −Z, so what lies in front of it has a negative z
//   (include/umbra/render/backend/camera/camera_rays.h). From the side:
//
//                  ▲ +Y
//                  │
//                  │
//       +Z ◀───────●───────▶ −Z, where the camera looks
//             center of
//             the lens
//
// - Light space is the own frame of a light, with the light's shape centered at
//   the origin (include/umbra/render/backend/light/light_shapes.h).
// - Dome space is the frame of the texture of a dome light. A dome light is
//   light that comes from all around, from infinitely far away, such as the
//   light of the sky. Its texture is a picture of those surroundings, and dome
//   space gives the directions that look up the picture. The top of the
//   picture, its pole, always lies along +Y. The scene may call another axis
//   up. So the dome has an orientation, a transform that carries dome space
//   into the dome's light space, and aligns the pole with the scene's up axis
//   when the scene asks for it (include/umbra/contract/prim/light.h).
// - Shading space is the frame of one point of a surface. One of its axes lies
//   along the normal, which points straight away from the surface
//   (include/umbra/base/math/values.h). A BSDF, the rule for how a surface
//   scatters light, is written in it
//   (include/umbra/render/frontend/delegate/material.h). Shading space has no
//   tag.
//
// The spaces of an image. The camera looks through a rectangle, the screen
// window, and what it sees through the window is the image
// (include/umbra/render/backend/camera/camera_rays.h). Three spaces measure
// places on that rectangle, each in its own way:
//
//    NDC                   raster space,             screen space
//                          for 4 × 2 pixels
//   (0, 0)                (0, 0)                           ▲ y
//      ┌─────────┬─▶ x       ┌───┬───┬───┬───┬─▶ x   ┌─────┼─────┐
//      │         │           │ ● │   │   │   │       │     │     │
//      │         │           ├───┼───┼───┼───┤       │     └─────┼─▶ x
//      │         │           │   │   │   │   │       │           │
//      ├─────────┘           ├───┴───┴───┴───┘       └───────────┘
//      ▼ y     (1, 1)        ▼ y           (4, 2)
//
// - NDC stands for normalized device coordinates. x and y run from (0, 0) at
//   the top left of the window to (1, 1) at its bottom right, whatever the size
//   of the image in pixels. NDC has a z too. It runs from 0 to 1 over the
//   clipping range, which is the range of depths that the camera sees. NDC
//   follows OpenEXR's worldToNDC. A camera that shows far things smaller has to
//   divide by their depth, and no Transform divides. So a value reaches NDC
//   only through a Projection (include/umbra/base/math/projection.h).
// - Raster space counts in pixels, x to the right and y down. It is 2D. The
//   pixel at column c and row r has its top left corner at (c, r), and its
//   center at (c + ½, r + ½). In the drawing, ● is the center of the first
//   pixel, at (½, ½).
// - Screen space is the plane that the window lies in, in camera space. It is
//   2D, with x to the right and y up. A perspective camera shows far things
//   smaller. Its plane lies at a distance of 1 in front of the lens, and its
//   numbers have no unit. An orthographic camera shows things at one size,
//   however far away they are. Its plane passes through the camera's origin,
//   and its numbers are meters.
//
// The spaces of the camera's random numbers. A camera draws points at random,
// such as the point of the lens that a ray leaves from. Two spaces hold them:
//
// - The unit square is [0, 1)²: the pairs of numbers that are each at least 0
//   and less than 1. Random numbers come as such pairs, spread evenly over the
//   square. Another step then maps the pair to the place that needs it. The
//   concentric mapping takes it to a point of the lens. The pixel filter takes
//   it to an offset in raster space. The unit square is 2D.
// - Lens space is the opening of the lens, as a disk of radius 1 about the
//   origin. A point of it, times the radius of the lens, is a point of the real
//   lens in camera space. Lens space is 2D.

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
