// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device holds of the prims committed to it, by id, and how the ids
// of a change set apply to it
// (docs/adr/0013-devices-render-from-their-own-memory.md). Every device
// applies a change set's ids by the same rules; the CPU and GPU devices
// word the status they return as include/umbra/device/held_prims.h does.
// Header-only: the GPU module, which links no umbra module, uses it too. The
// change set and why prims are named by dense ids are in
// include/umbra/device/change_set.h; this file owns how a change set's ids
// apply to what a device holds.
//
// A device keeps the prims of each kind in a table indexed by id: since ids
// are dense, a vector of slots, one per id below the kind's count, finds a
// prim in O(1) with no hashing. Each slot owns its value through a pointer
// of its own, so that growing the table moves the pointers and never the
// values: a device may keep the address of what it holds across commits,
// until the id is removed.
//
// The ids of a change set apply in an order that makes the reuse of ids
// sound:
//
// 1. Removals first: an id removed is freed, and the device drops what it
//    built from the prim.
// 2. Updates next, which must name ids still held after the removals, each
//    once, so that an update never lands on a prim just removed, nor
//    applies twice in an order nobody chose.
// 3. Additions last, which must name free ids: a fresh value is made in
//    each slot, for the device to fill.
//
// Any id that breaks these rules means the render delegate and the device
// disagree on what the device holds, which would make it render the wrong
// prim. The first such id is returned as an IdError, which a device fails
// its commit with; the CPU and GPU devices word it alike
// (include/umbra/device/held_prims.h).

#ifndef UMBRA_DEVICE_ID_TABLE_H_
#define UMBRA_DEVICE_ID_TABLE_H_

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/change_set.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// Why an id does not apply to a table. Each is a disagreement between the
// render delegate and a device on which prims the device holds.
enum class IdFault : std::uint8_t {
  // It is not below the number of ids of its kind, or not below the
  // table's size.
  kOutOfRange,
  // It is removed, and not held.
  kRemovedNotHeld,
  // It is updated, and not held, or removed by the same change set.
  kUpdatedNotHeld,
  // It is updated twice by the same change set.
  kUpdatedTwice,
  // It is added, and already held.
  kAddedHeld,
  // It is held, and not below the number of ids it shrinks to.
  kHeldOutOfRange,
};

// The id that does not apply, and why.
struct IdError {
  // Which rule of the change set the id breaks; a device names it in the
  // error it fails the commit with (include/umbra/device/held_prims.h).
  IdFault fault = IdFault::kOutOfRange;
  // The id, as its integer; the kind is the caller's to name.
  std::uint32_t id = 0;
};

// Whether an id, or every id of a change set, applies: empty when it does,
// the first IdError when it does not.
using IdStatus = std::expected<void, IdError>;

// The prims of one kind a device holds, by id: a value of T for each id it
// holds, below size(). A value stays where it is, at the same address,
// until its id is removed, whatever the table does with the other ids.
template <typename T, typename Id>
class IdTable {
 public:
  IdTable() = default;
  // A deep copy: each value held is copied into a slot of its own, so the
  // copy and the original never share a value. A device can apply a change
  // set to a copy, and keep the original if it fails.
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

  // The number of ids it has room for: every id it holds is below it. It
  // counts free slots too, not the values held.
  [[nodiscard]] std::uint32_t size() const {
    return static_cast<std::uint32_t>(slots_.size());
  }

  // Makes room for every id below `count`. It never shrinks. Every value
  // held stays at its address.
  void Reserve(std::uint32_t count) {
    if (count > slots_.size()) {
      slots_.resize(count);
    }
  }

  // Whether it holds `key`; false for an id not below size().
  [[nodiscard]] bool Contains(Id key) const { return Find(key) != nullptr; }

  // What it holds under `key`; null when it holds nothing there, or `key`
  // is not below size(). The pointer stays valid until `key` is removed or
  // the table cleared.
  [[nodiscard]] T* UMBRA_NULLABLE Find(Id key) UMBRA_LIFETIMEBOUND {
    const auto index = std::to_underlying(key);
    return index < slots_.size() ? slots_.at(index).get() : nullptr;
  }
  [[nodiscard]] const T* UMBRA_NULLABLE Find(Id key) const UMBRA_LIFETIMEBOUND {
    const auto index = std::to_underlying(key);
    return index < slots_.size() ? slots_.at(index).get() : nullptr;
  }

  // Holds `value` under `key`, which must be below size() and free. Fails
  // with kOutOfRange or kAddedHeld, and then holds what it held.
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

  // Drops what it holds under `key`, which must be held, and frees the id.
  // Fails with kOutOfRange or kRemovedNotHeld.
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

  // Makes room for the ids below `count` only, when it holds none of the
  // others; keeps what it holds otherwise, and fails with kHeldOutOfRange
  // and the first such id. It follows a kind's id count when it drops.
  [[nodiscard]] IdStatus Shrink(std::uint32_t count) {
    for (std::size_t index = count; index < slots_.size(); ++index) {
      if (slots_.at(index) != nullptr) {
        return std::unexpected(IdError{
            .fault = IdFault::kHeldOutOfRange,
            .id = static_cast<std::uint32_t>(index),
        });
      }
    }
    if (count < slots_.size()) {
      slots_.resize(count);
    }
    return {};
  }

