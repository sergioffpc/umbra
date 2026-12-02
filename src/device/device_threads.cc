// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How OnEachDevice runs work on every device.
//
// 1. One std::jthread per device, each configuring its floating point
//    and taking the name "device-<n>", n the device's index, then writing the
//    work's result into that device's slot of a vector sized beforehand, so
//    that no thread touches another's result.
// 2. The threads are joined, all of them, before any result is read: a
//    device that fails does not cut short the others.
// 3. The results are read in the devices' order, and the first error is
//    returned with its device's name.

#include "umbra/device/device_threads.h"

#include <expected>
#include <format>
#include <ranges>
#include <span>
#include <thread>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/thread_setup.h"
#include "umbra/device/device.h"

namespace umbra::device {

namespace {

// The result of `work` on each device of `devices`, in their order, each
// run on a host thread of its own whose floating point is configured
// first; once all are done.
std::vector<std::expected<void, core::Error>> RunOnThreads(
    std::span<Device* const> devices, const DeviceWork& work) {
  std::vector<std::expected<void, core::Error>> results(devices.size());
  std::vector<std::jthread> threads;
  threads.reserve(devices.size());
  for (const auto& [index, device, result] :
       std::views::zip(std::views::iota(0UZ), devices, results)) {
    threads.emplace_back([&work, index, device, &result] {
      core::ConfigureThread(std::format("device-{}", index));
      result = work(*device);
    });
  }
  // Joins every thread.
  threads.clear();
  return results;
}

}  // namespace

std::expected<void, core::Error> OnEachDevice(std::span<Device* const> devices,
                                              const DeviceWork& work) {
  const std::vector<std::expected<void, core::Error>> results =
      RunOnThreads(devices, work);
  for (const auto& [device, result] : std::views::zip(devices, results)) {
    if (!result.has_value()) {
      return std::unexpected(core::Error(
          result.error().code(), std::format("device {}: {}", device->name(),
                                             result.error().message())));
    }
  }
  return {};
}

}  // namespace umbra::device
