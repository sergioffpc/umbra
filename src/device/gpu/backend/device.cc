// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a device on a GPU commits a change set and renders. See device.h for what
// the device holds, and pipeline.h for the traversable graph that its IAS
// roots.
//
// 1. Create. Load OptiX, and check that the GPU is sm_120 or newer. Make the
//    GPU current, have its waits sleep, and make the device's stream and OptiX
//    context.
// 2. Commit.
//    a. For each kind of prim, apply the ids first: free those removed, and
//       take those added. A failure is worded as a CPU device words it
//       (include/umbra/device/memory/held_prims.h).
//    b. Apply the prototypes. An update refits, rebuilds or keeps its GAS, and
//       an addition builds one.
//    c. Apply the lights and cameras, each uploaded whole. Then come the
//       materials, each held as its base color
//       (include/umbra/render/backend/material/base_color.h), and the ids of
//       the textures.
//    d. Rebuild the IAS from every instance record. The build also gives the
//       box around the scene.
//    e. Join the emitters of every light, in the order of their ids, as a CPU
//       device does. Finish them with the sphere around the scene's box, and
//       upload them, with the emitter of each instance record.
//    f. Upload the lights' shapes by id. Upload what the stages read of a hit,
//       by id: each light's color, each prototype's materials and box, and each
//       material's base color.
//    g. Wait for the stream, even when a step failed. The copies queued before
//       the failure still read the change set's memory on the host.
//    h. Count the commit's figures:
//       - the bytes held and uploaded, from the CUDA bridge's counts for the
//         GPU before and after;
//       - the GASes built and refitted, which BuildAccel tallies;
//       - the IAS's instances and time;
//       - the GASes kept: those held that were neither built nor refitted.
// 3. Guide. Drop the guiding field held, copy the new one, if any, into the
//    GPU's memory (field.h), and count the bytes held again. The commit drops
//    the field too, before it counts.
// 4. CompilePrograms. Have the renderer make its pipeline, and say from the
//    context's last lookup whether OptiX compiled it or found it in its cache.
// 5. PrepareRender. Make the product's camera model from the held camera. The
//    renderer lays out the device film, numbers the image tiles, and fills in
//    the launch's parameters, with the address of the guiding field.
// 6. RenderStep. Run the step's waves over the zone's pixels, and wait once.
//    Learn runs the waves of a batch over every image tile, keeping the paths'
//    light samples, and copies the samples into host memory (learning.h).
// 7. CopyFilm. Copy the device film into host memory.
// 8. ClearFilm. Set the device film to zero.
//
// Each commit rebuilds the IAS, and never refits it. Instances come and go, and
// a refit cannot change how many records the IAS was built over.

#include "device.h"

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
#include <utility>
#include <vector>

#include "accel.h"
#include "accounts.h"
#include "launch.h"
#include "light.h"
#include "prototype.h"
#include "render.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/cuda/runtime.h"
#include "umbra/base/bridge/optix/optix.h"
#include "umbra/base/bridge/optix/owners.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/memory/frame_camera.h"
#include "umbra/device/memory/held_prims.h"
#include "umbra/device/memory/id_table.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_shapes.h"
#include "umbra/render/backend/material/base_color.h"

