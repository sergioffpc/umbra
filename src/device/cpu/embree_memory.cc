// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The memory monitor that charges Embree's allocations to the CPU device
// whose arena makes them. See src/device/cpu/embree_memory.h for why.
//
// How:
//
// 1. Every account alive is in one table, by its number, which a new
//    account takes from a counter that never goes back; an account leaves
//    the table as it goes, under the table's lock.
// 2. Each thread has one account number, 0 for none until an arena's
//    observer sets it to its device's account's.
// 3. Embree calls the monitor with the bytes of each allocation, before it
//    allocates, and with their negative when it frees them or the
//    allocation fails; the monitor looks the calling thread's account up
//    in the table, under its lock, and adds them to it, if it is still
//    there; it never refuses an allocation.
// 4. The monitor is set once, by the first CPU device made with Embree
//    initialized.

#include "embree_memory.h"

#include <embree4/rtcore_device.h>
#include <sys/types.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>

#include "umbra/core/safety.h"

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

// The process's accounts, never destroyed: Embree may free on a oneTBB
// pool thread as the process exits, after the static objects are destroyed.
Accounts& LiveAccounts() {
  // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): never freed, as above.
  static auto* const kAccounts = new Accounts();
  return *kAccounts;
}

// The number of the account the calling thread's Embree allocations are
// charged to; 0 for none.
std::uint64_t& ThreadAccount() {
  thread_local std::uint64_t account = 0;
  return account;
}

// Embree's memory monitor: charges `bytes`, allocated or freed when
// negative, to the calling thread's account, if it is still alive, and
// lets every allocation go ahead.
// NOLINTNEXTLINE(umbra-predicate-name, umbra-bool-parameter): Embree's API.
bool Charge(void* /*user*/, ssize_t bytes, bool /*post*/) {
  const std::uint64_t account = ThreadAccount();
  if (account == 0) {
    return true;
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

std::uint64_t EmbreeMemory::bytes() const {
  return static_cast<std::uint64_t>(
      std::max<std::int64_t>(bytes_.load(std::memory_order_relaxed), 0));
}

void EmbreeMemory::Add(std::int64_t bytes) {
  bytes_.fetch_add(bytes, std::memory_order_relaxed);
}

void ChargeThreadTo(EmbreeMemory* UMBRA_NULLABLE account) {
  ThreadAccount() = account == nullptr ? 0 : account->id();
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
