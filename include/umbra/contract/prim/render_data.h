// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Render data: what a device renders from, and the form in which it receives
// it. This file owns what render data is, and the units and conventions that
// every number in it follows.
//
// Two sides. On one side is the render frontend, the part of umbra that reads
// the scene. On the other are the devices, the CPUs and GPUs that render
// (include/umbra/device/pipeline/device.h). A device renders from its own
// memory, so everything it needs has to go from the one side to the other.
//
// The problem. A number alone does not say what it means. Suppose that the
// frontend hands over a lamp 250 away, in the centimeters of the scene. A
// device that counts in meters puts the lamp a hundred times too far, and the
// image comes out nearly black. No function fails, and nothing says why.
//
// The solution. Both sides use the types of this module, and one set of
// conventions. The frontend converts each value once, as it reads the scene
// (include/umbra/render/frontend/scene/host_copy.h). Every device then reads
// the numbers as they are, and converts no unit.
//
// From the scene to render data. The frontend holds the converted values in
// host copies, in the memory of the host, which is the part of umbra outside
// the devices. A device receives views of them:
//
//    the host                the memory of a device
//   ┌─────────────┐  views  ┌──────────┐ builds ┌──────────────────────┐
//   │ host copies ├────────▶│  copies  ├───────▶│ structures and lists │
//   └─────────────┘         └──────────┘        └──────────────────────┘
//                           └──────────────── render data ─────────────┘
//
// 1. The host hands every device the same views, in a change set
//    (include/umbra/contract/prim/change_set.h). A view is a struct of this
//    module. It holds plain values, and the address and length of each array,
//    as a span or a string view. It owns nothing, and holds no OpenUSD type. It
//    is valid only until the device has committed the change set.
// 2. The device copies what it needs of the views into its own memory.
// 3. From that, it builds what makes rendering fast: the structures that find
//    what a ray meets (include/umbra/device/memory/accel_update.h), and lists
//    such as the color of each material.
//
// What the device then holds is its render data. It renders from that alone
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// The kinds. The scene is made of prims, and each kind has a view in a header
// of its own:
//
//   view              what it is                       header
//   Prototype         a mesh, and where it is shown    prototype.h
//   Light             a lamp, the sun or the sky       light.h
//   MaterialNetwork   what a surface is made of        material_network.h
//   Camera            what an image is seen through    camera.h
//   Texture           an image file                    texture.h
//
// Four more headers hold their parts: prim_id.h, primvar.h, instance.h and
// emission.h. This file includes them all, and the color
// (include/umbra/base/colorimetry/color.h).
//
// Units. Each number that measures something has one unit, and its type says
// which (include/umbra/base/quantity/quantity.h):
//
//   value                               unit       type
//   length, such as a lamp's radius     meters     Meters
//   angle, such as a lamp's cone        radians    Radians
//   how bright a light is               nits       Nits
//   exposure, which scales that         stops      Stops
//   color temperature, which tints it   kelvins    Kelvins
//   intensity in an IES profile         candelas   Candelas
//
// - A scene measures lengths in a unit of its own choosing, and its angles are
//   in degrees. The frontend converts both
//   (include/umbra/render/frontend/delegate/meters.h).
// - A nit is one candela per square meter. The units of light are explained in
//   include/umbra/render/frontend/delegate/light.h.
// - The parameters of a material have no unit. Its nodes give them a meaning
//   (include/umbra/contract/prim/material_network.h).
//
// Colors. Every color is in ACEScg: linear red, green and blue on the primaries
// called AP1, with the white point D60
// (include/umbra/base/colorimetry/colorimetry.h). The renderer turns them into
// spectra (docs/adr/0007-spectral-rendering-from-acescg.md). The pixels of a
// texture are the exception. They stay in their file, and the view names their
// color space.
//
// Places. Coordinates are in meters too, but their type names their coordinate
// space instead (include/umbra/base/math/spaces.h). The points of a mesh are in
// its object space. An instance, a light and a camera each have a transform
// that carries them into the world. Transforms are in double precision, and a
// device may round them to float as it copies them.
//
// A transform is a table M of 4 × 4 numbers, for row vectors
// (include/umbra/base/math/transform.h). A point p, written as the row [p 1],
// goes to
//
//   [p 1] · M
//
// So the last row of M is the move, in meters. In a product of transforms, the
// leftmost applies first. A wheel on a car goes to the world by the wheel's own
// transform times the car's.
//
// Times. No view holds a time. The camera's shutter is open for a while, and
// what moves meanwhile has several values, its motion samples. They are equally
// spaced over the shutter: the first as it opens, and the last as it closes.
// With three, the middle one is halfway
// (include/umbra/render/frontend/delegate/motion_samples.h). What stands still
// has one.
//
// Layout. Each attribute of a mesh is one array: one for the points, one for
// the triangles, and so on. A point is a Float3, its x, y and z and then 4
// unused bytes, so that each point starts 16 bytes after the one before:
//
//   byte   0       4       8       12      16      20      24      28
//          ┌───────┬───────┬───────┬───────┬───────┬───────┬───────┬───────┐
//          │  x₀   │  y₀   │  z₀   │   0   │  x₁   │  y₁   │  z₁   │   0   │
//          └───────┴───────┴───────┴───────┴───────┴───────┴───────┴───────┘
//          └────────── point 0 ───────────┘└────────── point 1 ────────────┘
//
// A triangle is three whole numbers of 32 bits. Embree and OptiX, the libraries
// that trace the rays, read the points and the triangles in place, as the
// device copied them. Every array of numbers starts at an address that is a
// multiple of kBufferAlignment, 16 bytes.
//
// Each struct lists its members beside its definition, for the code that goes
// through all the members of a prim (include/umbra/contract/prim/members.h).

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

// The alignment, in bytes, of every numeric array a view points to: its first
// element lies at a multiple of 16. A processor can then load 16 bytes, 128
// bits, in one aligned step. Embree and OptiX accept multiples of 4, and OptiX
// recommends 16 for the points, to build its structures faster
// (vertexBuffers in optix_types.h).
inline constexpr std::size_t kBufferAlignment = 16;

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
