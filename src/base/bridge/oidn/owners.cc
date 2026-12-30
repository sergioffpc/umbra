// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the owners of OIDN's handles call its C API.
//
// 1. An OIDN device is created for its kind:
//    a. OIDN returns null when it refuses. The process-wide error then says
//       why.
//    b. The device's output is silenced.
//    c. A CPU device's threads are left unpinned, so they share oneTBB's
//       arena. Their count is OIDN's choice, unless the caller gives one.
//    d. The device is committed.
// 2. Buffers and filters are created on the device's handle. A null handle
//    becomes an empty owner. The device's next Check reports the cause.
// 3. Every other call forwards to OIDN unchecked. OIDN records the first
//    error on the device, and Check reads and clears it. A caller then
//    checks once after a run of calls, rather than after each call.

#include "umbra/base/bridge/oidn/owners.h"

#include <OpenImageDenoise/oidn.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "umbra/base/core/error.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::bridge::oidn {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// Returns umbra's error code for an OIDN error. The code is kUnavailable
// for what the machine lacks: memory, or supported hardware. It is
// kInternal for a misuse or a fault.
ErrorCode CodeOf(OIDNError error) {
  switch (error) {
    case OIDN_ERROR_OUT_OF_MEMORY:
    case OIDN_ERROR_UNSUPPORTED_HARDWARE:
      return ErrorCode::kUnavailable;
    default:
      break;
  }
  return ErrorCode::kInternal;
}

// Returns the error OIDN recorded for `device` since the last check, as the
// failure to do `what`. A null `device` reads the process-wide error.
std::expected<void, Error> CheckDevice(OIDNDevice UMBRA_NULLABLE device,
                                       std::string_view what) {
  const char* message = nullptr;
  const OIDNError error = oidnGetDeviceError(device, &message);
  if (error == OIDN_ERROR_NONE) {
    return {};
  }
  return std::unexpected(
      Error(CodeOf(error),
            std::format("Open Image Denoise: cannot {}: {}", what,
                        message == nullptr ? std::string_view("unknown error")
                                           : std::string_view(message))));
}

// Returns why OIDN could not create a device. Without a process-wide error,
// it is kUnavailable with no cause.
Error CreationError() {
  if (auto checked = CheckDevice(nullptr, "create its device");
      !checked.has_value()) {
    return std::move(checked.error());
  }
  return {ErrorCode::kUnavailable,
          "Open Image Denoise: cannot create its device"};
}

// What a device runs on.
enum class DeviceKind : std::uint8_t {
  // The host's cores, through oneTBB.
  kCpu,
  // A GPU, through CUDA.
  kCuda,
};

// Commits `device`, which OIDN created on `kind`, with its output off. On
// the CPU, its threads are left unpinned.
std::expected<void, Error> Commit(OIDNDevice device, DeviceKind kind) {
  oidnSetDeviceInt(device, "verbose", 0);
  if (kind == DeviceKind::kCpu) {
    oidnSetDeviceBool(device, "setAffinity", false);
  }
  oidnCommitDevice(device);
  return CheckDevice(device, "create its device");
}

// Returns OIDN's format for `format`. It is undefined for an unknown
// format, which OIDN rejects.
OIDNFormat FormatOf(ImageFormat format) {
  if (format == ImageFormat::kFloat3) {
    return OIDN_FORMAT_FLOAT3;
  }
  return OIDN_FORMAT_UNDEFINED;
}

// Returns OIDN's quality for `quality`.
OIDNQuality QualityOf(Quality quality) {
  switch (quality) {
    case Quality::kDefault:
      return OIDN_QUALITY_DEFAULT;
    case Quality::kFast:
      return OIDN_QUALITY_FAST;
    case Quality::kBalanced:
      return OIDN_QUALITY_BALANCED;
    case Quality::kHigh:
      return OIDN_QUALITY_HIGH;
  }
  return OIDN_QUALITY_DEFAULT;
}

// Cast the owners' handles back to OIDN's types. The owners hold them as
// void*, so OIDN's header stays out of the bridge's header.
OIDNDevice AsDevice(void* UMBRA_NULLABLE device) {
  return static_cast<OIDNDevice>(device);
}
OIDNBuffer AsBuffer(void* UMBRA_NULLABLE buffer) {
  return static_cast<OIDNBuffer>(buffer);
}
OIDNFilter AsFilter(void* UMBRA_NULLABLE filter) {
  return static_cast<OIDNFilter>(filter);
}

}  // namespace

