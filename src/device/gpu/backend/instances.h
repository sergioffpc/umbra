// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The records in the IAS of the instances of a prim that has a GAS of its
// own: a prototype, or a light with a shape. Instancing places one GAS many
// times. Each placement is a record of the IAS, with its own transform. The
// geometry is thus held once (see
// include/umbra/render/frontend/delegate/instancer.h). An instance that moves
// within the shutter cannot carry a single matrix. Its record points to a
// motion transform instead. The motion transform holds the instance's keys, and
// points to the GAS. See pipeline.h for the traversable graph that these
// records make.

#pragma once

#include <driver_types.h>
#include <optix_types.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "accel.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// What every record of a prim's instances tells the IAS: the prim's id, its
// hit group and its visibility mask.
struct RecordKind {
  // The prim's id. The programs read it back as the instance id. A light's
  // id indexes the lights' shapes.
  std::uint32_t prim = 0;
  // The index of the prim's hit record in the SBT (accel.h).
  std::uint32_t sbt_offset = kTriangleHitGroup;
  // The rays that see the prim (accel.h).
  std::uint32_t mask = kGeometryMask;
};

// The records of a prim's instances in the IAS, still ones first. Each
// record is an OptixInstance. A still instance's record points to the GAS.
// A moving instance's record points to its OptixMatrixMotionTransform.
struct InstanceRecords {
  // The records of the still instances, each with its object-to-world
  // transform, pointing to the GAS.
  base::bridge::cuda::DeviceBuffer still;
  std::uint32_t still_count = 0;
  // The records of the moving instances. Each has the identity transform,
  // and points to the motion transform that places the instance.
  base::bridge::cuda::DeviceBuffer moving;
  std::uint32_t moving_count = 0;
  // The motion transforms of the moving instances, in their order, and
  // `transform_stride` bytes apart. The stride has room for the most keys
  // any of them has, rounded up to OPTIX_TRANSFORM_BYTE_ALIGNMENT.
  base::bridge::cuda::DeviceBuffer transforms;
  base::quantity::Bytes transform_stride{0};
};

// The instances of a prim, still ones first. This order is the order of
// their records, and of the per-instance primvars that follow them. The
// pointers borrow the change set's instances, of a prototype or of a light,
// for the commit.
template <typename Space>
struct OrderedInstances {
  // The instances with one key, in their order.
  std::vector<const contract::prim::Placement<Space>*> still;
  // The instances with more than one key, in their order.
  std::vector<const contract::prim::Placement<Space>*> moving;
};

// Orders `instances`, still ones first. An instance moves when it has more
// than one key.
template <typename Space>
[[nodiscard]] OrderedInstances<Space> Order(
    std::span<const contract::prim::Placement<Space>> instances);

// Uploads the records of `ordered` into `records`. Each record is of the
// `kind` given, and points to `gas`. It uploads, in this order:
// 1. the still instances' records;
// 2. the moving instances' motion transforms;
// 3. the moving instances' records, which need the transforms' handles.
template <typename Space>
[[nodiscard]] Result<void> UploadRecords(const OrderedInstances<Space>& ordered,
                                         RecordKind kind,
                                         OptixTraversableHandle gas,
                                         InstanceRecords& records,
                                         const Gpu& gpu);

// Points every record of `records` at `gas`: each still instance, and the
// motion transform of each moving one. A rebuild moves a GAS to new memory
// and a new handle. PointAt rewrites only the handles, not the transforms.
[[nodiscard]] Result<void> PointAt(const InstanceRecords& records,
                                   OptixTraversableHandle gas,
                                   cudaStream_t stream);

// The count of records in `records`, still and moving.
[[nodiscard]] std::uint32_t CountOf(const InstanceRecords& records);

// Copies `records` into `input`, an array of OptixInstance, from the record
// `first` on: the still records, then the moving ones. The copies are
// queued on `stream`, within the GPU's memory.
[[nodiscard]] Result<void> CopyRecords(const InstanceRecords& records,
                                       base::bridge::cuda::DeviceBuffer& input,
                                       std::uint32_t first,
                                       cudaStream_t stream);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
