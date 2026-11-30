// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a CPU device holds of the prims committed to it, in the tables by id
// of umbra/device/id_table.h, in its node's memory: its copies of the
// prims, the BVHs built from them, and the top level that instances them
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// The BVHs are the two levels a ray traces: one per prototype and per
// shaped light, and the top level of their instances; see
// src/device/cpu/trace.h. A BVH reads its prototype's points and
// triangles, or its light's shape, in place, from the record it is held
// with, so a record must stay where it is while its BVH lives: the id
// tables keep each value at one address until its id is removed.

#ifndef UMBRA_DEVICE_CPU_HELD_H_
#define UMBRA_DEVICE_CPU_HELD_H_

#include <Imath/ImathVec.h>

#include <optional>
#include <vector>

#include "bvh.h"
#include "copies.h"
#include "umbra/core/safety.h"
#include "umbra/device/accel_update.h"
#include "umbra/device/id_table.h"
#include "umbra/device/light_shapes.h"
#include "umbra/device/light_tables.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/owners.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// A prototype held: its copy, and its BVH.
struct PrototypeRecord {
  // The device's own copy, in the node's memory, which the BVH reads.
  PrototypeCopy copy;
  // The bottom-level BVH of its triangles, in object space.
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
  // Its shape in its own space, in meters; none for a distant or dome
  // light, which no ray meets at a distance.
  std::optional<device::LightShape> shape;
  // The bottom-level BVH of its one user primitive; null without a shape.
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
  // Every material network, as the change set gives it; the placeholder
  // integrator reads their base colors, below.
  device::IdTable<Copy<device::MaterialNetwork>, device::MaterialId> materials;
  // The base color of each material, by material id, resolved at every
  // commit (include/umbra/device/base_color.h); the fallback material's for
  // an id no material holds.
  std::vector<Imath::V3f> base_colors;
  // The color of each light, by light id, the albedo of its shape; black
  // for an id no light holds.
  std::vector<Imath::V3f> light_colors;
  // What each light emits, by light id, and the motion samples of their
  // instances, laid out at every commit, which the renders light the first
  // hits with (include/umbra/device/light_tables.h).
  device::LightTables light_tables;
  // Every texture, by file and color space; the placeholder integrator
  // reads none.
  device::IdTable<Copy<device::Texture>, device::TextureId> textures;
  // The top level, rebuilt at every commit, that instances every
  // prototype's and shaped light's BVH; null before the first commit and
  // after one failed.
  ext::embree::Scene top;
  // What each instance of `top` places, by instance id.
  std::vector<Placement> placements;
};

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_CPU_HELD_H_
