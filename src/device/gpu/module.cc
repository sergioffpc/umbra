// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The loader of the GPU module, and the device it makes of each GPU. Every call
// of that device goes through the module's table. See
// include/umbra/device/gpu/module.h for why the module is loaded, and
// include/umbra/device/gpu/module_abi.h for the table.
//
// How:
//
// 1. Load opens the module:
//    a. It checks that the file exists.
//    b. It dlopens the file with every symbol bound now, so that a module that
//       misses one fails here and not in the middle of a render.
//    c. It finds the one entry point, and checks that the table it returns has
//       this build's ABI version. Any failure closes the module again.
//    d. It hands the module umbra's log function and the gpu component's
//       threshold.
// 2. DescribeDevices has the module fill an inventory of every GPU. The
//    inventory lives on the heap for its size. DescribeDevices adds what sysfs
//    says, the files in which Linux describes the hardware: the driver's
//    version, and each GPU's NUMA node from its PCI address.
// 3. CreateDevice has the module make a device on a GPU. It wraps that device
//    in a pipeline::Device, which destroys it through the module. After each
//    commit, the device has the module hand back the commit's figures. It keeps
//    them for the render delegate to read. It has the module read the GPU's
//    live figures from NVML when the live progress asks.
// 4. CompilePrograms has the module make the GPU's programs ready, and gives
//    their time only when OptiX compiled them, not when its disk cache held
//    them.
// 5. The device renders a product:
//    a. It prepares the product once.
//    b. It takes zones from the counter, and has the module render each a step
//       of passes at a time, waiting for each step
//       (src/device/gpu/zone_steps.h).
//    c. It has the module copy the device film into the host's copy between two
//       steps when a copy request asks, and once after the last step. It has
//       the module set the film to zero after each hand-over by swap and zero.
//    d. When a step or a copy fails, it tells the counter the passes lost with
//       its film, so that other devices render them. The GPU then sits out the
//       rest of the run (include/umbra/device/pipeline/frame_render.h).
// 6. Guide has the module copy the frame's guiding field into the GPU's
//    memory, or drop it, and hand back the figures that count it.
// 7. Learn has the module prepare the small image of a learning phase, trace
//    its passes, and copy their light samples into an array that the loader
//    keeps from one learning render to the next, with room for all of them. It
//    copies the GPU's film when the small image has vars.

#include "umbra/device/gpu/module.h"

#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/render/backend/guiding/field_arrays.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/integrator/light_samples.h"
#include "zone_steps.h"

namespace umbra::device::gpu {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The last dlopen or dlsym error, or "unknown error" when there is none.
std::string DlError() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): glibc keeps it per thread.
  const char* const error = dlerror();
  return error == nullptr ? std::string("unknown error") : std::string(error);
}

// The log function handed to the module. It logs the module's diagnostics
// under the gpu component, from the source line in the module that logged
// them.
void LogFromModule(base::diagnostic::LogLevel level, std::string_view message,
                   base::diagnostic::LogOrigin origin) {
  base::diagnostic::LogAt(level, base::diagnostic::LogComponent::kGpu, message,
                          origin);
}

// The lowest level of the gpu component that is shown, from trace to error.
// The module skips formatting any message below it.
base::diagnostic::LogLevel GpuThreshold() {
  constexpr std::array kLevels = {
      base::diagnostic::LogLevel::kTrace,
      base::diagnostic::LogLevel::kDebug,
      base::diagnostic::LogLevel::kInfo,
      base::diagnostic::LogLevel::kWarning,
  };
  const auto* const shown = std::ranges::find_if(kLevels, [](auto level) {
    return base::diagnostic::IsLogEnabled(base::diagnostic::LogComponent::kGpu,
                                          level);
  });
  return shown == kLevels.end() ? base::diagnostic::LogLevel::kError : *shown;
}

