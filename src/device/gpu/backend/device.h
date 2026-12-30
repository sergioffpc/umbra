// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A device on a GPU: all that the GPU module keeps for one GPU, from the first
// commit to the end of the run. Each function of the module (module.cc) calls
// into it.
//
// What a device needs of its GPU, besides memory:
// - a stream, the queue through which the host gives the GPU its work: copies,
//   builds and launches, which run in the order they were added
//   (include/umbra/base/bridge/cuda/runtime.h);
// - an OptiX context, which stands for the GPU in OptiX's calls.
//
// A device does two things, one after the other, for every frame
// (include/umbra/device/pipeline/device.h):
//
// 1. Commit. The host hands it what changed in the scene. The device copies
//    that into the GPU's memory, and builds the acceleration structures that
//    rays walk (pipeline.h).
// 2. Render. The device renders the steps of zones that its host thread gives
//    it, into a device film in the GPU's memory (render.h, paths.h).
//
// While the GPU renders, it reads only its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). A read from the
// host's memory would have to cross the bus between the two each time. So the
// device keeps its own copy of all that a ray may meet. It keeps each kind of
// prim in a table by id. The ids are small numbers, the same on every device
// (include/umbra/device/memory/id_table.h).

#pragma once

#include <unistd.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <variant>

#include "accel.h"
#include "field.h"
#include "held.h"
#include "light.h"
#include "nvml.h"
#include "prototype.h"
#include "render.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/optix/owners.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/memory/id_table.h"
#include "umbra/render/backend/guiding/guiding_field.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu {

// A device on one GPU. Most of CUDA's calls do not say which GPU they are for.
// They go to the GPU that is current on the calling thread. So every call here
// first makes its GPU current, and each device may be called from a thread of
// its own.
class ModuleDevice {
 public:
  // Makes a device on the GPU of CUDA ordinal `ordinal`. Fails when the GPU
  // is older than sm_120, or when CUDA or OptiX cannot be used on it.
  [[nodiscard]] static backend::Result<std::unique_ptr<ModuleDevice>> Create(
      base::identity::CudaOrdinal ordinal);

  // Takes `stream` and `context`, and destroys them at the end. Create makes
  // them on the GPU of `ordinal`, which must be current.
  ModuleDevice(base::identity::CudaOrdinal ordinal,
               base::bridge::cuda::Stream stream,
               base::bridge::optix::DeviceContext context);
  ModuleDevice(const ModuleDevice&) = delete;
  ModuleDevice& operator=(const ModuleDevice&) = delete;
  ModuleDevice(ModuleDevice&&) = delete;
  ModuleDevice& operator=(ModuleDevice&&) = delete;
  // Waits for the device's work, frees its memory, and destroys its context
  // and stream. The device's GPU is current meanwhile. Logs each failure as
  // a warning.
  ~ModuleDevice();

  // Applies `changes`, and for each kind of prim its removals, then its updates
  // and its additions:
  // 1. Uploads the prototypes, lights and cameras.
  // 2. Builds or refits the GAS of each prototype, as its change flags ask.
  // 3. Builds the GAS of each light with a shape it uploads.
  // 4. Rebuilds the IAS. Every commit rebuilds it.
  // 5. Joins the emitters of every light into one table.
  // 6. Waits for all of this work, failed or not.
  // `changes` only views memory that the render delegate owns, and a queued
  // copy may still read it. After step 6 none does, so `changes` may end once
  // Commit returns. Of each material, the device holds
  // the base color (include/umbra/render/backend/material/base_color.h). Of
  // each texture, it holds the id alone. Fails at the first id that does not
  // apply, with the message a CPU device gives
  // (include/umbra/device/memory/held_prims.h). Fails, too, at the first upload
  // or build that fails. Counts the commit's figures as it goes
  // (include/umbra/contract/metric/commit_figures.h):
  // - the bytes of the CUDA memory it allocated, as the CUDA bridge counts
  //   them for its GPU;
  // - the bytes it uploaded, counted the same way;
  // - its GAS builds and refits.
  [[nodiscard]] backend::Result<void> Commit(
      const contract::prim::ChangeSet& changes);

  // Estimates the bytes a commit of `changes`, a whole change set, would
  // hold, and a render of `products` after it, without a commit. It writes
  // each prim's bytes into `prims`, in the order of
  // device::pipeline::ListPrims, and the bytes of no prim into `unowned`. It
  // allocates and uploads nothing, and leaves the device as it was
  // (estimate.cc). Fails when `prims` has not an entry per prim added, or
  // when OptiX cannot size a structure.
  [[nodiscard]] backend::Result<void> EstimateMemory(
      const contract::prim::ChangeSet& changes,
      std::span<const contract::product::FrameParameters> products,
      std::span<contract::metric::RangeByKind> prims,
      contract::metric::RangeByKind& unowned);

