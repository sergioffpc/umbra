// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The interface between umbra and its GPU module, libumbra-gpu.so, which umbra
// loads as it runs (module.h). This file owns what the module's ABI is, and its
// version.
//
// The table. The module exports one C symbol, kModuleEntryPoint. It is a
// function that returns the module's ModuleApi, a table of pointers to the
// functions of the module. umbra calls a GPU only through this table.
//
// The problem. When a program is built whole, the compiler and the linker see
// that its parts agree. Here they see only one side at a time. The two sides
// have to agree on every byte that crosses: where each member of a struct lies,
// and which function has which place in the table. That is the ABI, the
// application binary interface. Say this build puts the major number of a
// compute capability at byte 0 and the minor at byte 4, and another build adds
// a member before them. A loader of one build would then read the wrong numbers
// from the module of the other, and nothing would say so.
//
// The solution. The loader takes only a module of its own build. Both sides
// hold a version of the ABI, and the loader compares them before it calls
// anything else. Nobody has to remember to raise the version. It is a hash of
// this header and of every umbra header that it includes, directly or not. The
// build computes it (cmake/UmbraModuleAbi.cmake), so a change to any of them
// changes the version. Since both sides are of one build, the table may use C++
// types.
//
// What crosses. Every call returns only once its work is done, and the module
// reads what it is given only during the call. The change set, the frame
// parameters and the guiding field cross as views of plain data, which
// include/umbra/contract/prim/change_set.h,
// include/umbra/contract/product/frame_parameters.h and
// include/umbra/render/backend/guiding/guiding_field.h describe. The module
// hands back plain data of a fixed size: a status, or a commit's figures
// (include/umbra/contract/metric/commit_figures.h). It writes them, and the
// light samples of a learning phase, into memory that the loader owns. So
// neither side ever frees memory that the other allocated.
//
// What the calls do to the GPU is in src/device/gpu/backend/paths.h, which
// follows a sample through it, and in src/device/gpu/backend/pipeline.h.
// include/umbra/contract/pass/image_tile_counter.h defines sample passes.

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string_view>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/device/gpu/module_abi_version.h"
#include "umbra/render/backend/guiding/guiding_field.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu {

// A version of the ABI: the first 32 bits of a SHA-256 hash, which the build
// computes. The hash covers the headers that define the ABI: this one and
// those it includes. The version changes whenever one of them changes, such
// as a type of the change set, of the frame parameters or of the commit's
// figures. Two versions are equal or not, and neither is the later one. It is
// written as its number.
enum class ModuleAbiVersion : std::uint32_t {};

// The version of the ABI of this build. The loader and the module of one
// build share it.
inline constexpr ModuleAbiVersion kModuleAbiVersion{UMBRA_MODULE_ABI_VERSION};

// A version of the CUDA driver's API, as cudaDriverGetVersion encodes it:
// 1000 × major + 10 × minor, 13040 for CUDA 13.4. It is written "13.4".
enum class CudaVersion : std::int32_t {};

// A version of OptiX, as OPTIX_VERSION encodes it: 10000 × major + 100 ×
// minor + micro, 90100 for OptiX 9.1.0. It is written "9.1.0".
enum class OptixVersion : std::int32_t {};

// A GPU's compute capability: the generation of its architecture and the
// revision within it, 12 and 0 for sm_120. A later architecture orders after
// an earlier one. It is written "sm_120".
struct ComputeCapability {
  // The generation.
  std::int32_t major = 0;
  // The revision within the generation.
  std::int32_t minor = 0;

  friend constexpr auto operator<=>(const ComputeCapability&,
                                    const ComputeCapability&) = default;
};

// The name of the exported entry point, of type ModuleEntryPoint.
inline constexpr const char* kModuleEntryPoint = "umbra_gpu_module";

// Whether a module call succeeded.
enum class ModuleOutcome : std::uint8_t {
  // It did what it says.
  kOk,
  // It did not; ModuleStatus::message says why.
  kFailed,
  // It did not, because the GPU ran out of memory, or the host did for
  // OptiX. ModuleStatus::message says where. Only commit gives it. The loader
  // turns it into kResourceExhausted. A device whose commit gives that sits
  // out the rest of the run (include/umbra/device/pipeline/device.h).
  kOutOfMemory,
};

// The outcome of a module call and, when it failed, its error message
// (NUL-terminated, truncated to fit).
struct ModuleStatus {
  // Whether the call succeeded.
  ModuleOutcome outcome = ModuleOutcome::kOk;
  // Why it failed, NUL-terminated, and empty on success. The array has a
  // fixed size, so a status crosses the module boundary with no allocation
  // on either side.
  std::array<char, 256> message{};
};

