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

#include "umbra/base/core/safety.h"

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

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
