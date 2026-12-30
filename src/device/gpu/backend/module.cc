// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The functions that the GPU module, libumbra-gpu.so, gives to umbra
// (include/umbra/device/gpu/module_abi.h). The module exports one symbol,
// umbra_gpu_module, at the end of this file. It returns a table of the
// functions here. Each turns a call of plain data into a call of a ModuleDevice
// (device.h), and the device's error into a ModuleStatus:
// - kOutOfMemory when a commit fails with a message in which the CUDA or OptiX
//   bridge says that it ran out of memory;
// - kFailed for the others.
//
// 1. set_log hands umbra's log function to the module and to both bridges.
// 2. describe_devices reads each GPU's properties from the CUDA runtime, and
//    marks the GPUs older than sm_120. Then, if a GPU is left, it loads OptiX
//    once. If OptiX cannot load, it marks those GPUs unusable.
// 3. The other functions create a device, compile its programs, commit to
//    it, hand it a guiding field, prepare and render with it, trace a learning
//    phase's passes with it, hand back its last commit's figures and its live
//    figures, and destroy it.

#include <driver_types.h>
#include <optix.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "device.h"
#include "nvml.h"
#include "support.h"
#include "umbra/base/bridge/cuda/errors.h"
#include "umbra/base/bridge/cuda/runtime.h"
#include "umbra/base/bridge/optix/errors.h"
#include "umbra/base/bridge/optix/optix.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/render/backend/guiding/guiding_field.h"