// A failed status with `message` and `outcome`, one of the failures. The
// message is truncated to at most 255 characters. The last byte holds the
// NUL.
inline ModuleStatus FailedStatus(
    std::string_view message, ModuleOutcome outcome = ModuleOutcome::kFailed) {
  ModuleStatus status{.outcome = outcome};
  std::ranges::copy(message.substr(0, status.message.size() - 1),
                    status.message.begin());
  return status;
}

// The function of umbra's log, as the loader hands it to the module. The module
// writes no log itself. Each message goes through this function, and shows as
// one of the gpu component, from the source line that `origin` names.
using ModuleLogFunction = void (*)(base::diagnostic::LogLevel level,
                                   std::string_view message,
                                   base::diagnostic::LogOrigin origin);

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
  base::identity::CudaOrdinal ordinal{};
  // Whether the module can run on it, or why not.
  GpuUsability usability = GpuUsability::kUsable;
  // Its compute capability.
  ComputeCapability capability{};
  // Its total memory.
  base::quantity::Bytes memory_bytes{0};
  // The product name, NUL-terminated, truncated to fit.
  std::array<char, 256> name{};
  // The PCI address, "0000:01:00.0", NUL-terminated, from which the loader
  // reads the GPU's NUMA node.
  std::array<char, 32> pci_bus_id{};
};

// The most GPUs a module describes, so that GpuInventory has a fixed size.
// A GPU past it is not described.
inline constexpr std::size_t kMaxGpus = 64;

// Is the tag of the GPUs an inventory describes, in CUDA order.
struct DescribedGpu {
  using Rep = std::uint32_t;
};

// Every GPU the CUDA runtime sees, in CUDA order, and what they run on.
struct GpuInventory {
  // How many of `gpus` are described, from 0 to kMaxGpus.
  base::quantity::Count<DescribedGpu> count;
  // The first `count` entries are the GPUs. DescribedGpus gives them.
  std::array<GpuDescription, kMaxGpus> gpus{};
  // The version of the CUDA driver's API, or 0 when the driver does not say.
  CudaVersion cuda_driver_version{};
  // The OptiX version the module is built against.
  OptixVersion optix_version{};
  // Why OptiX cannot be used, for the GPUs that are kNoOptix.
  // NUL-terminated.
  std::array<char, 256> optix_error{};
};

// The text of a NUL-terminated array of the ABI, up to its first NUL, or the
// whole array when it has none.
template <std::size_t N>
constexpr std::string_view TextOf(const std::array<char, N>& text) {
  return {text.begin(), std::ranges::find(text, '\0')};
}

// The GPUs that `inventory` describes: its first `count`. A count above
// kMaxGpus reads as kMaxGpus. A bad module thus cannot make the loader read
// past the array.
inline std::span<const GpuDescription> DescribedGpus(
    const GpuInventory& inventory) {
  return std::span(inventory.gpus)
      .first(std::min(static_cast<std::size_t>(inventory.count.Value()),
                      kMaxGpus));
}

// Whether the module read a figure of ModuleLiveFigures.
enum class FigureRead : std::uint8_t { kUnread, kRead };

// A share of a GPU's time, and whether the module read it.
struct ModuleShare {
  // Whether the share was read.
  FigureRead state = FigureRead::kUnread;
  // The share.
  base::quantity::Fraction share{0.0F};
};

// A GPU's live figures, as the module reads them from NVML
// (include/umbra/base/machine/live_devices.h). NVML may be missing, or not know
// a figure: each says whether it was read.
struct ModuleLiveFigures {
  // Whether the memory figures were read.
  FigureRead memory_state = FigureRead::kUnread;
  // The VRAM in use and the VRAM there is.
  base::quantity::Bytes memory_used{0};
  base::quantity::Bytes memory_total{0};
  // Whether the slowdown was read.
  FigureRead slowdown_state = FigureRead::kUnread;
  // Why the GPU's clocks are slowed down, or kNone.
  base::machine::Slowdown slowdown = base::machine::Slowdown::kNone;
  // The shares of the time a kernel ran, the GPU ran throttled, and other
  // processes took (base::machine::LiveFigures).
  ModuleShare busy;
  ModuleShare throttled;
  ModuleShare others;
};

// What a GPU counted as it rendered a step of a zone.
struct RenderedStep {
  // The samples the step dropped as not finite
  // (include/umbra/render/backend/integrator/pixel_sums.h).
  base::quantity::SampleTotal dropped;
  // The rays the step traced, by kind.
  contract::pass::RayCounts rays;
};

// What a GPU counted as it traced a batch of a learning phase
// (include/umbra/contract/pass/learning.h).
struct LearnedBatch {
  // What it counted as a step of the batch's passes would.
  RenderedStep rendered;
  // The light samples it kept.
  contract::pass::LightSampleCount kept;
};

