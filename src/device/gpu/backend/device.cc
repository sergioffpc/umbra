// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a device on a GPU commits a change set and renders. See device.h for
// what it holds, and pipeline.h for the traversable graph its IAS roots.
//
// 1. Create: load OptiX, check the GPU is sm_120 or newer, make it current,
//    and make the device's stream and OptiX context.
// 2. Commit: apply the prototypes (removals, updates that refit or rebuild
//    their GAS, additions that build it), then the lights and cameras,
//    each uploaded whole, and the materials, each held as its base color
//    (include/umbra/device/base_color.h); rebuild the IAS from every
//    instance record; upload the lights' shapes by id, and what the
//    closest-hit programs color a hit with: each light's color, each
//    prototype's materials and each material's base color, by id, and the
//    tables of what the lights emit, which the integrator lights hits
//    with; wait for the stream. Count its
//    figures: the bytes held and uploaded, from the CUDA bridge's counts
//    for the GPU before and after; the GASes built and refitted, which
//    BuildAccel tallies; the IAS's instances and time; and the GASes kept,
//    those held that were neither built nor refitted.
// 3. PrepareRender: make the product's camera model from the held camera,
//    and have the renderer lay out the film and write the launch's
//    parameters.
// 4. RenderPasses: launch the batch over the data window and wait for it;
//    CopyFilm: copy the film into host memory.
//
// The IAS is rebuilt, never refitted, at each commit: instances come and
// go, and a refit cannot change the number of records it was built over.

#include "device.h"

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>
#include <driver_types.h>
#include <optix_types.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "accel.h"
#include "held.h"
#include "launch.h"
#include "light.h"
#include "prototype.h"
#include "render.h"
#include "support.h"
#include "umbra/core/log.h"
#include "umbra/device/base_color.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/device.h"
#include "umbra/device/direct_light.h"
#include "umbra/device/film.h"
#include "umbra/device/id_table.h"
#include "umbra/device/light_shapes.h"
#include "umbra/device/light_tables.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/cuda/owners.h"
#include "umbra/ext/cuda/runtime.h"
#include "umbra/ext/optix/optix.h"
#include "umbra/ext/optix/owners.h"