namespace umbra::device::gpu {
namespace {

using backend::kMinComputeCapabilityMajor;
using backend::Log;
using backend::Result;
using base::bridge::cuda::DeviceBuffer;
using memory::PrimKind;

// Fails when the GPU of CUDA ordinal `ordinal` is older than sm_120, or when
// the runtime cannot read its compute capability.
Result<void> CheckArchitecture(base::identity::CudaOrdinal ordinal) {
  const auto major = base::bridge::cuda::ComputeCapabilityMajor(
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

// Calls `apply` on each of `items`, in order, until one fails. Returns that
// failure.
template <typename Range, typename Apply>
Result<void> ApplyEach(const Range& items, const Apply& apply) {
  for (const auto& item : items) {
    if (auto done = apply(item); !done.has_value()) {
      return done;
    }
  }
  return {};
}

// The color of each light, by id, or black for an id no light holds. Each
// table that UploadColors uploads is by id (memory::ValuesById). An id that
// nothing holds thus keeps a fallback.
std::vector<base::colorimetry::Color> LightColorsOf(
    const memory::IdTable<backend::GpuLight, contract::prim::LightId>& lights,
    const contract::prim::IdCounts& ids) {
  return memory::ValuesById(
      lights, ids.lights, base::colorimetry::Color(),
      [](const backend::GpuLight& held) { return held.color; });
}

// Where the materials of each prototype lie, by id. An id that no prototype
// holds has none, and shows the fallback material's gray.
std::vector<backend::PrototypeMaterials> PrototypeMaterialsOf(
    const memory::IdTable<backend::GpuPrototype, contract::prim::PrototypeId>&
        prototypes,
    const contract::prim::IdCounts& ids) {
  return memory::ValuesById(
      prototypes, ids.prototypes, backend::PrototypeMaterials(),
      [](const backend::GpuPrototype& held) {
        return backend::PrototypeMaterials{
            .materials = held.materials.address(),
            .material_count = static_cast<std::uint32_t>(
                held.materials.size() /
                base::quantity::BytesOf<contract::prim::MaterialId>(1)),
            .triangle_materials = held.triangle_materials.address(),
            .triangle_count = static_cast<std::uint32_t>(
                held.triangle_materials.size() /
                base::quantity::BytesOf<std::uint32_t>(1)),
        };
      });
}

// The bounds of each prototype, by id, in its object space. An id that no
// prototype holds has an empty box.
std::vector<base::math::Boxf<base::math::Object>> BoundsOf(
    const memory::IdTable<backend::GpuPrototype, contract::prim::PrototypeId>&
        prototypes,
    const contract::prim::IdCounts& ids) {
  return memory::ValuesById(
      prototypes, ids.prototypes, base::math::Boxf<base::math::Object>(),
      [](const backend::GpuPrototype& held) { return held.bounds; });
}

// The base color of each material, by id. An id that no material holds has
// the fallback material's color.
std::vector<base::colorimetry::Color> BaseColorsOf(
    const memory::IdTable<base::colorimetry::Color, contract::prim::MaterialId>&
        materials,
    const contract::prim::IdCounts& ids) {
  return memory::ValuesById(
      materials, ids.materials, render::backend::material::kFallbackColor,
      [](const base::colorimetry::Color& color) { return color; });
}

// Replaces `held` with what `upload` makes of `view`. Leaves `held` as it
// was when the upload fails.
template <typename T, typename View, typename Upload>
Result<void> UploadInto(T& held, const View& view, const Upload& upload) {
  return upload(view).transform(
      [&](T uploaded) { held = std::move(uploaded); });
}

// Applies the removals, updates and additions of `changes` to `table`, of
// `count` ids of the prims `kind`. `upload` uploads one prim, such as a
// light or a camera. Each prim is added and updated whole.
template <typename T, typename View, typename Id, typename Upload>
Result<void> ApplyWhole(const contract::prim::Changes<View, Id>& changes,
                        contract::prim::IdCount<Id> count,
                        memory::IdTable<T, Id>& table, PrimKind kind,
                        const Upload& upload) {
  const auto upload_into = [&](const View& view) {
    return memory::HeldIn(table, view.id, kind).and_then([&](T* held) {
      return UploadInto(*held, view, upload);
    });
  };
  return memory::ApplyKindIds(changes, count, table, kind)
      .and_then([&] { return ApplyEach(changes.updated, upload_into); })
      .and_then([&] { return ApplyEach(changes.added, upload_into); });
}

// What the IAS holds: the records of the prototypes' instances, then those
// of the lights' instances. The counts size the IAS's input and fill the
// log.
struct IasCounts {
  // The count of records of prototypes' instances, and how many of them
  // sit behind a motion transform.
  std::uint32_t instances = 0;
  std::uint32_t moving = 0;
  // The count of records of lights' instances, and how many of them
  // move.
  std::uint32_t lights = 0;
  std::uint32_t moving_lights = 0;
};

// The options of a build of a static acceleration structure. Such a
// structure is rebuilt and never refitted. It has one motion key, and is
// built for fast tracing.
OptixAccelBuildOptions StaticBuild() {
  return backend::BuildOptions(OPTIX_BUILD_FLAG_PREFER_FAST_TRACE,
                               OPTIX_BUILD_OPERATION_BUILD, 1);
}

// The device's tables of lights and of prototypes.
using Lights = memory::IdTable<backend::GpuLight, contract::prim::LightId>;
using Prototypes =
    memory::IdTable<backend::GpuPrototype, contract::prim::PrototypeId>;

// The count of records that the prims of `table` add to the IAS, and how
// many of them move. A prim without a GAS adds none.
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
// `first` on. Returns the record after the last one copied. The copies are
// queued, from the GPU's memory to the GPU's memory. Once one fails, the
// rest are skipped and the failure is returned.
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

// The count of GASes of `table` that the device holds: one per prim with
// triangles or a shape.
template <typename Table>
std::uint64_t CountGases(const Table& table) {
  std::uint64_t gases = 0;
  table.ForEach([&](auto /*id*/, const auto& held) {
    gases += held.gas.handle == 0 ? 0 : 1;
  });
  return gases;
}

// The box that an IAS build wrote into `box`, an OptixAabb in the GPU's
// memory, brought to the host. It holds every instance over the whole shutter.
// Waits for the copy.
Result<base::math::Boxf<base::math::World>> ReadBox(const DeviceBuffer& box,
                                                    cudaStream_t stream) {
  std::array<OptixAabb, 1> read{};
  return box.Read(std::as_writable_bytes(std::span(read)), {}, stream)
      .and_then([&] {
        return base::bridge::cuda::Synchronize(
            stream, "cannot read the box of the IAS");
      })
      .transform([&] {
        const OptixAabb& aabb = read.front();
        return base::math::Boxf<base::math::World>(
            {aabb.minX, aabb.minY, aabb.minZ},
            {aabb.maxX, aabb.maxY, aabb.maxZ});
      });
}

// Builds `ias` over `inputs`, and gives the box of everything it holds over
// the whole shutter, which the build emits. Waits for the build and the box.
Result<base::math::Boxf<base::math::World>> BuildBoxed(
    const backend::Gpu& gpu, std::span<const OptixBuildInput> inputs,
    backend::AccelStructure& ias) {
  auto box = DeviceBuffer::Allocate(
      base::quantity::BytesOf<OptixAabb>(1),
      backend::AccountOf(contract::metric::MemoryKind::kStructures));
  if (!box.has_value()) {
    return std::unexpected(box.error());
  }
  const std::array emitted = {
      OptixAccelEmitDesc{
          .result = box->address(),
          .type = OPTIX_PROPERTY_TYPE_AABBS,
      },
  };
  return backend::BuildAccel(gpu, StaticBuild(), inputs, ias, emitted)
      .and_then([&] { return ReadBox(*box, gpu.stream); });
}

// The emitters of every light of `lights`, joined in the order of their
// ids, as a CPU device makes them. Appends to `records` the emitter of each
// record of the lights' instances in the IAS, in the order of the records.
render::backend::light::EmitterArrays JoinEmitters(
    const Lights& lights, std::vector<std::uint32_t>& records) {
  render::backend::light::EmitterArrays joined;
  lights.ForEach(
      [&](contract::prim::LightId /*id*/, const backend::GpuLight& held) {
        const auto first = static_cast<std::uint32_t>(joined.emitters.size());
        // A light without records in the IAS keeps no record instances.
        const std::span<const std::uint32_t> instances =
            backend::InstanceCount(held) > 0
                ? std::span<const std::uint32_t>(held.record_instances)
                : std::span<const std::uint32_t>();
        for (const std::uint32_t instance : instances) {
          records.push_back(first + instance);
        }
        render::backend::light::AppendEmitters(held.emitters, joined);
      });
  return joined;
}

// Gathers the `total` records of the IAS into one array of OptixInstance,
// in the GPU's memory, as an instance build input takes them. The records
// of every prototype's instances come first, then those of every light's.
Result<DeviceBuffer> GatherInstances(const Prototypes& prototypes,
                                     const Lights& lights, std::uint32_t total,
                                     cudaStream_t stream) {
  auto input = DeviceBuffer::Allocate(
      base::quantity::BytesOf<OptixInstance>(total),
      backend::AccountOf(contract::metric::MemoryKind::kInstances));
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

Result<std::unique_ptr<ModuleDevice>> ModuleDevice::Create(
    base::identity::CudaOrdinal ordinal) {
  if (auto usable = base::bridge::optix::Initialize()
                        .and_then([&] { return CheckArchitecture(ordinal); })
                        .and_then([&] {
                          return base::bridge::cuda::SetDevice(
                              ordinal, "cannot use device {}", ordinal);
                        });
      !usable.has_value()) {
    return std::unexpected(usable.error());
  }
  // The host thread sleeps while a step renders, and leaves its core to the
  // CPU devices. A GPU whose waits cannot sleep still renders, and its host
  // thread spins while it waits.
  if (auto sleeps = base::bridge::cuda::SleepWhileWaiting(
          "cannot have its host thread sleep while it waits");
      !sleeps.has_value()) {
    Log(base::diagnostic::LogLevel::kWarning, "{}: {}",
        contract::metric::DeviceName(ordinal), sleeps.error());
  }
  auto stream = base::bridge::cuda::Stream::Create("cannot create a stream");
  if (!stream.has_value()) {
    return std::unexpected(stream.error());
  }
  auto context =
      base::bridge::optix::DeviceContext::Create("cannot create a context");
  if (!context.has_value()) {
    return std::unexpected(context.error());
  }
  return std::make_unique<ModuleDevice>(ordinal, *std::move(stream),
                                        *std::move(context));
}

ModuleDevice::ModuleDevice(base::identity::CudaOrdinal ordinal,
                           base::bridge::cuda::Stream stream,
                           base::bridge::optix::DeviceContext context)
    : ordinal_(ordinal),
      name_(contract::metric::DeviceName(ordinal)),
      stream_(std::move(stream)),
      context_(std::move(context)) {
  Log(base::diagnostic::LogLevel::kDebug,
      "{}: created, with its stream and context", name_);
}

ModuleDevice::~ModuleDevice() {
  if (auto current = base::bridge::cuda::SetDevice(ordinal_, "cannot use it")
                         .and_then([&] {
                           return base::bridge::cuda::Synchronize(
                               stream_.get(), "cannot wait for its work");
                         });
      !current.has_value()) {
    Log(base::diagnostic::LogLevel::kWarning, "{}: {}", name_, current.error());
  }
  prototypes_.Clear();
  lights_.Clear();
  cameras_.Clear();
  materials_.Clear();
  textures_.Clear();
  ias_ = {};
  light_shapes_ = {};
  light_colors_ = {};
  prototype_materials_ = {};
  prototype_boxes_ = {};
  base_colors_ = {};
  instance_emitters_ = {};
  emitters_ = {};
  renderer_ = backend::Renderer();
  if (auto destroyed =
          context_.Destroy("cannot destroy its context").and_then([&] {
            return stream_.Destroy("cannot destroy its stream");
          });
      !destroyed.has_value()) {
    Log(base::diagnostic::LogLevel::kWarning, "{}: {}", name_,
        destroyed.error());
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
  return base::bridge::cuda::SetDevice(ordinal_, "cannot use device {}",
                                       ordinal_);
}

Result<void> ModuleDevice::Commit(const contract::prim::ChangeSet& changes) {
  using Clock = std::chrono::steady_clock;
  const Clock::time_point start = Clock::now();
  const base::bridge::cuda::BufferCounts before =
      base::bridge::cuda::CountsOf(ordinal_);
  last_commit_ = {};
  tally_ = {};
  // The guiding field belongs to the frame before. Guide hands over the
  // field of this one.
  field_ = {};
  Result<void> committed = UploadAndBuild(changes);
  CountHeld();
  const base::bridge::cuda::BufferCounts after =
      base::bridge::cuda::CountsOf(ordinal_);
  last_commit_.copied_bytes = after.uploaded_bytes - before.uploaded_bytes;
  last_commit_.structures_refit =
      contract::metric::StructureCount(tally_.refits);
  last_commit_.structures_rebuilt =
      contract::metric::StructureCount(tally_.builds);
  last_commit_.structures_time = tally_.time;
  const std::uint64_t built = tally_.refits + tally_.builds;
  const std::uint64_t gases = CountGases(prototypes_) + CountGases(lights_);
  last_commit_.structures_kept =
      contract::metric::StructureCount(gases > built ? gases - built : 0);
  last_commit_.SetTotalTime(Clock::now() - start);
  return committed;
}

Result<void> ModuleDevice::UploadAndBuild(
    const contract::prim::ChangeSet& changes) {
  Result<void> applied =
      MakeCurrent()
          .and_then([&] { return ApplyPrims(changes); })
          .and_then([&] {
            const auto start = std::chrono::steady_clock::now();
            Result<void> built = BuildIas();
            last_commit_.tlas_time = std::chrono::steady_clock::now() - start;
            return built;
          })
          .and_then([&] { return UploadEmitters(); })
          .and_then([&] { return UploadLightShapes(changes.ids.lights); })
          .and_then([&] { return UploadTables(changes.ids); });
  // The wait stays outside the chain, which an error ends. A queued copy
  // reads its host memory only when the stream reaches it
  // (docs/adr/0013-devices-render-from-their-own-memory.md). The first
  // error is the commit's.
  Result<void> waited = base::bridge::cuda::Synchronize(
      stream_.get(), "cannot wait for the commit's copies");
  if (!applied.has_value()) {
    if (!waited.has_value()) {
      Log(base::diagnostic::LogLevel::kWarning, "{}: {}", name_,
          waited.error());
    }
    return applied;
  }
  return waited;
}

Result<void> ModuleDevice::ApplyPrims(
    const contract::prim::ChangeSet& changes) {
  const auto upload_light = [&](const contract::prim::Light& light) {
    return backend::UploadLight(light, gpu());
  };
  const auto upload_camera = [&](const contract::prim::Camera& camera) {
    return backend::UploadCamera(camera, stream_.get());
  };
  const auto resolve_material =
      [](const contract::prim::MaterialNetwork& material) {
        return Result<base::colorimetry::Color>(
            render::backend::material::BaseColorOf(material));
      };
  return ApplyPrototypes(changes.prototypes, changes.ids.prototypes)
      .and_then([&] {
        return ApplyWhole(changes.lights, changes.ids.lights, lights_,
                          PrimKind::kLight, upload_light);
      })
      .and_then([&] {
        return ApplyWhole(changes.cameras, changes.ids.cameras, cameras_,
                          PrimKind::kCamera, upload_camera);
      })
      .and_then([&] {
        return ApplyWhole(changes.materials, changes.ids.materials, materials_,
                          PrimKind::kMaterial, resolve_material);
      })
      .and_then([&] {
        return memory::ApplyKindIds(changes.textures, changes.ids.textures,
                                    textures_, PrimKind::kTexture);
      });
}

Result<void> ModuleDevice::UploadLightShapes(
    contract::prim::IdCount<contract::prim::LightId> lights) {
  // The shapes are indexed by light id. A light without a shape, or an id
  // that no light holds, keeps zeros. Rays never reach those, since no
  // instance points there.
  const std::vector<render::backend::light::LightShape> shapes =
      memory::ValuesById(
          lights_, lights, render::backend::light::LightShape(),
          [](const backend::GpuLight& held) {
            return held.shape.value_or(render::backend::light::LightShape());
          });
  return base::bridge::cuda::Replace(
             light_shapes_,
             std::span<const render::backend::light::LightShape>(shapes),
             backend::AccountOf(contract::metric::MemoryKind::kLights),
             stream_.get())
      .and_then([&] {
        return base::bridge::cuda::Synchronize(
            stream_.get(), "cannot upload the lights' shapes");
      });
}

Result<void> ModuleDevice::UploadTables(const contract::prim::IdCounts& ids) {
  const std::vector<base::colorimetry::Color> light_colors =
      LightColorsOf(lights_, ids);
  const std::vector<backend::PrototypeMaterials> prototypes =
      PrototypeMaterialsOf(prototypes_, ids);
  const std::vector<base::math::Boxf<base::math::Object>> boxes =
      BoundsOf(prototypes_, ids);
  const std::vector<base::colorimetry::Color> base_colors =
      BaseColorsOf(materials_, ids);
  prototype_count_ = ids.prototypes.Value();
  base_color_count_ = ids.materials.Value();
  using enum contract::metric::MemoryKind;
  // The materials of each prototype are indices of material networks, and
  // the boxes of the prototypes bound their structures.
  return base::bridge::cuda::Replace(
             light_colors_,
             std::span<const base::colorimetry::Color>(light_colors),
             backend::AccountOf(kLights), stream_.get())
      .and_then([&] {
        return base::bridge::cuda::Replace(
            prototype_materials_,
            std::span<const backend::PrototypeMaterials>(prototypes),
            backend::AccountOf(kIndices), stream_.get());
      })
      .and_then([&] {
        return base::bridge::cuda::Replace(
            prototype_boxes_,
            std::span<const base::math::Boxf<base::math::Object>>(boxes),
            backend::AccountOf(kStructures), stream_.get());
      })
      .and_then([&] {
        return base::bridge::cuda::Replace(
            base_colors_,
            std::span<const base::colorimetry::Color>(base_colors),
            backend::AccountOf(kMaterials), stream_.get());
      })
      .and_then([&] {
        return base::bridge::cuda::Synchronize(stream_.get(),
                                               "cannot upload the tables");
      });
}

Result<ReadiedPrograms> ModuleDevice::CompilePrograms() {
  return MakeCurrent().and_then([&] -> Result<ReadiedPrograms> {
    const auto start = std::chrono::steady_clock::now();
    return renderer_.Initialize(context_.get(), stream_.get()).transform([&] {
      const bool cached = context_.last_cache_lookup() ==
                          base::bridge::optix::CacheLookup::kHit;
      return ReadiedPrograms{
          .source = cached ? ProgramSource::kCache : ProgramSource::kCompiled,
          .time = std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now() - start),
      };
    });
  });
}

Result<void> ModuleDevice::PrepareRender(
    const contract::product::FrameParameters& frame) {
  return MakeCurrent().and_then([&] -> Result<void> {
    const std::optional<render::backend::camera::CameraModel> camera =
        memory::FrameCameraModel(cameras_, frame,
                                 [](const backend::GpuCamera& held) {
                                   return backend::ViewOf(held);
                                 });
    if (!camera.has_value()) {
      return std::unexpected(memory::NotHeldMessage(
          PrimKind::kCamera, std::to_underlying(frame.camera)));
    }
    const backend::Scene scene{
        .camera = *camera,
        .top = ias_.handle,
        .light_shapes = light_shapes_.address(),
        .light_colors = light_colors_.address(),
        .prototype_materials = prototype_materials_.address(),
        .prototype_boxes = prototype_boxes_.address(),
        .prototype_count = prototype_count_,
        .base_colors = base_colors_.address(),
        .base_color_count = base_color_count_,
        .instance_emitters = instance_emitters_.address(),
        .emitters = emitters_.table,
        .field = field_.address(),
    };
    return renderer_.Prepare(frame, scene, context_.get(), stream_.get());
  });
}

void ModuleDevice::CountHeld() {
  const base::bridge::cuda::BufferCounts counts =
      base::bridge::cuda::CountsOf(ordinal_);
  last_commit_.held_bytes = counts.held_bytes;
  last_commit_.held_by_kind = backend::HeldByKindOf(counts);
  UMBRA_ASSERT(last_commit_.held_by_kind.total() == last_commit_.held_bytes,
               "every buffer counts under the account of a MemoryKind");
}

Result<void> ModuleDevice::Guide(
    const render::backend::guiding::GuidingField* UMBRA_NULLABLE field) {
  field_ = {};
  Result<void> guided = MakeCurrent().and_then([&] -> Result<void> {
    if (field == nullptr) {
      return {};
    }
    return backend::HeldField::Upload(*field, stream_.get())
        .transform([&](backend::HeldField held) { field_ = std::move(held); });
  });
  CountHeld();
  return guided;
}

Result<LearnedBatch> ModuleDevice::Learn(
    const contract::film::PassBatch& batch,
    std::span<contract::pass::LightSample> samples) {
  return MakeCurrent().and_then(
      [&] { return renderer_.Learn(batch, samples, stream_.get()); });
}

Result<RenderedStep> ModuleDevice::RenderStep(
    contract::product::Zone zone, const contract::film::PassBatch& passes) {
  return MakeCurrent().and_then(
      [&] { return renderer_.RenderStep(zone, passes, stream_.get()); });
}

Result<void> ModuleDevice::ClearFilm() {
  return MakeCurrent().and_then(
      [&] { return renderer_.ClearFilm(stream_.get()); });
}

Result<void> ModuleDevice::CopyFilm(std::span<float> film) {
  return MakeCurrent().and_then(
      [&] { return renderer_.CopyFilm(film, stream_.get()); });
}

Result<void> ModuleDevice::ApplyPrototypes(
    const contract::prim::PrototypeChanges& changes,
    contract::prim::IdCount<contract::prim::PrototypeId> count) {
  const auto update = [&](const contract::prim::UpdatedPrototype& updated) {
    return memory::HeldIn(prototypes_, updated.prototype.id,
                          PrimKind::kPrototype)
        .and_then([&](backend::GpuPrototype* held) {
          return backend::UpdatePrototype(updated, *held, gpu());
        });
  };
  const auto upload = [&](const contract::prim::Prototype& added) {
    return backend::AddPrototype(added, gpu());
  };
  const auto add = [&](const contract::prim::Prototype& added) {
    return memory::HeldIn(prototypes_, added.id, PrimKind::kPrototype)
        .and_then([&](backend::GpuPrototype* held) {
          return UploadInto(*held, added, upload);
        });
  };
  return memory::ApplyKindIds(changes, count, prototypes_, PrimKind::kPrototype)
      .and_then([&] { return ApplyEach(changes.updated, update); })
      .and_then([&] { return ApplyEach(changes.added, add); });
}

Result<void> ModuleDevice::UploadEmitters() {
  // A prototype's record names no emitter.
  std::vector<std::uint32_t> records(CountRecords(prototypes_).first, 0);
  render::backend::light::EmitterArrays joined = JoinEmitters(lights_, records);
  render::backend::light::FinishEmitters(
      joined, render::backend::light::SphereAround(world_box_));
  return backend::UploadEmitters(joined, emitters_, stream_.get())
      .and_then([&] {
        return base::bridge::cuda::Replace(
            instance_emitters_, std::span<const std::uint32_t>(records),
            backend::AccountOf(contract::metric::MemoryKind::kLights),
            stream_.get());
      })
      .and_then([&] {
        return base::bridge::cuda::Synchronize(stream_.get(),
                                               "cannot upload the emitters");
      });
}

Result<void> ModuleDevice::BuildIas() {
  const IasCounts counts = CountIas(prototypes_, lights_);
  const std::uint32_t total = counts.instances + counts.lights;
  last_commit_.tlas_instances = contract::metric::TlasInstanceCount(total);
  world_box_ = {};
  if (total == 0) {
    ias_ = {};
    Log(base::diagnostic::LogLevel::kTrace, "{}: the IAS is empty", name_);
    return {};
  }
  // The build reads the records from the GPU's memory. `input` must live
  // until the build has run. BuildAccel waits for the build.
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
  // The IAS is not tallied with the GASes. The figures time the TLAS
  // apart.
  backend::Gpu untallied = gpu();
  untallied.tally = nullptr;
  return BuildBoxed(untallied, inputs, ias_)
      .transform([&](const base::math::Boxf<base::math::World>& read) {
        world_box_ = read;
        Log(base::diagnostic::LogLevel::kTrace,
            "{}: rebuilt the IAS: {} prototype instances ({} moving), {} light "
            "instances ({} moving)",
            name_, counts.instances, counts.moving, counts.lights,
            counts.moving_lights);
      });
}

}  // namespace umbra::device::gpu
