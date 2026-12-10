// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The process's Embree device, its errors and its ISA. See
// include/umbra/ext/embree/embree.h for the bridge, and
// src/device/cpu/trace.h for how the CPU device traces with Embree.
//
// How:
//
// 1. Initialize creates one device with Embree's default configuration,
//    once; a second call finds it made.
// 2. Every error Embree raises on it goes to umbra's log as the embree
//    component, besides staying on the device for CheckBuild to read.
// 3. BuildError and CheckBuild read the device's error on the calling
//    thread, which reading clears, and turn it into kResourceExhausted
//    when Embree ran out of memory, kUnavailable otherwise.
// 4. NativeIsa asks the device whether it handles 16-ray packets natively,
//    which only its AVX-512 kernels do; on arm64 it is always 2xNEON.

#include "umbra/ext/embree/embree.h"

#include <embree4/rtcore_device.h>

#include <expected>
#include <format>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/handle_owner.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/ext/embree/errors.h"
#include "umbra/ext/embree/owners.h"

namespace umbra::ext::embree {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::core::LogComponent;
using ::umbra::core::LogLevel;

// The process's Embree device, released at exit.
core::HandleOwner<RTCDevice, rtcReleaseDevice>& OwnedDevice() {
  static core::HandleOwner<RTCDevice, rtcReleaseDevice> device;
  return device;
}

// The device's error function: every error Embree reports.
void LogError(void* /*user*/, RTCError code, const char* const message) {
  if (code == RTC_ERROR_NONE) {
    return;
  }
  core::Log(LogLevel::kError, LogComponent::kEmbree,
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
  // Embree catches what it throws, std::bad_alloc included, and records
  // it as RTC_ERROR_OUT_OF_MEMORY.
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

}  // namespace umbra::ext::embree
