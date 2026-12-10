// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU uploads what it holds of a prim. See held.h for the row-vector
// to column-vector conversion of transforms.
//
// 1. A primvar's values and indices are each uploaded into a buffer of
//    their own; an empty span leaves an empty buffer.
// 2. A transform is written in RowMajor order, then transposed into the
//    three rows OptiX takes.
// 3. Placements are flattened on the host: a KeyRange per instance and
//    every key one after another, then uploaded in two buffers.

#include "held.h"

#include <Imath/ImathMatrix.h>
#include <driver_types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "support.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/cuda/owners.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

namespace umbra::device::gpu::backend {

using ext::cuda::Replace;

Result<HeldPrimvar> UploadPrimvar(const device::Primvar& primvar,
                                  cudaStream_t stream) {
  HeldPrimvar held{
      .name = std::string(primvar.name),
      .rate = primvar.rate,
      .components = primvar.components,
      .floats = {},
      .integers = {},
      .indices = {},
  };
  return Replace(held.floats, primvar.floats, stream)
      .and_then(
          [&] { return Replace(held.integers, primvar.integers, stream); })
      .and_then([&] { return Replace(held.indices, primvar.indices, stream); })
      .transform([&] { return std::move(held); });
}

std::array<float, 12> RowsOf(const Imath::M44d& matrix) {
  // Its first three columns, transposed: row `row` of the result is column
  // `row` of the matrix, whose fourth entry is the translation's component.
  const std::array<float, 16> numbers = math::imath::RowMajor<float>(matrix);
  std::array<float, 12> rows{};
  for (std::size_t row = 0; row < 3; ++row) {
    for (std::size_t column = 0; column < 4; ++column) {
      rows.at((row * 4) + column) = numbers.at((column * 4) + row);
    }
  }
  return rows;
}

template <typename Space>
Result<HeldPlacements> UploadPlacements(
    std::span<const device::Placement<Space>> instances, cudaStream_t stream) {
  std::vector<KeyRange> ranges;
  ranges.reserve(instances.size());
  std::vector<std::array<float, 12>> keys;
  for (const device::Placement<Space>& instance : instances) {
    ranges.push_back({
        .first = static_cast<std::uint32_t>(keys.size()),
        .count = static_cast<std::uint32_t>(instance.to_world.size()),
    });
    for (const math::Transformd<Space, math::World>& transform :
         instance.to_world) {
      keys.push_back(RowsOf(transform.ToImath()));
    }
  }
  HeldPlacements held{
      .ranges = {},
      .keys = {},
      .count = static_cast<std::uint32_t>(instances.size()),
  };
  return Replace(held.ranges, std::span<const KeyRange>(ranges), stream)
      .and_then([&] {
        return Replace(held.keys, std::span<const std::array<float, 12>>(keys),
                       stream);
      })
      .transform([&] { return std::move(held); });
}

// The placements uploaded: of lights and of cameras.
template Result<HeldPlacements> UploadPlacements(
    std::span<const device::LightInstance> instances, cudaStream_t stream);
// See the placements of lights.
template Result<HeldPlacements> UploadPlacements(
    std::span<const device::Placement<math::Camera>> instances,
    cudaStream_t stream);

}  // namespace umbra::device::gpu::backend