// A module status as the result of a loader call. It is ok, or an error
// with the status's message up to its terminating NUL. The error is
// kResourceExhausted when the module ran out of memory, and kUnavailable
// otherwise.
std::expected<void, Error> ResultOf(const ModuleStatus& status) {
  if (status.outcome == ModuleOutcome::kOk) {
    return {};
  }
  const auto* const end = std::ranges::find(status.message, '\0');
  return std::unexpected(Error(status.outcome == ModuleOutcome::kOutOfMemory
                                   ? ErrorCode::kResourceExhausted
                                   : ErrorCode::kUnavailable,
                               std::string(status.message.begin(), end)));
}

// The first line of a file, without its newline, or empty when it cannot be
// read.
std::string FirstLine(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::string line;
  std::getline(file, line);
  return line;
}

// The NUMA node of the PCI device at `bus_id` ("0000:01:00.0"), from sysfs.
// sysfs spells the id in lowercase with a four-digit domain.
std::optional<base::identity::NumaNode> NumaNodeOf(std::string bus_id) {
  if (bus_id.empty()) {
    return std::nullopt;
  }
  std::ranges::transform(bus_id, bus_id.begin(), [](unsigned char character) {
    return static_cast<char>(std::tolower(character));
  });
  // "0000:01:00.0" is 12 characters. An id with an eight-digit domain
  // ("00000000:01:00.0") keeps its last 12, as sysfs spells it.
  constexpr std::size_t kSysfsLength = 12;
  if (bus_id.size() > kSysfsLength) {
    bus_id.erase(0, bus_id.size() - kSysfsLength);
  }
  return base::machine::ParseNumaNode(FirstLine(
      std::filesystem::path("/sys/bus/pci/devices") / bus_id / "numa_node"));
}

// `gpu` as the loader describes it, with its NUMA node read from sysfs.
GpuDevice DeviceOf(const GpuDescription& gpu) {
  return {
      .ordinal = gpu.ordinal,
      .usability = gpu.usability,
      .name = std::string(TextOf(gpu.name)),
      .capability = gpu.capability,
      .memory_bytes = gpu.memory_bytes,
      .numa_node = NumaNodeOf(std::string(TextOf(gpu.pci_bus_id))),
  };
}

// The share `read` gives, or none when the module could not read it.
std::optional<base::quantity::Fraction> ShareOf(const ModuleShare& read) {
  return read.state == FigureRead::kRead ? std::optional(read.share)
                                         : std::nullopt;
}

// The figures `read` gives, each absent when the module could not read it.
base::machine::LiveFigures LiveFiguresOf(const ModuleLiveFigures& read) {
  const bool has_memory = read.memory_state == FigureRead::kRead;
  return {
      .waited = std::nullopt,
      .memory_used =
          has_memory ? std::optional(read.memory_used) : std::nullopt,
      .memory_total =
          has_memory ? std::optional(read.memory_total) : std::nullopt,
      .slowdown = read.slowdown_state == FigureRead::kRead
                      ? std::optional(read.slowdown)
                      : std::nullopt,
      .busy = ShareOf(read.busy),
      .throttled = ShareOf(read.throttled),
      .others = ShareOf(read.others),
  };
}

// The steps of a product's zones, as the module renders them on the device
// `held` through `api`.
class Steps final : public internal::GpuSteps {
 public:
  Steps(const ModuleApi& api UMBRA_LIFETIMEBOUND,
        ModuleDevice& held UMBRA_LIFETIMEBOUND)
      : api_(&api), held_(&held) {}

  [[nodiscard]] std::expected<RenderedStep, Error> RenderStep(
      const contract::pass::TakenZone& step) override {
    RenderedStep counted;
    return ResultOf(api_->render_step(held_, step.zone, step.passes, &counted))
        .transform([&counted] { return counted; });
  }

  [[nodiscard]] std::expected<void, Error> CopyFilm(
      std::span<float> film) override {
    return ResultOf(api_->copy_film(held_, film));
  }

