// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The interface between umbra and its GPU module, libumbra-gpu.so, which umbra
// loads at run time with dlopen (see module.h). The module exports one C
// symbol, kModuleEntryPoint, a function that returns its ModuleApi. Both sides
// come from the same build, so the table may use C++ types; abi_version only
// guards against a module left over from another build, whose types may be
// laid out otherwise: it is a hash of this header and of every header of
// umbra's it includes, directly or not, which the build computes
// (cmake/UmbraModuleAbi.cmake), so a change to any of them changes it.
//
// Every call is synchronous and reads what it is given only during the call, so
// the change set and the frame parameters cross as the views of plain data that
// include/umbra/device/change_set.h and include/umbra/device/frame_parameters.h
// describe. What the module hands back, a status or a commit's figures
// (include/umbra/device/commit_figures.h), is plain data of a fixed size, which
// the loader's memory holds: nothing is allocated across the boundary. The GPU
// renders a batch of sample passes in one launch over the whole data window;
// see include/umbra/device/pass_counter.h for sample passes and
// src/device/gpu/backend/pipeline.h for how it traces rays with OptiX.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/gpu/module_abi_version.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu {

// The version of the ABI: the first 32 bits of a SHA-256 hash of the
// headers that define it, this one and those it includes, computed by the
// build. It changes whenever one of them does, a type of the change set,
// of the frame parameters or of the commit's figures among them, and is
// the same for the loader and the module of one build.
inline constexpr std::uint32_t kModuleAbiVersion = UMBRA_MODULE_ABI_VERSION;

// The name of the exported entry point, of type ModuleEntryPoint.
inline constexpr const char* kModuleEntryPoint = "umbra_gpu_module";

// Whether a module call succeeded.
enum class ModuleOutcome : std::uint8_t {
  // It did what it says.
  kOk,
  // It did not; ModuleStatus::message says why.
  kFailed,
  // It did not, as the GPU, or the host for OptiX, ran out of memory;
  // ModuleStatus::message says where. Only commit gives it. The loader turns it
  // into kResourceExhausted, which has a commit's device sit out the rest of
  // the run (include/umbra/device/device.h).
  kOutOfMemory,
};

// The outcome of a module call and, when it failed, its error message
// (NUL-terminated, truncated to fit).
struct ModuleStatus {
  // Whether the call succeeded.
  ModuleOutcome outcome = ModuleOutcome::kOk;
  // Why it failed, NUL-terminated; empty on success. A fixed array, so a
  // status crosses the module boundary with no allocation on either side.
  std::array<char, 256> message{};
};

// A failed status with `message`, truncated to fit: at most 255 characters,
// the last byte left for the NUL, and `outcome`, one of the failures.
inline ModuleStatus FailedStatus(
    std::string_view message, ModuleOutcome outcome = ModuleOutcome::kFailed) {
  ModuleStatus status{.outcome = outcome};
  std::ranges::copy(message.substr(0, status.message.size() - 1),
                    status.message.begin());
  return status;
}

// umbra's diagnostics, as the loader hands them to the module: the module
// keeps no logging state of its own and logs through this function, as the
// gpu component, from the source line `origin` names.
using ModuleLogFunction = void (*)(core::LogLevel level,
                                   std::string_view message,
                                   core::LogOrigin origin);

// Whether the module can run on a GPU, or why not.
enum class GpuUsability : std::uint8_t {
  // None of the reasons below applies: the module can run on it.
  kUsable,
  // Its architecture is older than the oldest the module is built for.
  kTooOld,
  // The driver's OptiX runtime cannot be used; GpuInventory says why.
  kNoOptix,
  // The CUDA runtime cannot describe it.
  kUnreadable,
};

// One GPU, as the CUDA runtime describes it.
struct GpuDescription {
  // The CUDA ordinal.
  std::int32_t ordinal = 0;
  // Whether the module can run on it, or why not.
  GpuUsability usability = GpuUsability::kUsable;
  // Its compute capability, sm_<major><minor>.
  std::int32_t sm_major = 0;
  std::int32_t sm_minor = 0;
  // Its total memory, in bytes.
  std::uint64_t memory_bytes = 0;
  // The product name, NUL-terminated, truncated to fit.
  std::array<char, 256> name{};
  // The PCI address, "0000:01:00.0", NUL-terminated, from which the loader
  // reads the GPU's NUMA node.
  std::array<char, 32> pci_bus_id{};
};

// The most GPUs a module describes, so that GpuInventory has a fixed size;
// a GPU past it is not described.
inline constexpr std::size_t kMaxGpus = 64;

// Every GPU the CUDA runtime sees, in CUDA order, and what they run on.
struct GpuInventory {
  // How many of `gpus` are described, from 0 to kMaxGpus.
  std::int32_t count = 0;
  // The first `count` are the GPUs; DescribedGpus gives them.
  std::array<GpuDescription, kMaxGpus> gpus{};
  // cudaDriverGetVersion: 13040 for CUDA 13.4.
  std::int32_t cuda_driver_version = 0;
  // OPTIX_VERSION of the module: 90100 for OptiX 9.1.0.
  std::int32_t optix_version = 0;
  // Why OptiX cannot be used, for GPUs that are kNoOptix; NUL-terminated.
  std::array<char, 256> optix_error{};
};

