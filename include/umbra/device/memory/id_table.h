// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device holds of the prims committed to it, by id, and how the ids
// of a change set apply to it
// (docs/adr/0013-devices-render-from-their-own-memory.md). This file owns
// how a change set's ids apply to what a device holds.
// include/umbra/contract/prim/change_set.h holds the change set, and says why
// prims are named by dense ids.
//
// Every device applies a change set's ids by the same rules. The CPU and GPU
// devices word the status they return as
// include/umbra/device/memory/held_prims.h does. This file is header-only,
// since the GPU module links no umbra module and uses it too.
//
// A device keeps the prims of each kind in a table indexed by id. Ids are
// dense, so the table is a vector of slots, one per id below the kind's
// count. It finds a prim in O(1), with no hashing. Each slot owns its value
// through a pointer of its own. Growing the table moves the pointers, and
// never the values. A device may thus keep the address of what it holds
// across commits, until the id is removed.
//
// The ids of a change set apply in an order that makes the reuse of ids
// sound:
//
// 1. Removals first. A removed id is freed, and the device drops what it
//    built from the prim.
// 2. Updates next. Each update names an id still held after the removals,
//    and each id once. An update thus never lands on a prim just removed.
//    Nor does it apply twice, in an order that nobody chose.
// 3. Additions last. Each addition names a free id. A fresh value is made
//    in each slot, for the device to fill.
//
// An id that breaks these rules means that the render delegate and the
// device disagree on what the device holds. The device would then render the
// wrong prim. The first such id is returned as an IdError, and the device
// fails its commit with it. The CPU and GPU devices word it alike
// (include/umbra/device/memory/held_prims.h).

#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::memory {

// Why an id does not apply to a table. Each is a disagreement between the
// render delegate and a device on which prims the device holds.
enum class IdFault : std::uint8_t {
  // The id is not below the number of ids of its kind, or not below the
  // table's size.
  kOutOfRange,
  // The id is removed, and not held.
  kRemovedNotHeld,
  // The id is updated, and not held, or removed by the same change set.
  kUpdatedNotHeld,
  // The id is updated twice by the same change set.
  kUpdatedTwice,
  // The id is added, and already held.
  kAddedHeld,
  // The id is held, and not below the number of ids the table shrinks to.
  kHeldOutOfRange,
};

// The id that does not apply, and why.
struct IdError {
  // Which rule of the change set the id breaks. A device names the rule in
  // the error it fails the commit with
  // (include/umbra/device/memory/held_prims.h).
  IdFault fault = IdFault::kOutOfRange;
  // The id, as its integer. The caller names the kind.
  std::uint32_t id = 0;
};

// Whether an id, or every id of a change set, applies. It is empty when the
// ids apply, and the first IdError when they do not.
using IdStatus = std::expected<void, IdError>;

// The prims of one kind that a device holds, by id. The table holds a value
// of T for each held id, among the ids it has room for (Reserve). A value
// stays at the same address until its id is removed. What the table does
// with the other ids does not move it.
template <typename T, typename Id>
class IdTable {
 public:
  IdTable() = default;
  // A deep copy. Each value held is copied into a slot of its own, so the
  // copy and the original never share a value. A device can apply a change
  // set to a copy, and keep the original if the change set fails.
  IdTable(const IdTable& other)
    requires std::copy_constructible<T>
      : slots_(other.slots_.size()) {
    for (std::size_t index = 0; index < slots_.size(); ++index) {
      if (const std::unique_ptr<T>& held = other.slots_.at(index);
          held != nullptr) {
        slots_.at(index) = std::make_unique<T>(*held);
      }
    }
  }
  // A deep copy, as the copy constructor makes.
  IdTable& operator=(const IdTable& other)
    requires std::copy_constructible<T>
  {
    if (this != &other) {
      IdTable copy(other);
      slots_ = std::move(copy.slots_);
    }
    return *this;
  }
  IdTable(IdTable&&) noexcept = default;
  IdTable& operator=(IdTable&&) noexcept = default;
  ~IdTable() = default;

