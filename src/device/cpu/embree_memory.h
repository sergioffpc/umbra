// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device counts the bytes Embree allocates for it: its BVHs and
// what Embree keeps beside them (see include/umbra/device/commit_figures.h
// for what a device counts, and why).
//
// The process has one Embree device (include/umbra/ext/embree/embree.h),
// which every CPU device builds its BVHs with, and Embree reports every
// allocation and free of it to one memory monitor function, on the thread
// that makes it. Every BVH of a CPU device is built and released on the
// threads of its arena (src/device/cpu/arena.h), and a thread is in one
// arena at a time, so the monitor charges each allocation to the device
// whose arena the calling thread is in: the arena's observer points the
// thread at the device's account as it enters, and away as it leaves.

#ifndef UMBRA_DEVICE_CPU_EMBREE_MEMORY_H_
#define UMBRA_DEVICE_CPU_EMBREE_MEMORY_H_

#include <embree4/rtcore_device.h>

#include <atomic>
#include <cstdint>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// The bytes Embree holds for one CPU device: what the threads of its
// arena allocated through Embree, less what they freed.
class EmbreeMemory {
 public:
  // The bytes held now; 0 should frees outnumber allocations, as when a
  // BVH built before the account existed is freed.
  [[nodiscard]] std::uint64_t bytes() const;

  // Counts `bytes` allocated, or freed when negative. Callable from any
  // thread at once.
  void Add(std::int64_t bytes);

 private:
  // The sum of what Add counted. Relaxed: it orders nothing else.
  std::atomic<std::int64_t> bytes_{0};
};

// Charges what Embree allocates and frees on the calling thread to
// `account`, from now on; to no account when null, and Embree's memory is
// then not counted.
void ChargeThreadTo(EmbreeMemory* UMBRA_NULLABLE account);

// Sets the memory monitor of Embree's `device`, the process's, once for
// the process: later calls do nothing, and so does a null device. Every
// allocation Embree makes is then charged as ChargeThreadTo says.
void MonitorEmbreeMemory(RTCDevice UMBRA_NULLABLE device);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_CPU_EMBREE_MEMORY_H_
