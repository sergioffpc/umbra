// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU estimates a frame's memory without a commit
// (include/umbra/device/pipeline/memory_estimate.h). It uploads nothing, and
// changes nothing that the device holds.
//
// A GPU's estimate is known to the byte, all but one list. Each buffer that a
// commit uploads has the size of an array of the change set, and the uploads
// say how large. OptiX gives the size of each acceleration structure from the
// counts of its inputs, without a build (optixAccelComputeMemoryUsage, in
// docs/adr/0091-nvidias-libraries-are-used-where-they-exist.md). Its input
// points at no memory, since OptiX reads none of it to size the structure.
//
// 1. Each prototype, light and camera gives the bytes of its uploads, from the
//    files that upload them (prototype.h, light.h). A material is held as its
//    base color in a table by id, and a texture as its id alone, so neither
//    has bytes of its own.
// 2. The bytes of no prim are the tables by id, the emitters of every light,
//    the IAS, and what the renderer holds for the products (render.h).
//
// The one list known within a range is the cumulative sums of the emitters'
// powers (include/umbra/render/backend/density/discrete_choice.h). It has an
// entry per emitter and one more, or none when the lights emit nothing in all.
// The powers of the sun and the sky depend on the size of the scene, which the
// IAS gives once it is built.

#include <optix_types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <span>

#include "accel.h"
#include "device.h"
#include "launch.h"
#include "light.h"
#include "prototype.h"
#include "render.h"
#include "support.h"
#include "umbra/base/bridge/optix/host.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_shapes.h"

