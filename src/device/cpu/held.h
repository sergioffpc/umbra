// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a CPU device holds of the prims committed to it
// (docs/adr/0013-devices-render-from-their-own-memory.md). The device holds
// its copies of the prims, the BVHs built from them, and the TLAS that
// instances them. It keeps them in the memory of its NUMA node, in the
// tables by id of include/umbra/device/memory/id_table.h.
//
// The BVHs are the two levels that a ray traces (src/device/cpu/trace.h):
//
// - one BVH per prototype and per shaped light;
// - the TLAS of their instances.
//
// A BVH reads its prototype's points and triangles, or its light's shape,
// in place. It reads them from the record it is held with. So a record must
// stay where it is while its BVH lives. The id tables keep each value at
// one address until its id is removed.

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
  // How the BVH was built. It is static until the prototype's points first
  // change, and refittable after that (memory::PlanAccelUpdate).
  BvhKind kind = BvhKind::kStatic;
  // The refits in a row since the BVH was built, up to memory::kMaxRefits.
  // Each refit loosens the BVH's boxes.
  memory::RefitCount refits;
  // What the last commit did to the BVH. It is none when that commit added
  // the prototype, and so built the BVH.
  std::optional<memory::AccelUpdate> event;
};

// A light held: its copy and, when rays meet the light, its shape. The
// light's BVH holds the shape, and reads it where it is. The table that
// holds the record keeps the shape there.
struct LightRecord {
  // The device's own copy of the light.
  Copy<contract::prim::Light> copy;
  // The light's shape in light space, in meters. It is none for a distant
  // light, a dome or a portal, which no ray meets.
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
  // The color of each light, by light id. A ray that meets the light's
  // shape takes it as its albedo. An id that no light holds has black.
  std::vector<base::colorimetry::Color> light_colors;
  // Every texture, by file and color space. The render reads none.
  memory::IdTable<Copy<contract::prim::Texture>, contract::prim::TextureId>
      textures;
  // The TLAS that instances every prototype's and shaped light's BVH,
  // rebuilt at every commit. It is null before the first commit, and after
  // a commit failed.
  base::bridge::embree::Scene top;
  // What each instance of `top` places, by instance id.
  std::vector<Placement> placements;
  // The lights the render samples
  // (include/umbra/render/backend/light/emitter.h). There is one emitter per
  // instance of a light with a shape, with the probability of choosing it.
  // Remade with `top` at every commit.
  render::backend::light::EmitterArrays emitters;
};

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
