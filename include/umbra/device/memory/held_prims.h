// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Three things that every device that renders does with the prims it holds: it
// looks one up by id, it says in words what is wrong with an id, and it makes
// lists with one value per id. A prim is one thing of the scene, such as a mesh
// or a light, and an id is the number that names it
// (include/umbra/device/memory/id_table.h).
//
// Why they are shared. A CPU device and a GPU device each hold a copy of the
// same prims, and receive the same changes. When an id does not fit, both
// should say the same thing, and both should lay out their lists alike. So both
// call this file. The part of umbra that runs the GPUs is a library of its own,
// the GPU module, and links no other module of umbra. It compiles held_prims.cc
// for itself (src/device/gpu/README.md).
//
// Messages. A device names a prim by its kind and its id, as "prototype 7". The
// id alone would not do: each kind counts its ids from 0, so there may be a
// light 7 too. When an id breaks a rule of
// include/umbra/device/memory/id_table.h, the message is the kind, the id and
// the rule: "prototype 7 is updated twice". The device fails its commit at the
// first such id. The message is a string, because a string is all that the GPU
// module returns for an error. A CPU device makes an error of kind kInternal
// from it, which stands for a fault in umbra itself.
//
// When the device component logs at debug level, the change set check finds
// such a fault before any device does, and words it in its own way
// (include/umbra/device/validation/change_set_check.h). Otherwise the device is
// the first to notice.
//
// Lists by id. While it renders, a device needs a few values of a prim again
// and again, such as the color of a light. The device copies them, at each
// commit, into a list with one value per id. A lookup is then one step: the
// color of light 2 is entry 2. An id that no prim holds gets a value that
// stands for none. For example, with four light ids, of which 0 and 2 are held:
//
//   id       0      1       2       3
//   color    red    black   white   black
//
// Black stands for no light. Ids are reused, so the list is about as long as
// the number of prims of the kind.
//
// Memory. This file does not count the bytes that a device holds, since the
// tables do not show them all. A CPU device adds up its copies and its
// acceleration structures, with what Embree, the library that traces its rays,
// holds for it (src/device/cpu/commit.h). A GPU device takes the count that
// umbra's CUDA bridge keeps of every buffer it allocated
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
  // A mesh with the instances that place it, a Prototype.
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

// Makes a list with one value per id below `count`, indexed by id. For an id
// that `table` holds, the value is what `value_of` returns for the held T. It
// is called as Value(const T&). For any other id, the value is `none`. An id
// held at or past `count` is left out.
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
