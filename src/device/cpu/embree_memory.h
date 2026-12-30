// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Counts the bytes that Embree allocates for each CPU device. They are the
// bytes of the device's BVHs, and of what Embree keeps beside them. The run
// reports them with the rest of the device's memory
// (include/umbra/contract/metric/commit_figures.h).
//
// The problem. Embree builds the BVHs, and allocates their memory by itself. It
// reports each allocation, by calling a function that umbra gives it, the
// memory monitor. But the report does not say whose memory it is. A process has
// one Embree device, the object through which it uses Embree
// (include/umbra/base/bridge/embree/embree.h). On a machine of several NUMA
// nodes, every CPU device builds its BVHs with that same Embree device. So
// Embree cannot tell cpu0's bytes from cpu1's.
//
// The solution. Embree calls the monitor on the very thread that allocates, and
// the thread tells the device apart. While a device lives, it builds and
// releases its BVHs in its own arena, and a thread is in one arena at a time
// (src/device/cpu/arena.h). So each device has an account, a count of bytes. A
// thread that enters the arena notes the device's account, and the monitor adds
// the bytes to the account that the calling thread noted:
//
//    thread A, in cpu0's arena:  + 4096 bytes  ──▶  account of cpu0
//    thread B, in cpu1's arena:  + 512 bytes   ──▶  account of cpu1
//    thread A, in cpu0's arena:  − 4096 bytes  ──▶  account of cpu0
//    thread C, in no arena:      + 256 bytes   ──▶  not counted
//
// When the device goes. A thread that leaves an arena stops noting its account,
// because the arena's observer tells it to. But the observer goes with the
// device. A thread that is still in the arena at that moment is never told, and
// goes on noting the account of a device that is gone. If the note were the
// address of the account, the thread's next allocation through Embree would
// write to freed memory. So the note is a number. No two accounts ever have the
// same number, and the monitor looks the number up among the accounts that are
// alive. The number of a gone account is not there, and nothing is written.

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

  // The number of the account, which a thread notes to have its bytes charged
  // to it. It is never 0, and no other account ever has it, not even after this
  // one goes.
  [[nodiscard]] std::uint64_t id() const { return id_; }

  // The bytes held now. It is 0 when frees outnumber allocations, as when
  // a BVH built before the account existed is freed.
  [[nodiscard]] base::quantity::Bytes bytes() const;

  // Counts `bytes` allocated, or freed when negative. Callable from any
  // thread at once.
  // NOLINTNEXTLINE(custom-umbra-unit-parameter): Embree's signed byte count.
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

// Whether the memory monitor lets Embree's allocations go ahead.
enum class EmbreeAllocations : std::uint8_t {
  // Every allocation goes ahead, as it does in a render.
  kAllowed,
  // Every allocation charged to an account is refused, as when the memory is
  // full. Embree then fails with RTC_ERROR_OUT_OF_MEMORY, and the account
  // does not count the bytes refused.
  kRefused,
};

// Has the memory monitor allow or refuse the allocations that Embree charges to
// an account, from now on, for the whole process. It is kAllowed until a call
// says otherwise. The tests refuse them, to see what a CPU device does when it
// runs out of memory.
void SetEmbreeAllocations(EmbreeAllocations allocations);

// Sets the memory monitor of Embree's `device`, the process's, once for the
// process. Later calls do nothing, and so does a null device. Every
// allocation that Embree makes is then charged as ChargeThreadTo says.
void MonitorEmbreeMemory(RTCDevice UMBRA_NULLABLE device);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