  // Makes room for every id below `count`. It never shrinks. Every value
  // held stays at its address.
  void Reserve(contract::prim::IdCount<Id> count) {
    if (count.Value() > slots_.size()) {
      slots_.resize(count.Value());
    }
  }

  // Whether the table holds `key`. It is false for an id the table has no
  // room for.
  [[nodiscard]] bool Contains(Id key) const { return Find(key) != nullptr; }

  // What the table holds under `key`. It is null when the table holds
  // nothing there, or has no room for `key`. The pointer stays valid until
  // `key` is removed or the table is cleared.
  [[nodiscard]] T* UMBRA_NULLABLE Find(Id key) UMBRA_LIFETIMEBOUND {
    const auto index = std::to_underlying(key);
    return index < slots_.size() ? slots_.at(index).get() : nullptr;
  }
  [[nodiscard]] const T* UMBRA_NULLABLE Find(Id key) const UMBRA_LIFETIMEBOUND {
    const auto index = std::to_underlying(key);
    return index < slots_.size() ? slots_.at(index).get() : nullptr;
  }

  // Holds `value` under `key`. The table must have room for `key`, and `key`
  // must be free. Fails with kOutOfRange or kAddedHeld, and then the table
  // holds what it held.
  [[nodiscard]] IdStatus Add(Id key, T value) {
    const auto index = std::to_underlying(key);
    if (index >= slots_.size()) {
      return std::unexpected(
          IdError{.fault = IdFault::kOutOfRange, .id = index});
    }
    std::unique_ptr<T>& slot = slots_.at(index);
    if (slot != nullptr) {
      return std::unexpected(
          IdError{.fault = IdFault::kAddedHeld, .id = index});
    }
    slot = std::make_unique<T>(std::move(value));
    return {};
  }

  // Drops what the table holds under `key`, and frees the id. `key` must be
  // held. Fails with kOutOfRange or kRemovedNotHeld.
  [[nodiscard]] IdStatus Remove(Id key) {
    const auto index = std::to_underlying(key);
    if (index >= slots_.size()) {
      return std::unexpected(
          IdError{.fault = IdFault::kOutOfRange, .id = index});
    }
    std::unique_ptr<T>& slot = slots_.at(index);
    if (slot == nullptr) {
      return std::unexpected(
          IdError{.fault = IdFault::kRemovedNotHeld, .id = index});
    }
    slot.reset();
    return {};
  }

  // Makes room for the ids below `count` only, when the table holds none of
  // the others. Otherwise it keeps what it holds, and fails with
  // kHeldOutOfRange and the first such id. It follows a kind's id count when
  // the count drops.
  [[nodiscard]] IdStatus Shrink(contract::prim::IdCount<Id> count) {
    for (std::size_t index = count.Value(); index < slots_.size(); ++index) {
      if (slots_.at(index) != nullptr) {
        return std::unexpected(IdError{
            .fault = IdFault::kHeldOutOfRange,
            .id = static_cast<std::uint32_t>(index),
        });
      }
    }
    if (count.Value() < slots_.size()) {
      slots_.resize(count.Value());
    }
    return {};
  }

  // Calls `visit` with each id the table holds and its value, in increasing
  // order of id.
  template <typename Visit>
  void ForEach(const Visit& visit) const {
    for (std::size_t index = 0; index < slots_.size(); ++index) {
      if (const std::unique_ptr<T>& held = slots_.at(index); held != nullptr) {
        visit(Id{static_cast<std::uint32_t>(index)}, *held);
      }
    }
  }

  // Drops everything, and the room for every id.
  void Clear() { slots_.clear(); }

 private:
  // One slot per id the table has room for, by id. A slot is null when the
  // id is free. Otherwise it is the value held under the id, at an address
  // of its own.
  std::vector<std::unique_ptr<T>> slots_;
};

// The id of a prim that a change set adds, updates or removes. It is the
// view's own id. For an updated prototype, it is the id of the prototype
// that the update carries.
template <typename View>
[[nodiscard]] constexpr auto IdOf(const View& view) {
  return view.id;
}
// See the overload above.
[[nodiscard]] constexpr contract::prim::PrototypeId IdOf(
    const contract::prim::UpdatedPrototype& updated) {
  return updated.prototype.id;
}

