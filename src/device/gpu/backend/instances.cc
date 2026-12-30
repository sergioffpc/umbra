// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU makes the records of a prim's instances in its IAS. See instances.h
// for why a moving instance sits behind a motion transform.
//
// 1. Order the instances: the still ones, with one key, come first, then the
//    moving ones.
// 2. Give each still instance one OptixInstance. Its transform is the
//    instance's only key, in the 3×4 rows that OptiX takes (rows.h). It points
//    to the GAS.
// 3. For the moving instances:
//    a. Lay out an OptixMatrixMotionTransform per instance, on the host, byte
//       by byte. Each holds the handle of the GAS, its motion options and its
//       keys. The struct that OptiX declares has room for two keys, and further
//       keys follow it in memory. So the bytes are placed by hand, all at one
//       stride.
//    b. Upload the motion transforms, and ask OptiX for the handle of each.
//    c. Give each instance a record with the identity transform. The record
//       points to the handle of its motion transform.
// 4. After a rebuild of the GAS, write its new handle over the old one in every
//    record. The handles lie at equal steps, so one copy with a stride per kind
//    of record writes them all.

#include "instances.h"

#include <driver_types.h>
#include <optix_types.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <span>
#include <vector>

#include "accel.h"
#include "accounts.h"
#include "rows.h"
#include "support.h"
#include "umbra/base/bridge/cuda/conversions.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/cuda/runtime.h"
#include "umbra/base/bridge/optix/host.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::device::gpu::backend {

using base::bridge::cuda::DeviceBuffer;
using base::bridge::cuda::Replace;

