// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The table in which a device keeps the prims it was given, by id, and how a
// commit changes what the table holds. This file owns how the ids of a change
// set apply.
//
// The problem. A prim is one thing of the scene, such as a mesh, a light or a
// camera. Each device keeps a copy of every prim in its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). Between two frames,
// a few prims change. The render delegate, the part of umbra that reads the
// scene, then hands every device a change set: the prims added, updated and
// removed (include/umbra/contract/prim/change_set.h). A device has to find each
// of them among those it holds. If it changed the wrong one, it would render a
// wrong image, and nothing would say so.
//
// Names that are numbers. The change set names a prim by an id: a whole number
// from 0 up, counted apart for each kind of prim. The id of a prim that is gone
// is free, and a later prim may take it. So the ids stay small, and a table
// with one slot per id has few empty slots. To find prim 2, a device looks in
// slot 2, with no search.
//
// The table. Each slot is empty, or points to a value of its own, which is what
// the device keeps of the prim:
//
//   id        0       1       2       3
//          ┌─────┬───────┬───────┬───────┐
//   slots  │  ●  │ empty │   ●   │   ●   │
//          └──┼──┴───────┴───┼───┴───┼───┘
//             ▼              ▼       ▼
//          value of       value of  value of
//          prim 0         prim 2    prim 3
//
// When the table grows, the slots may move in memory, but the values do not. So
// a value keeps its address until its id is removed, and others may hold that
// address. The CPU device relies on it: Embree, the library that traces its
// rays, reads the shape of a light where the table keeps it
// (src/device/cpu/held.h).
//
// The order. ApplyIds applies a change set to a table in three steps:
//
// 1. The removals. Each id removed must be held. Its value goes, and the id is
//    free.
// 2. The updates. Each id updated must still be held, and may come only once.
//    Two updates of one prim would leave open which of them counts.
// 3. The additions. Each id added must be free. Its slot gets a new value, for
//    the device to fill.
//
// The removals come first, so that one change set may remove a prim and give
// its id to another. For example, a table holds ids 0 and 1:
//
//   step                  ids held after it
//   (before)              0, 1
//   1. remove 0           1
//   2. update 1           1
//   3. add 0 and 2        0, 1, 2       0 now names another prim
//
// Had the additions come first, id 0 would not have been free.
//
// When an id does not fit. An id that breaks a rule means that the render
// delegate and the device disagree on which prims the device holds. ApplyIds
// then stops, and returns the id and the rule it breaks, as an IdError. The
// device fails its commit with it. include/umbra/device/memory/held_prims.h
// words the message.
//
// Every device uses this file. It is header-only, since the part of umbra that
// runs the GPUs is a library of its own, and links no other module of umbra
// (src/device/gpu/README.md).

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

// The prims of one kind that a device holds, by id. The table has a slot for
// each id below its size, which Reserve sets. A slot is empty, or holds a
// value of T. A value stays at the same address until its id is removed,
// whatever happens to the other ids.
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
  // kHeldOutOfRange and the first such id. It never adds room. The change set
  // check calls it after ApplyIds, to find a prim that is held although the
  // kind's id count says that it is gone
  // (include/umbra/device/validation/change_set_check.h).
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
