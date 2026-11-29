// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The loader of the GPU module, and the device it makes of each GPU, whose
// every call goes through the module's table. See
// include/umbra/device/gpu/module.h for the module, and
// src/device/gpu/backend/pipeline.h for how a GPU traces rays.
//
// How:
//
// 1. Load checks that the file exists, dlopens it with every symbol bound
//    now, finds its one entry point, and checks that the table it returns
//    has this build's ABI version; any failure closes the module again.
//    It then hands the module umbra's log function and the gpu
//    component's threshold.
// 2. DescribeDevices has the module fill an inventory of every GPU, on the
//    heap for its size, and adds what sysfs says: the kernel driver's
//    version, and each GPU's NUMA node from its PCI address.
// 3. CreateDevice has the module make a device on a GPU, and wraps it in a
//    device::Device that destroys it with the module. After each commit,
//    that device has the module hand back the commit's figures, which it
//    keeps for the render delegate to read.
// 4. That device renders a product by preparing it once, then taking
//    batches of up to kPassesPerLaunch passes from the counter, rendering
//    each in one launch over the whole data window, and having the module
//    copy its film into the host's after every batch for a display, or
//    once after the last.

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

#include "umbra/core/cpu_topology.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/gpu/module_abi.h"

namespace umbra::device::gpu {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The last dlopen or dlsym error, or "unknown error" when there is none.
std::string DlError() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): glibc keeps it per thread.
  const char* error = dlerror();
  return error == nullptr ? std::string("unknown error") : std::string(error);
}

// The log function handed to the module: its diagnostics, under the gpu
// component, from the source line in the module that logged them.
void LogFromModule(core::LogLevel level, std::string_view message,
                   core::LogOrigin origin) {
  core::LogAt(level, core::LogComponent::kGpu, message, origin);
}

// The lowest level of the gpu component that is shown, from trace to
// error, for the module to skip formatting what would not be.
core::LogLevel GpuThreshold() {
  constexpr std::array kLevels = {
      core::LogLevel::kTrace,
      core::LogLevel::kDebug,
      core::LogLevel::kInfo,
      core::LogLevel::kWarning,
  };
  const auto* const shown = std::ranges::find_if(kLevels, [](auto level) {
    return core::IsLogEnabled(core::LogComponent::kGpu, level);
  });
  return shown == kLevels.end() ? core::LogLevel::kError : *shown;
}

// A module status as the result of a loader call: ok, or kUnavailable with
// the status's message, up to its terminating NUL.
std::expected<void, Error> ResultOf(const ModuleStatus& status) {
  if (status.outcome == ModuleOutcome::kOk) {
    return {};
  }
  const auto* const end = std::ranges::find(status.message, '\0');
  return std::unexpected(
      Error(ErrorCode::kUnavailable, std::string(status.message.begin(), end)));
}

// The first line of a file, without its newline, or empty when it cannot be
// read.
std::string FirstLine(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::string line;
  std::getline(file, line);
  return line;
}

// The NUMA node of the PCI device at `bus_id` ("0000:01:00.0"), from sysfs,
// which spells it in lowercase with a four-digit domain.
std::optional<int> NumaNodeOf(std::string bus_id) {
  if (bus_id.empty()) {
    return std::nullopt;
  }
  std::ranges::transform(bus_id, bus_id.begin(), [](unsigned char character) {
    return static_cast<char>(std::tolower(character));
  });
  // "0000:01:00.0" is 12 characters; an id with an eight-digit domain
  // ("00000000:01:00.0") keeps its last 12, as sysfs spells it.
  constexpr std::size_t kSysfsLength = 12;
  if (bus_id.size() > kSysfsLength) {
    bus_id.erase(0, bus_id.size() - kSysfsLength);
  }
  return core::ParseNumaNode(FirstLine(
      std::filesystem::path("/sys/bus/pci/devices") / bus_id / "numa_node"));
}

// `gpu` as the loader describes it, with its NUMA node read from sysfs.
GpuDevice DeviceOf(const GpuDescription& gpu) {
  return {
      .ordinal = gpu.ordinal,
      .usability = gpu.usability,
      .name = std::string(TextOf(gpu.name)),
      .sm_major = gpu.sm_major,
      .sm_minor = gpu.sm_minor,
      .memory_bytes = gpu.memory_bytes,
      .numa_node = NumaNodeOf(std::string(TextOf(gpu.pci_bus_id))),
  };
}

// A device on a GPU that the module holds: each call goes through the
// module's functions.
class ModuleBackedDevice final : public device::Device {
 public:
  // The device `held`, which the module made on the GPU of CUDA ordinal
  // `ordinal`, through `api`; it takes `held` and destroys it.
  ModuleBackedDevice(const ModuleApi& api UMBRA_LIFETIMEBOUND,
                     ModuleDevice& held, int ordinal)
      : api_(&api),
        held_(&held),
        name_(device::DeviceName(device::DeviceKind::kGpu, ordinal)) {}
  ModuleBackedDevice(const ModuleBackedDevice&) = delete;
  ModuleBackedDevice& operator=(const ModuleBackedDevice&) = delete;
  ModuleBackedDevice(ModuleBackedDevice&&) = delete;
  ModuleBackedDevice& operator=(ModuleBackedDevice&&) = delete;
  ~ModuleBackedDevice() override { api_->destroy_device(held_); }

