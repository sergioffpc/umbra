// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A prototype as a GPU holds it: a piece of geometry held once, and shown at
// every place where the scene has an instance of it. The GPU holds its arrays,
// its GAS, and the records of its instances in the IAS.
//
// The arrays are the prototype's points, its triangles, and the values that
// follow them (include/umbra/render/frontend/delegate/mesh.h). The GAS is a BVH
// over the triangles, in the prototype's own object space (pipeline.h). A
// prototype whose points move within the shutter has one array of points per
// motion key.
//
// When a frame changes a prototype, the GPU does as little as it can. A chair
// that only moves gets new records. A flag that waves has new points and the
// same triangles, so its GAS is refitted: the tree stays, and its boxes follow
// the points. A mesh with other triangles needs a new GAS.
// include/umbra/device/memory/accel_update.h explains BVHs, decides between the
// three, and says why a refit cannot go on forever.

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
#include "umbra/base/math/spaces.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// Whether a prototype's points have ever changed while its triangles stayed.
// OptiX refits only a GAS built with OPTIX_BUILD_FLAG_ALLOW_UPDATE. The flag
// costs trace speed and memory. So the GPU sets it only once the points of a
// prototype have changed, and geometry that stays still never pays for it.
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
  // point_count Float3, in meters, in object space. A Float3 takes 16 bytes,
  // of which the last 4 are padding.
  base::bridge::cuda::DeviceBuffer points;
  std::uint32_t point_count = 0;
  // The count of motion keys of the points, equally spaced over the
  // shutter. It is 1 when the prototype does not deform.
  std::uint32_t motion_keys = 0;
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

// The bytes that AddPrototype would hold of `prototype`, by kind, with no
// upload: its arrays, the records and the primvars of its instances, and its
// GAS, whose size OptiX gives on `context` without a build. Every one is
// known to the byte. Fails when OptiX cannot size the GAS.
[[nodiscard]] Result<contract::metric::RangeByKind> EstimatePrototype(
    const contract::prim::Prototype& prototype, OptixDeviceContext context);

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
