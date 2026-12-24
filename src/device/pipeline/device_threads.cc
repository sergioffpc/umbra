// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How OnEachDevice runs work on every device.
//
// 1. OnEachDevice starts one std::jthread per device. Each thread:
//    a. sets itself up, and takes the name "device-<n>", with n the device's
//       position, from 0;
//    b. runs the work, and writes the result into the device's slot of a vector
//       that has its full size already. Each thread writes a slot of its own,
//       so the threads need no lock.
// 2. OnEachDevice joins every thread before it reads any result. A device that
//    fails does not cut short the others.
// 3. OnEachDevice reads the results in the devices' order. It returns the first
//    error, with its device's name.

#include "umbra/device/pipeline/device_threads.h"

#include <expected>
#include <format>
#include <ranges>
#include <span>
#include <thread>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::device::pipeline {

namespace {

// Runs `work` on each device of `devices`, each on a host thread of its own
// that is set up first. Returns the results in the devices' order, once all are
// done.
std::vector<std::expected<void, base::core::Error>> RunOnThreads(
    std::span<Device* const> devices, const DeviceWork& work) {
  std::vector<std::expected<void, base::core::Error>> results(devices.size());
  std::vector<std::jthread> threads;
  threads.reserve(devices.size());
  for (const auto& [index, device, result] :
       std::views::zip(std::views::iota(0UZ), devices, results)) {
    threads.emplace_back([&work, index, device, &result] {
      base::thread::ConfigureThread(std::format("device-{}", index));
      result = work(*device);
    });
  }
  // Joins every thread.
  threads.clear();
  return results;
}

}  // namespace

std::expected<void, base::core::Error> OnEachDevice(
    std::span<Device* const> devices, const DeviceWork& work) {
  const std::vector<std::expected<void, base::core::Error>> results =
      RunOnThreads(devices, work);
  for (const auto& [device, result] : std::views::zip(devices, results)) {
    if (!result.has_value()) {
      return std::unexpected(base::core::Error(
          result.error().code(), std::format("device {}: {}", device->name(),
                                             result.error().message())));
    }
  }
  return {};
}

}  // namespace umbra::device::pipeline