// Where the programs of a GPU came from, once compile_programs made them
// ready.
enum class ProgramSource : std::uint8_t {
  // OptiX's disk cache held them, compiled by an earlier run for the same GPU
  // and driver.
  kCache,
  // OptiX compiled them.
  kCompiled,
};

// What a GPU did to make its programs ready.
struct ReadiedPrograms {
  // Whether OptiX compiled them.
  ProgramSource source = ProgramSource::kCache;
  // The time it took, from the cache or compiled.
  std::chrono::nanoseconds time{};
};

// A device the module created on a GPU, which only the module reads.
class ModuleDevice;

// Creates a device on the GPU of a CUDA ordinal. When it cannot, it returns
// null and sets a failed *status.
using CreateDeviceFunction = ModuleDevice* UMBRA_NULLABLE (*)(
    base::identity::CudaOrdinal ordinal, ModuleStatus* status);

// The functions of the module.
struct ModuleApi {
  // kModuleAbiVersion of the build that produced the module. The loader
  // checks it before it calls anything else.
  ModuleAbiVersion abi_version;

  // Hands the module umbra's log function and the gpu component's threshold.
  // With the threshold, the module formats only the messages that are shown.
  // The loader calls it once, before any other function.
  void (*set_log)(ModuleLogFunction log, base::diagnostic::LogLevel threshold);

  // Describes in *inventory every GPU the CUDA runtime sees, usable or not.
  // A GPU is usable when it is sm_120 or newer and the module can use the
  // driver's OptiX runtime. Fails when the CUDA runtime cannot be
  // initialized.
  ModuleStatus (*describe_devices)(GpuInventory* inventory);

  // Creates a device on the usable GPU of CUDA ordinal `ordinal`. The device
  // has its own stream and OptiX context. When the GPU cannot be used, it
  // sets *status and returns null.
  CreateDeviceFunction create_device;

  // Destroys a device that create_device made, and frees its memory on the
  // GPU. The loader calls it before the module is unloaded.
  void (*destroy_device)(ModuleDevice* device);

  // Makes the programs of `gpu` ready before its first render: OptiX
  // compiles them, unless its disk cache holds them. It also uploads the
  // tables that they read, and allocates the paths. prepare_render then does
  // none of it again. It writes into *readied whether OptiX compiled the
  // programs, and the time it took. Fails with the cause when it cannot.
  ModuleStatus (*compile_programs)(ModuleDevice* gpu, ReadiedPrograms* readied);

  // Commits `changes` to `gpu`. It uploads what the changes give into the
  // GPU's memory, and builds or updates the acceleration structures from
  // them. It waits for both, so it reads the change set only during the
  // call. Fails with the cause when it cannot. The device must then not
  // render.
  ModuleStatus (*commit)(ModuleDevice* gpu,
                         const contract::prim::ChangeSet* changes);

  // Prepares `gpu` to render the render product that `frame` describes,
  // from what it committed. It sets the camera model. It makes a device film
  // in the GPU's memory for the product's vars, with every float at 0. It
  // numbers the image tiles of the data window in the frame's image tile
  // order, and uploads where each lies. The device keeps the device film and
  // the image tiles' table across products while they are large enough. At
  // the first render, it does what compile_programs does, unless
  // compile_programs did it. It reads `frame` only during the call. Fails
  // with the cause when it cannot.
  ModuleStatus (*prepare_render)(
      ModuleDevice* gpu, const contract::product::FrameParameters* frame);

  // Renders the passes `passes` of every pixel of the image tiles of `zone`,
  // in waves of paths, into the device film of the prepared product. Each
  // pixel's samples join the mean that the pixel's count in the film says it
  // holds. The call waits for the step. It writes into *counted the samples
  // the step dropped as not finite, and the rays it traced.
  ModuleStatus (*render_step)(ModuleDevice* gpu, contract::product::Zone zone,
                              contract::film::PassBatch passes,
                              RenderedStep* counted);

  // Sets every float of the device film of the prepared product to 0, so
  // that no pixel holds a sample. The call waits for it.
  ModuleStatus (*clear_film)(ModuleDevice* gpu);

  // Holds `field`, the guiding field of the frame that `gpu` committed last,
  // or no field when `field` is null. It copies the field's arrays into the
  // GPU's memory, and waits for the copies, so it reads `field` only during
  // the call. Every product prepared after it, until the next commit, renders
  // guided by the field (include/umbra/device/pipeline/device.h). The next
  // commit drops it. It counts the field's bytes under their own kind, in the
  // figures of the last commit. Fails with the cause when it cannot copy the
  // field: the device then holds none.
  ModuleStatus (*guide)(
      ModuleDevice* gpu,
      const render::backend::guiding::GuidingField* UMBRA_NULLABLE field);