namespace {

// The record of `kind` that points to `handle`. `transform`, for row vectors,
// carries what lies behind `handle` from `Space` to the world:
// - for a still instance, `handle` is the GAS, in its prim's space, and
//   `transform` is the instance's only key;
// - for a moving instance, `handle` is the motion transform, which already
//   carries to the world. So `transform` is the identity.
template <typename Space>
OptixInstance RecordOf(
    const base::math::Transformd<Space, base::math::World>& transform,
    RecordKind kind, OptixTraversableHandle handle) {
  OptixInstance record{};
  std::ranges::copy(RowsOf(transform), std::begin(record.transform));
  record.instanceId = kind.prim;
  record.sbtOffset = kind.sbt_offset;
  record.visibilityMask = kind.mask;
  record.flags = OPTIX_INSTANCE_FLAG_NONE;
  record.traversableHandle = handle;
  return record;
}

// Whether `instance` moves within the shutter: it has more than one key.
template <typename Space>
bool IsMoving(const contract::prim::Placement<Space>& instance) {
  return instance.to_world.size() > 1;
}

// Writes the bytes of `value` into `out` at `offset`, where they must fit. A
// motion transform is laid out with it, since its keys go past the end of its
// struct.
template <typename T>
void Put(std::span<std::byte> out, std::size_t offset, const T& value) {
  const auto bytes = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
  std::ranges::copy(bytes, out.subspan(offset, sizeof(T)).begin());
}

// The offset of the keys in an OptixMatrixMotionTransform. The struct declares
// room for two keys. The keys of a transform with more of them go on past the
// end of the struct, one after another.
constexpr std::size_t kKeysOffset =
    offsetof(OptixMatrixMotionTransform, transform);
// The bytes of a key: a 3×4 matrix of floats.
constexpr std::size_t kKeyBytes = 12 * sizeof(float);

// The bytes from one motion transform to the next, for `moving`. The stride has
// room for the header and the most keys any of them has. It is rounded up to a
// multiple of OPTIX_TRANSFORM_BYTE_ALIGNMENT, since OptiX wants the address of
// every transform to be one.
template <typename Space>
base::quantity::Bytes TransformStride(
    std::span<const contract::prim::Placement<Space>* const> moving) {
  std::size_t keys = 0;
  for (const contract::prim::Placement<Space>* const instance : moving) {
    keys = std::max(keys, instance->to_world.size());
  }
  const std::size_t bytes = kKeysOffset + (keys * kKeyBytes);
  return base::quantity::Bytes((bytes + OPTIX_TRANSFORM_BYTE_ALIGNMENT - 1) /
                               OPTIX_TRANSFORM_BYTE_ALIGNMENT *
                               OPTIX_TRANSFORM_BYTE_ALIGNMENT);
}

// The motion transforms of `moving`, `stride` bytes apart, each pointing to
// `child`. Each transform's keys are equally spaced over the shutter. OptiX
// interpolates them linearly at a ray's time.
template <typename Space>
std::vector<std::byte> TransformsOf(
    std::span<const contract::prim::Placement<Space>* const> moving,
    base::quantity::Bytes stride, OptixTraversableHandle child) {
  // A vector counts its bytes as a size_t.
  const std::size_t step = stride.Value();
  std::vector<std::byte> bytes(step * moving.size());
  std::size_t offset = 0;
  for (const contract::prim::Placement<Space>* const instance : moving) {
    const auto keys = static_cast<std::uint32_t>(instance->to_world.size());
    Put(bytes, offset, child);
    Put(bytes, offset + offsetof(OptixMatrixMotionTransform, motionOptions),
        MotionOptions(keys));
    std::size_t key_offset = offset + kKeysOffset;
    for (const base::math::Transformd<Space, base::math::World>& transform :
         instance->to_world) {
      Put(bytes, key_offset, RowsOf(transform));
      key_offset += kKeyBytes;
    }
    offset += step;
  }
  return bytes;
}

// Uploads the records of the still instances, each placed by its only key,
// pointing to `gas`.
template <typename Space>
Result<void> UploadStill(
    std::span<const contract::prim::Placement<Space>* const> still,
    RecordKind kind, OptixTraversableHandle gas, InstanceRecords& records,
    cudaStream_t stream) {
  std::vector<OptixInstance> uploaded;
  uploaded.reserve(still.size());
  for (const contract::prim::Placement<Space>* const instance : still) {
    // An instance without keys is placed by the identity.
    uploaded.push_back(
        RecordOf(instance->to_world.empty()
                     ? base::math::Transformd<Space, base::math::World>{}
                     : instance->to_world.front(),
                 kind, gas));
  }
  records.still_count = static_cast<std::uint32_t>(uploaded.size());
  return Replace(records.still, std::span<const OptixInstance>(uploaded),
                 AccountOf(contract::metric::MemoryKind::kInstances), stream);
}

// The records that point to the motion transforms of `records`, which are
// already in the GPU's memory. OptiX turns each transform's address into a
// handle.
Result<std::vector<OptixInstance>> MovingRecords(const InstanceRecords& records,
                                                 RecordKind kind,
                                                 const Gpu& gpu) {
  std::vector<OptixInstance> moving;
  moving.reserve(records.moving_count);
  for (std::uint32_t index = 0; index < records.moving_count; ++index) {
    const auto handle = base::bridge::optix::TraversableHandle(
        gpu.context,
        records.transforms.AddressAt(records.transform_stride *
                                     std::uint64_t{index}),
        OPTIX_TRAVERSABLE_TYPE_MATRIX_MOTION_TRANSFORM,
        "cannot address a motion transform");
    if (!handle.has_value()) {
      return std::unexpected(handle.error());
    }
    moving.push_back(
        RecordOf(base::math::Transformd<base::math::World, base::math::World>{},
                 kind, *handle));
  }
  return moving;
}

// Uploads the motion transforms of the moving instances, then their
// records. A record needs the address of its transform.
template <typename Space>
Result<void> UploadMoving(
    std::span<const contract::prim::Placement<Space>* const> moving,
    RecordKind kind, OptixTraversableHandle gas, InstanceRecords& records,
    const Gpu& gpu) {
  records.transform_stride = TransformStride(moving);
  records.moving_count = static_cast<std::uint32_t>(moving.size());
  const std::vector<std::byte> transforms =
      TransformsOf(moving, records.transform_stride, gas);
  if (auto uploaded = Replace(
          records.transforms, std::span<const std::byte>(transforms),
          AccountOf(contract::metric::MemoryKind::kInstances), gpu.stream);
      !uploaded.has_value()) {
    return uploaded;
  }
  return MovingRecords(records, kind, gpu)
      .and_then([&](const std::vector<OptixInstance>& records_of_moving) {
        return Replace(
            records.moving, std::span<const OptixInstance>(records_of_moving),
            AccountOf(contract::metric::MemoryKind::kInstances), gpu.stream);
      });
}

}  // namespace

