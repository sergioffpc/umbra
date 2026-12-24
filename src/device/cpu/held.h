// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a CPU device keeps from one commit to the next: its copies of the prims,
// the BVHs built over them, and the tables that a render looks up. All of it
// lies in the memory of the device's NUMA node
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// Each kind of prim has a table of its own, indexed by the prim's id
// (include/umbra/device/memory/id_table.h). For a prototype, the table holds
// its copy and its BVH, the BLAS. For a light, it holds its copy and, when rays
// can meet it, its shape and the BLAS of the shape. Above them stands the TLAS,
// the one tree over every instance (src/device/cpu/trace.h).
//
// Records stay in place. A BVH does not copy what it is built over. It reads
// the points and the triangles of the prototype, or the shape of the light,
// from the record that also holds the BVH. If the record moved, the BVH would
// read freed memory. So the tables keep each record at one address until its id
// is removed.

#pragma once

#include <optional>
#include <vector>

#include "bvh.h"
#include "copies.h"
#include "umbra/base/bridge/embree/owners.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/memory/accel_update.h"
#include "umbra/device/memory/id_table.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_shapes.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// A prototype held: its copy, and its BVH.
struct PrototypeRecord {
  // The device's own copy, in the node's memory. The BVH reads it.
  PrototypeCopy copy;
  // The BLAS of the prototype's triangles, in object space.
  base::bridge::embree::Scene bvh;
  // How the BVH was built. It is built for tracing alone until the prototype's
  // points first change, and to be refitted from then on
  // (memory::PlanAccelUpdate).
  BvhKind kind = BvhKind::kStatic;
  // The refits in a row since the BVH was built, up to memory::kMaxRefits.
  // A refit may loosen the BVH's boxes.
  memory::RefitCount refits;
  // What the last commit did to the BVH. It is none when that commit added
  // the prototype, and so built the BVH.
  std::optional<memory::AccelUpdate> event;
};

// A light held: its copy and, when rays can meet the light, its shape and the
// BVH of the shape. The BVH reads the shape from this record, which the table
// keeps in place.
struct LightRecord {
  // The device's own copy of the light.
  Copy<contract::prim::Light> copy;
  // The light's shape in light space, in meters. It is none for a light that no
  // ray meets: a point, a distant light, a dome or a portal.
  std::optional<render::backend::light::LightShape> shape;
  // The BLAS of the light's one user primitive. Null without a shape.
  base::bridge::embree::Scene bvh;
};

// Everything a CPU device holds of the commits, each kind by its dense id.
struct Held {
  // Every prototype, with its BVH.
  memory::IdTable<PrototypeRecord, contract::prim::PrototypeId> prototypes;
  // Every light, with the BVH of its shape when it has one.
  memory::IdTable<LightRecord, contract::prim::LightId> lights;
  // Every camera, from which a render makes its camera model.
  memory::IdTable<Copy<contract::prim::Camera>, contract::prim::CameraId>
      cameras;
  // Every material network, as the change set gives it. The render reads
  // the networks' base colors, below.
  memory::IdTable<Copy<contract::prim::MaterialNetwork>,
                  contract::prim::MaterialId>
      materials;
  // The base color of each material, by material id, resolved at every
  // commit (include/umbra/render/backend/material/base_color.h). An id that no
  // material holds has the fallback material's.
  std::vector<base::colorimetry::Color> base_colors;
  // The color of each light, by light id. The render takes it as the base color
  // of a light that a camera ray meets. An id that no light holds has black.
  std::vector<base::colorimetry::Color> light_colors;
  // Every texture, by file and color space. The render reads none.
  memory::IdTable<Copy<contract::prim::Texture>, contract::prim::TextureId>
      textures;
  // The TLAS: the tree over every instance of every prototype and of every
  // light with a shape. Every commit builds it anew. It is null before the
  // first commit, and after a commit that failed.
  base::bridge::embree::Scene top;
  // What each instance of `top` places, by instance id.
  std::vector<Placement> placements;
  // The lights that a path may choose from
  // (include/umbra/render/backend/light/emitter.h). There is one emitter per
  // instance of each light but the portals, with the probability of choosing
  // it. Every commit makes them anew, with `top`.
  render::backend::light::EmitterArrays emitters;
};

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