namespace umbra::device::gpu {
namespace {

using backend::kMinComputeCapabilityMajor;
using backend::Log;
using backend::Result;
using ext::cuda::DeviceBuffer;

// Fails when the GPU of CUDA ordinal `ordinal` is older than sm_120, or the
// runtime cannot read its compute capability.
Result<void> CheckArchitecture(int ordinal) {
  const auto major = ext::cuda::ComputeCapabilityMajor(
      ordinal, "cannot describe device {}", ordinal);
  if (!major.has_value()) {
    return std::unexpected(major.error());
  }
  if (*major < kMinComputeCapabilityMajor) {
    return std::unexpected(std::format("device {} is older than sm_{}0",
                                       ordinal, kMinComputeCapabilityMajor));
  }
  return {};
}

// Calls `apply` on each of `items`, in order, until one fails, and returns
// that failure.
template <typename Range, typename Apply>
Result<void> ApplyEach(const Range& items, const Apply& apply) {
  for (const auto& item : items) {
    if (auto done = apply(item); !done.has_value()) {
      return done;
    }
  }
  return {};
}

// What UploadColors uploads, each indexed by id, so that an id nothing
// holds keeps a fallback. The color of each light, black for none.
std::vector<Imath::V3f> LightColorsOf(
    const device::IdTable<backend::GpuLight, device::LightId>& lights,
    const device::IdCounts& ids) {
  std::vector<Imath::V3f> colors(ids.lights, Imath::V3f(0.0F));
  lights.ForEach([&](device::LightId key, const backend::GpuLight& held) {
    const auto light = std::to_underlying(key);
    if (light < colors.size()) {
      colors.at(light) = held.color;
    }
  });
  return colors;
}

// Where the materials of each prototype lie; none for an id no prototype
// holds, which then shows the fallback material's gray.
std::vector<backend::PrototypeMaterials> PrototypeMaterialsOf(
    const device::IdTable<backend::GpuPrototype, device::PrototypeId>&
        prototypes,
    const device::IdCounts& ids) {
  std::vector<backend::PrototypeMaterials> held_materials(ids.prototypes);
  prototypes.ForEach(
      [&](device::PrototypeId key, const backend::GpuPrototype& held) {
        const auto prototype = std::to_underlying(key);
        if (prototype < held_materials.size()) {
          held_materials.at(prototype) = {
              .materials = held.materials.address(),
              .material_count = static_cast<std::uint32_t>(
                  held.materials.size() / sizeof(device::MaterialId)),
              .triangle_materials = held.triangle_materials.address(),
              .triangle_count = static_cast<std::uint32_t>(
                  held.triangle_materials.size() / sizeof(std::uint32_t)),
          };
        }
      });
  return held_materials;
}

// The base color of each material, the fallback material's for none.
std::vector<Imath::V3f> BaseColorsOf(
    const device::IdTable<std::array<float, 3>, device::MaterialId>& materials,
    const device::IdCounts& ids) {
  std::vector<Imath::V3f> colors(ids.materials,
                                 Imath::V3f(device::kFallbackBaseColor));
  materials.ForEach([&](device::MaterialId key,
                        const std::array<float, 3>& color) {
    const auto material = std::to_underlying(key);
    if (material < colors.size()) {
      colors.at(material) = Imath::V3f(color.at(0), color.at(1), color.at(2));
    }
  });
  return colors;
}

// Replaces `held` with what `upload` makes of `view`; leaves it as it was
// when the upload fails.
template <typename T, typename View, typename Upload>
Result<void> UploadInto(T& held, const View& view, const Upload& upload) {
  return upload(view).transform(
      [&](T uploaded) { held = std::move(uploaded); });
}

// Applies the removals, updates and additions of `changes` to `table`, of
// `count` ids of the prims `kind`: `upload` uploads a light or a camera,
// which is added and updated whole.
template <typename T, typename View, typename Id, typename Upload>
Result<void> ApplyWhole(const device::Changes<View, Id>& changes,
                        std::uint32_t count, device::IdTable<T, Id>& table,
                        std::string_view kind, const Upload& upload) {
  const auto upload_into = [&](const View& view) {
    return backend::HeldIn(table, view.id, kind).and_then([&](T* held) {
      return UploadInto(*held, view, upload);
    });
  };
  return backend::ApplyIds(changes, count, table, kind)
      .and_then([&] { return ApplyEach(changes.updated, upload_into); })
      .and_then([&] { return ApplyEach(changes.added, upload_into); });
}

// What the IAS holds: the records of the prototypes' instances, then those
// of the lights' instances. The counts size its input and fill the log.
struct IasCounts {
  // The records of prototypes' instances, and how many of them sit behind
  // a motion transform.
  std::uint32_t instances = 0;
  std::uint32_t moving = 0;
  // The records of lights' instances, and how many of them move.
  std::uint32_t lights = 0;
  std::uint32_t moving_lights = 0;
};

// The options of a build of a static acceleration structure, one that is
// rebuilt and never refitted: one motion key, built for fast tracing.
OptixAccelBuildOptions StaticBuild() {
  return backend::BuildOptions(OPTIX_BUILD_FLAG_PREFER_FAST_TRACE,
                               OPTIX_BUILD_OPERATION_BUILD, 1);
}

// The device's tables of lights and of prototypes.
using Lights = device::IdTable<backend::GpuLight, device::LightId>;
using Prototypes = device::IdTable<backend::GpuPrototype, device::PrototypeId>;

// The names of the prims of each table in messages.
constexpr std::string_view kPrototype = "prototype";
constexpr std::string_view kLight = "light";
constexpr std::string_view kCamera = "camera";
constexpr std::string_view kMaterial = "material";

// The records the prims of `table` add to the IAS, and how many of them
// move: a prim without a GAS adds none.
template <typename Table>
std::pair<std::uint32_t, std::uint32_t> CountRecords(const Table& table) {
  std::pair<std::uint32_t, std::uint32_t> counts;
  table.ForEach([&](auto /*id*/, const auto& held) {
    const std::uint32_t records = backend::InstanceCount(held);
    counts.first += records;
    counts.second += records == 0 ? 0 : held.instances.moving_count;
  });
  return counts;
}

// What the IAS of `prototypes` and `lights` holds.
IasCounts CountIas(const Prototypes& prototypes, const Lights& lights) {
  const auto [instances, moving] = CountRecords(prototypes);
  const auto [light_instances, moving_lights] = CountRecords(lights);
  return {
      .instances = instances,
      .moving = moving,
      .lights = light_instances,
      .moving_lights = moving_lights,
  };
}

// Copies the records of every prim of `table` into `input`, from the record
// `first` on, and tells the record after the last it copied. The copies
// are queued, from the GPU's memory to the GPU's memory; once one fails,
// the rest are skipped and the failure is returned.
template <typename Table>
Result<std::uint32_t> CopyEachRecords(const Table& table, DeviceBuffer& input,
                                      std::uint32_t first,
                                      cudaStream_t stream) {
  Result<void> copied;
  table.ForEach([&](auto /*id*/, const auto& held) {
    copied = copied.and_then(
        [&] { return backend::CopyInstances(held, input, first, stream); });
    first += backend::InstanceCount(held);
  });
  return copied.transform([&] { return first; });
}

// The GASes of `table` that the device holds: one per prim with triangles
// or a shape.
template <typename Table>
std::uint64_t CountGases(const Table& table) {
  std::uint64_t gases = 0;
  table.ForEach([&](auto /*id*/, const auto& held) {
    gases += held.gas.handle == 0 ? 0 : 1;
  });
  return gases;
}

// The `total` records of the IAS, gathered into one array of OptixInstance
// in the GPU's memory, as an instance build input takes them: those of
// every prototype's instances, then those of every light's.
Result<DeviceBuffer> GatherInstances(const Prototypes& prototypes,
                                     const Lights& lights, std::uint32_t total,
                                     cudaStream_t stream) {
  auto input = DeviceBuffer::Allocate(total * sizeof(OptixInstance));
  if (!input.has_value()) {
    return input;
  }
  return CopyEachRecords(prototypes, *input, 0, stream)
      .and_then([&](std::uint32_t first) {
        return CopyEachRecords(lights, *input, first, stream);
      })
      .and_then([&](std::uint32_t /*end*/) { return std::move(input); });
}

}  // namespace

Result<std::unique_ptr<ModuleDevice>> ModuleDevice::Create(int ordinal) {
  if (auto usable = ext::optix::Initialize()
                        .and_then([&] { return CheckArchitecture(ordinal); })
                        .and_then([&] {
                          return ext::cuda::SetDevice(
                              ordinal, "cannot use device {}", ordinal);
                        });
      !usable.has_value()) {
    return std::unexpected(usable.error());
  }
  auto stream = ext::cuda::Stream::Create("cannot create a stream");
  if (!stream.has_value()) {
    return std::unexpected(stream.error());
  }
  auto context = ext::optix::DeviceContext::Create("cannot create a context");
  if (!context.has_value()) {
    return std::unexpected(context.error());
  }
  return std::make_unique<ModuleDevice>(ordinal, *std::move(stream),
                                        *std::move(context));
}

ModuleDevice::ModuleDevice(int ordinal, ext::cuda::Stream stream,
                           ext::optix::DeviceContext context)
    : ordinal_(ordinal),
      name_(device::DeviceName(device::DeviceKind::kGpu, ordinal)),
      stream_(std::move(stream)),
      context_(std::move(context)) {
  Log(core::LogLevel::kDebug, "{}: created, with its stream and context",
      name_);
}

ModuleDevice::~ModuleDevice() {
  if (auto current =
          ext::cuda::SetDevice(ordinal_, "cannot use it").and_then([&] {
            return ext::cuda::Synchronize(stream_.get(),
                                          "cannot wait for its work");
          });
      !current.has_value()) {
    Log(core::LogLevel::kWarning, "{}: {}", name_, current.error());
  }
  prototypes_.Clear();
  lights_.Clear();
  cameras_.Clear();
  materials_.Clear();
  ias_ = {};
  light_shapes_ = {};
  light_colors_ = {};
  prototype_materials_ = {};
  base_colors_ = {};
  light_tables_ = {};
  light_emissions_ = {};
  light_instances_ = {};
  light_keys_ = {};
  renderer_ = backend::Renderer();
  if (auto destroyed =
          context_.Destroy("cannot destroy its context").and_then([&] {
            return stream_.Destroy("cannot destroy its stream");
          });
      !destroyed.has_value()) {
    Log(core::LogLevel::kWarning, "{}: {}", name_, destroyed.error());
  }
}

backend::Gpu ModuleDevice::gpu() {
  return {
      .context = context_.get(),
      .stream = stream_.get(),
      .name = name_,
      .tally = &tally_,
  };
}

Result<void> ModuleDevice::MakeCurrent() const {
  return ext::cuda::SetDevice(ordinal_, "cannot use device {}", ordinal_);
}

Result<void> ModuleDevice::Commit(const device::ChangeSet& changes) {
  using Clock = std::chrono::steady_clock;
  const Clock::time_point start = Clock::now();
  const ext::cuda::BufferCounts before = ext::cuda::CountsOf(ordinal_);
  last_commit_ = {};
  tally_ = {};
  Result<void> committed = UploadAndBuild(changes);
  const ext::cuda::BufferCounts after = ext::cuda::CountsOf(ordinal_);
  last_commit_.held_bytes = after.held_bytes;
  last_commit_.copied_bytes = after.uploaded_bytes - before.uploaded_bytes;
  last_commit_.structures_refit = tally_.refits;
  last_commit_.structures_rebuilt = tally_.builds;
  last_commit_.structures_time = tally_.time;
  const std::uint64_t built = tally_.refits + tally_.builds;
  const std::uint64_t gases = CountGases(prototypes_) + CountGases(lights_);
  last_commit_.structures_kept = gases > built ? gases - built : 0;
  last_commit_.SetTotalTime(Clock::now() - start);
  return committed;
}

Result<void> ModuleDevice::UploadAndBuild(const device::ChangeSet& changes) {
  if (auto current = MakeCurrent(); !current.has_value()) {
    return current;
  }
  const auto upload_light = [&](const device::Light& light) {
    return backend::UploadLight(light, gpu());
  };
  const auto upload_camera = [&](const device::Camera& camera) {
    return backend::UploadCamera(camera, stream_.get());
  };
  const auto resolve_material = [](const device::MaterialNetwork& material) {
    const Imath::V3f color = device::BaseColorOf(material);
    return Result<std::array<float, 3>>(std::array{color.x, color.y, color.z});
  };
  return ApplyPrototypes(changes.prototypes, changes.ids.prototypes)
      .and_then([&] {
        return ApplyWhole(changes.lights, changes.ids.lights, lights_, kLight,
                          upload_light);
      })
      .and_then([&] {
        return ApplyWhole(changes.cameras, changes.ids.cameras, cameras_,
                          kCamera, upload_camera);
      })
      .and_then([&] {
        return ApplyWhole(changes.materials, changes.ids.materials, materials_,
                          kMaterial, resolve_material);
      })
      .and_then([&] {
        const auto start = std::chrono::steady_clock::now();
        Result<void> built = BuildIas();
        last_commit_.top_level_time = std::chrono::steady_clock::now() - start;
        return built;
      })
      .and_then([&] { return UploadLightShapes(changes.ids.lights); })
      .and_then([&] { return UploadColors(changes.ids); })
      .and_then([&] {
        return ext::cuda::Synchronize(stream_.get(), "the commit failed");
      });
}

Result<void> ModuleDevice::UploadLightShapes(std::uint32_t lights) {
  // Indexed by light id, so a light without a shape, or an id no light
  // holds, keeps zeros; rays never reach those, as no instance points
  // there.
  std::vector<device::LightShape> shapes(lights);
  lights_.ForEach([&](device::LightId key, const backend::GpuLight& held) {
    const auto light = std::to_underlying(key);
    if (held.shape.has_value() && light < shapes.size()) {
      shapes.at(light) = *held.shape;
    }
  });
  return ext::cuda::Replace(light_shapes_,
                            std::span<const device::LightShape>(shapes),
                            stream_.get())
      .and_then([&] {
        return ext::cuda::Synchronize(stream_.get(),
                                      "cannot upload the lights' shapes");
      });
}

Result<void> ModuleDevice::UploadLightTables() {
  cudaStream_t stream = stream_.get();
  return ext::cuda::Replace(
             light_emissions_,
             std::span<const device::LightEmission>(light_tables_.lights),
             stream)
      .and_then([&] {
        return ext::cuda::Replace(
            light_instances_,
            std::span<const device::LightInstance>(light_tables_.instances),
            stream);
      })
      .and_then([&] {
        return ext::cuda::Replace(
            light_keys_, std::span<const Imath::M44f>(light_tables_.keys),
            stream);
      });
}

Result<void> ModuleDevice::UploadColors(const device::IdCounts& ids) {
  const std::vector<Imath::V3f> light_colors = LightColorsOf(lights_, ids);
  const std::vector<backend::PrototypeMaterials> prototypes =
      PrototypeMaterialsOf(prototypes_, ids);
  const std::vector<Imath::V3f> base_colors = BaseColorsOf(materials_, ids);
  prototype_count_ = ids.prototypes;
  base_color_count_ = ids.materials;
  device::ResetTables(light_tables_, ids.lights);
  lights_.ForEach([&](device::LightId key, const backend::GpuLight& held) {
    device::AddToTables(key, held.emission, light_tables_);
  });
  return ext::cuda::Replace(light_colors_,
                            std::span<const Imath::V3f>(light_colors),
                            stream_.get())
      .and_then([&] { return UploadLightTables(); })
      .and_then([&] {
        return ext::cuda::Replace(
            prototype_materials_,
            std::span<const backend::PrototypeMaterials>(prototypes),
            stream_.get());
      })
      .and_then([&] {
        return ext::cuda::Replace(base_colors_,
                                  std::span<const Imath::V3f>(base_colors),
                                  stream_.get());
      })
      .and_then([&] {
        return ext::cuda::Synchronize(stream_.get(),
                                      "cannot upload the colors");
      });
}

Result<void> ModuleDevice::PrepareRender(const device::FrameParameters& frame) {
  return MakeCurrent().and_then([&] -> Result<void> {
    const std::optional<device::CameraModel> camera = device::FrameCameraModel(
        cameras_, frame,
        [](const backend::GpuCamera& held) { return backend::ViewOf(held); });
    if (!camera.has_value()) {
      return std::unexpected(std::format("{} {} is not held", kCamera,
                                         std::to_underlying(frame.camera)));
    }
    const backend::Scene scene{
        .camera = *camera,
        .top = ias_.handle,
        .light_shapes = light_shapes_.address(),
        .light_colors = light_colors_.address(),
        .prototype_materials = prototype_materials_.address(),
        .prototype_count = prototype_count_,
        .base_colors = base_colors_.address(),
        .base_color_count = base_color_count_,
        .light_emissions = light_emissions_.address(),
        .light_emission_count =
            static_cast<std::uint32_t>(light_tables_.lights.size()),
        .light_instances = light_instances_.address(),
        .light_instance_count =
            static_cast<std::uint32_t>(light_tables_.instances.size()),
        .light_keys = light_keys_.address(),
        .light_key_count =
            static_cast<std::uint32_t>(light_tables_.keys.size()),
    };
    return renderer_.Prepare(frame, scene, context_.get(), stream_.get());
  });
}

Result<void> ModuleDevice::RenderPasses(const device::PassBatch& batch,
                                        std::uint64_t rendered) {
  return MakeCurrent().and_then(
      [&] { return renderer_.RenderPasses(batch, rendered, stream_.get()); });
}

Result<void> ModuleDevice::CopyFilm(std::span<float> film) {
  return MakeCurrent().and_then(
      [&] { return renderer_.CopyFilm(film, stream_.get()); });
}

Result<void> ModuleDevice::ApplyPrototypes(
    const device::PrototypeChanges& changes, std::uint32_t count) {
  const auto update = [&](const device::UpdatedPrototype& updated) {
    return backend::HeldIn(prototypes_, updated.prototype.id, kPrototype)
        .and_then([&](backend::GpuPrototype* held) {
          return backend::UpdatePrototype(updated, *held, gpu());
        });
  };
  const auto upload = [&](const device::Prototype& added) {
    return backend::AddPrototype(added, gpu());
  };
  const auto add = [&](const device::Prototype& added) {
    return backend::HeldIn(prototypes_, added.id, kPrototype)
        .and_then([&](backend::GpuPrototype* held) {
          return UploadInto(*held, added, upload);
        });
  };
  return backend::ApplyIds(changes, count, prototypes_, kPrototype)
      .and_then([&] { return ApplyEach(changes.updated, update); })
      .and_then([&] { return ApplyEach(changes.added, add); });
}

Result<void> ModuleDevice::BuildIas() {
  const IasCounts counts = CountIas(prototypes_, lights_);
  const std::uint32_t total = counts.instances + counts.lights;
  last_commit_.top_level_instances = total;
  if (total == 0) {
    ias_ = {};
    Log(core::LogLevel::kTrace, "{}: the IAS is empty", name_);
    return {};
  }
  // The build reads the records from the GPU's memory; `input` must live
  // until the build has run, which BuildAccel waits for.
  auto input = GatherInstances(prototypes_, lights_, total, stream_.get());
  if (!input.has_value()) {
    return std::unexpected(input.error());
  }
  OptixBuildInputInstanceArray instances{};
  instances.instances = input->address();
  instances.numInstances = total;
  const std::array inputs = {
      OptixBuildInput{
          .type = OPTIX_BUILD_INPUT_TYPE_INSTANCES,
          .instanceArray = instances,
      },
  };
  // Not tallied with the GASes: the figures time the top level apart.
  backend::Gpu untallied = gpu();
  untallied.tally = nullptr;
  return backend::BuildAccel(untallied, StaticBuild(), inputs, ias_)
      .transform([&] {
        Log(core::LogLevel::kTrace,
            "{}: rebuilt the IAS: {} prototype instances ({} moving), {} light "
            "instances ({} moving)",
            name_, counts.instances, counts.moving, counts.lights,
            counts.moving_lights);
      });
}

}  // namespace umbra::device::gpu
