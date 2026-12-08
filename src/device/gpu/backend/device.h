// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A device on a GPU, as the GPU module holds it: its stream, its OptiX
// context, and what it holds of the prims committed to it, in its own
// memory (docs/adr/0013-devices-render-from-their-own-memory.md). It is
// what each entry point of the module (module.cc) calls into: a commit
// uploads the change set and builds the acceleration structures, and a
// render traces the sample passes of a render product. See
// include/umbra/device/device.h for devices and frames,
// include/umbra/device/pass_counter.h for sample passes, and pipeline.h for
// how a GPU traces a ray.

#ifndef UMBRA_DEVICE_GPU_BACKEND_DEVICE_H_
#define UMBRA_DEVICE_GPU_BACKEND_DEVICE_H_

#include <Imath/ImathVec.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <variant>

#include "accel.h"
#include "held.h"
#include "light.h"
#include "prototype.h"
#include "render.h"
#include "support.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/film.h"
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
  // A device on the GPU of CUDA ordinal `ordinal`. Fails when the GPU is
  // older than sm_120 or CUDA or OptiX cannot be used on it.
  [[nodiscard]] static backend::Result<std::unique_ptr<ModuleDevice>> Create(
      int ordinal);

  // Takes `stream` and `context`, which it destroys; Create makes them on
  // the GPU of `ordinal`, which must be current.
  ModuleDevice(int ordinal, ext::cuda::Stream stream,
               ext::optix::DeviceContext context);
  ModuleDevice(const ModuleDevice&) = delete;
  ModuleDevice& operator=(const ModuleDevice&) = delete;
  ModuleDevice(ModuleDevice&&) = delete;
  ModuleDevice& operator=(ModuleDevice&&) = delete;
  // Waits for the device's work, frees its memory and destroys its context
  // and stream, its GPU current; logs what fails, as a warning.
  ~ModuleDevice();

  // Applies `changes`: its removals, then its updates and its additions.
  // Uploads prototypes, lights and cameras, builds or refits the GAS of each
  // prototype as its change flags ask, builds the GAS of each light with a
  // shape it uploads, rebuilds the IAS at every commit, and waits for all of
  // it, failed or not, so that `changes`, a view of the render delegate's
  // host copies, may end when it returns. Of each material it holds the base
  // color (include/umbra/device/base_color.h), and of each texture its id
  // alone. Fails at the first id that does not apply, with the message a CPU
  // device gives it (include/umbra/device/held_prims.h), or the first
  // upload or build that fails. Counts the commit's figures as it goes
  // (include/umbra/device/commit_figures.h): the bytes the CUDA memory it
  // allocated holds and those it uploaded, as the CUDA bridge counts them
  // for its GPU, and its builds and refits.
  [[nodiscard]] backend::Result<void> Commit(const device::ChangeSet& changes);

  // The figures of its last commit, as far as it went when it failed.
  [[nodiscard]] const device::CommitFigures& last_commit() const
      UMBRA_LIFETIMEBOUND {
    return last_commit_;
  }

  // Prepares the render of the product `frame` describes, from what it
  // committed: the camera model of its camera, and the film of its vars.
  // Fails when the frame's camera is not held, or the film cannot be laid
  // out or allocated.
  [[nodiscard]] backend::Result<void> PrepareRender(
      const device::FrameParameters& frame);

  // Renders the passes of `batch` in one launch into the film of the
  // product prepared, over the `rendered` passes it holds, and waits for
  // the launch.
  [[nodiscard]] backend::Result<void> RenderPasses(
      const device::PassBatch& batch, std::uint64_t rendered);

  // Copies the film of the product prepared into `film`, in host memory,
  // and waits for the copy.
  [[nodiscard]] backend::Result<void> CopyFilm(std::span<float> film);

 private:
  // The context, stream, name and tally the builds need, borrowed from the
  // device.
  [[nodiscard]] backend::Gpu gpu() UMBRA_LIFETIMEBOUND;

  // Applies the prototypes of a change set, of `count` prototype ids:
  // removals, then updates (each refitting or rebuilding its GAS as
  // include/umbra/device/accel_update.h decides), then additions.
  [[nodiscard]] backend::Result<void> ApplyPrototypes(
      const device::PrototypeChanges& changes, std::uint32_t count);
  // Applies the prims of `changes`, kind after kind: the prototypes, then
  // the lights and cameras, uploaded whole, the materials, held as their
  // base colors, and the ids of the textures. Fails at the first id that
  // does not apply or the first upload or build that fails.
  [[nodiscard]] backend::Result<void> ApplyPrims(
      const device::ChangeSet& changes);
  // Rebuilds the IAS from the instance records of every prototype, then of
  // every light with a shape; empties it when there are none. Counts its
  // instances into the last commit's figures, and not into the tally of
  // GAS builds; its caller times it.
  [[nodiscard]] backend::Result<void> BuildIas();
  // Uploads what `changes` gives into the GPU's memory and builds its
  // acceleration structures from it, timing the IAS's build: the work of
  // Commit, which counts the rest of the figures around it. Waits for the
  // stream before it returns, whether or not it fails, so that no queued
  // copy reads `changes` after it.
  [[nodiscard]] backend::Result<void> UploadAndBuild(
      const device::ChangeSet& changes);
  // Uploads the shape of each light, by light id, for `lights` ids, which
  // the intersection program reads by instance id.
  [[nodiscard]] backend::Result<void> UploadLightShapes(std::uint32_t lights);
  // Uploads what the closest-hit programs read to color a hit, by id, for
  // the counts of `ids`: each light's color, each prototype's materials and
  // each material's base color.
  [[nodiscard]] backend::Result<void> UploadColors(const device::IdCounts& ids);
  // Makes the device's GPU current on the calling thread, which each call
  // does first: the CUDA runtime's current GPU is per thread.
  [[nodiscard]] backend::Result<void> MakeCurrent() const;

  // The GPU's CUDA ordinal.
  int ordinal_;
  // "gpu0", for the messages.
  std::string name_;
  // The stream every upload, build, launch and copy of the device is queued
  // on, so they run in the order they are queued.
  ext::cuda::Stream stream_;
  // The OptiX context its pipeline and acceleration structures belong to.
  ext::optix::DeviceContext context_;
  // What it holds of each prototype, light and camera, by id.
  device::IdTable<backend::GpuPrototype, device::PrototypeId> prototypes_;
  device::IdTable<backend::GpuLight, device::LightId> lights_;
  device::IdTable<backend::GpuCamera, device::CameraId> cameras_;
  // The base color of each material, by id, resolved as it is committed:
  // linear RGB in ACEScg.
  device::IdTable<std::array<float, 3>, device::MaterialId> materials_;
  // The ids of the textures, each holding nothing: the placeholder
  // integrator reads no texture, and a light's record names its texture by
  // id (src/device/gpu/backend/light.h). They are applied as every device
  // applies them, so that a texture id that does not apply fails the commit
  // here as it fails it on a CPU.
  device::IdTable<std::monostate, device::TextureId> textures_;
  // The root of the traversable graph, rebuilt at every commit; its handle
  // is 0 when there is nothing to trace.
  backend::AccelStructure ias_;
  // The shape of each light, by light id: zeros for a light without one.
  ext::cuda::DeviceBuffer light_shapes_;
  // What UploadColors uploads: an Imath::V3f per light id, a
  // backend::PrototypeMaterials per prototype id and an Imath::V3f per
  // material id, with the counts of the last two.
  ext::cuda::DeviceBuffer light_colors_;
  ext::cuda::DeviceBuffer prototype_materials_;
  std::uint32_t prototype_count_ = 0;
  ext::cuda::DeviceBuffer base_colors_;
  std::uint32_t base_color_count_ = 0;
  // The pipeline, sampler's cache and film it renders with.
  backend::Renderer renderer_;
  // The GAS builds and refits of the commit running.
  backend::BuildTally tally_;
  // See last_commit().
  device::CommitFigures last_commit_;
};

}  // namespace umbra::device::gpu

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_GPU_BACKEND_DEVICE_H_