  [[nodiscard]] std::expected<void, Error> ClearFilm() override {
    return ResultOf(api_->clear_film(held_));
  }

 private:
  const ModuleApi* api_;
  ModuleDevice* held_;
};

// A device on a GPU that the module holds. Each call goes through the
// module's functions.
class ModuleBackedDevice final : public pipeline::Device {
 public:
  // The device `held`, which the module made through `api` on the GPU of
  // CUDA ordinal `ordinal`. It takes `held`, and destroys it.
  ModuleBackedDevice(const ModuleApi& api UMBRA_LIFETIMEBOUND,
                     ModuleDevice& held, base::identity::CudaOrdinal ordinal)
      : api_(&api),
        held_(&held),
        name_(contract::metric::DeviceName(ordinal)) {}
  ModuleBackedDevice(const ModuleBackedDevice&) = delete;
  ModuleBackedDevice& operator=(const ModuleBackedDevice&) = delete;
  ModuleBackedDevice(ModuleBackedDevice&&) = delete;
  ModuleBackedDevice& operator=(ModuleBackedDevice&&) = delete;
  ~ModuleBackedDevice() override { api_->destroy_device(held_); }

  [[nodiscard]] std::string_view name() const override { return name_; }

  // Has the module make the GPU's programs ready. Gives their time only when
  // OptiX compiled them.
  [[nodiscard]] std::expected<std::optional<contract::metric::PhaseTime>, Error>
  CompilePrograms() override {
    ReadiedPrograms readied;
    if (auto compiled = ResultOf(api_->compile_programs(held_, &readied));
        !compiled.has_value()) {
      return std::unexpected(compiled.error());
    }
    if (readied.source == ProgramSource::kCache) {
      return std::nullopt;
    }
    return contract::metric::PhaseTime(readied.time);
  }

  // Commits through the module. Then it has the module hand back the
  // commit's figures, the bytes held among them, whether the commit failed
  // or not.
  [[nodiscard]] std::expected<void, Error> Commit(
      const contract::prim::ChangeSet& changes) override {
    auto committed = ResultOf(api_->commit(held_, &changes));
    api_->commit_figures(held_, &last_commit_);
    return committed;
  }

  [[nodiscard]] contract::metric::CommitFigures last_commit() const override {
    return last_commit_;
  }

  // Lists the prims, has the module estimate the bytes of each and of no
  // prim, and gives the GPU's VRAM as the capacity.
  [[nodiscard]] std::expected<pipeline::MemoryEstimate, Error> EstimateMemory(
      const contract::prim::ChangeSet& changes,
      std::span<const contract::product::FrameParameters> products) override {
    auto estimate = pipeline::ListPrims(changes);
    if (!estimate.has_value()) {
      return estimate;
    }
    std::vector<contract::metric::RangeByKind> prims(estimate->prims.size());
    if (auto estimated = ResultOf(api_->estimate_memory(
            held_, &changes, products, prims, &estimate->unowned));
        !estimated.has_value()) {
      return std::unexpected(estimated.error());
    }
    for (std::size_t index = 0; index < prims.size(); ++index) {
      estimate->prims.at(index).bytes = prims.at(index);
    }
    estimate->capacity = HardwareFigures().memory_total;
    return estimate;
  }

  // Has the module copy the field's arrays into the GPU's memory, or drop
  // the field the GPU holds. Then it has the module hand back the last
  // commit's figures again, which count the field under its own kind. Fails
  // when the module cannot copy the field, and the GPU then holds none.
  [[nodiscard]] std::expected<void, Error> Guide(
      const render::backend::guiding::FieldArrays* UMBRA_NULLABLE
          field) override {
    const std::optional<render::backend::guiding::GuidingField> view =
        field == nullptr ? std::nullopt : std::optional(field->View());
    auto guided =
        ResultOf(api_->guide(held_, view.has_value() ? &*view : nullptr));
    api_->commit_figures(held_, &last_commit_);
    return guided;
  }

