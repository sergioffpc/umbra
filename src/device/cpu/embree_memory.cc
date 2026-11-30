// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The memory monitor that charges Embree's allocations to the CPU device
// whose arena makes them. See src/device/cpu/embree_memory.h for why.
//
// How:
//
// 1. Each thread has one account pointer, null until an arena's observer
//    points it at its device's account.
// 2. Embree calls the monitor with the bytes of each allocation, before it
//    allocates, and with their negative when it frees them or the
//    allocation fails; the monitor adds them to the calling thread's
//    account, if any, and never refuses an allocation.
// 3. The monitor is set once, by the first CPU device made with Embree
//    initialized.

#include "embree_memory.h"

#include <embree4/rtcore_device.h>
#include <sys/types.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>

#include "umbra/core/safety.h"

namespace umbra::device::cpu::internal {
namespace {

// An account Embree's allocations may be charged to: none when null.
using Account = EmbreeMemory* UMBRA_NULLABLE;

// The account the calling thread's Embree allocations are charged to.
Account& ThreadAccount() {
  thread_local Account account = nullptr;
  return account;
}

// Embree's memory monitor: charges `bytes`, allocated or freed when
// negative, to the calling thread's account, and lets every allocation go
// ahead.
// NOLINTNEXTLINE(umbra-predicate-name, umbra-bool-parameter): Embree's API.
bool Charge(void* /*user*/, ssize_t bytes, bool /*post*/) {
  if (const Account account = ThreadAccount(); account != nullptr) {
    account->Add(bytes);
  }
  return true;
}

}  // namespace

std::uint64_t EmbreeMemory::bytes() const {
  return static_cast<std::uint64_t>(
      std::max<std::int64_t>(bytes_.load(std::memory_order_relaxed), 0));
}

void EmbreeMemory::Add(std::int64_t bytes) {
  bytes_.fetch_add(bytes, std::memory_order_relaxed);
}

void ChargeThreadTo(EmbreeMemory* UMBRA_NULLABLE account) {
  ThreadAccount() = account;
}

void MonitorEmbreeMemory(RTCDevice UMBRA_NULLABLE device) {
  if (device == nullptr) {
    return;
  }
  static std::once_flag monitored;
  std::call_once(monitored, [device] {
    rtcSetDeviceMemoryMonitorFunction(device, Charge, nullptr);
  });
}

}  // namespace umbra::device::cpu::internal
