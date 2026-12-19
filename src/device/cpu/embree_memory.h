// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device counts the bytes that Embree allocates for it: its BVHs,
// and what Embree keeps beside them.
// include/umbra/contract/metric/commit_figures.h says what a device counts, and
// why.
//
// The process has one Embree device
// (include/umbra/base/bridge/embree/embree.h). Every CPU device builds its BVHs
// with it. Embree reports every allocation and free to one memory monitor
// function, on the thread that makes it.
//
// The monitor charges each allocation to the device whose arena the calling
// thread is in. That works for two reasons:
//
// - A CPU device builds and releases every BVH on the threads of its arena
//   (src/device/cpu/arena.h).
// - A thread is in one arena at a time. The arena's observer points the
//   thread at the device's account as the thread enters, and away as it
//   leaves.
//
// oneTBB tells an observer that a thread leaves its arena only while the
// observer observes. A pool thread still in a device's arena as the device
// goes is never told. That thread stays pointed at the account. So a thread
// names its account by a number, not an address. The monitor charges an
// allocation only to an account still alive. A pool thread of a gone
// device's arena may later allocate through Embree, in another arena or in
// none. The gone device's account is never written.

#pragma once

#include <embree4/rtcore_device.h>

#include <atomic>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// The bytes that Embree holds for one CPU device: what the threads of its
// arena allocated through Embree, less what they freed.
class EmbreeMemory {
 public:
  // An account of no bytes. Embree may charge it until it goes.
  EmbreeMemory();
  EmbreeMemory(const EmbreeMemory&) = delete;
  EmbreeMemory& operator=(const EmbreeMemory&) = delete;
  EmbreeMemory(EmbreeMemory&&) = delete;
  EmbreeMemory& operator=(EmbreeMemory&&) = delete;
  // Once the destructor returns, no thread charges the account.
  ~EmbreeMemory();

  // The number that names the account to the threads charged to it. It is
  // never 0, and never another account's, even a gone one's.
  [[nodiscard]] std::uint64_t id() const { return id_; }

  // The bytes held now. It is 0 when frees outnumber allocations, as when
  // a BVH built before the account existed is freed.
  [[nodiscard]] base::quantity::Bytes bytes() const;

  // Counts `bytes` allocated, or freed when negative. Callable from any
  // thread at once.
  // NOLINTNEXTLINE(umbra-unit-parameter): Embree's signed count of bytes.
  void Add(std::int64_t bytes);

 private:
  // See id().
  std::uint64_t id_;
  // The sum of what Add counted, in bytes. Relaxed: it orders nothing else.
  std::atomic<std::int64_t> bytes_{0};
};

// Charges what Embree allocates and frees on the calling thread to
// `account`, from now on, for as long as the account lives. With a null
// account, or once the account has gone, Embree's memory is not counted.
void ChargeThreadTo(EmbreeMemory* UMBRA_NULLABLE account);

// Sets the memory monitor of Embree's `device`, the process's, once for the
// process. Later calls do nothing, and so does a null device. Every
// allocation that Embree makes is then charged as ChargeThreadTo says.
void MonitorEmbreeMemory(RTCDevice UMBRA_NULLABLE device);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