  [[nodiscard]] std::string_view name() const override { return name_; }

  // Commits through the module, then has it hand back the commit's
  // figures, the bytes held among them, whether the commit failed or not.
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& changes) override {
    auto committed = ResultOf(api_->commit(held_, &changes));
    api_->commit_figures(held_, &last_commit_);
    return committed;
  }

  [[nodiscard]] device::CommitFigures last_commit() const override {
    return last_commit_;
  }

  // Takes batches of kPassesPerLaunch passes, renders each in one launch
  // and waits for it before it takes the next, then has the module copy
  // the film into `film`: after every batch when `frame` asks for it, and
  // otherwise once, after the last. The loop runs here, on the host thread
  // that drives the GPU, so each batch is recorded into `batches` on this
  // side of the module, and no record crosses it.
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override {
    if (auto prepared = ResultOf(api_->prepare_render(held_, &frame));
        !prepared.has_value()) {
      return prepared;
    }
    // The module planned the same layout: prepare_render fails without one.
    const std::uint64_t floats =
        device::PlanFilm(frame).value_or(device::FilmLayout()).floats;
    const bool mirrored = frame.mirroring == device::FilmMirroring::kEveryBatch;
    // The passes the film holds: n of its running means.
    std::uint64_t rendered = 0;
    auto result = passes.ForEachBatch(
        kPassesPerLaunch, batches,
        [&](const device::PassBatch& batch) -> std::expected<void, Error> {
          if (auto launched =
                  ResultOf(api_->render_passes(held_, batch, rendered));
              !launched.has_value()) {
            return launched;
          }
          rendered += batch.size();
          return mirrored ? HandOff(film, floats, rendered)
                          : std::expected<void, Error>();
        });
    // Mirrored, the last batch's copy is the hand-off; a device that took
    // no pass hands nothing.
    if (!result.has_value() || mirrored || rendered == 0) {
      return result;
    }
    return HandOff(film, floats, rendered);
  }

 private:
  // Has the module copy its film, `floats` floats averaging `passes`
  // passes, into `film`.
  [[nodiscard]] std::expected<void, Error> HandOff(device::HostFilm& film,
                                                   std::uint64_t floats,
                                                   std::uint64_t passes) {
    return film.Write(floats, passes, [this](std::span<float> into) {
      return ResultOf(api_->copy_film(held_, into));
    });
  }

  // The module's table, valid while the module is loaded.
  const ModuleApi* api_;
  // The module's device, which only the module reads.
  ModuleDevice* held_;
  // "gpu<ordinal>".
  std::string name_;
  // What the module counted of the last commit.
  device::CommitFigures last_commit_;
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
  // A missing module is kNotFound, the expected case on a machine without
  // a GPU build; anything else that fails is kUnavailable.
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error)) {
    return std::unexpected(
        Error(ErrorCode::kNotFound,
              std::format("{} is not installed", path.string())));
  }
  // Every symbol resolved now, so a module that cannot link fails here; its
  // symbols stay out of the global namespace.
  void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot load {}: {}", path.string(), DlError())));
  }
  void* symbol = dlsym(handle, kModuleEntryPoint);
  if (symbol == nullptr) {
    dlclose(handle);
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("{} has no entry point {}", path.string(),
                          kModuleEntryPoint)));
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): dlsym API.
  const auto entry_point = reinterpret_cast<ModuleEntryPoint>(symbol);
  const ModuleApi* api = entry_point();
  // Read before dlclose, which unmaps the table.
  const std::uint32_t abi_version = api == nullptr ? 0 : api->abi_version;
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

std::expected<std::unique_ptr<device::Device>, Error> Module::CreateDevice(
    int ordinal) const {
  ModuleStatus status;
  // A failed status and a null device both mean no device; either is
  // reported.
  ModuleDevice* UMBRA_NULLABLE held = api_->create_device(ordinal, &status);
  if (auto created = ResultOf(status); !created.has_value()) {
    return std::unexpected(created.error());
  }
  if (held == nullptr) {
    return std::unexpected(Error(
        ErrorCode::kUnavailable,
        std::format("{}: the module created no device",
                    device::DeviceName(device::DeviceKind::kGpu, ordinal))));
  }
  return std::make_unique<ModuleBackedDevice>(*api_, *held, ordinal);
}

std::expected<GpuDevices, Error> DescribeGpus(
    const std::filesystem::path& path) {
  return Module::Load(path).and_then(
      [](const Module& module) { return module.DescribeDevices(); });
}

}  // namespace umbra::device::gpu