  // Has the module prepare the small image that `frame` describes, and trace
  // `passes` of it, into the device's array of light samples, which it makes
  // larger when it has less room than the passes may keep. Then it copies the
  // GPU's film into `film`, when `frame` has vars. Returns a copy of the
  // samples kept.
  [[nodiscard]] std::expected<std::vector<contract::pass::LightSample>, Error>
  Learn(const contract::product::FrameParameters& frame,
        const contract::film::PassBatch& passes,
        std::span<float> film) override {
    if (auto prepared = ResultOf(api_->prepare_render(held_, &frame));
        !prepared.has_value()) {
      return std::unexpected(prepared.error());
    }
    const contract::product::PixelWindow& window = frame.image.window;
    const auto room = static_cast<std::size_t>(
        render::backend::integrator::LightSampleRoom(
            base::quantity::SampleTotal(
                static_cast<std::uint64_t>(std::max(window.width(), 0)) *
                static_cast<std::uint64_t>(std::max(window.height(), 0)) *
                passes.size().Value()))
            .Value());
    if (learned_.size() < room) {
      learned_ = std::vector<contract::pass::LightSample>(room);
    }
    LearnedBatch learned;
    if (auto traced = ResultOf(api_->learn(
            held_, passes, std::span(learned_).first(room), &learned));
        !traced.has_value()) {
      return std::unexpected(traced.error());
    }
    if (!frame.vars.empty()) {
      if (auto copied = ResultOf(api_->copy_film(held_, film));
          !copied.has_value()) {
        return std::unexpected(copied.error());
      }
    }
    const std::span<const contract::pass::LightSample> kept =
        std::span(learned_).first(
            static_cast<std::size_t>(learned.kept.Value()));
    return std::vector(kept.begin(), kept.end());
  }

  // A GPU that fails as it renders sits out the rest of the run. CUDA or
  // OptiX may fail on one GPU while the other devices render on.
  [[nodiscard]] bool CanSitOut() const override { return true; }

  // Prepares the product, then renders the blocks it takes, a zone at a
  // time and a step at a time, through the module (internal::RenderZones).
  // The loop runs here, on the host thread that drives the GPU. So the render
  // is recorded into `batches` on this side of the module, and no record
  // crosses the boundary. A render that fails tells `passes` the passes lost
  // with the GPU's film.
  [[nodiscard]] std::expected<void, Error> Render(
      const contract::product::FrameParameters& frame,
      contract::pass::ImageTileCounter& passes, contract::film::HostFilm& film,
      contract::pass::BatchLog& batches) override {
    if (auto prepared = ResultOf(api_->prepare_render(held_, &frame));
        !prepared.has_value()) {
      return prepared;
    }
    Steps steps(*api_, *held_);
    return internal::RenderZones(steps, frame, passes, film, batches);
  }

 protected:
  // The GPU's VRAM, slowdown and load, as the module reads them from NVML.
  [[nodiscard]] base::machine::LiveFigures HardwareFigures() const override {
    ModuleLiveFigures read;
    api_->live_figures(held_, &read);
    return LiveFiguresOf(read);
  }

 private:
  // The module's table, valid while the module is loaded.
  const ModuleApi* api_;
  // The module's device, which only the module reads.
  ModuleDevice* held_;
  // "gpu<ordinal>".
  std::string name_;
  // What the module counted of the last commit.
  contract::metric::CommitFigures last_commit_;
  // The light samples that a learning render copies out of the GPU, with room
  // for every sample of the largest one so far. Learn makes it, and makes it
  // again only for a larger render.
  std::vector<contract::pass::LightSample> learned_;
};

}  // namespace

std::expected<std::filesystem::path, Error> DefaultModulePath() {
  std::error_code error;
  const std::filesystem::path executable =
      std::filesystem::read_symlink("/proc/self/exe", error);
  if (error) {
    return std::unexpected(Error(
        ErrorCode::kUnavailable,
        std::format("cannot locate the executable: {}", error.message())));
  }
  return executable.parent_path().parent_path() / "lib" / kModuleFileName;
}