  // Calls `visit` with each id it holds and its value, in increasing order
  // of id.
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
  // One slot per id below size(), by id: null when the id is free, else the
  // value held under it, at an address of its own.
  std::vector<std::unique_ptr<T>> slots_;
};

// The id of a prim a change set adds, updates or removes: the view's own
// id, and for an updated prototype that of the prototype it carries.
template <typename View>
[[nodiscard]] constexpr auto IdOf(const View& view) {
  return view.id;
}
// See the overload above.
[[nodiscard]] constexpr PrototypeId IdOf(const UpdatedPrototype& updated) {
  return updated.prototype.id;
}

namespace internal {

// Fails with kOutOfRange when `key` is not below `count`, the id count of
// its kind. The table checks only its own size, which Reserve never
// shrinks, so the count is checked apart.
inline IdStatus CheckBelow(std::uint32_t key, std::uint32_t count) {
  if (key >= count) {
    return std::unexpected(IdError{.fault = IdFault::kOutOfRange, .id = key});
  }
  return {};
}

// Drops the ids `removed` from `table`, which must hold them, each below
// `count`; step 1 of ApplyIds.
template <typename T, typename Id>
IdStatus RemoveIds(std::span<const Id> removed, std::uint32_t count,
                   IdTable<T, Id>& table) {
  for (const Id key : removed) {
    if (auto done = CheckBelow(std::to_underlying(key), count).and_then([&] {
          return table.Remove(key);
        });
        !done.has_value()) {
      return done;
    }
  }
  return {};
}

// Checks that `table` holds each id of `updated`, each below `count`, and
// that none comes twice; step 2 of ApplyIds. It changes nothing: the device
// fills the values of the ids updated itself.
template <typename View, typename T, typename Id>
IdStatus CheckUpdated(std::span<const View> updated, std::uint32_t count,
                      const IdTable<T, Id>& table) {
  std::vector<std::uint32_t> ids;
  ids.reserve(updated.size());
  for (const View& view : updated) {
    const Id key = IdOf(view);
    const auto index = std::to_underlying(key);
    if (auto below = CheckBelow(index, count); !below.has_value()) {
      return below;
    }
    if (!table.Contains(key)) {
      return std::unexpected(
          IdError{.fault = IdFault::kUpdatedNotHeld, .id = index});
    }
    ids.push_back(index);
  }
  // Sorted, two updates of one id are neighbours.
  std::ranges::sort(ids);
  if (const auto twice = std::ranges::adjacent_find(ids); twice != ids.end()) {
    return std::unexpected(
        IdError{.fault = IdFault::kUpdatedTwice, .id = *twice});
  }
  return {};
}

// Holds each id of `added` in `table`, which must not hold it yet, with a
// value of T made anew, each below `count`; step 3 of ApplyIds.
template <typename View, typename T, typename Id>
IdStatus AddIds(std::span<const View> added, std::uint32_t count,
                IdTable<T, Id>& table) {
  for (const View& view : added) {
    const Id key = IdOf(view);
    if (auto done = CheckBelow(std::to_underlying(key), count).and_then([&] {
          return table.Add(key, T());
        });
        !done.has_value()) {
      return done;
    }
  }
  return {};
}

}  // namespace internal

// Applies the ids of `changes`, the changes of one kind of prim, to
// `table`, which makes room for the `count` ids of the kind: drops the ids
// removed, checks that it holds each id updated, once, then holds each id
// added, which must be free, with a value of T made anew, which the device
// then fills as it fills the values of the ids updated. Every id must be
// below `count`. It stops at the first id that does not apply, and keeps
// what it applied before it: a device that must not keep a partial change
// set applies it to a copy of its table.
template <typename Changes, typename T, typename Id>
[[nodiscard]] IdStatus ApplyIds(const Changes& changes, std::uint32_t count,
                                IdTable<T, Id>& table) {
  table.Reserve(count);
  return internal::RemoveIds(changes.removed, count, table)
      .and_then(
          [&] { return internal::CheckUpdated(changes.updated, count, table); })
      .and_then([&] { return internal::AddIds(changes.added, count, table); });
}

// The camera model of the render product `frame` describes, from its
// camera in `cameras`, whose camera `view_of` gives of the value held:
// none when it holds no such camera. A device makes it once per product,
// before it renders; the camera model is explained in
// include/umbra/device/camera_rays.h.
template <typename T, typename ViewOf>
[[nodiscard]] std::optional<CameraModel> FrameCameraModel(
    const IdTable<T, CameraId>& cameras, const FrameParameters& frame,
    const ViewOf& view_of) {
  const T* UMBRA_NULLABLE const held = cameras.Find(frame.camera);
  if (held == nullptr) {
    return std::nullopt;
  }
  return MakeCameraModel(view_of(*held), frame);
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_ID_TABLE_H_