  // Traces the passes of `batch` of the prepared product, the small image of
  // a learning phase, over every pixel of its data window, guided by the field
  // that `gpu` holds, if any. It sets the device film to zero first, so the
  // film then holds the mean of the batch's passes alone. It keeps a light
  // sample of each of the first contract::pass::kMostSampledBounces bounces of
  // each path, and copies them into `samples`, which has room for that many of
  // every sample of the batch. The call waits for the batch and the copy. It
  // writes into *learned how many samples it kept, and what render_step would
  // count.
  ModuleStatus (*learn)(ModuleDevice* gpu, contract::film::PassBatch batch,
                        std::span<contract::pass::LightSample> samples,
                        LearnedBatch* learned);

  // Copies the device film of the prepared product into `film`, in host
  // memory, plane after plane. `film` holds at least as many floats as the
  // film layout. The call waits for the copy.
  ModuleStatus (*copy_film)(ModuleDevice* gpu, std::span<float> film);

  // Writes into *figures what the last commit of `gpu` did, as the device
  // counted it while it committed. The figures are zeros before the first
  // commit. After a failed commit, they count as far as it went. It reads
  // only what the device counted.
  void (*commit_figures)(const ModuleDevice* gpu,
                         contract::metric::CommitFigures* figures);

  // Writes into *figures the VRAM, the slowdown and the load of `gpu`, as
  // NVML says them now. Any thread calls it, even while the device renders.
  // The share throttled spans the time since the call before.
  void (*live_figures)(const ModuleDevice* gpu, ModuleLiveFigures* figures);

  // Estimates the bytes that a commit of `changes`, a whole change set, would
  // hold on `gpu`, and a render of `products` after it, without a commit
  // (include/umbra/device/pipeline/memory_estimate.h). It writes the bytes of
  // each prim the change set adds into `prims`, which has an entry per prim,
  // in the order of device::pipeline::ListPrims, and the bytes of no prim
  // into *unowned. It allocates and uploads nothing, and changes nothing that
  // `gpu` holds. It reads `changes` and `products` only during the call.
  // Fails with the cause when it cannot.
  ModuleStatus (*estimate_memory)(
      ModuleDevice* gpu, const contract::prim::ChangeSet* changes,
      std::span<const contract::product::FrameParameters> products,
      std::span<contract::metric::RangeByKind> prims,
      contract::metric::RangeByKind* unowned);
};

// The type of the module's entry point. It returns the module's table, or
// null when the module has none. The table lives as long as the module is
// loaded.
using ModuleEntryPoint = const ModuleApi* UMBRA_NULLABLE (*)();

}  // namespace umbra::device::gpu

// The entry point, named kModuleEntryPoint, which returns the module's
// table. The module defines it. The loader looks it up by name, never by
// this declaration.
extern "C" const umbra::device::gpu::ModuleApi*
umbra_gpu_module();  // NOLINT(readability-identifier-naming): C symbol.

// Writes a CUDA version major.minor: "13.4" for 13040.
template <>
struct std::formatter<umbra::device::gpu::CudaVersion, char>
    : std::formatter<std::string_view, char> {
  // Writes `version` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::device::gpu::CudaVersion version,
                           Context& context) const {
    constexpr std::int32_t kMajor = 1000;
    constexpr std::int32_t kMinor = 10;
    const std::int32_t number = std::to_underlying(version);
    return std::format_to(context.out(), "{}.{}", number / kMajor,
                          number % kMajor / kMinor);
  }
};

// Writes an OptiX version major.minor.micro: "9.1.0" for 90100.
template <>
struct std::formatter<umbra::device::gpu::OptixVersion, char>
    : std::formatter<std::string_view, char> {
  // Writes `version` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::device::gpu::OptixVersion version,
                           Context& context) const {
    constexpr std::int32_t kMajor = 10000;
    constexpr std::int32_t kMinor = 100;
    const std::int32_t number = std::to_underlying(version);
    return std::format_to(context.out(), "{}.{}.{}", number / kMajor,
                          number / kMinor % kMinor, number % kMinor);
  }
};

// Writes a compute capability as its architecture: "sm_120".
template <>
struct std::formatter<umbra::device::gpu::ComputeCapability, char>
    : std::formatter<std::string_view, char> {
  // Writes `capability` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::device::gpu::ComputeCapability capability,
                           Context& context) const {
    return std::format_to(context.out(), "sm_{}{}", capability.major,
                          capability.minor);
  }
};

// Writes an ABI version as its number.
template <>
struct std::formatter<umbra::device::gpu::ModuleAbiVersion, char>
    : std::formatter<std::uint32_t, char> {
  // Writes `version` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::device::gpu::ModuleAbiVersion version,
                           Context& context) const {
    return std::formatter<std::uint32_t, char>::format(
        std::to_underlying(version), context);
  }
};

UMBRA_ASSUME_NONNULL_END