namespace umbra::device::gpu {
namespace {

using ::umbra::base::quantity::Bytes;
using ::umbra::base::quantity::BytesOf;
using ::umbra::contract::metric::ByteRange;
using ::umbra::contract::metric::RangeByKind;
using enum ::umbra::contract::metric::MemoryKind;

// The count of prims that `changes` adds: the entries of an estimate.
std::size_t PrimsAdded(const contract::prim::ChangeSet& changes) {
  return changes.prototypes.added.size() + changes.lights.added.size() +
         changes.materials.added.size() + changes.cameras.added.size() +
         changes.textures.added.size();
}

// The records of the IAS: one per instance of each prototype with
// triangles, and of each light with a shape.
std::uint32_t IasRecords(const contract::prim::ChangeSet& changes) {
  std::size_t records = 0;
  for (const contract::prim::Prototype& prototype : changes.prototypes.added) {
    records += prototype.triangles.empty() ? 0 : prototype.instances.size();
  }
  for (const contract::prim::Light& light : changes.lights.added) {
    records += render::backend::light::ShapeOf(light.shape).has_value()
                   ? light.instances.size()
                   : 0;
  }
  return static_cast<std::uint32_t>(records);
}

// The bytes of the emitters of every light of `changes`, joined, as
// UploadEmitters uploads them, and of the emitter of each of the IAS's
// `records`.
ByteRange EmitterRange(const contract::prim::ChangeSet& changes,
                       std::uint32_t records) {
  render::backend::light::EmitterArrays joined;
  for (const contract::prim::Light& light : changes.lights.added) {
    render::backend::light::AddEmitters(light, joined);
  }
  const Bytes known =
      BytesOf<render::backend::light::Emitter>(joined.emitters.size()) +
      BytesOf<render::backend::light::Placement>(joined.placements.size()) +
      BytesOf<render::backend::light::EmitterIndex>(joined.infinite.size()) +
      BytesOf<std::uint32_t>(records);
  const Bytes sums = joined.emitters.empty()
                         ? Bytes()
                         : BytesOf<float>(joined.emitters.size() + 1);
  return {.minimum = known, .maximum = known + sums};
}

// The bytes of no prim (see the top of this file), with the IAS's size from
// OptiX on `context`.
backend::Result<RangeByKind> UnownedRange(
    const contract::prim::ChangeSet& changes,
    std::span<const contract::product::FrameParameters> products,
    OptixDeviceContext context) {
  const contract::prim::IdCounts& ids = changes.ids;
  RangeByKind kinds =
      RangeByKind::Exactly(backend::Renderer::HeldFor(products));
  kinds.at(kIndices) = ByteRange::Exactly(
      BytesOf<backend::PrototypeMaterials>(ids.prototypes.Value()));
  kinds.at(kMaterials) = ByteRange::Exactly(
      BytesOf<base::colorimetry::Color>(ids.materials.Value()));
  const std::uint32_t records = IasRecords(changes);
  kinds.at(kLights) =
      ByteRange::Exactly(
          BytesOf<base::colorimetry::Color>(ids.lights.Value()) +
          BytesOf<render::backend::light::LightShape>(ids.lights.Value())) +
      EmitterRange(changes, records);
  if (records == 0) {
    return kinds;
  }
  OptixBuildInputInstanceArray instances{};
  instances.numInstances = records;
  const std::array inputs = {
      OptixBuildInput{
          .type = OPTIX_BUILD_INPUT_TYPE_INSTANCES,
          .instanceArray = instances,
      },
  };
  const OptixAccelBuildOptions options = backend::BuildOptions(
      OPTIX_BUILD_FLAG_PREFER_FAST_TRACE, OPTIX_BUILD_OPERATION_BUILD, 1);
  return base::bridge::optix::AccelMemoryUsage(context, options, inputs,
                                               "cannot size the IAS")
      .transform([&](const base::bridge::optix::AccelMemory& sizes) {
        kinds.at(kStructures) = ByteRange::Exactly(sizes.output);
        return kinds;
      });
}

// Writes into `prims`, from `next` on, the bytes each of `views` would take,
// as `estimate` gives them. Returns the position after the last.
template <typename View, typename Estimate>
backend::Result<std::size_t> FillEach(std::span<const View> views,
                                      const Estimate& estimate,
                                      std::span<RangeByKind> prims,
                                      std::size_t next) {
  for (const View& view : views) {
    backend::Result<RangeByKind> estimated = estimate(view);
    if (!estimated.has_value()) {
      return std::unexpected(estimated.error());
    }
    prims.subspan(next, 1).front() = *estimated;
    ++next;
  }
  return next;
}

// Writes into `prims` the bytes of each prim that `changes` adds, in
// ListPrims' order: the prototypes, the lights, the materials, the cameras
// and the textures. OptiX sizes the structures on `context`.
backend::Result<void> FillPrims(const contract::prim::ChangeSet& changes,
                                OptixDeviceContext context,
                                std::span<RangeByKind> prims) {
  const auto prototype = [context](const contract::prim::Prototype& added) {
    return backend::EstimatePrototype(added, context);
  };
  const auto light = [context](const contract::prim::Light& added) {
    return backend::EstimateLight(added, context);
  };
  const auto camera = [](const contract::prim::Camera& added) {
    return backend::Result<RangeByKind>(backend::EstimateCamera(added));
  };
  // A material and a texture hold nothing of their own.
  const auto nothing = [](const auto& /*added*/) {
    return backend::Result<RangeByKind>(RangeByKind());
  };
  return FillEach(changes.prototypes.added, prototype, prims, 0)
      .and_then([&](std::size_t next) {
        return FillEach(changes.lights.added, light, prims, next);
      })
      .and_then([&](std::size_t next) {
        return FillEach(changes.materials.added, nothing, prims, next);
      })
      .and_then([&](std::size_t next) {
        return FillEach(changes.cameras.added, camera, prims, next);
      })
      .and_then([&](std::size_t next) {
        return FillEach(changes.textures.added, nothing, prims, next);
      })
      .transform([](std::size_t /*end*/) {});
}

}  // namespace

backend::Result<void> ModuleDevice::EstimateMemory(
    const contract::prim::ChangeSet& changes,
    std::span<const contract::product::FrameParameters> products,
    std::span<RangeByKind> prims, RangeByKind& unowned) {
  if (prims.size() != PrimsAdded(changes)) {
    return std::unexpected(
        std::format("cannot estimate {} prims into {} entries",
                    PrimsAdded(changes), prims.size()));
  }
  OptixDeviceContext context = context_.get();
  return MakeCurrent()
      .and_then([&] { return FillPrims(changes, context, prims); })
      .and_then([&] { return UnownedRange(changes, products, context); })
      .transform([&](const RangeByKind& kinds) { unowned = kinds; });
}

}  // namespace umbra::device::gpu
