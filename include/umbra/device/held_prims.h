// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the devices that render word what goes wrong with the prims they
// hold, and find and tabulate them by id: the CPU devices and the GPU
// module both call it, so that a change set whose ids do not apply fails
// both with the same message, and both lay out their tables by id alike.
// The change set check, which the committer runs on a change set before
// any device commits it, words what it finds in its own messages
// (include/umbra/device/change_set_check.h). The rules by which a change
// set's ids apply, and the faults that break them, are in
// include/umbra/device/id_table.h. The GPU module, which links no umbra
// module, builds held_prims.cc in.
//
// A device names a prim in a message by its kind and its id, as
// "prototype 7": an id is meaningful only within its kind
// (include/umbra/device/change_set.h). An id fault then reads as the kind,
// the id and the rule it breaks, "prototype 7 is updated twice", and each
// device that renders fails its commit at the first. The messages are
// strings, which cross the GPU module's ABI as they are; a CPU device fails
// with them as kInternal errors, since a fault means the render delegate
// and the device disagree on what the device holds.
//
// What a device's render reads by id (the color of each light, the base
// color of each material, ...) it lays out at the commit as one value per
// id, indexed by the id, so that a lookup is an index with no search: the
// ids are dense, so the table is about as long as the prims of the kind.
// An id no prim holds keeps a value that stands for none.
//
// The bytes a device holds are not counted here, since no walk of its
// tables sees them all: a CPU device sums its copies, its BVHs and what
// Embree holds for it (src/device/cpu/commit.h), and a GPU device takes the
// count the CUDA bridge keeps of every buffer it allocated
// (src/device/gpu/backend/device.h).

#ifndef UMBRA_DEVICE_HELD_PRIMS_H_
#define UMBRA_DEVICE_HELD_PRIMS_H_

#include <cstdint>
#include <expected>
#include <string>
#include <utility>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/id_table.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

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

// The message of `error`, an id of the prims `kind` that does not apply:
// the kind, the id and the rule it breaks, "prototype 7 is updated twice".
[[nodiscard]] std::string MessageOf(const IdError& error, PrimKind kind);

// The message of `key`, an id of the prims `kind`, under which a device
// holds nothing where it must hold a prim: "camera 2 is not held".
[[nodiscard]] std::string NotHeldMessage(PrimKind kind, std::uint32_t key);

// Applies the ids of `changes`, of `count` ids of the prims `kind`, to
// `table`, as ApplyIds does: fails with the message of the first id that
// does not apply.
template <typename Changes, typename T, typename Id>
[[nodiscard]] std::expected<void, std::string> ApplyKindIds(
    const Changes& changes, std::uint32_t count, IdTable<T, Id>& table,
    PrimKind kind) {
  return ApplyIds(changes, count, table)
      .transform_error(
          [kind](const IdError& error) { return MessageOf(error, kind); });
}

// What `table`, of the prims `kind`, holds under `key`, or its
// NotHeldMessage when it holds nothing there: after the ids of a change
// set applied, every id the change set adds or updates is held. The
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

// A value per id below `count`, indexed by id: `value_of` of what `table`
// holds under the id, called as Value(const T&), and `none` for an id it
// holds nothing under. An id held at or past `count` is left out.
template <typename Value, typename T, typename Id, typename ValueOf>
[[nodiscard]] std::vector<Value> ValuesById(const IdTable<T, Id>& table,
                                            std::uint32_t count,
                                            const Value& none,
                                            const ValueOf& value_of) {
  std::vector<Value> values(count, none);
  table.ForEach([&](Id key, const T& held) {
    if (const auto index = std::to_underlying(key); index < count) {
      values.at(index) = value_of(held);
    }
  });
  return values;
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_HELD_PRIMS_H_
