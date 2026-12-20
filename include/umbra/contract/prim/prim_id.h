// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A prim's id: a dense integer per kind. The render delegate assigns it, and
// it is the same on every device.
//
// The ids follow the units and conventions of render data
// (include/umbra/contract/prim/render_data.h).

#pragma once

#include <concepts>
#include <cstdint>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// A prim's id: a dense integer per kind, from 0 up. The render delegate
// assigns it, and it is the same on every device. Render data refers to
// prims by id, and a device indexes its tables with it. Each kind has a type
// of its own, so that one kind's id cannot stand for another's.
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

// Any of the ids above: what names a prim, rather than a value of one. Code
// that walks the members of a prim (include/umbra/contract/prim/members.h) uses
// it to tell a reference to another prim from a number.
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

// How many ids of the kind `Id` there are. Every id in use is below it.
template <PrimId Id>
using IdCount = base::quantity::Count<IdsOf<Id>>;

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