namespace internal {

// Fails with kOutOfRange when `key` is not below `count`, the id count of
// its kind. The table checks only its own size, which Reserve never
// shrinks. So the count is checked apart.
template <typename Id>
IdStatus CheckBelow(Id key, contract::prim::IdCount<Id> count) {
  const auto index = std::to_underlying(key);
  if (index >= count.Value()) {
    return std::unexpected(IdError{.fault = IdFault::kOutOfRange, .id = index});
  }
  return {};
}

// Drops the ids `removed` from `table`. The table must hold them, and each
// must be below `count`. This is step 1 of ApplyIds.
template <typename T, typename Id>
IdStatus RemoveIds(std::span<const Id> removed,
                   contract::prim::IdCount<Id> count, IdTable<T, Id>& table) {
  for (const Id key : removed) {
    if (auto done =
            CheckBelow(key, count).and_then([&] { return table.Remove(key); });
        !done.has_value()) {
      return done;
    }
  }
  return {};
}

// Checks that `table` holds each id of `updated`, each below `count`, and
// that no id comes twice. This is step 2 of ApplyIds. It changes nothing,
// since the device fills the values of the updated ids itself.
template <typename View, typename T, typename Id>
IdStatus CheckUpdated(std::span<const View> updated,
                      contract::prim::IdCount<Id> count,
                      const IdTable<T, Id>& table) {
  std::vector<std::uint32_t> ids;
  ids.reserve(updated.size());
  for (const View& view : updated) {
    const Id key = IdOf(view);
    const auto index = std::to_underlying(key);
    if (auto below = CheckBelow(key, count); !below.has_value()) {
      return below;
    }
    if (!table.Contains(key)) {
      return std::unexpected(
          IdError{.fault = IdFault::kUpdatedNotHeld, .id = index});
    }
    ids.push_back(index);
  }
  // Once the ids are sorted, two updates of one id are neighbors.
  std::ranges::sort(ids);
  if (const auto twice = std::ranges::adjacent_find(ids); twice != ids.end()) {
    return std::unexpected(
        IdError{.fault = IdFault::kUpdatedTwice, .id = *twice});
  }
  return {};
}

// Holds each id of `added` in `table`, with a value of T made anew. The
// table must not hold the id yet, and each id must be below `count`. This
// is step 3 of ApplyIds.
template <typename View, typename T, typename Id>
IdStatus AddIds(std::span<const View> added, contract::prim::IdCount<Id> count,
                IdTable<T, Id>& table) {
  for (const View& view : added) {
    const Id key = IdOf(view);
    if (auto done = CheckBelow(key, count).and_then([&] {
          return table.Add(key, T());
        });
        !done.has_value()) {
      return done;
    }
  }
  return {};
}

}  // namespace internal

// Applies the ids of `changes`, the changes of one kind of prim, to `table`.
// The table makes room for the `count` ids of the kind. Then ApplyIds runs
// three steps:
//
// 1. It drops the removed ids.
// 2. It checks that the table holds each updated id, once.
// 3. It holds each added id, which must be free, with a value of T made
//    anew. The device then fills the new values, as it fills the values of
//    the updated ids.
//
// Every id must be below `count`. ApplyIds stops at the first id that does
// not apply, and keeps what it applied before that id. A device that must
// not keep a partial change set applies it to a copy of its table.
template <typename Changes, typename T, typename Id>
[[nodiscard]] IdStatus ApplyIds(const Changes& changes,
                                contract::prim::IdCount<Id> count,
                                IdTable<T, Id>& table) {
  table.Reserve(count);
  return internal::RemoveIds(changes.removed, count, table)
      .and_then(
          [&] { return internal::CheckUpdated(changes.updated, count, table); })
      .and_then([&] { return internal::AddIds(changes.added, count, table); });
}

}  // namespace umbra::device::memory

UMBRA_ASSUME_NONNULL_END
