// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A prototype as a GPU holds it: its arrays, its GAS and the records of its
// instances in the IAS. Its GAS is a BVH over its triangles in object
// space, with one array of points per motion key when it deforms within
// the shutter; an update keeps, refits or rebuilds it as
// include/umbra/device/accel_update.h decides, which explains BVHs and why
// a refit loosens them. See src/delegate/mesh.h for triangles and primvars,
// and pipeline.h for how rays meet the GAS.

#ifndef UMBRA_DEVICE_GPU_BACKEND_PROTOTYPE_H_
#define UMBRA_DEVICE_GPU_BACKEND_PROTOTYPE_H_

#include <driver_types.h>
#include <optix_types.h>

#include <cstdint>
#include <string>
#include <vector>

#include "accel.h"
#include "held.h"
#include "instances.h"
#include "support.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/cuda/owners.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// Whether a prototype's points have ever changed without its topology: its
// GAS is then built with OPTIX_BUILD_FLAG_ALLOW_UPDATE, so that it refits.
// The flag costs trace speed and memory, so static geometry never pays it.
enum class Deformation : std::uint8_t {
  // Its points never changed alone: built for tracing only.
  kRigid,
  // Its points changed alone at least once: built so that it can refit.
  kDeforms,
};

// A prototype in a GPU's memory. See device::Prototype
// (include/umbra/device/render_data.h) for what each array means.
struct GpuPrototype {
  // Its id among the prototypes: its instance id in the IAS.
  device::PrototypeId id{};
  // For the messages.
  std::string path;
  // Every motion key's points, one after another: point_count Float3 per
  // key, in meters, in object space, at a 16-byte stride.
  ext::cuda::DeviceBuffer points;
  std::uint32_t point_count = 0;
  // The keys of its points, equally spaced over the shutter: 1 when it does
  // not deform.
  std::uint32_t motion_keys = 0;
  // Three point indices per triangle.
  ext::cuda::DeviceBuffer triangles;
  std::uint32_t triangle_count = 0;
  // The face of the mesh each triangle comes from.
  ext::cuda::DeviceBuffer source_faces;
  // The number of vertices of each of the mesh's faces.
  ext::cuda::DeviceBuffer face_vertex_counts;
  // Whether the back of its triangles is seen.
  device::Sidedness sidedness = device::Sidedness::kSingleSided;
  // Its normals, and its other primvars, by name.
  HeldPrimvar normals;
  std::vector<HeldPrimvar> primvars;
  // The ids of its materials, and the index into them of each triangle's.
  ext::cuda::DeviceBuffer materials;
  ext::cuda::DeviceBuffer triangle_materials;
  // Its GAS; none while it has no triangles.
  AccelStructure gas;
  // Whether `gas` was built to refit.
  Deformation deformation = Deformation::kRigid;
  // The refits of its GAS since it was last built: a rebuild follows
  // kMaxRefits of them in a row.
  std::uint32_t refits = 0;
  // The records of its instances in the IAS.
  InstanceRecords instances;
  // Each primvar of its instances, one value per instance, in the order of
  // their records.
  std::vector<HeldPrimvar> instance_primvars;
};

// Uploads `prototype` and builds its GAS and the records of its instances;
// waits for it all, so `prototype` may end when it returns. The new GAS is
// rigid: it is built to refit only once its points change alone.
[[nodiscard]] Result<GpuPrototype> AddPrototype(
    const device::Prototype& prototype, const Gpu& gpu);

// Applies `update` to `held`: uploads the members its flags name and
// rebuilds or refits the GAS as they ask, then rewrites its instance
// records, or only their pointers when the GAS moved. Waits for it all.
[[nodiscard]] Result<void> UpdatePrototype(
    const device::UpdatedPrototype& update, GpuPrototype& held, const Gpu& gpu);

// The records `held` adds to the IAS: none while it has no triangles.
[[nodiscard]] std::uint32_t InstanceCount(const GpuPrototype& held);

// Copies the records of `held` into `input`, an array of OptixInstance, from
// the record `first` on.
[[nodiscard]] Result<void> CopyInstances(const GpuPrototype& held,
                                         ext::cuda::DeviceBuffer& input,
                                         std::uint32_t first,
                                         cudaStream_t stream);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_GPU_BACKEND_PROTOTYPE_H_
