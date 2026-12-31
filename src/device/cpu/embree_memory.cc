// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The memory monitor, which charges each allocation of Embree to the CPU device
// that it is for. src/device/cpu/embree_memory.h says how the device is found.
//
// How:
//
// 1. A table holds every account alive, by its number. A new account takes the
//    next number of a counter that never goes back. An account leaves the table
//    as it goes. A lock guards the table.
// 2. Each thread has a number of its own, that of the account it is charged to.
//    It is 0, for none, until an arena's observer sets it.
// 3. Embree calls the monitor before it allocates, with the count of bytes. It
//    calls it again with the negative count when it frees them, or when the
//    allocation fails.
// 4. The monitor takes the table's lock, and looks up the number of the calling
//    thread. When the account is there, the monitor adds the bytes to it. The
//    lock also keeps the account from going meanwhile.
// 5. The monitor tells Embree to go ahead, unless SetEmbreeAllocations has
//    it refuse. A refused allocation is not made, so the account does not
//    count it. Embree then fails as out of memory. Frees always go ahead.
//
// The monitor belongs to Embree's device, of which the process has one. So the
// first CPU device that finds Embree initialized sets the monitor, and the
// others find it set.

#include "embree_memory.h"

#include <embree4/rtcore_device.h>
#include <sys/types.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::device::cpu::internal {
namespace {

// The accounts alive, by number.
struct Accounts {
  // Guards the table.
  std::mutex mutex;
  std::unordered_map<std::uint64_t, EmbreeMemory*> live UMBRA_GUARDED_BY(mutex);
  // The number the next account takes.
  std::uint64_t next UMBRA_GUARDED_BY(mutex) = 1;
};

// The process's accounts, never destroyed. Embree may free on a oneTBB pool
// thread as the process exits, after the static objects are destroyed.
Accounts& LiveAccounts() {
  // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): never freed, as above.
  static auto* const kAccounts = new Accounts();
  return *kAccounts;
}

// The number of the account that the calling thread's Embree allocations
// are charged to. 0 means none.
std::uint64_t& ThreadAccount() {
  thread_local std::uint64_t account = 0;
  return account;
}

// Whether the monitor refuses the allocations charged to an account. Relaxed:
// it orders nothing else.
std::atomic<EmbreeAllocations>& Allocations() {
  static std::atomic<EmbreeAllocations> allocations{
      EmbreeAllocations::kAllowed};
  return allocations;
}

// Embree's memory monitor. It charges `bytes` to the calling thread's
// account, if the account is still alive. Negative bytes are freed. It
// lets every allocation go ahead, unless SetEmbreeAllocations refuses them.
// NOLINTNEXTLINE(custom-umbra-predicate-name): Embree's API.
bool Charge(void* /*user*/, ssize_t bytes,
            // NOLINTNEXTLINE(custom-umbra-bool-parameter): Embree's API.
            bool /*post*/) {
  const std::uint64_t account = ThreadAccount();
  if (account == 0) {
    return true;
  }
  if (bytes > 0 && Allocations().load(std::memory_order_relaxed) ==
                       EmbreeAllocations::kRefused) {
    return false;
  }
  Accounts& accounts = LiveAccounts();
  const std::scoped_lock lock(accounts.mutex);
  if (const auto found = accounts.live.find(account);
      found != accounts.live.end()) {
    found->second->Add(bytes);
  }
  return true;
}

}  // namespace

EmbreeMemory::EmbreeMemory() {
  Accounts& accounts = LiveAccounts();
  const std::scoped_lock lock(accounts.mutex);
  id_ = accounts.next++;
  accounts.live.emplace(id_, this);
}

EmbreeMemory::~EmbreeMemory() {
  Accounts& accounts = LiveAccounts();
  const std::scoped_lock lock(accounts.mutex);
  accounts.live.erase(id_);
}

base::quantity::Bytes EmbreeMemory::bytes() const {
  return base::quantity::Bytes(static_cast<std::uint64_t>(
      std::max<std::int64_t>(bytes_.load(std::memory_order_relaxed), 0)));
}

// NOLINTNEXTLINE(custom-umbra-unit-parameter): Embree's signed count of bytes.
void EmbreeMemory::Add(std::int64_t bytes) {
  bytes_.fetch_add(bytes, std::memory_order_relaxed);
}

void ChargeThreadTo(EmbreeMemory* UMBRA_NULLABLE account) {
  ThreadAccount() = account == nullptr ? 0 : account->id();
}

void SetEmbreeAllocations(EmbreeAllocations allocations) {
  Allocations().store(allocations, std::memory_order_relaxed);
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
