// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The loader of the GPU module, and the device it makes of each GPU. Every
// call of that device goes through the module's table. See
// include/umbra/device/gpu/module.h for the module, and
// src/device/gpu/backend/pipeline.h for how a GPU traces rays.
//
// How:
//
// 1. Load opens the module:
//    a. It checks that the file exists.
//    b. It dlopens the file with every symbol bound now.
//    c. It finds the one entry point, and checks that the table it returns
//       has this build's ABI version. Any failure closes the module again.
//    d. It hands the module umbra's log function and the gpu component's
//       threshold.
// 2. DescribeDevices has the module fill an inventory of every GPU. The
//    inventory lives on the heap for its size. DescribeDevices adds what
//    sysfs says: the kernel driver's version, and each GPU's NUMA node from
//    its PCI address.
// 3. CreateDevice has the module make a device on a GPU. It wraps that
//    device in a device::Device, which destroys it through the module. After
//    each commit, the device has the module hand back the commit's figures.
//    It keeps them for the render delegate to read. It has the module read
//    the GPU's live figures from NVML when the live progress asks.
// 4. The device renders a product:
//    a. It prepares the product once.
//    b. It takes batches of about device::kBatchTarget from the counter.
//    c. It renders each batch in one launch over the whole data window.
//    d. It has the module copy the device film into the host's copy after a
//       batch when a copy request asks, and once after the last batch.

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
#include "umbra/core/live_devices.h"
#include "umbra/core/log.h"
#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/batch_size.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/device.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"

namespace umbra::device::gpu {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The last dlopen or dlsym error, or "unknown error" when there is none.
std::string DlError() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): glibc keeps it per thread.
  const char* const error = dlerror();
  return error == nullptr ? std::string("unknown error") : std::string(error);
}

// The log function handed to the module. It logs the module's diagnostics
// under the gpu component, from the source line in the module that logged
// them.
void LogFromModule(core::LogLevel level, std::string_view message,
                   core::LogOrigin origin) {
  core::LogAt(level, core::LogComponent::kGpu, message, origin);
}

// The lowest level of the gpu component that is shown, from trace to error.
// The module skips formatting any message below it.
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
std::optional<int> NumaNodeOf(std::string bus_id) {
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

// The share `read` gives, or none when the module could not read it.
std::optional<double> ShareOf(const ModuleShare& read) {
  return read.state == FigureRead::kRead ? std::optional(read.share)
                                         : std::nullopt;
}

// The figures `read` gives, each absent when the module could not read it.
core::LiveFigures LiveFiguresOf(const ModuleLiveFigures& read) {
  const bool has_memory = read.memory_state == FigureRead::kRead;
  return {
      .waited = std::nullopt,
      .memory_used = has_memory ? std::optional(core::Bytes(read.memory_used))
                                : std::nullopt,
      .memory_total = has_memory ? std::optional(core::Bytes(read.memory_total))
                                 : std::nullopt,
      .slowdown = read.slowdown_state == FigureRead::kRead
                      ? std::optional(read.slowdown)
                      : std::nullopt,
      .busy = ShareOf(read.busy),
      .throttled = ShareOf(read.throttled),
      .others = ShareOf(read.others),
  };
}

// A device on a GPU that the module holds. Each call goes through the
// module's functions.
class ModuleBackedDevice final : public device::Device {
 public:
  // The device `held`, which the module made through `api` on the GPU of
  // CUDA ordinal `ordinal`. It takes `held`, and destroys it.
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

  // Commits through the module. Then it has the module hand back the
  // commit's figures, the bytes held among them, whether the commit failed
  // or not.
  [[nodiscard]] std::expected<void, Error> Commit(
      const device::ChangeSet& changes) override {
    auto committed = ResultOf(api_->commit(held_, &changes));
    api_->commit_figures(held_, &last_commit_);
    return committed;
  }

  [[nodiscard]] device::CommitFigures last_commit() const override {
    return last_commit_;
  }

  // Takes batches of about kBatchTarget. It renders each in one launch, and
  // waits for the launch before it takes the next batch. It has the module
  // copy the film into `film` as a FilmHandOff decides:
  // - after the batch that follows a copy request;
  // - before the feed waits for passes, on a render node;
  // - once after the last batch, when no copy holds it yet.
  // The loop runs here, on the host thread that drives the GPU. Each batch
  // is thus recorded into `batches` on this side of the module, and no
  // record crosses the boundary.
  [[nodiscard]] std::expected<void, Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override {
    if (auto prepared = ResultOf(api_->prepare_render(held_, &frame));
        !prepared.has_value()) {
      return prepared;
    }
    // The module planned the same layout. prepare_render fails without one.
    const device::FilmLayout layout =
        device::PlanFilm(frame).value_or(device::FilmLayout());
    device::FilmHandOff hand_off(frame, layout, film);
    // Has the module copy its film into the span it is given.
    const auto copy = [this](std::span<float> into) {
      return ResultOf(api_->copy_film(held_, into));
    };
    auto result = passes.ForEachBatch(
        device::BatchSize(), batches,
        [&](const device::PassBatch& batch) -> std::expected<void, Error> {
          std::uint64_t dropped = 0;
          if (auto launched = ResultOf(api_->render_passes(
                  held_, batch, hand_off.passes(), &dropped));
              !launched.has_value()) {
            return launched;
          }
          batches.Dropped(dropped);
          return hand_off.AfterBatch(batch, copy);
        },
        [&] { return hand_off.BeforeWait(copy); });
    if (!result.has_value()) {
      return result;
    }
    return hand_off.AtTheEnd(copy);
  }

 protected:
  // The GPU's VRAM, slowdown and load, as the module reads them from NVML.
  [[nodiscard]] core::LiveFigures HardwareFigures() const override {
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
  // A failed status and a null device both mean no device. Either is
  // reported.
  ModuleDevice* UMBRA_NULLABLE const held =
      api_->create_device(ordinal, &status);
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
