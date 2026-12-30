// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The places where one piece of geometry stands in the scene, as OptiX takes
// them. This file owns what a motion transform is. pipeline.h explains the IAS
// and the GAS, which it joins.
//
// The records. A scene may show one chair a hundred times. The GPU holds the
// chair's triangles once, in its GAS. Each chair is a record in the IAS, with
// the transform that places it in the world. This is instancing
// (include/umbra/render/frontend/delegate/instancer.h). The prims with a GAS of
// their own are the prototypes, and the lights with a shape.
//
// The problem. A record has room for one transform. A ball that flies past
// while the shutter is open has no single place. Each ray has a time, and has
// to meet the ball where the ball is at that time.
//
// The solution. The record of a moving instance does not point to the GAS. It
// points to a motion transform, a node of its own, which points to the GAS. The
// motion transform holds several transforms, the motion keys, at equal steps
// from the shutter's open, time 0, to its close, time 1. When a ray comes by,
// OptiX finds the two keys around the ray's time, and blends them, number by
// number, in proportion. Say a ball has two keys. It stands at x = 0 m at time
// 0, and at x = 4 m at time 1:
//
//   key 0       the ray                             key 1
//   time 0      time 0.25                           time 1
//   ├───────────●───────────────────────────────────┤
//   x = 0 m     ¾ · 0 + ¼ · 4 = 1 m                 x = 4 m
//
// The ray meets the ball at x = 1 m. Many rays of different times meet the ball
// at many places, and their mean is a blurred ball.
//
// The two kinds of record:
//
//   still    record: places it ─────────────────────────────────▶ GAS
//   moving   record: identity ──▶ motion transform: places it ──▶ GAS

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
  // Which rays see the prim (accel.h).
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
  // which moves nothing, and points to the motion transform that places the
  // instance.
  base::bridge::cuda::DeviceBuffer moving;
  std::uint32_t moving_count = 0;
  // The motion transforms of the moving instances, in their order, and
  // `transform_stride` bytes apart. OptiX wants each to start at a multiple
  // of OPTIX_TRANSFORM_BYTE_ALIGNMENT. So the stride is the size of the one
  // with the most keys, rounded up to that multiple.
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

// The bytes that UploadRecords holds of `ordered`: a record per instance,
// and a motion transform per moving instance, TransformStride apart.
template <typename Space>
[[nodiscard]] base::quantity::Bytes RecordsBytes(
    const OrderedInstances<Space>& ordered);

// Points every record of `records` at `gas`: each still instance, and the
// motion transform of each moving one. A GAS that is rebuilt lies in new
// memory, with a new handle, and the records still name the old one. PointAt
// rewrites only the handles, not the transforms.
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
