// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Prototype of issue 1406, never to be merged: which texture tile a hit reads.

#pragma once

#include <cstdint>
#include <utility>
#include <variant>

#include "paths.h"
#include "proto.h"
#include "render.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/device/cpu/cpu_device.h"

namespace umbra::device::cpu::internal::proto {

// Whether Run renders, rather than the device.
inline bool running = false;

// The angle between the rays of two neighboring pixels.
inline float pixel_angle = 0.0F;

// The source face of each triangle, by prototype.
inline std::vector<std::span<const std::uint32_t>> source_faces;

// The hit key: material, mesh, face. The lights come first.
inline std::uint64_t HitKey(const Hit& hit) {
  const auto* const mesh = std::get_if<contract::prim::PrototypeId>(&hit.prim);
  if (mesh == nullptr) {
    return 0;
  }
  const std::uint64_t material =
      hit.material.has_value() ? std::to_underlying(*hit.material) + 1U : 0U;
  const std::uint64_t number = std::to_underlying(*mesh);
  const std::uint32_t triangle = hit.primitive.Position();
  std::uint64_t face = triangle;
  if (number < source_faces.size() && triangle < source_faces[number].size()) {
    face = source_faces[number][triangle];
  }
  // 16 bits of material, 18 of mesh, 30 of face.
  return material << 48 | number << 30 | (face & 0x3fffffff);
}

// Records the texture tile that `path` reads at `hit`, and widens its cone.
void Request(const RenderState& state, PathBuffer& paths, std::uint32_t path,
             const Hit& hit, std::uint32_t bounces);

}  // namespace umbra::device::cpu::internal::proto
