// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A device on a GPU, as the GPU module holds it. The device holds its
// stream, its OptiX context, and the prims committed to it. It holds them
// in its own memory (docs/adr/0013-devices-render-from-their-own-memory.md).
// Each entry point of the module (module.cc) calls into it. A commit uploads
// the change set and builds the acceleration structures. A render traces
// the sample passes of a render product. See include/umbra/device/device.h
// for devices and frames, include/umbra/device/pass_counter.h for sample
// passes, and pipeline.h for how a GPU traces a ray.

#pragma once

#include <unistd.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <variant>

#include "accel.h"
#include "held.h"
#include "light.h"
#include "nvml.h"
#include "prototype.h"
#include "render.h"
#include "support.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/color.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/id_table.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/cuda/owners.h"
#include "umbra/ext/optix/owners.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu {

// A device on one GPU. Every call makes its GPU current on the calling
// thread, so that each device may be called from a thread of its own.
class ModuleDevice {
 public:
  // Makes a device on the GPU of CUDA ordinal `ordinal`. Fails when the GPU
  // is older than sm_120, or when CUDA or OptiX cannot be used on it.
  [[nodiscard]] static backend::Result<std::unique_ptr<ModuleDevice>> Create(
      int ordinal);

  // Takes `stream` and `context`, and destroys them at the end. Create makes
  // them on the GPU of `ordinal`, which must be current.
  ModuleDevice(int ordinal, ext::cuda::Stream stream,
               ext::optix::DeviceContext context);
  ModuleDevice(const ModuleDevice&) = delete;
  ModuleDevice& operator=(const ModuleDevice&) = delete;
  ModuleDevice(ModuleDevice&&) = delete;
  ModuleDevice& operator=(ModuleDevice&&) = delete;
  // Waits for the device's work, frees its memory, and destroys its context
  // and stream. The device's GPU is current meanwhile. Logs each failure as
  // a warning.
  ~ModuleDevice();

  // Applies `changes`: its removals, then its updates and its additions.
  // 1. Uploads the prototypes, lights and cameras.
  // 2. Builds or refits the GAS of each prototype, as its change flags ask.
  // 3. Builds the GAS of each light with a shape it uploads.
  // 4. Rebuilds the IAS. Every commit rebuilds it.
  // 5. Waits for all of this work, failed or not.
  // `changes` is a view of the render delegate's host copies. Step 5 lets
  // `changes` end once Commit returns. Of each material, the device holds
  // the base color (include/umbra/material/base_color.h). Of each texture,
  // it holds the id alone. Fails at the first id that does not apply, with
  // the message a CPU device gives (include/umbra/device/held_prims.h).
  // Fails, too, at the first upload or build that fails. Counts the
  // commit's figures as it goes (include/umbra/device/commit_figures.h):
  // - the bytes of the CUDA memory it allocated, as the CUDA bridge counts
  //   them for its GPU;
  // - the bytes it uploaded, counted the same way;
  // - its GAS builds and refits.
  [[nodiscard]] backend::Result<void> Commit(const device::ChangeSet& changes);

  // The GPU's CUDA ordinal.
  [[nodiscard]] int ordinal() const { return ordinal_; }

  // What reads the GPU's live figures from NVML, for this process.
  [[nodiscard]] const backend::NvmlMeter& meter() const UMBRA_LIFETIMEBOUND {
    return meter_;
  }

  // The figures of the last commit. A commit that failed has the figures
  // of the work it did before it failed.
  [[nodiscard]] const device::CommitFigures& last_commit() const
      UMBRA_LIFETIMEBOUND {
    return last_commit_;
  }

  // Prepares the render of the product that `frame` describes, from what
  // the device committed. It prepares the camera model of the frame's
  // camera, and the device film of the product's vars. Fails when the
  // frame's camera is not held, or when the device film cannot be laid out
  // or allocated.
  [[nodiscard]] backend::Result<void> PrepareRender(
      const device::FrameParameters& frame);

  // Renders the passes of `batch` in one launch, and waits for the launch.
  // The samples go into the device film of the product prepared. That device
  // film already holds `rendered` passes. Gives the samples dropped as not
  // finite.
  [[nodiscard]] backend::Result<std::uint64_t> RenderPasses(
      const device::PassBatch& batch, std::uint32_t rendered);

  // Copies the device film of the product prepared into `film`, in host
  // memory, and waits for the copy.
  [[nodiscard]] backend::Result<void> CopyFilm(std::span<float> film);