  // The GPU's CUDA ordinal.
  [[nodiscard]] base::identity::CudaOrdinal ordinal() const { return ordinal_; }

  // What reads the GPU's live figures from NVML, for this process.
  [[nodiscard]] const backend::NvmlMeter& meter() const UMBRA_LIFETIMEBOUND {
    return meter_;
  }

  // The figures of the last commit. A commit that failed has the figures
  // of the work it did before it failed, and the bytes the GPU held as it
  // failed: the device drops nothing when it runs out of memory.
  [[nodiscard]] const contract::metric::CommitFigures& last_commit() const
      UMBRA_LIFETIMEBOUND {
    return last_commit_;
  }

  // Makes the device's programs ready before its first render: OptiX
  // compiles them, unless its disk cache holds them (render.h). Gives whether
  // OptiX compiled them, as the context's last lookup in the cache says, and
  // the time it took. Fails when the pipeline cannot be made, or the tables
  // uploaded, or the paths allocated.
  [[nodiscard]] backend::Result<ReadiedPrograms> CompilePrograms();

  // Prepares the render of the product that `frame` describes, from what
  // the device committed. It prepares the camera model of the frame's
  // camera, the device film of the product's vars, at zero, and the table of
  // the product's image tiles. Fails when the frame's camera is not held, or
  // when the device film or the table cannot be laid out or allocated.
  [[nodiscard]] backend::Result<void> PrepareRender(
      const contract::product::FrameParameters& frame);

  // Holds `field`, the guiding field of the frame committed last, or no field
  // when `field` is null. It copies the field's arrays into the GPU's memory
  // (field.h), and the products prepared from then on render guided by it.
  // The next commit drops it. It counts the bytes held again into the last
  // commit's figures, the field's under its own kind. Fails when the field
  // cannot be copied: the device then holds none.
  [[nodiscard]] backend::Result<void> Guide(
      const render::backend::guiding::GuidingField* UMBRA_NULLABLE field);

  // Traces the passes of `batch` of the small image of a learning phase,
  // which the product prepared is, over the whole image, and copies the light
  // samples of its paths into `samples` (backend/learning.h). Gives how many
  // it kept, and what it counted.
  [[nodiscard]] backend::Result<LearnedBatch> Learn(
      const contract::film::PassBatch& batch,
      std::span<contract::pass::LightSample> samples);

  // Renders the passes `passes` of the pixels of `zone` in waves of paths,
  // and waits for them once. The samples go into the device film of the
  // product prepared. Gives the samples dropped as not finite, and the rays
  // traced.
  [[nodiscard]] backend::Result<RenderedStep> RenderStep(
      contract::product::Zone zone, const contract::film::PassBatch& passes);

  // Sets the device film of the product prepared to zero, and waits for it.
  [[nodiscard]] backend::Result<void> ClearFilm();

  // Copies the device film of the product prepared into `film`, in host
  // memory, and waits for the copy.
  [[nodiscard]] backend::Result<void> CopyFilm(std::span<float> film);

 private:
  // The context, stream, name and tally the builds need, borrowed from the
  // device.
  [[nodiscard]] backend::Gpu gpu() UMBRA_LIFETIMEBOUND;

