// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU uploads a prototype, builds its GAS, and keeps the GAS in step with
// the prototype's updates. See prototype.h for what a GPU holds of a prototype,
// and include/umbra/device/memory/accel_update.h for the plan to keep, refit or
// rebuild.
//
// 1. Add a prototype:
//    a. Upload the points of every motion key into one buffer. Upload the
//       triangles, primvars and materials.
//    b. Build the GAS, for tracing only. A prototype without triangles has
//       none.
//    c. Upload the records of the instances, and their primvars. The primvars
//       are packed one value per instance, in the records' order.
// 2. Update the geometry, by the plan for what the GPU holds and what changed:
//    a. New triangles: upload the points and triangles, and rebuild the GAS.
//    b. New points alone: refit the GAS in place, or rebuild it in one of three
//       cases. It is rebuilt the first time, so that it can refit from then on.
//       It is rebuilt when the count of motion keys or of points changed. It is
//       rebuilt after kMaxRefits refits in a row, since a refit may loosen its
//       boxes.
// 3. Upload new primvars and materials, if any.
// 4. When the instances moved, upload all their records again. When only the
//    GAS lies in new memory, write its new handle into the records.

#include "prototype.h"

#include <driver_types.h>
#include <optix_types.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "accel.h"
#include "accounts.h"
#include "held.h"
#include "instances.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/cuda/runtime.h"
#include "umbra/base/bridge/optix/host.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/prototype.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/memory/accel_update.h"

