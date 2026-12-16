// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a CPU device holds of the prims committed to it, in the tables by id of
// include/umbra/device/id_table.h, in its node's memory: its copies of the
// prims, the BVHs built from them, and the TLAS that instances them
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// The BVHs are the two levels a ray traces: one per prototype and per
// shaped light, and the TLAS of their instances; see
// src/device/cpu/trace.h. A BVH reads its prototype's points and
// triangles, or its light's shape, in place, from the record it is held
// with, so a record must stay where it is while its BVH lives: the id
// tables keep each value at one address until its id is removed.

#pragma once

#include <optional>
#include <vector>

#include "bvh.h"
#include "copies.h"
#include "umbra/core/safety.h"
#include "umbra/device/accel_update.h"
#include "umbra/device/color.h"
#include "umbra/device/id_table.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/owners.h"
#include "umbra/light/emitter.h"
#include "umbra/light/light_shapes.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// A prototype held: its copy, and its BVH.
struct PrototypeRecord {
  // The device's own copy, in the node's memory, which the BVH reads.
  PrototypeCopy copy;
  // The BLAS of its triangles, in object space.
  ext::embree::Scene bvh;
  // How the BVH was built: static until its points first change, then
  // refittable (device::PlanAccelUpdate).
  BvhKind kind = BvhKind::kStatic;
  // The refits in a row since it was built, up to device::kMaxRefits: each
  // loosens its boxes.
  int refits = 0;
  // What the last commit did to its BVH: none when it built it, as it
  // added the prototype.
  std::optional<device::AccelUpdate> event;
};

// A light held: its copy and, when rays meet it, its shape, which its BVH
// holds. Its BVH reads its shape where it is: the table it is held in
// keeps it there.
struct LightRecord {
  // The device's own copy of the light.
  Copy<device::Light> copy;
  // Its shape in its own space, in meters; none for a distant light, a
  // dome or a portal, which no ray meets.
  std::optional<light::LightShape> shape;
  // The BLAS of its one user primitive; null without a shape.
  ext::embree::Scene bvh;
};

// Everything a CPU device holds of the commits, each kind by its dense id.
struct Held {
  // Every prototype, with its BVH.
  device::IdTable<PrototypeRecord, device::PrototypeId> prototypes;
  // Every light, with the BVH of its shape when it has one.
  device::IdTable<LightRecord, device::LightId> lights;
  // Every camera, from which a render makes its camera model.
  device::IdTable<Copy<device::Camera>, device::CameraId> cameras;
  // Every material network, as the change set gives it. The render reads their
  // base colors, below.
  device::IdTable<Copy<device::MaterialNetwork>, device::MaterialId> materials;
  // The base color of each material, by material id, resolved at every
  // commit (include/umbra/material/base_color.h); the fallback material's for
  // an id no material holds.
  std::vector<device::Color> base_colors;
  // The color of each light, by light id, which the albedo of a ray that meets
  // its shape takes; black for an id no light holds.
  std::vector<device::Color> light_colors;
  // Every texture, by file and color space. The render reads none.
  device::IdTable<Copy<device::Texture>, device::TextureId> textures;
  // The TLAS, rebuilt at every commit, that instances every
  // prototype's and shaped light's BVH; null before the first commit and
  // after one failed.
  ext::embree::Scene top;
  // What each instance of `top` places, by instance id.
  std::vector<Placement> placements;
  // The lights the render samples: one emitter per instance of a light with a
  // shape, and how likely each is to be chosen (include/umbra/light/emitter.h).
  // Remade with `top` at every commit.
  light::EmitterArrays emitters;
};

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