  // Applies the prototypes of a change set, of `count` prototype ids. It
  // applies the removals, then the updates, then the additions. Each update
  // refits or rebuilds its GAS, as include/umbra/device/memory/accel_update.h
  // decides.
  [[nodiscard]] backend::Result<void> ApplyPrototypes(
      const contract::prim::PrototypeChanges& changes,
      contract::prim::IdCount<contract::prim::PrototypeId> count);
  // Applies the prims of `changes`, kind after kind:
  // 1. the prototypes;
  // 2. the lights and cameras, uploaded whole;
  // 3. the materials, held as their base colors;
  // 4. the ids of the textures.
  // Fails at the first id that does not apply, or at the first upload or
  // build that fails.
  [[nodiscard]] backend::Result<void> ApplyPrims(
      const contract::prim::ChangeSet& changes);
  // Rebuilds the IAS from the instance records of every prototype, then of
  // every light with a shape, and keeps the box around them all. Empties the
  // IAS when there are none. Counts the IAS's instances into the last commit's
  // figures, not into the tally of GAS builds. The caller times the build.
  [[nodiscard]] backend::Result<void> BuildIas();
  // Does the work of Commit. It uploads what `changes` gives into the GPU's
  // memory, and builds the acceleration structures from it. It times the
  // IAS's build. Commit counts the rest of the figures around it. Waits for
  // the stream before it returns, whether or not it fails. No queued copy
  // then reads `changes` after it returns.
  [[nodiscard]] backend::Result<void> UploadAndBuild(
      const contract::prim::ChangeSet& changes);
  // Joins the emitters of every light, finishes them with the sphere around
  // the IAS's box, and uploads them. Uploads the emitter of each record of
  // the IAS too. The closest-hit program of the lights' shapes reads it by
  // the record's index.
  [[nodiscard]] backend::Result<void> UploadEmitters();
  // Uploads the shape of each light, by light id, for `lights` ids. The
  // intersection program reads the shapes by instance id.
  [[nodiscard]] backend::Result<void> UploadLightShapes(
      contract::prim::IdCount<contract::prim::LightId> lights);
  // Uploads what the stages read of a hit, by id, for the counts of `ids`.
  // That is each light's color, each prototype's materials and box, and
  // each material's base color.
  [[nodiscard]] backend::Result<void> UploadTables(
      const contract::prim::IdCounts& ids);
  // Counts the bytes that the device's GPU holds now, and by kind, into the
  // last commit's figures.
  void CountHeld();
  // Makes the device's GPU current on the calling thread. Each public call
  // does this first, since the CUDA runtime keeps a current GPU per thread.
  [[nodiscard]] backend::Result<void> MakeCurrent() const;

  // The GPU's CUDA ordinal.
  base::identity::CudaOrdinal ordinal_;
  // The device's name in messages, such as "gpu0".
  std::string name_;
  // The stream that queues every upload, build, launch and copy of the
  // device. They run one after another, in the order they are queued.
  base::bridge::cuda::Stream stream_;
  // The OptiX context that owns the pipeline and acceleration structures.
  base::bridge::optix::DeviceContext context_;
  // What the device holds of each prototype, light and camera, by id.
  memory::IdTable<backend::GpuPrototype, contract::prim::PrototypeId>
      prototypes_;
  memory::IdTable<backend::GpuLight, contract::prim::LightId> lights_;
  memory::IdTable<backend::GpuCamera, contract::prim::CameraId> cameras_;
  // The base color of each material, by id, resolved as it is committed:
  // linear RGB in ACEScg.
  memory::IdTable<base::colorimetry::Color, contract::prim::MaterialId>
      materials_;
  // The ids of the textures, each holding nothing. The path tracer reads no
  // texture. A light's record names its texture by id
  // (src/device/gpu/backend/light.h). The device applies the ids as every
  // device does. A texture id that does not apply thus fails the commit here
  // as it does on a CPU.
  memory::IdTable<std::monostate, contract::prim::TextureId> textures_;
  // The root of the traversable graph, rebuilt at every commit. Its handle
  // is 0 when there is nothing to trace.
  backend::AccelStructure ias_;
  // The box of every instance of the IAS over the whole shutter, as its
  // build gives it. It is empty when the IAS is.
  base::math::Boxf<base::math::World> world_box_;
  // The emitters of every light, joined into one table.
  backend::HeldEmitters emitters_;
  // The emitter of each record of the IAS, a std::uint32_t each.
  base::bridge::cuda::DeviceBuffer instance_emitters_;
  // The shape of each light, by light id: zeros for a light without one.
  base::bridge::cuda::DeviceBuffer light_shapes_;
  // What UploadTables uploads:
  // - a base::colorimetry::Color per light id;
  // - a backend::PrototypeMaterials per prototype id, with their count;
  // - a base::colorimetry::Color per material id, with its count.
  base::bridge::cuda::DeviceBuffer light_colors_;
  base::bridge::cuda::DeviceBuffer prototype_materials_;
  std::uint32_t prototype_count_ = 0;
  base::bridge::cuda::DeviceBuffer base_colors_;
  std::uint32_t base_color_count_ = 0;
  // The guiding field of the frame committed last, or none. Guide hands it
  // over, and each commit drops it.
  backend::HeldField field_;
  // The pipeline, the sampler's cache and the device film it renders with.
  backend::Renderer renderer_;
  // The GAS builds and refits of the commit running.
  backend::BuildTally tally_;
  // See last_commit().
  contract::metric::CommitFigures last_commit_;
  // See meter().
  backend::NvmlMeter meter_{static_cast<unsigned int>(getpid())};
};

}  // namespace umbra::device::gpu

UMBRA_ASSUME_NONNULL_END