void Device::Release(void* device) { oidnReleaseDevice(AsDevice(device)); }

void Buffer::Release(void* buffer) { oidnReleaseBuffer(AsBuffer(buffer)); }

void Filter::Release(void* filter) { oidnReleaseFilter(AsFilter(filter)); }

std::expected<Device, Error> Device::CreateCpu(
    std::optional<machine::CpuCount> threads) {
  // NOLINTNEXTLINE(misc-misplaced-const): the handle is never reseated.
  const OIDNDevice created = oidnNewDevice(OIDN_DEVICE_TYPE_CPU);
  if (created == nullptr) {
    return std::unexpected(CreationError());
  }
  Device device(created);
  if (threads.has_value()) {
    // OIDN takes the count as an int, and a machine has fewer CPUs than an
    // int counts.
    oidnSetDeviceInt(created, "numThreads", static_cast<int>(threads->Value()));
  }
  return Commit(created, DeviceKind::kCpu).transform([&device] {
    return std::move(device);
  });
}

std::expected<Device, Error> Device::CreateCuda(identity::CudaOrdinal ordinal) {
  // OIDN reads the ordinal as an int, through a pointer.
  const int device_id = std::to_underlying(ordinal);
  // The default stream.
  // NOLINTNEXTLINE(misc-misplaced-const): the handle is never reseated.
  const cudaStream_t stream = nullptr;
  // NOLINTNEXTLINE(misc-misplaced-const): the handle is never reseated.
  const OIDNDevice created = oidnNewCUDADevice(&device_id, &stream, 1);
  if (created == nullptr) {
    return std::unexpected(CreationError());
  }
  Device device(created);
  return Commit(created, DeviceKind::kCuda).transform([&device] {
    return std::move(device);
  });
}

std::expected<void, Error> Device::Check(std::string_view what) const {
  return CheckDevice(AsDevice(handle_.get()), what);
}

int Device::threads() const {
  return oidnGetDeviceInt(AsDevice(handle_.get()), "numThreads");
}

Buffer Buffer::Create(const Device& device, quantity::Bytes size) {
  // NOLINTNEXTLINE(misc-misplaced-const): the handle is never reseated.
  const OIDNBuffer created =
      oidnNewBuffer(AsDevice(device.handle_.get()), size.Value());
  if (created == nullptr) {
    return {};
  }
  return Buffer(created);
}

void Buffer::Write(std::span<const float> values) {
  oidnWriteBuffer(AsBuffer(handle_.get()), 0, values.size_bytes(),
                  values.data());
}

void Buffer::Read(std::span<float> values) const {
  oidnReadBuffer(AsBuffer(handle_.get()), 0, values.size_bytes(),
                 values.data());
}

Filter Filter::Create(const Device& device, const char* type) {
  // NOLINTNEXTLINE(misc-misplaced-const): the handle is never reseated.
  const OIDNFilter created =
      oidnNewFilter(AsDevice(device.handle_.get()), type);
  if (created == nullptr) {
    return {};
  }
  return Filter(created);
}

void Filter::Enable(const char* name) {
  oidnSetFilterBool(AsFilter(handle_.get()), name, true);
}

void Filter::SetQuality(Quality quality) {
  oidnSetFilterInt(AsFilter(handle_.get()), "quality", QualityOf(quality));
}

void Filter::SetProgressMonitor(ProgressMonitor monitor,
                                void* UMBRA_NULLABLE user) {
  oidnSetFilterProgressMonitorFunction(AsFilter(handle_.get()), monitor, user);
}

void Filter::SetImage(const char* name, const Image& image) {
  // From offset 0 of the buffer; a row stride of 0 packs the rows.
  oidnSetFilterImage(
      AsFilter(handle_.get()), name,
      image.buffer == nullptr ? nullptr : AsBuffer(image.buffer->handle_.get()),
      FormatOf(image.format), image.width, image.height, 0,
      image.pixel_stride.Value(), 0);
}

void Filter::Commit() { oidnCommitFilter(AsFilter(handle_.get())); }

void Filter::Execute() { oidnExecuteFilter(AsFilter(handle_.get())); }

}  // namespace umbra::base::bridge::oidn
