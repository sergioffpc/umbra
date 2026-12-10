// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The records in the IAS of the instances of a prim that has a GAS of its
// own: a prototype, or a light with a shape. Instancing places one GAS many
// times, each placement a record of the IAS with its own transform, so the
// geometry is held once (see src/delegate/instancer.h). An instance that
// moves within the shutter cannot carry a single matrix: its record points
// to a motion transform, which holds its keys and points to the GAS. See
// pipeline.h for the traversable graph these records make.

#pragma once

#include <driver_types.h>
#include <optix_types.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "accel.h"
#include "support.h"
#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/cuda/owners.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// What every record of a prim's instances tells the IAS: the id of the
// prim, its hit group and its visibility mask.
struct RecordKind {
  // The prim's id, which the programs read back as the instance id: a
  // light's indexes the lights' shapes.
  std::uint32_t prim = 0;
  // The index of its hit record in the SBT (accel.h).
  std::uint32_t sbt_offset = kTriangleHitGroup;
  // The rays that see it (accel.h).
  std::uint32_t mask = kGeometryMask;
};

// The records of a prim's instances in the IAS, still ones first: an
// OptixInstance each, which points to the GAS for a still instance, and to
// its OptixMatrixMotionTransform for a moving one.
struct InstanceRecords {
  // The records of the still instances, each with its object-to-world
  // transform, pointing to the GAS.
  ext::cuda::DeviceBuffer still;
  std::uint32_t still_count = 0;
  // The records of the moving instances, each with the identity, pointing
  // to its motion transform, which places it.
  ext::cuda::DeviceBuffer moving;
  std::uint32_t moving_count = 0;
  // The motion transforms of the moving instances, in their order,
  // `transform_stride` bytes apart: room for the most keys any of them has,
  // rounded up to OPTIX_TRANSFORM_BYTE_ALIGNMENT.
  ext::cuda::DeviceBuffer transforms;
  std::size_t transform_stride = 0;
};

// The instances of a prim, still ones first: the order of their records,
// and of the per-instance primvars that follow them. The pointers borrow
// the change set's instances, of a prototype or of a light, for the commit.
template <typename Space>
struct OrderedInstances {
  // The instances with one key, in their order.
  std::vector<const device::Placement<Space>*> still;
  // The instances with more than one key, in their order.
  std::vector<const device::Placement<Space>*> moving;
};

// `instances`, still ones first: an instance moves when it has more than
// one key.
template <typename Space>
[[nodiscard]] OrderedInstances<Space> Order(
    std::span<const device::Placement<Space>> instances);

// Uploads the records of `ordered`, each of the `kind` given, pointing to
// `gas`, into `records`: the still ones' records, the moving ones' motion
// transforms, and their records, which need the transforms' handles.
template <typename Space>
[[nodiscard]] Result<void> UploadRecords(const OrderedInstances<Space>& ordered,
                                         RecordKind kind,
                                         OptixTraversableHandle gas,
                                         InstanceRecords& records,
                                         const Gpu& gpu);

// Points every record of `records` at `gas`: each still instance, and the
// motion transform of each moving one. A rebuild moves a GAS to new memory
// and a new handle; this rewrites only the handles, not the transforms.
[[nodiscard]] Result<void> PointAt(const InstanceRecords& records,
                                   OptixTraversableHandle gas,
                                   cudaStream_t stream);

// The number of records of `records`, still and moving.
[[nodiscard]] std::uint32_t CountOf(const InstanceRecords& records);

// Copies `records` into `input`, an array of OptixInstance, from the record
// `first` on: the still records, then the moving ones. The copies are
// queued on `stream`, within the GPU's memory.
[[nodiscard]] Result<void> CopyRecords(const InstanceRecords& records,
                                       ext::cuda::DeviceBuffer& input,
                                       std::uint32_t first,
                                       cudaStream_t stream);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