 private:
  // The context, stream, name and tally the builds need, borrowed from the
  // device.
  [[nodiscard]] backend::Gpu gpu() UMBRA_LIFETIMEBOUND;

  // Applies the prototypes of a change set, of `count` prototype ids. It
  // applies the removals, then the updates, then the additions. Each update
  // refits or rebuilds its GAS, as include/umbra/device/accel_update.h
  // decides.
  [[nodiscard]] backend::Result<void> ApplyPrototypes(
      const device::PrototypeChanges& changes, std::uint32_t count);
  // Applies the prims of `changes`, kind after kind:
  // 1. the prototypes;
  // 2. the lights and cameras, uploaded whole;
  // 3. the materials, held as their base colors;
  // 4. the ids of the textures.
  // Fails at the first id that does not apply, or at the first upload or
  // build that fails.
  [[nodiscard]] backend::Result<void> ApplyPrims(
      const device::ChangeSet& changes);
  // Rebuilds the IAS from the instance records of every prototype, then of
  // every light with a shape. Empties the IAS when there are none. Counts
  // the IAS's instances into the last commit's figures, not into the tally
  // of GAS builds. The caller times the build.
  [[nodiscard]] backend::Result<void> BuildIas();
  // Does the work of Commit. It uploads what `changes` gives into the GPU's
  // memory, and builds the acceleration structures from it. It times the
  // IAS's build. Commit counts the rest of the figures around it. Waits for
  // the stream before it returns, whether or not it fails. No queued copy
  // then reads `changes` after it returns.
  [[nodiscard]] backend::Result<void> UploadAndBuild(
      const device::ChangeSet& changes);
  // Uploads the shape of each light, by light id, for `lights` ids. The
  // intersection program reads the shapes by instance id.
  [[nodiscard]] backend::Result<void> UploadLightShapes(std::uint32_t lights);
  // Uploads what the closest-hit programs read to color a hit, by id, for
  // the counts of `ids`. That is each light's color, each prototype's
  // materials, and each material's base color.
  [[nodiscard]] backend::Result<void> UploadColors(const device::IdCounts& ids);
  // Makes the device's GPU current on the calling thread. Each call does
  // this first, since the CUDA runtime keeps a current GPU per thread.
  [[nodiscard]] backend::Result<void> MakeCurrent() const;

  // The GPU's CUDA ordinal.
  int ordinal_;
  // The device's name in messages, such as "gpu0".
  std::string name_;
  // The stream that queues every upload, build, launch and copy of the
  // device. They run in the order they are queued.
  ext::cuda::Stream stream_;
  // The OptiX context that owns the pipeline and acceleration structures.
  ext::optix::DeviceContext context_;
  // What the device holds of each prototype, light and camera, by id.
  device::IdTable<backend::GpuPrototype, device::PrototypeId> prototypes_;
  device::IdTable<backend::GpuLight, device::LightId> lights_;
  device::IdTable<backend::GpuCamera, device::CameraId> cameras_;
  // The base color of each material, by id, resolved as it is committed:
  // linear RGB in ACEScg.
  device::IdTable<device::Color, device::MaterialId> materials_;
  // The ids of the textures, each holding nothing. The placeholder
  // integrator reads no texture. A light's record names its texture by id
  // (src/device/gpu/backend/light.h). The device applies the ids as every
  // device does. A texture id that does not apply thus fails the commit here
  // as it does on a CPU.
  device::IdTable<std::monostate, device::TextureId> textures_;
  // The root of the traversable graph, rebuilt at every commit. Its handle
  // is 0 when there is nothing to trace.
  backend::AccelStructure ias_;
  // The shape of each light, by light id: zeros for a light without one.
  ext::cuda::DeviceBuffer light_shapes_;
  // What UploadColors uploads:
  // - a device::Color per light id;
  // - a backend::PrototypeMaterials per prototype id, with its count;
  // - a device::Color per material id, with its count.
  ext::cuda::DeviceBuffer light_colors_;
  ext::cuda::DeviceBuffer prototype_materials_;
  std::uint32_t prototype_count_ = 0;
  ext::cuda::DeviceBuffer base_colors_;
  std::uint32_t base_color_count_ = 0;
  // The pipeline, the sampler's cache and the device film it renders with.
  backend::Renderer renderer_;
  // The GAS builds and refits of the commit running.
  backend::BuildTally tally_;
  // See last_commit().
  device::CommitFigures last_commit_;
  // See meter().
  backend::NvmlMeter meter_{static_cast<unsigned int>(getpid())};
};

}  // namespace umbra::device::gpu

UMBRA_ASSUME_NONNULL_END
