// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A prototype as a GPU holds it: its arrays, its GAS and the records of its
// instances in the IAS. The GAS is a BVH over the prototype's triangles, in
// object space. A prototype that deforms within the shutter has one array
// of points per motion key. An update keeps, refits or rebuilds the GAS, as
// include/umbra/device/memory/accel_update.h decides. That file explains BVHs,
// and why a refit loosens them. See
// include/umbra/render/frontend/delegate/mesh.h for triangles and primvars, and
// pipeline.h for how rays meet the GAS.

#pragma once

#include <driver_types.h>
#include <optix_types.h>

#include <cstdint>
#include <string>
#include <vector>

#include "accel.h"
#include "held.h"
#include "instances.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/spaces.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// Whether a prototype's points have ever changed without its topology. The
// GAS of such a prototype is built with OPTIX_BUILD_FLAG_ALLOW_UPDATE, so
// that it refits. The flag costs trace speed and memory, so static geometry
// never pays it.
enum class Deformation : std::uint8_t {
  // The points never changed alone. The GAS is built for tracing only.
  kRigid,
  // The points changed alone at least once. The GAS is built so that it
  // can refit.
  kDeforms,
};

// A prototype in a GPU's memory. See contract::prim::Prototype
// (include/umbra/contract/prim/prototype.h) for what each array means.
struct GpuPrototype {
  // The prototype's id among the prototypes, and its instance id in the
  // IAS.
  contract::prim::PrototypeId id{};
  // The prototype's path, for the messages.
  std::string path;
  // Every motion key's points, one after another. Each key holds
  // point_count Float3, in meters, in object space, at a 16-byte stride.
  base::bridge::cuda::DeviceBuffer points;
  std::uint32_t point_count = 0;
  // The count of motion keys of the points, equally spaced over the
  // shutter. It is 1 when the prototype does not deform.
  std::uint32_t motion_keys = 0;
  // The box of the points of every motion key, in object space. A ray that
  // meets an instance takes the reach of its point from it
  // (include/umbra/base/math/reach.h).
  base::math::Boxf<base::math::Object> bounds;
  // Three point indices per triangle.
  base::bridge::cuda::DeviceBuffer triangles;
  std::uint32_t triangle_count = 0;
  // The face of the mesh each triangle comes from.
  base::bridge::cuda::DeviceBuffer source_faces;
  // The count of vertices of each of the mesh's faces.
  base::bridge::cuda::DeviceBuffer face_vertex_counts;
  // Whether the back of the triangles is seen.
  contract::prim::Sidedness sidedness = contract::prim::Sidedness::kSingleSided;
  // The prototype's normals, and its other primvars, by name.
  HeldPrimvar normals;
  std::vector<HeldPrimvar> primvars;
  // The ids of the prototype's materials, and for each triangle the index
  // of its material among them.
  base::bridge::cuda::DeviceBuffer materials;
  base::bridge::cuda::DeviceBuffer triangle_materials;
  // The prototype's GAS, or none while it has no triangles.
  AccelStructure gas;
  // Whether `gas` was built to refit.
  Deformation deformation = Deformation::kRigid;
  // The count of refits of the GAS since it was last built. A rebuild
  // follows kMaxRefits refits in a row.
  std::uint32_t refits = 0;
  // The records of the prototype's instances in the IAS.
  InstanceRecords instances;
  // Each primvar of the instances, one value per instance, in the order of
  // their records.
  std::vector<HeldPrimvar> instance_primvars;
};

// Uploads `prototype`, and builds its GAS and the records of its instances.
// Waits for all of it, so `prototype` may end when AddPrototype returns.
// The new GAS is rigid. It is built to refit only once its points change
// alone.
[[nodiscard]] Result<GpuPrototype> AddPrototype(
    const contract::prim::Prototype& prototype, const Gpu& gpu);

// Applies `update` to `held`, and waits for all of it:
// 1. uploads the members that the update's flags name;
// 2. rebuilds or refits the GAS, as the flags ask;
// 3. rewrites the instance records, or only their pointers when the GAS
//    moved.
[[nodiscard]] Result<void> UpdatePrototype(
    const contract::prim::UpdatedPrototype& update, GpuPrototype& held,
    const Gpu& gpu);

// The count of records `held` adds to the IAS: none while it has no
// triangles.
[[nodiscard]] std::uint32_t InstanceCount(const GpuPrototype& held);

// Copies the records of `held` into `input`, an array of OptixInstance, from
// the record `first` on.
[[nodiscard]] Result<void> CopyInstances(
    const GpuPrototype& held, base::bridge::cuda::DeviceBuffer& input,
    std::uint32_t first, cudaStream_t stream);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
