// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The ids that name prims between the host and the devices. A prim is one thing
// of the scene, such as a mesh or a light.
//
// The problem. In the scene, a path names a prim, such as "/World/Car/Body". A
// device would have to compare text to find a prim by its path, and a path is
// long to store wherever one prim refers to another.
//
// The solution. The host gives each prim an id: a whole number from 0 up. Each
// kind of prim counts its own ids, so there may be a light 3 and a camera 3.
// The id is the same on every device. It serves two ends:
//
// - A device keeps the prims of a kind in a table, and finds prim 3 in slot 3,
//   with no search (include/umbra/device/memory/id_table.h).
// - One prim refers to another by its id. A mesh names its material as
//   material 5, and that is the same material on every device.
//
// The ids are dense, which means that few numbers are left unused: the id of a
// prim that is gone goes to a later one. So the tables stay short.
// include/umbra/render/frontend/commit/ledger.h explains how a prim gets its id
// and gives it back.

#pragma once

#include <concepts>
#include <cstdint>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// Each kind of prim has an id type of its own, so the compiler refuses the id
// of a light where a material's is meant.
//
// The id of a Prototype.
enum class PrototypeId : std::uint32_t {};
// The id of a Light.
enum class LightId : std::uint32_t {};
// The id of a MaterialNetwork.
enum class MaterialId : std::uint32_t {};
// The id of a Camera.
enum class CameraId : std::uint32_t {};
// The id of a Texture.
enum class TextureId : std::uint32_t {};

// Any of the ids above. Code that goes through the members of a prim
// (include/umbra/contract/prim/members.h) uses it to tell a reference to
// another prim from a number.
template <typename T>
concept PrimId = std::same_as<T, PrototypeId> || std::same_as<T, LightId> ||
                 std::same_as<T, MaterialId> || std::same_as<T, CameraId> ||
                 std::same_as<T, TextureId>;

// Is the tag of the ids of the kind `Id`. They are counted in the width of
// the id itself.
template <PrimId Id>
struct IdsOf {
  using Rep = std::underlying_type_t<Id>;
};

// How many ids of the kind `Id` there are. Every id in use is below it. With
// the ids 0, 1 and 4 in use, it is 5 or more.
template <PrimId Id>
using IdCount = base::quantity::Count<IdsOf<Id>>;

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