// The text of a NUL-terminated array of the ABI, up to its first NUL, or the
// whole array when it has none.
template <std::size_t N>
constexpr std::string_view TextOf(const std::array<char, N>& text) {
  return {text.begin(), std::ranges::find(text, '\0')};
}

// The GPUs `inventory` describes: its first `count`, with a count below 0
// read as 0 and one above kMaxGpus as kMaxGpus, so a bad module cannot read
// past the array.
inline std::span<const GpuDescription> DescribedGpus(
    const GpuInventory& inventory) {
  return std::span(inventory.gpus)
      .first(std::min(static_cast<std::size_t>(std::max(inventory.count, 0)),
                      kMaxGpus));
}

// The passes a GPU renders in one launch, which it takes from the
// product's counter as one batch: enough for a launch over every pixel of
// the data window to run for a few tens of milliseconds, so that the
// launch's own cost is small beside it, yet the batch leaves the other
// devices the rest of the passes
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
// Tuned by measuring.
inline constexpr std::uint32_t kPassesPerLaunch = 16;

// A device the module created on a GPU, which only the module reads.
class ModuleDevice;

// Creates a device on the GPU of a CUDA ordinal: null, with a failed
// *status, when it cannot.
using CreateDeviceFunction = ModuleDevice* UMBRA_NULLABLE (*)(
    std::int32_t ordinal, ModuleStatus* status);

// The functions of the module.
struct ModuleApi {
  // kModuleAbiVersion of the build that produced the module, which the
  // loader checks before it calls anything else.
  std::uint32_t abi_version;

  // Hands the module umbra's log function and the gpu component's threshold,
  // so that it formats only the messages that will be shown. The loader
  // calls it once, before any other function.
  void (*set_log)(ModuleLogFunction log, core::LogLevel threshold);

  // Describes every GPU the CUDA runtime sees in *inventory, usable or not:
  // a GPU is usable when it is sm_120 or newer and the module can use the
  // driver's OptiX runtime.
  // Fails when the CUDA runtime cannot be initialized.
  ModuleStatus (*describe_devices)(GpuInventory* inventory);

  // Creates a device on the usable GPU of CUDA ordinal `ordinal`, with its
  // own stream and OptiX context. Fails, setting *status and returning null,
  // when the GPU cannot be used.
  CreateDeviceFunction create_device;

  // Destroys a device made by create_device, freeing its memory on the GPU,
  // before the module is unloaded.
  void (*destroy_device)(ModuleDevice* device);

  // Commits `changes` to `gpu`: uploads what they give into its memory,
  // builds or updates its acceleration structures from it, and waits for
  // both, so that the change set is read only during the call. Fails with
  // the cause when it cannot; the device must then not render.
  ModuleStatus (*commit)(ModuleDevice* gpu, const device::ChangeSet* changes);

  // Prepares `gpu` to render the render product `frame` describes, from
  // what it committed: its camera model, and a film in its memory for the
  // product's vars, which it keeps across products while it is large
  // enough. Uploads its sampler's cache at its first render. It reads
  // `frame` only during the call. Fails with the cause when it cannot.
  ModuleStatus (*prepare_render)(ModuleDevice* gpu,
                                 const device::FrameParameters* frame);

  // Renders the passes of `batch` in one launch over every pixel of the
  // data window into the film of the product prepared, taking each pixel's
  // mean of them into its running mean of the `rendered` passes the film
  // holds, and waits for the launch.
  ModuleStatus (*render_passes)(ModuleDevice* gpu, device::PassBatch batch,
                                std::uint32_t rendered);

  // Copies the film of the product prepared into `film`, in host memory,
  // at least as many floats as the film's layout, plane after plane, and
  // waits for the copy.
  ModuleStatus (*copy_film)(ModuleDevice* gpu, std::span<float> film);

  // Writes into *figures what the last commit of `gpu` did, as it counted
  // it while it committed: zeros before its first commit, and as far as it
  // went after one that failed. It reads only what the device counted.
  void (*commit_figures)(const ModuleDevice* gpu,
                         device::CommitFigures* figures);
};

// The type of the module's entry point: its table, which lives as long as
// the module is loaded, or null when it has none.
using ModuleEntryPoint = const ModuleApi* UMBRA_NULLABLE (*)();

}  // namespace umbra::device::gpu

// The entry point, named kModuleEntryPoint, that the module defines and the
// loader looks up by name, never by this declaration: its table.
extern "C" const umbra::device::gpu::ModuleApi*
umbra_gpu_module();  // NOLINT(readability-identifier-naming): C symbol.

UMBRA_ASSUME_NONNULL_END