namespace umbra::device::gpu::backend {

using base::bridge::cuda::DeviceBuffer;
using base::bridge::cuda::Replace;

namespace {

using ::umbra::contract::prim::ChangeFlags;

// Uploads the points of every motion key, one after another, into
// `held.points`. The buffer is
// reallocated only when its size changes. A refit thus writes the same
// memory the GAS was built from.
Result<void> UploadPoints(
    std::span<const std::span<const contract::prim::Float3>> points,
    GpuPrototype& held, cudaStream_t stream) {
  const std::size_t count = points.empty() ? 0 : points.front().size();
  const base::quantity::Bytes size =
      base::quantity::BytesOf<contract::prim::Float3>(count * points.size());
  if (held.points.size() != size) {
    auto buffer = DeviceBuffer::Allocate(
        size, AccountOf(contract::metric::MemoryKind::kPoints));
    if (!buffer.has_value()) {
      return std::unexpected(buffer.error());
    }
    held.points = std::move(*buffer);
  }
  base::quantity::Bytes offset;
  for (const std::span<const contract::prim::Float3> key : points) {
    if (auto written = held.points.Write(std::as_bytes(key), offset, stream);
        !written.has_value()) {
      return written;
    }
    offset += base::quantity::BytesOf<contract::prim::Float3>(key.size());
  }
  held.point_count = static_cast<std::uint32_t>(count);
  held.motion_keys = static_cast<std::uint32_t>(points.size());
  return {};
}

// Uploads the triangles of `prototype` and what follows them: its source
// faces, its faces' vertex counts and its sidedness.
Result<void> UploadTopology(const contract::prim::Prototype& prototype,
                            GpuPrototype& held, cudaStream_t stream) {
  held.triangle_count = static_cast<std::uint32_t>(prototype.triangles.size());
  held.sidedness = prototype.sidedness;
  const base::bridge::cuda::BufferAccount indices =
      AccountOf(contract::metric::MemoryKind::kIndices);
  return Replace(held.triangles, prototype.triangles, indices, stream)
      .and_then([&] {
        return Replace(held.source_faces, prototype.source_faces, indices,
                       stream);
      })
      .and_then([&] {
        return Replace(held.face_vertex_counts, prototype.face_vertex_counts,
                       indices, stream);
      });
}

// Uploads the normals and the other primvars of `prototype`. Replaces the
// primvars of `held` only once every upload succeeded.
Result<void> UploadPrimvars(const contract::prim::Prototype& prototype,
                            GpuPrototype& held, cudaStream_t stream) {
  auto normals = UploadPrimvar(prototype.normals, stream);
  if (!normals.has_value()) {
    return std::unexpected(normals.error());
  }
  std::vector<HeldPrimvar> primvars;
  primvars.reserve(prototype.primvars.size());
  for (const contract::prim::Primvar& primvar : prototype.primvars) {
    auto uploaded = UploadPrimvar(primvar, stream);
    if (!uploaded.has_value()) {
      return std::unexpected(uploaded.error());
    }
    primvars.push_back(std::move(*uploaded));
  }
  held.normals = std::move(*normals);
  held.primvars = std::move(primvars);
  return {};
}

// Uploads the materials of `prototype`, and the material of each triangle.
// They are indices of material networks, as the host copies count them.
Result<void> UploadMaterials(const contract::prim::Prototype& prototype,
                             GpuPrototype& held, cudaStream_t stream) {
  const base::bridge::cuda::BufferAccount indices =
      AccountOf(contract::metric::MemoryKind::kIndices);
  return Replace(held.materials, prototype.materials, indices, stream)
      .and_then([&] {
        return Replace(held.triangle_materials, prototype.triangle_materials,
                       indices, stream);
      });
}

// How a GAS is made from its prototype's arrays.
enum class GasBuild : std::uint8_t {
  // A build anew, into memory of its own. The BVH fits the triangles.
  kBuild,
  // A refit in place. The BVH stays the same, and its boxes grow or shrink
  // to the moved points.
  kRefit,
};

// The flags of every triangle of a GAS: no any-hit program runs for it
// (pipeline.h).
constexpr unsigned kTriangleFlags = OPTIX_GEOMETRY_FLAG_DISABLE_ANYHIT;

// The build input of a GAS of `triangle_count` triangles at `triangles`, over
// `point_count` points in each motion key, the points of each key at the
// address that `keys` gives for it. It has a single SBT record. The input
// points to `keys`, which must outlive it.
OptixBuildInput TriangleInput(std::span<const CUdeviceptr> keys,
                              std::uint32_t point_count, CUdeviceptr triangles,
                              std::uint32_t triangle_count) {
  OptixBuildInputTriangleArray input{};
  input.vertexBuffers = keys.data();
  input.numVertices = point_count;
  input.vertexFormat = OPTIX_VERTEX_FORMAT_FLOAT3;
  input.vertexStrideInBytes = sizeof(contract::prim::Float3);
  input.indexBuffer = triangles;
  input.numIndexTriplets = triangle_count;
  input.indexFormat = OPTIX_INDICES_FORMAT_UNSIGNED_INT3;
  input.indexStrideInBytes = sizeof(contract::prim::Triangle);
  input.flags = &kTriangleFlags;
  input.numSbtRecords = 1;
  return {
      .type = OPTIX_BUILD_INPUT_TYPE_TRIANGLES,
      .triangleArray = input,
  };
}

// The build flags of a GAS that deforms as `deformation` says. One that
// refits carries OPTIX_BUILD_FLAG_ALLOW_UPDATE.
unsigned GasFlags(Deformation deformation) {
  return deformation == Deformation::kDeforms
             ? OPTIX_BUILD_FLAG_PREFER_FAST_TRACE |
                   OPTIX_BUILD_FLAG_ALLOW_UPDATE
             : OPTIX_BUILD_FLAG_PREFER_FAST_TRACE;
}

// Builds the GAS of `held`, or refits it. The build has one triangle build
// input (TriangleInput), and one vertex buffer per motion key.
Result<void> BuildGas(GpuPrototype& held, GasBuild build, const Gpu& gpu) {
  // The address of each motion key's points within `held.points`. OptiX
  // takes one vertex buffer per key, all with the same triangles.
  std::vector<CUdeviceptr> keys;
  keys.reserve(held.motion_keys);
  const std::size_t key_bytes =
      held.point_count * sizeof(contract::prim::Float3);
  for (std::uint32_t key = 0; key < held.motion_keys; ++key) {
    keys.push_back(held.points.address() + (key * key_bytes));
  }
  const std::array inputs = {
      TriangleInput(keys, held.point_count, held.triangles.address(),
                    held.triangle_count),
  };
  return BuildAccel(
      gpu,
      BuildOptions(GasFlags(held.deformation),
                   build == GasBuild::kRefit ? OPTIX_BUILD_OPERATION_UPDATE
                                             : OPTIX_BUILD_OPERATION_BUILD,
                   held.motion_keys),
      inputs, held.gas);
}

// Builds the GAS of `held`, or none for a prototype with no triangle. OptiX
// cannot build over no primitive. The prototype's instances then add no
// record.
Result<void> BuildGasOrNone(GpuPrototype& held, const Gpu& gpu) {
  if (held.triangle_count == 0) {
    held.gas = {};
    return {};
  }
  return BuildGas(held, GasBuild::kBuild, gpu);
}

// Copies the first `width` numbers of `from` into `into` at `offset`, as many
// as fit.
template <typename T>
void CopyValue(std::span<const T> from, std::vector<T>& into,
               std::size_t offset, std::size_t width) {
  if (offset >= into.size()) {
    return;
  }
  const std::size_t count =
      std::min({width, from.size(), into.size() - offset});
  std::ranges::copy(from.first(count), std::span(into).subspan(offset).begin());
}

// Packs the primvar named as `first`, of every instance of `ordered`. Each
// instance gives one constant value. The value is zeros for an instance
// that does not give the primvar, or gives it with another count of
// components. The values are floats or integers, as `first` is.
Result<HeldPrimvar> PackPrimvar(
    const contract::prim::Primvar& first,
    std::span<const contract::prim::Instance* const> ordered,
    cudaStream_t stream) {
  const std::size_t width = first.components.Value();
  const std::size_t numbers = width * ordered.size();
  std::vector<float> floats(first.floats.empty() ? 0 : numbers);
  std::vector<std::int32_t> integers(first.floats.empty() ? numbers : 0);
  std::size_t offset = 0;
  for (const contract::prim::Instance* const instance : ordered) {
    const auto own = std::ranges::find(instance->primvars, first.name,
                                       &contract::prim::Primvar::name);
    if (own != instance->primvars.end() &&
        own->components == first.components) {
      CopyValue(own->floats, floats, offset, width);
      CopyValue(own->integers, integers, offset, width);
    }
    offset += width;
  }
  const contract::prim::Primvar packed{
      .name = first.name,
      .rate = contract::prim::PrimvarRate::kConstant,
      .components = first.components,
      .floats = floats,
      .integers = integers,
      .indices = {},
  };
  return UploadPrimvar(packed, stream);
}

// The first primvar of each name among those of `ordered`. It sets the
// name's components and kind.
std::vector<const contract::prim::Primvar*> FirstOfEachName(
    std::span<const contract::prim::Instance* const> ordered) {
  std::vector<const contract::prim::Primvar*> firsts;
  const auto primvars_of = [](const contract::prim::Instance* instance) {
    return instance->primvars;
  };
  for (const contract::prim::Primvar& primvar :
       ordered | std::views::transform(primvars_of) | std::views::join) {
    if (!std::ranges::contains(firsts, primvar.name,
                               &contract::prim::Primvar::name)) {
      firsts.push_back(&primvar);
    }
  }
  return firsts;
}

// Uploads the primvars of the instances, in the order of their records.
// The i-th value of each primvar is the i-th record's.
Result<void> UploadInstancePrimvars(
    std::span<const contract::prim::Instance* const> ordered,
    GpuPrototype& held, cudaStream_t stream) {
  std::vector<HeldPrimvar> primvars;
  for (const contract::prim::Primvar* const first : FirstOfEachName(ordered)) {
    auto packed = PackPrimvar(*first, ordered, stream);
    if (!packed.has_value()) {
      return std::unexpected(packed.error());
    }
    primvars.push_back(std::move(*packed));
  }
  held.instance_primvars = std::move(primvars);
  return {};
}

// The bytes that UploadInstancePrimvars holds of the primvars of `ordered`:
// one value of each name per instance, of the components of the name's first
// primvar. A float and an integer take 4 bytes alike.
base::quantity::Bytes InstancePrimvarBytes(
    std::span<const contract::prim::Instance* const> ordered) {
  base::quantity::Bytes bytes;
  for (const contract::prim::Primvar* const first : FirstOfEachName(ordered)) {
    static_assert(sizeof(float) == sizeof(std::int32_t));
    bytes += base::quantity::BytesOf<float>(first->components.Value() *
                                            ordered.size());
  }
  return bytes;
}

// The instances of `ordered`, still ones first, as their records lie.
std::vector<const contract::prim::Instance*> InRecordOrder(
    const OrderedInstances<base::math::Object>& ordered) {
  std::vector<const contract::prim::Instance*> all = ordered.still;
  all.insert(all.end(), ordered.moving.begin(), ordered.moving.end());
  return all;
}

// The bytes that AddPrototype uploads of `prototype`'s arrays, and of the
// records and primvars of its instances: all it holds but its GAS.
contract::metric::HeldByKind ArrayBytes(
    const contract::prim::Prototype& prototype) {
  using enum contract::metric::MemoryKind;
  using base::quantity::BytesOf;
  const std::size_t points =
      prototype.points.empty() ? 0 : prototype.points.front().size();
  contract::metric::HeldByKind kinds;
  kinds.at(kPoints) =
      BytesOf<contract::prim::Float3>(points * prototype.points.size());
  kinds.at(kIndices) =
      BytesOf<contract::prim::Triangle>(prototype.triangles.size()) +
      BytesOf<std::uint32_t>(prototype.source_faces.size() +
                             prototype.face_vertex_counts.size() +
                             prototype.triangle_materials.size()) +
      BytesOf<contract::prim::MaterialId>(prototype.materials.size());
  kinds += PrimvarBytes(prototype.normals);
  for (const contract::prim::Primvar& primvar : prototype.primvars) {
    kinds += PrimvarBytes(primvar);
  }
  const OrderedInstances<base::math::Object> ordered =
      Order(prototype.instances);
  kinds.at(kInstances) = RecordsBytes(ordered);
  kinds.at(kPrimvars) += InstancePrimvarBytes(InRecordOrder(ordered));
  return kinds;
}

// Uploads the records of every instance of `instances`, and their primvars,
// and waits for them.
Result<void> UploadInstances(
    std::span<const contract::prim::Instance> instances, GpuPrototype& held,
    const Gpu& gpu) {
  const OrderedInstances<base::math::Object> ordered = Order(instances);
  const std::vector<const contract::prim::Instance*> all =
      InRecordOrder(ordered);
  const RecordKind kind{
      .prim = std::to_underlying(held.id),
      .sbt_offset = kTriangleHitGroup,
      .mask = kGeometryMask,
  };
  return UploadRecords(ordered, kind, held.gas.handle, held.instances, gpu)
      .and_then([&] { return UploadInstancePrimvars(all, held, gpu.stream); })
      .and_then([&] {
        return base::bridge::cuda::Synchronize(gpu.stream,
                                               "cannot upload the instances");
      });
}

// Logs that the GAS of `held` was built or rebuilt (`done`), and why.
void LogGas(const GpuPrototype& held, std::string_view done,
            std::string_view why, const Gpu& gpu) {
  Log(base::diagnostic::LogLevel::kTrace,
      "{}: {} the GAS of {}{}: {} triangles, {} motion key{}{}", gpu.name, done,
      held.path, why, held.triangle_count, held.motion_keys,
      held.motion_keys == 1 ? "" : "s",
      held.deformation == Deformation::kDeforms ? ", refittable" : "");
}

// Why `update` rebuilds the GAS of a prototype for new points, for the log.
std::string_view RebuildReason(memory::AccelUpdate update) {
  switch (update) {
    case memory::AccelUpdate::kRebuildToRefit:
      return " (it deforms)";
    case memory::AccelUpdate::kRebuildPoints:
      return " (its motion keys or points changed)";
    case memory::AccelUpdate::kRebuildAfterRefits:
      return " (after its refits)";
    case memory::AccelUpdate::kKeep:
    case memory::AccelUpdate::kRefit:
    case memory::AccelUpdate::kRebuildTopology:
      break;
  }
  return {};
}

// Refits the GAS of `held` to its new points, or rebuilds it, as `update`
// says. It rebuilds the GAS in three cases:
// - the first time the points change, so that the GAS refits from then on;
// - when the count of motion keys or of points changed;
// - after kMaxRefits refits in a row.
Result<void> RefitOrRebuild(GpuPrototype& held, memory::AccelUpdate update,
                            const Gpu& gpu) {
  if (held.gas.handle == 0) {
    return {};
  }
  if (update != memory::AccelUpdate::kRefit) {
    held.deformation = Deformation::kDeforms;
    held.refits = 0;
    return BuildGas(held, GasBuild::kBuild, gpu).transform([&] {
      LogGas(held, "rebuilt", RebuildReason(update), gpu);
    });
  }
  ++held.refits;
  return BuildGas(held, GasBuild::kRefit, gpu).transform([&] {
    Log(base::diagnostic::LogLevel::kTrace,
        "{}: refitted the GAS of {} ({} of {})", gpu.name, held.path,
        held.refits, memory::kMaxRefits.Value());
  });
}

// The GAS of `held` before an update, as it was built or last refitted. It
// is in the form PlanAccelUpdate reads.
memory::HeldAccel HeldOf(const GpuPrototype& held) {
  return {
      .kind = held.deformation == Deformation::kDeforms
                  ? memory::AccelKind::kRefittable
                  : memory::AccelKind::kStatic,
      .points =
          {
              .motion_samples =
                  base::quantity::MotionSampleCount(held.motion_keys),
              .count = contract::prim::PointCount(held.point_count),
          },
      .refits = memory::RefitCount(held.refits),
  };
}

// Applies the geometry of `update` to `held`. Rebuilds the GAS for new
// triangles. Refits or rebuilds it for new points, as RefitOrRebuild
// decides.
Result<void> UpdateGeometry(const contract::prim::UpdatedPrototype& update,
                            GpuPrototype& held, const Gpu& gpu) {
  const memory::AccelUpdate plan = memory::PlanAccelUpdate(
      HeldOf(held), update.changes, memory::AccelPointsOf(update.prototype));
  switch (plan) {
    case memory::AccelUpdate::kKeep:
      return {};
    case memory::AccelUpdate::kRebuildTopology:
      held.refits = 0;
      return UploadPoints(update.prototype.points, held, gpu.stream)
          .and_then([&] {
            return UploadTopology(update.prototype, held, gpu.stream);
          })
          .and_then([&] { return BuildGasOrNone(held, gpu); })
          .transform([&] {
            LogGas(held, held.gas.handle == 0 ? "dropped" : "rebuilt",
                   " (new topology)", gpu);
          });
    case memory::AccelUpdate::kRefit:
    case memory::AccelUpdate::kRebuildToRefit:
    case memory::AccelUpdate::kRebuildPoints:
    case memory::AccelUpdate::kRebuildAfterRefits:
      break;
  }
  return UploadPoints(update.prototype.points, held, gpu.stream).and_then([&] {
    return RefitOrRebuild(held, plan, gpu);
  });
}

// Applies what `update` gives besides geometry to `held`.
Result<void> UpdateShading(const contract::prim::UpdatedPrototype& update,
                           GpuPrototype& held, cudaStream_t stream) {
  if (contract::prim::HasAny(update.changes, ChangeFlags::kPrimvars)) {
    if (auto uploaded = UploadPrimvars(update.prototype, held, stream);
        !uploaded.has_value()) {
      return uploaded;
    }
  }
  if (contract::prim::HasAny(update.changes, ChangeFlags::kMaterials)) {
    return UploadMaterials(update.prototype, held, stream);
  }
  return {};
}

}  // namespace

Result<GpuPrototype> AddPrototype(const contract::prim::Prototype& prototype,
                                  const Gpu& gpu) {
  GpuPrototype held;
  held.id = prototype.id;
  held.path = prototype.path;
  return UploadPoints(prototype.points, held, gpu.stream)
      .and_then([&] { return UploadTopology(prototype, held, gpu.stream); })
      .and_then([&] { return UploadPrimvars(prototype, held, gpu.stream); })
      .and_then([&] { return UploadMaterials(prototype, held, gpu.stream); })
      .and_then([&] { return BuildGasOrNone(held, gpu); })
      .and_then([&] {
        LogGas(held, "built", "", gpu);
        return UploadInstances(prototype.instances, held, gpu);
      })
      .transform([&] { return std::move(held); });
}

Result<void> UpdatePrototype(const contract::prim::UpdatedPrototype& update,
                             GpuPrototype& held, const Gpu& gpu) {
  const OptixTraversableHandle old_gas = held.gas.handle;
  return UpdateGeometry(update, held, gpu)
      .and_then([&] { return UpdateShading(update, held, gpu.stream); })
      .and_then([&] -> Result<void> {
        if (contract::prim::HasAny(update.changes, ChangeFlags::kPlacement)) {
          return UploadInstances(update.prototype.instances, held, gpu);
        }
        if (held.gas.handle != old_gas) {
          return PointAt(held.instances, held.gas.handle, gpu.stream);
        }
        return {};
      })
      .and_then([&] {
        return base::bridge::cuda::Synchronize(gpu.stream,
                                               "cannot update a prototype");
      });
}

Result<contract::metric::RangeByKind> EstimatePrototype(
    const contract::prim::Prototype& prototype, OptixDeviceContext context) {
  const std::size_t points =
      prototype.points.empty() ? 0 : prototype.points.front().size();
  const auto motion_keys = static_cast<std::uint32_t>(prototype.points.size());
  contract::metric::HeldByKind kinds = ArrayBytes(prototype);
  if (prototype.triangles.empty()) {
    return contract::metric::RangeByKind::Exactly(kinds);
  }
  // OptiX sizes the GAS from the counts alone, so the input points at no
  // memory. A prototype is first built for tracing alone.
  const std::vector<CUdeviceptr> keys(motion_keys, CUdeviceptr{0});
  const std::array inputs = {
      TriangleInput(keys, static_cast<std::uint32_t>(points), CUdeviceptr{0},
                    static_cast<std::uint32_t>(prototype.triangles.size())),
  };
  return base::bridge::optix::AccelMemoryUsage(
             context,
             BuildOptions(GasFlags(Deformation::kRigid),
                          OPTIX_BUILD_OPERATION_BUILD, motion_keys),
             inputs, "cannot size the GAS of {}", prototype.path)
      .transform([&](const base::bridge::optix::AccelMemory& sizes) {
        kinds.at(contract::metric::MemoryKind::kStructures) = sizes.output;
        return contract::metric::RangeByKind::Exactly(kinds);
      });
}

std::uint32_t InstanceCount(const GpuPrototype& held) {
  return held.gas.handle == 0 ? 0 : CountOf(held.instances);
}

Result<void> CopyInstances(const GpuPrototype& held, DeviceBuffer& input,
                           std::uint32_t first, cudaStream_t stream) {
  if (InstanceCount(held) == 0) {
    return {};
  }
  return CopyRecords(held.instances, input, first, stream);
}

}  // namespace umbra::device::gpu::backend
