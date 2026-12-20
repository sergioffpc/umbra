// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The process's Embree device, its errors and its ISA. See
// include/umbra/base/bridge/embree/embree.h for the bridge, and
// src/device/cpu/trace.h for how the CPU device traces with Embree.
//
// How:
// 1. Initialize creates one Embree device with Embree's default
//    configuration. A second call finds the Embree device made.
// 2. Every error Embree raises on the Embree device goes to umbra's log, as
//    the embree component. The error also stays on the Embree device for
//    CheckBuild to read.
// 3. BuildError and CheckBuild read the error on the calling thread, which
//    reading clears. They turn it into kResourceExhausted when Embree ran out
//    of memory, and into kUnavailable otherwise.
// 4. NativeIsa asks the Embree device whether it handles 16-ray packets
//    natively. Only its AVX-512 kernels do. On arm64 the ISA is always
//    2xNEON.

#include "umbra/base/bridge/embree/embree.h"

#include <embree4/rtcore_device.h>

#include <expected>
#include <format>
#include <string_view>

#include "umbra/base/bridge/embree/errors.h"
#include "umbra/base/bridge/embree/owners.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"

namespace umbra::base::bridge::embree {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::diagnostic::LogComponent;
using ::umbra::base::diagnostic::LogLevel;

// The owner of the process's Embree device. A static, it releases the
// Embree device at exit.
core::HandleOwner<RTCDevice, rtcReleaseDevice>& OwnedDevice() {
  static core::HandleOwner<RTCDevice, rtcReleaseDevice> device;
  return device;
}

// The Embree device's error function. It logs every error Embree reports,
// with Embree's text for the code and its message.
void LogError(void* /*user*/, RTCError code, const char* const message) {
  if (code == RTC_ERROR_NONE) {
    return;
  }
  diagnostic::Log(LogLevel::kError, LogComponent::kEmbree,
                  std::format("{}: {}", rtcGetErrorString(code),
                              message == nullptr ? std::string_view()
                                                 : std::string_view(message)));
}

}  // namespace

std::expected<void, Error> Initialize() {
  auto& device = OwnedDevice();
  if (device.get() != nullptr) {
    return {};
  }
  // NOLINTNEXTLINE(misc-misplaced-const): the handle is never reseated.
  const RTCDevice created = rtcNewDevice(nullptr);
  if (created == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("Embree: cannot create the device: {}",
                          rtcGetErrorString(rtcGetDeviceError(nullptr)))));
  }
  rtcSetDeviceErrorFunction(created, LogError, nullptr);
  device.reset(created);
  // Embree's version as one number, major·10000 + minor·100 + patch.
  const auto version =
      rtcGetDeviceProperty(created, RTC_DEVICE_PROPERTY_VERSION);
  UMBRA_LOG_DEBUG(kEmbree, "Embree {}.{}.{}", version / 10000,
                  version / 100 % 100, version % 100);
  return {};
}

RTCDevice UMBRA_NULLABLE ProcessDevice() { return OwnedDevice().get(); }

Error BuildError(RTCError code, std::string_view what) {
  // Embree catches what it throws, std::bad_alloc included. It records a
  // std::bad_alloc as RTC_ERROR_OUT_OF_MEMORY.
  return {
      code == RTC_ERROR_OUT_OF_MEMORY ? ErrorCode::kResourceExhausted
                                      : ErrorCode::kUnavailable,
      std::format("Embree cannot build {}: {}", what, rtcGetErrorString(code))};
}

Error BuildError(RTCDevice device, std::string_view what) {
  return BuildError(rtcGetDeviceError(device), what);
}

std::expected<void, Error> CheckBuild(RTCDevice device, std::string_view what) {
  const RTCError code = rtcGetDeviceError(device);
  if (code == RTC_ERROR_NONE) {
    return {};
  }
  return std::unexpected(BuildError(code, what));
}

std::string_view NativeIsa() {
  // NOLINTNEXTLINE(misc-misplaced-const): the handle is never reseated.
  const RTCDevice device = OwnedDevice().get();
  if (device == nullptr) {
    return "none";
  }
#ifdef __aarch64__
  // 2xNEON is the only set of kernels umbra builds Embree with on arm64.
  return "2xNEON";
#else
  if (rtcGetDeviceProperty(device,
                           RTC_DEVICE_PROPERTY_NATIVE_RAY16_SUPPORTED) != 0) {
    return "AVX-512";
  }
  return "AVX2";
#endif
}

}  // namespace umbra::base::bridge::embree