std::expected<Module, Error> Module::Load(const std::filesystem::path& path) {
  // A missing module is kNotFound, the expected case on a machine without a
  // GPU build. Any other failure is kUnavailable.
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error)) {
    return std::unexpected(
        Error(ErrorCode::kNotFound,
              std::format("{} is not installed", path.string())));
  }
  // Every symbol resolves now, so a module that cannot link fails here. Its
  // symbols stay out of the global namespace.
  void* const handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot load {}: {}", path.string(), DlError())));
  }
  void* const symbol = dlsym(handle, kModuleEntryPoint);
  if (symbol == nullptr) {
    dlclose(handle);
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("{} has no entry point {}", path.string(),
                          kModuleEntryPoint)));
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): dlsym API.
  const auto entry_point = reinterpret_cast<ModuleEntryPoint>(symbol);
  const ModuleApi* const api = entry_point();
  // Read before dlclose, which unmaps the table.
  const ModuleAbiVersion abi_version =
      api == nullptr ? ModuleAbiVersion{} : api->abi_version;
  if (abi_version != kModuleAbiVersion) {
    dlclose(handle);
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("{} has ABI version {}, umbra needs {}",
                          path.string(), abi_version, kModuleAbiVersion)));
  }
  api->set_log(LogFromModule, GpuThreshold());
  return Module(handle, *api);
}

Module::Module(void* handle, const ModuleApi& api)
    : handle_(handle), api_(&api) {}

Module::Module(Module&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)),
      api_(std::exchange(other.api_, nullptr)) {}

Module& Module::operator=(Module&& other) noexcept {
  if (this != &other) {
    if (handle_ != nullptr) {
      dlclose(handle_);
    }
    handle_ = std::exchange(other.handle_, nullptr);
    api_ = std::exchange(other.api_, nullptr);
  }
  return *this;
}

Module::~Module() {
  if (handle_ != nullptr) {
    dlclose(handle_);
  }
}

std::expected<GpuDevices, Error> Module::DescribeDevices() const {
  // On the heap: the inventory is about 20 KiB.
  const auto inventory = std::make_unique<GpuInventory>();
  if (auto described = ResultOf(api_->describe_devices(inventory.get()));
      !described.has_value()) {
    return std::unexpected(described.error());
  }
  GpuDevices devices{
      .gpus = {},
      .driver_version = FirstLine("/sys/module/nvidia/version"),
      .cuda_driver_version = inventory->cuda_driver_version,
      .optix_version = inventory->optix_version,
      .optix_error = std::string(TextOf(inventory->optix_error)),
  };
  const auto described = DescribedGpus(*inventory);
  devices.gpus.reserve(described.size());
  for (const GpuDescription& gpu : described) {
    devices.gpus.push_back(DeviceOf(gpu));
  }
  return devices;
}

std::expected<std::unique_ptr<pipeline::Device>, Error> Module::CreateDevice(
    base::identity::CudaOrdinal ordinal) const {
  ModuleStatus status;
  // A failed status and a null device both mean no device. Either is
  // reported.
  ModuleDevice* UMBRA_NULLABLE const held =
      api_->create_device(ordinal, &status);
  if (auto created = ResultOf(status); !created.has_value()) {
    return std::unexpected(created.error());
  }
  if (held == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("{}: the module created no device",
                          contract::metric::DeviceName(ordinal))));
  }
  return std::make_unique<ModuleBackedDevice>(*api_, *held, ordinal);
}

std::expected<GpuDevices, Error> DescribeGpus(
    const std::filesystem::path& path) {
  return Module::Load(path).and_then(
      [](const Module& module) { return module.DescribeDevices(); });
}

}  // namespace umbra::device::gpu