template <typename Space>
OrderedInstances<Space> Order(
    std::span<const contract::prim::Placement<Space>> instances) {
  OrderedInstances<Space> ordered;
  for (const contract::prim::Placement<Space>& instance : instances) {
    (IsMoving(instance) ? ordered.moving : ordered.still).push_back(&instance);
  }
  return ordered;
}

template <typename Space>
Result<void> UploadRecords(const OrderedInstances<Space>& ordered,
                           RecordKind kind, OptixTraversableHandle gas,
                           InstanceRecords& records, const Gpu& gpu) {
  return UploadStill<Space>(ordered.still, kind, gas, records, gpu.stream)
      .and_then([&] {
        return UploadMoving<Space>(ordered.moving, kind, gas, records, gpu);
      });
}

template <typename Space>
base::quantity::Bytes RecordsBytes(const OrderedInstances<Space>& ordered) {
  const base::quantity::Bytes records = base::quantity::BytesOf<OptixInstance>(
      ordered.still.size() + ordered.moving.size());
  if (ordered.moving.empty()) {
    return records;
  }
  return records +
         (ordered.moving.size() * TransformStride<Space>(ordered.moving));
}

// The kinds of instance ordered and uploaded: of prototypes and of
// lights.
template OrderedInstances<base::math::Object> Order(
    std::span<const contract::prim::Instance> instances);
// See the instances of prototypes.
template OrderedInstances<base::math::Light> Order(
    std::span<const contract::prim::LightInstance> instances);
// See the instances ordered.
template Result<void> UploadRecords(
    const OrderedInstances<base::math::Object>& ordered, RecordKind kind,
    OptixTraversableHandle gas, InstanceRecords& records, const Gpu& gpu);
// See the instances ordered.
template Result<void> UploadRecords(
    const OrderedInstances<base::math::Light>& ordered, RecordKind kind,
    OptixTraversableHandle gas, InstanceRecords& records, const Gpu& gpu);
// The bytes of the records, of prototypes and of lights.
template base::quantity::Bytes RecordsBytes(
    const OrderedInstances<base::math::Object>& ordered);
// See the bytes of the records of prototypes.
template base::quantity::Bytes RecordsBytes(
    const OrderedInstances<base::math::Light>& ordered);

Result<void> PointAt(const InstanceRecords& records, OptixTraversableHandle gas,
                     cudaStream_t stream) {
  // Writes `gas` into `count` places, the first at `first` and each `stride`
  // bytes after the one before. It is a pitched copy whose rows are one handle
  // each (include/umbra/base/bridge/cuda/runtime.h).
  constexpr base::quantity::Bytes kHandle =
      base::quantity::BytesOf<OptixTraversableHandle>(1);
  const auto patch = [&](CUdeviceptr first, base::quantity::Bytes stride,
                         std::uint32_t count) -> Result<void> {
    if (count == 0) {
      return {};
    }
    const std::vector<OptixTraversableHandle> handles(count, gas);
    return base::bridge::cuda::Copy2DAsync(
        {
            .to = base::bridge::cuda::PointerOf(first),
            .to_pitch = stride,
            .from = handles.data(),
            .from_pitch = kHandle,
            .row_bytes = kHandle,
            .rows = count,
            .kind = cudaMemcpyHostToDevice,
        },
        stream, "cannot point the instances at their GAS");
  };
  // A still record's child is its traversableHandle. A motion transform's
  // child is its first field, at offset 0.
  return patch(records.still.AddressAt(base::quantity::Bytes(
                   offsetof(OptixInstance, traversableHandle))),
               base::quantity::BytesOf<OptixInstance>(1), records.still_count)
      .and_then([&] {
        return patch(records.transforms.address(), records.transform_stride,
                     records.moving_count);
      });
}

std::uint32_t CountOf(const InstanceRecords& records) {
  return records.still_count + records.moving_count;
}

Result<void> CopyRecords(const InstanceRecords& records, DeviceBuffer& input,
                         std::uint32_t first, cudaStream_t stream) {
  const base::quantity::Bytes offset =
      base::quantity::BytesOf<OptixInstance>(first);
  return input.CopyFrom(records.still, offset, stream).and_then([&] {
    return input.CopyFrom(records.moving, offset + records.still.size(),
                          stream);
  });
}

}  // namespace umbra::device::gpu::backend