namespace umbra::device::gpu::backend {
namespace {

// Sets the log of the module and of its CUDA and OptiX bridges. The log is
// the loader's function, with the gpu component's threshold.
void SetLog(ModuleLogFunction log, base::diagnostic::LogLevel threshold) {
  Logging().Set(log, threshold);
  base::bridge::cuda::SetLog(log, threshold);
  base::bridge::optix::SetLog(log, threshold);
}

// Copies `text` into `out`, NUL-terminated and truncated to fit.
template <std::size_t N>
void CopyText(std::string_view text, std::array<char, N>& out) {
  out.fill('\0');
  std::ranges::copy(text.substr(0, N - 1), out.begin());
}

// Logs a GPU at debug, or at warning when the runtime cannot describe it.
void LogDevice(const GpuDescription& gpu) {
  const std::string_view name = TextOf(gpu.name);
  switch (gpu.usability) {
    case GpuUsability::kUsable:
      Log(base::diagnostic::LogLevel::kDebug, "device {}: {} ({})", gpu.ordinal,
          name, gpu.capability);
      return;
    case GpuUsability::kTooOld:
      Log(base::diagnostic::LogLevel::kDebug,
          "device {}: {} ({}), skipped: older than sm_{}0", gpu.ordinal, name,
          gpu.capability, kMinComputeCapabilityMajor);
      return;
    case GpuUsability::kNoOptix:
      Log(base::diagnostic::LogLevel::kDebug,
          "device {}: {}, skipped: no OptiX", gpu.ordinal, name);
      return;
    case GpuUsability::kUnreadable:
      Log(base::diagnostic::LogLevel::kWarning,
          "device {}: skipped: the CUDA runtime cannot describe it",
          gpu.ordinal);
      return;
  }
}

// The GPU at `ordinal`, as the CUDA runtime describes it. The GPU is
// kUnreadable when the runtime cannot describe it.
GpuDescription Describe(base::identity::CudaOrdinal ordinal) {
  const auto read =
      base::bridge::cuda::DeviceProperties(ordinal, "cannot describe it");
  if (!read.has_value()) {
    return {.ordinal = ordinal, .usability = GpuUsability::kUnreadable};
  }
  const cudaDeviceProp& properties = *read;
  GpuDescription gpu{
      .ordinal = ordinal,
      .usability = properties.major < kMinComputeCapabilityMajor
                       ? GpuUsability::kTooOld
                       : GpuUsability::kUsable,
      .capability = {.major = properties.major, .minor = properties.minor},
      .memory_bytes = base::quantity::Bytes(properties.totalGlobalMem),
      .name = {},
      .pci_bus_id = {},
  };
  CopyText(std::string_view(std::ranges::begin(properties.name),
                            std::ranges::find(properties.name, '\0')),
           gpu.name);
  if (!base::bridge::cuda::PciBusId(ordinal, gpu.pci_bus_id,
                                    "cannot read its bus id")
           .has_value()) {
    gpu.pci_bus_id.fill('\0');
  }
  return gpu;
}

// The version of the driver's CUDA API, or 0 when the driver does not say.
CudaVersion DriverVersion() {
  const int version =
      base::bridge::cuda::DriverVersion("cannot read the driver's version")
          .value_or(0);
  return CudaVersion{version};
}

// Logs the versions of the driver and of OptiX that the module runs on.
void LogVersions() {
  Log(base::diagnostic::LogLevel::kDebug, "CUDA driver {}, OptiX {}",
      DriverVersion(), OptixVersion{OPTIX_VERSION});
}

// The described GPUs of `inventory`, to change.
std::span<GpuDescription> GpusOf(GpuInventory& inventory) {
  return std::span(inventory.gpus)
      .first(static_cast<std::size_t>(inventory.count.Value()));
}

// Marks the usable GPUs kNoOptix when the driver's OptiX cannot be used,
// and keeps the reason in the inventory. OptiX is loaded only when some GPU
// is usable.
void CheckOptix(GpuInventory& inventory) {
  const auto usable = [](const GpuDescription& gpu) {
    return gpu.usability == GpuUsability::kUsable;
  };
  if (std::ranges::none_of(GpusOf(inventory), usable)) {
    return;
  }
  const Result<void> optix = base::bridge::optix::Initialize();
  if (optix.has_value()) {
    LogVersions();
    return;
  }
  CopyText(optix.error(), inventory.optix_error);
  for (GpuDescription& gpu : GpusOf(inventory)) {
    if (usable(gpu)) {
      gpu.usability = GpuUsability::kNoOptix;
    }
  }
}

// Fills `inventory` with every GPU, up to kMaxGpus, usable or not. It adds
// the driver's and OptiX's versions. Fails only when the runtime cannot
// count the GPUs.
ModuleStatus DescribeDevices(GpuInventory* const inventory) {
  *inventory = {};
  const auto counted = base::bridge::cuda::DeviceCount("no device");
  if (!counted.has_value()) {
    return FailedStatus(counted.error());
  }
  int count = *counted;
  if (std::cmp_greater(count, kMaxGpus)) {
    Log(base::diagnostic::LogLevel::kWarning,
        "{} devices; describing the first {}", count, kMaxGpus);
    count = static_cast<int>(kMaxGpus);
  }
  // The CUDA runtime numbers its devices from 0: a device's number is its
  // ordinal.
  for (std::int32_t number = 0; number < count; ++number) {
    inventory->gpus.at(static_cast<std::size_t>(number)) =
        Describe(base::identity::CudaOrdinal{number});
  }
  inventory->count =
      base::quantity::Count<DescribedGpu>(static_cast<std::uint32_t>(count));
  CheckOptix(*inventory);
  for (const GpuDescription& gpu : DescribedGpus(*inventory)) {
    LogDevice(gpu);
  }
  inventory->cuda_driver_version = DriverVersion();
  inventory->optix_version = OptixVersion{OPTIX_VERSION};
  return {};
}

// A device on the GPU of `ordinal`, owned by the caller until DestroyDevice.
// When it cannot be made, it is null, with the reason in `status`.
ModuleDevice* UMBRA_NULLABLE CreateDevice(base::identity::CudaOrdinal ordinal,
                                          ModuleStatus* const status) {
  auto made = ModuleDevice::Create(ordinal);
  if (!made.has_value()) {
    *status = FailedStatus(made.error());
    return nullptr;
  }
  *status = {};
  return made->release();
}

// Destroys a device that CreateDevice made.
void DestroyDevice(ModuleDevice* const destroyed) {
  const std::unique_ptr<ModuleDevice> owned(destroyed);
}

// A failed status of `message`. It is kOutOfMemory when CUDA or OptiX ran
// out of memory, as their bridges word it, and kFailed otherwise.
ModuleStatus FailedStatusOf(std::string_view message) {
  return FailedStatus(message,
                      base::bridge::cuda::IsOutOfMemory(message) ||
                              base::bridge::optix::IsOutOfMemory(message)
                          ? ModuleOutcome::kOutOfMemory
                          : ModuleOutcome::kFailed);
}

// Commits `changes` to `gpu`. See ModuleDevice::Commit. Only a commit tells
// out of memory apart. The device then sits out the rest of the run.
ModuleStatus Commit(ModuleDevice* const gpu,
                    const contract::prim::ChangeSet* const changes) {
  if (auto committed = gpu->Commit(*changes); !committed.has_value()) {
    return FailedStatusOf(committed.error());
  }
  return {};
}

// A module status of `result`.
ModuleStatus StatusOf(const Result<void>& result) {
  return result.has_value() ? ModuleStatus() : FailedStatus(result.error());
}

// Estimates what a commit of `changes` and a render of `products` would hold
// on `gpu`. See ModuleDevice::EstimateMemory.
ModuleStatus EstimateMemory(
    ModuleDevice* const gpu, const contract::prim::ChangeSet* const changes,
    std::span<const contract::product::FrameParameters> products,
    std::span<contract::metric::RangeByKind> prims,
    contract::metric::RangeByKind* const unowned) {
  return StatusOf(gpu->EstimateMemory(*changes, products, prims, *unowned));
}

// See ModuleDevice::CompilePrograms.
ModuleStatus CompilePrograms(ModuleDevice* const gpu,
                             ReadiedPrograms* const readied) {
  const auto compiled = gpu->CompilePrograms();
  if (!compiled.has_value()) {
    return FailedStatus(compiled.error());
  }
  *readied = *compiled;
  return {};
}

// See ModuleDevice::PrepareRender.
ModuleStatus PrepareRender(
    ModuleDevice* const gpu,
    const contract::product::FrameParameters* const frame) {
  return StatusOf(gpu->PrepareRender(*frame));
}

// See ModuleDevice::RenderStep.
ModuleStatus RenderStep(ModuleDevice* const gpu, contract::product::Zone zone,
                        contract::film::PassBatch passes,
                        RenderedStep* const counted) {
  const auto rendered = gpu->RenderStep(zone, passes);
  if (!rendered.has_value()) {
    return FailedStatus(rendered.error());
  }
  *counted = *rendered;
  return {};
}

// See ModuleDevice::ClearFilm.
ModuleStatus ClearFilm(ModuleDevice* const gpu) {
  return StatusOf(gpu->ClearFilm());
}

// See ModuleDevice::Guide.
ModuleStatus Guide(
    ModuleDevice* const gpu,
    const render::backend::guiding::GuidingField* UMBRA_NULLABLE const field) {
  return StatusOf(gpu->Guide(field));
}

// See ModuleDevice::Learn.
ModuleStatus Learn(ModuleDevice* const gpu, contract::film::PassBatch batch,
                   std::span<contract::pass::LightSample> samples,
                   LearnedBatch* const learned) {
  const auto learned_batch = gpu->Learn(batch, samples);
  if (!learned_batch.has_value()) {
    return FailedStatus(learned_batch.error());
  }
  *learned = *learned_batch;
  return {};
}

// See ModuleDevice::CopyFilm.
ModuleStatus CopyFilm(ModuleDevice* const gpu, std::span<float> film) {
  return StatusOf(gpu->CopyFilm(film));
}

// See ModuleDevice::last_commit.
void LastCommit(const ModuleDevice* const gpu,
                contract::metric::CommitFigures* const figures) {
  *figures = gpu->last_commit();
}

// The share `read`, as the ABI carries it.
ModuleShare ModuleShareOf(std::optional<base::quantity::Fraction> read) {
  return {
      .state = read.has_value() ? FigureRead::kRead : FigureRead::kUnread,
      .share = read.value_or(base::quantity::Fraction()),
  };
}

// Reads the VRAM, the slowdown and the load of `gpu` from NVML, through
// the device's meter. The figures are unread without NVML, or without the
// GPU's PCI address.
void LiveFigures(const ModuleDevice* const gpu,
                 ModuleLiveFigures* const figures) {
  decltype(GpuDescription::pci_bus_id) bus_id{};
  if (!base::bridge::cuda::PciBusId(gpu->ordinal(), bus_id,
                                    "cannot read its bus id")
           .has_value()) {
    *figures = {};
    return;
  }
  const base::machine::LiveFigures read =
      gpu->meter().Read(LoadedNvml(), TextOf(bus_id),
                        {
                            .steady = std::chrono::steady_clock::now(),
                            .wall = std::chrono::system_clock::now(),
                        });
  *figures = {
      .memory_state = read.memory_used.has_value() ? FigureRead::kRead
                                                   : FigureRead::kUnread,
      .memory_used = read.memory_used.value_or(base::quantity::Bytes()),
      .memory_total = read.memory_total.value_or(base::quantity::Bytes()),
      .slowdown_state =
          read.slowdown.has_value() ? FigureRead::kRead : FigureRead::kUnread,
      .slowdown = read.slowdown.value_or(base::machine::Slowdown::kNone),
      .busy = ModuleShareOf(read.busy),
      .throttled = ModuleShareOf(read.throttled),
      .others = ModuleShareOf(read.others),
  };
}

// The module's table, which umbra_gpu_module hands the loader. It holds the
// ABI version, which the loader checks before any call, and the entries.
constexpr ModuleApi kApi{
    .abi_version = kModuleAbiVersion,
    .set_log = SetLog,
    .describe_devices = DescribeDevices,
    .create_device = CreateDevice,
    .destroy_device = DestroyDevice,
    .compile_programs = CompilePrograms,
    .commit = Commit,
    .prepare_render = PrepareRender,
    .render_step = RenderStep,
    .clear_film = ClearFilm,
    .guide = Guide,
    .learn = Learn,
    .copy_film = CopyFilm,
    .commit_figures = LastCommit,
    .live_figures = LiveFigures,
    .estimate_memory = EstimateMemory,
};

}  // namespace
}  // namespace umbra::device::gpu::backend

// The module's one exported symbol. The loader looks it up after it opens
// the library.
extern "C" [[gnu::visibility("default")]] const umbra::device::gpu::ModuleApi*
umbra_gpu_module() {  // NOLINT(readability-identifier-naming): C symbol.
  return &umbra::device::gpu::backend::kApi;
}
