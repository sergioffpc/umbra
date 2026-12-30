// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU uploads a light or a camera. See light.h for what each holds.
//
// 1. Flatten a light's parameters into a LightRecord (light_record.h).
// 2. Upload the record, the placements and the tilt factors.
// 3. For a light with a shape:
//    a. Build a GAS of one custom primitive: the box that BoundsOf gives the
//       shape, in the light's space.
//    b. Upload the records of the light's instances. They point to the GAS,
//       with the hit group and the visibility mask of lights (accel.h).
// 4. Convert a camera's parameters to float, and upload them with the camera's
//    motion keys. The host keeps a copy, from which it makes the camera model
//    of each render product.

#include "light.h"

#include <driver_types.h>
#include <optix_types.h>

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <utility>

#include "accel.h"
#include "accounts.h"
#include "held.h"
#include "instances.h"
#include "light_record.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/cuda/runtime.h"
#include "umbra/base/bridge/optix/host.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_shapes.h"

namespace umbra::device::gpu::backend {

using base::bridge::cuda::DeviceBuffer;
using base::bridge::cuda::Replace;

namespace {

// Converts `lengths` to float, rounded to nearest.
std::array<base::quantity::Meters<float>, 2> FloatsOf(
    const std::array<base::quantity::Meters<double>, 2>& lengths) {
  return {
      base::quantity::Meters<float>(lengths.at(0)),
      base::quantity::Meters<float>(lengths.at(1)),
  };
}

// The flags of a light's one box: no any-hit program runs for it.
constexpr unsigned kBoxFlags = OPTIX_GEOMETRY_FLAG_DISABLE_ANYHIT;

// The build input of a light's GAS: one custom primitive, the box at
// `address`, with one SBT record. The input points to `address`, which must
// outlive it.
OptixBuildInput BoxInput(const CUdeviceptr& address UMBRA_LIFETIMEBOUND) {
  OptixBuildInputCustomPrimitiveArray custom{};
  custom.aabbBuffers = &address;
  custom.numPrimitives = 1;
  custom.flags = &kBoxFlags;
  custom.numSbtRecords = 1;
  return {
      .type = OPTIX_BUILD_INPUT_TYPE_CUSTOM_PRIMITIVES,
      .customPrimitiveArray = custom,
  };
}

// The options of a light's GAS: built for fast tracing, still.
OptixAccelBuildOptions LightGasOptions() {
  return BuildOptions(OPTIX_BUILD_FLAG_PREFER_FAST_TRACE,
                      OPTIX_BUILD_OPERATION_BUILD, 1);
}

// Builds the GAS of a light whose shape has `bounds`, in the light's space.
// The GAS holds one custom primitive, the box, with one SBT record and no
// any-hit program. It is built for fast tracing and never refitted, since a
// light is uploaded whole at every update.
Result<void> BuildLightGas(const base::math::Boxf<base::math::Light>& bounds,
                           GpuLight& held, const Gpu& gpu) {
  const std::array boxes = {
      OptixAabb{
          .minX = bounds.Min().x(),
          .minY = bounds.Min().y(),
          .minZ = bounds.Min().z(),
          .maxX = bounds.Max().x(),
          .maxY = bounds.Max().y(),
          .maxZ = bounds.Max().z(),
      },
  };
  // The box must stay in the GPU's memory until the build has run.
  // BuildAccel waits for the build.
  auto uploaded = DeviceBuffer::UploadOf(
      std::span<const OptixAabb>(boxes),
      AccountOf(contract::metric::MemoryKind::kStructures), gpu.stream);
  if (!uploaded.has_value()) {
    return std::unexpected(uploaded.error());
  }
  const CUdeviceptr address = uploaded->address();
  const std::array inputs = {BoxInput(address)};
  return BuildAccel(gpu, LightGasOptions(), inputs, held.gas);
}

// Builds the GAS of `held` from the shape's bounds, and the records of its
// instances, when the light has a shape that rays meet. A distant light, a
// dome and a portal have none. A portal only marks an opening that a dome
// shines through (include/umbra/contract/prim/light.h). It emits nothing, so
// rays never hit it.
Result<void> BuildShape(const contract::prim::Light& light, GpuLight& held,
                        const Gpu& gpu) {
  if (!held.shape.has_value()) {
    return {};
  }
  const OrderedInstances<base::math::Light> ordered = Order(light.instances);
  held.record_instances.clear();
  for (const auto& instances : {ordered.still, ordered.moving}) {
    for (const contract::prim::LightInstance* const instance : instances) {
      held.record_instances.push_back(
          static_cast<std::uint32_t>(instance - light.instances.data()));
    }
  }
  const RecordKind kind{
      .prim = std::to_underlying(light.id),
      .sbt_offset = kLightHitGroup,
      .mask = kLightMask,
  };
  return BuildLightGas(render::backend::light::BoundsOf(*held.shape), held, gpu)
      .and_then([&] {
        return UploadRecords(ordered, kind, held.gas.handle, held.instances,
                             gpu);
      })
      .transform([&] {
        Log(base::diagnostic::LogLevel::kTrace,
            "{}: built the GAS of light {}: a {}, {} instances ({} moving)",
            gpu.name, held.path,
            contract::prim::kLightShapeNames.at(light.shape.index()),
            CountOf(held.instances), held.instances.moving_count);
      });
}

}  // namespace

Result<GpuLight> UploadLight(const contract::prim::Light& light,
                             const Gpu& gpu) {
  const std::array records = {RecordOf(light)};
  GpuLight held;
  held.id = light.id;
  held.path = light.path;
  held.shape = render::backend::light::ShapeOf(light.shape);
  held.color = light.color;
  render::backend::light::AddEmitters(light, held.emitters);
  using enum contract::metric::MemoryKind;
  return Replace(held.record, std::span<const LightRecord>(records),
                 AccountOf(kLights), gpu.stream)
      .and_then([&] {
        return UploadPlacements<base::math::Light>(
            light.instances, AccountOf(kInstances), gpu.stream);
      })
      .and_then([&](HeldPlacements placements) {
        held.placements = std::move(placements);
        return Replace(held.tilt_factors, light.tilt_factors,
                       AccountOf(kLights), gpu.stream);
      })
      .and_then([&] { return BuildShape(light, held, gpu); })
      .and_then([&] {
        return base::bridge::cuda::Synchronize(gpu.stream,
                                               "cannot upload a light");
      })
      .transform([&] { return std::move(held); });
}

Result<contract::metric::RangeByKind> EstimateLight(
    const contract::prim::Light& light, OptixDeviceContext context) {
  using enum contract::metric::MemoryKind;
  contract::metric::HeldByKind kinds;
  kinds.at(kLights) = base::quantity::BytesOf<LightRecord>(1) +
                      base::quantity::BytesOf<float>(light.tilt_factors.size());
  kinds.at(kInstances) = PlacementsBytes<base::math::Light>(light.instances);
  if (!render::backend::light::ShapeOf(light.shape).has_value()) {
    return contract::metric::RangeByKind::Exactly(kinds);
  }
  kinds.at(kInstances) += RecordsBytes(Order(light.instances));
  // OptiX sizes the GAS from the count of boxes alone, so the input points
  // at no memory.
  const CUdeviceptr nowhere = 0;
  const std::array inputs = {BoxInput(nowhere)};
  return base::bridge::optix::AccelMemoryUsage(
             context, LightGasOptions(), inputs, "cannot size the GAS of {}",
             light.path)
      .transform([&](const base::bridge::optix::AccelMemory& sizes) {
        kinds.at(kStructures) = sizes.output;
        return contract::metric::RangeByKind::Exactly(kinds);
      });
}

contract::metric::RangeByKind EstimateCamera(
    const contract::prim::Camera& camera) {
  const std::array placement = {
      contract::prim::Placement<base::math::Camera>{
          .to_world = camera.camera_to_world,
          .primvars = {},
      },
  };
  contract::metric::RangeByKind kinds;
  kinds.at(contract::metric::MemoryKind::kCameras) =
      contract::metric::ByteRange::Exactly(
          base::quantity::BytesOf<CameraRecord>(1) +
          PlacementsBytes<base::math::Camera>(placement));
  return kinds;
}

std::uint32_t InstanceCount(const GpuLight& held) {
  return held.gas.handle == 0 ? 0 : CountOf(held.instances);
}

Result<void> CopyInstances(const GpuLight& held, DeviceBuffer& input,
                           std::uint32_t first, cudaStream_t stream) {
  if (InstanceCount(held) == 0) {
    return {};
  }
  return CopyRecords(held.instances, input, first, stream);
}

Result<void> UploadEmitters(const render::backend::light::EmitterArrays& arrays,
                            HeldEmitters& held, cudaStream_t stream) {
  using render::backend::light::Emitter;
  using render::backend::light::Placement;
  const base::bridge::cuda::BufferAccount lights =
      AccountOf(contract::metric::MemoryKind::kLights);
  return Replace(held.emitters, std::span<const Emitter>(arrays.emitters),
                 lights, stream)
      .and_then([&] {
        return Replace(held.placements,
                       std::span<const Placement>(arrays.placements), lights,
                       stream);
      })
      .and_then([&] {
        return Replace(held.cumulative,
                       std::span<const float>(arrays.cumulative), lights,
                       stream);
      })
      .and_then([&] {
        return Replace(held.infinite,
                       std::span<const render::backend::light::EmitterIndex>(
                           arrays.infinite),
                       lights, stream);
      })
      .transform([&] {
        held.table = {
            .emitters = held.emitters.address(),
            .emitter_count = static_cast<std::uint32_t>(arrays.emitters.size()),
            .placements = held.placements.address(),
            .placement_count =
                static_cast<std::uint32_t>(arrays.placements.size()),
            .cumulative = held.cumulative.address(),
            .cumulative_count =
                static_cast<std::uint32_t>(arrays.cumulative.size()),
            .infinite = held.infinite.address(),
            .infinite_count =
                static_cast<std::uint32_t>(arrays.infinite.size()),
            .scene = arrays.scene,
        };
      });
}

Result<GpuCamera> UploadCamera(const contract::prim::Camera& camera,
                               cudaStream_t stream) {
  const std::array records = {
      CameraRecord{
          .projection = camera.projection,
          .focal_length = base::quantity::Meters<float>(camera.focal_length),
          .aperture = FloatsOf(camera.aperture),
          .aperture_offset = FloatsOf(camera.aperture_offset),
          .clipping_range = FloatsOf(camera.clipping_range),
          .f_stop = static_cast<float>(camera.f_stop),
          .focus_distance =
              base::quantity::Meters<float>(camera.focus_distance),
      },
  };
  const std::array placement = {
      contract::prim::Placement<base::math::Camera>{
          .to_world = camera.camera_to_world,
          .primvars = {},
      },
  };
  GpuCamera held;
  held.parameters = camera;
  held.parameters.path = {};
  held.parameters.camera_to_world = {};
  held.camera_to_world.assign(camera.camera_to_world.begin(),
                              camera.camera_to_world.end());
  const base::bridge::cuda::BufferAccount cameras =
      AccountOf(contract::metric::MemoryKind::kCameras);
  return Replace(held.record, std::span<const CameraRecord>(records), cameras,
                 stream)
      .and_then([&] {
        return UploadPlacements<base::math::Camera>(placement, cameras, stream);
      })
      .transform([&](HeldPlacements placements) {
        held.placements = std::move(placements);
        return std::move(held);
      });
}

contract::prim::Camera ViewOf(const GpuCamera& held) {
  contract::prim::Camera camera = held.parameters;
  camera.camera_to_world = held.camera_to_world;
  return camera;
}

}  // namespace umbra::device::gpu::backend
