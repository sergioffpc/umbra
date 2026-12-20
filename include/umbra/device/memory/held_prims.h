// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the devices that render word what goes wrong with the prims they
// hold, and how they find and tabulate those prims by id. The CPU devices
// and the GPU module both call this file. So a change set whose ids do not
// apply fails both with the same message, and both lay out their tables by
// id alike. The GPU module links no umbra module, so it builds
// held_prims.cc in.
//
// The committer runs the change set check on a change set before any
// device commits it. That check words what it finds in its own messages
// (include/umbra/device/validation/change_set_check.h). The rules by which a
// change set's ids apply, and the faults that break them, are in
// include/umbra/device/memory/id_table.h.
//
// Messages. A device names a prim in a message by its kind and its id, as
// "prototype 7". An id is meaningful only within its kind
// (include/umbra/contract/prim/change_set.h). An id fault reads as the kind,
// the id and the rule it breaks: "prototype 7 is updated twice". Each device
// that renders fails its commit at the first fault. The messages are
// strings, which cross the GPU module's ABI as they are. A CPU device fails
// with them as kInternal errors. A fault means that the render delegate and
// the device disagree on what the device holds.
//
// Tables by id. A device's render reads some values by id, such as the
// color of each light or the base color of each material. The device lays
// them out at the commit as one value per id, indexed by the id. So a
// lookup is an index, with no search. The ids are dense, so the table is
// about as long as the prims of the kind. An id that no prim holds keeps a
// value that stands for none.
//
// This file does not count the bytes a device holds, since no walk of the
// tables sees them all. A CPU device sums its copies, its BVHs and what
// Embree holds for it (src/device/cpu/commit.h). A GPU device takes the
// count that the CUDA bridge keeps of every buffer it allocated
// (src/device/gpu/backend/device.h).

#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/device/memory/id_table.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::memory {

// The kinds of prims a change set gives, each with ids of its own.
enum class PrimKind : std::uint8_t {
  // A mesh with its instances, a Prototype.
  kPrototype,
  // A UsdLux light, a Light.
  kLight,
  // A camera, from which a render makes its camera model.
  kCamera,
  // A material network, a MaterialNetwork.
  kMaterial,
  // A texture file with its color space, a Texture.
  kTexture,
};

// The message of `error`, an id of the prims `kind` that does not apply.
// It gives the kind, the id and the rule it breaks: "prototype 7 is updated
// twice".
[[nodiscard]] std::string MessageOf(const IdError& error, PrimKind kind);

// The message of `key`, an id of the prims `kind`, under which a device
// holds nothing where it must hold a prim: "camera 2 is not held".
[[nodiscard]] std::string NotHeldMessage(PrimKind kind, std::uint32_t key);

// Applies the ids of `changes` to `table`, as ApplyIds does. The prims
// `kind` have `count` ids. Fails with the message of the first id that does
// not apply.
template <typename Changes, typename T, typename Id>
[[nodiscard]] std::expected<void, std::string> ApplyKindIds(
    const Changes& changes, contract::prim::IdCount<Id> count,
    IdTable<T, Id>& table, PrimKind kind) {
  return ApplyIds(changes, count, table)
      .transform_error(
          [kind](const IdError& error) { return MessageOf(error, kind); });
}

// What `table`, of the prims `kind`, holds under `key`. Fails with the
// NotHeldMessage when the table holds nothing there. Once a change set's
// ids apply, the table holds every id the change set adds or updates. The
// pointer lives as long as the entry in `table`.
template <typename T, typename Id>
[[nodiscard]] std::expected<T*, std::string> HeldIn(
    IdTable<T, Id>& table UMBRA_LIFETIMEBOUND, Id key, PrimKind kind) {
  T* UMBRA_NULLABLE const held = table.Find(key);
  if (held == nullptr) {
    return std::unexpected(NotHeldMessage(kind, std::to_underlying(key)));
  }
  T& value = *held;
  return &value;
}

// A value per id below `count`, indexed by id. The value is `value_of` of
// what `table` holds under the id, called as Value(const T&). It is `none`
// for an id the table holds nothing under. An id held at or past `count`
// is left out.
template <typename Value, typename T, typename Id, typename ValueOf>
[[nodiscard]] std::vector<Value> ValuesById(const IdTable<T, Id>& table,
                                            contract::prim::IdCount<Id> count,
                                            const Value& none,
                                            const ValueOf& value_of) {
  std::vector<Value> values(count.Value(), none);
  table.ForEach([&](Id key, const T& held) {
    if (const auto index = std::to_underlying(key); index < count.Value()) {
      values.at(index) = value_of(held);
    }
  });
  return values;
}

}  // namespace umbra::device::memory

UMBRA_ASSUME_NONNULL_END
