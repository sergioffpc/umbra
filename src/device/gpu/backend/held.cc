// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU uploads what it holds of a prim. See rows.h for the layout of the
// transforms.
//
// 1. Upload a primvar's values and its indices, each into a buffer of its own.
//    An empty span leaves an empty buffer.
// 2. Flatten the placements on the host: a KeyRange per instance, and every key
//    one after another. Upload them in two buffers.

#include "held.h"

#include <driver_types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "accounts.h"
#include "rows.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::device::gpu::backend {

using base::bridge::cuda::Replace;

Result<HeldPrimvar> UploadPrimvar(const contract::prim::Primvar& primvar,
                                  cudaStream_t stream) {
  HeldPrimvar held{
      .name = std::string(primvar.name),
      .rate = primvar.rate,
      .components = primvar.components.Value(),
      .floats = {},
      .integers = {},
      .indices = {},
  };
  using enum contract::metric::MemoryKind;
  return Replace(held.floats, primvar.floats, AccountOf(kPrimvars), stream)
      .and_then([&] {
        return Replace(held.integers, primvar.integers, AccountOf(kPrimvars),
                       stream);
      })
      .and_then([&] {
        return Replace(held.indices, primvar.indices, AccountOf(kIndices),
                       stream);
      })
      .transform([&] { return std::move(held); });
}

contract::metric::HeldByKind PrimvarBytes(
    const contract::prim::Primvar& primvar) {
  using enum contract::metric::MemoryKind;
  contract::metric::HeldByKind kinds;
  kinds.at(kPrimvars) =
      base::quantity::BytesOf<float>(primvar.floats.size()) +
      base::quantity::BytesOf<std::int32_t>(primvar.integers.size());
  kinds.at(kIndices) =
      base::quantity::BytesOf<std::uint32_t>(primvar.indices.size());
  return kinds;
}

template <typename Space>
base::quantity::Bytes PlacementsBytes(
    std::span<const contract::prim::Placement<Space>> instances) {
  std::size_t keys = 0;
  for (const contract::prim::Placement<Space>& instance : instances) {
    keys += instance.to_world.size();
  }
  return base::quantity::BytesOf<KeyRange>(instances.size()) +
         base::quantity::BytesOf<std::array<float, 12>>(keys);
}

template <typename Space>
Result<HeldPlacements> UploadPlacements(
    std::span<const contract::prim::Placement<Space>> instances,
    base::bridge::cuda::BufferAccount account, cudaStream_t stream) {
  std::vector<KeyRange> ranges;
  ranges.reserve(instances.size());
  std::vector<std::array<float, 12>> keys;
  for (const contract::prim::Placement<Space>& instance : instances) {
    ranges.push_back({
        .first = static_cast<std::uint32_t>(keys.size()),
        .count = static_cast<std::uint32_t>(instance.to_world.size()),
    });
    for (const base::math::Transformd<Space, base::math::World>& transform :
         instance.to_world) {
      keys.push_back(RowsOf(transform));
    }
  }
  HeldPlacements held{
      .ranges = {},
      .keys = {},
      .count = static_cast<std::uint32_t>(instances.size()),
  };
  return Replace(held.ranges, std::span<const KeyRange>(ranges), account,
                 stream)
      .and_then([&] {
        return Replace(held.keys, std::span<const std::array<float, 12>>(keys),
                       account, stream);
      })
      .transform([&] { return std::move(held); });
}

// The kinds of placement uploaded: of lights and of cameras.
template Result<HeldPlacements> UploadPlacements(
    std::span<const contract::prim::LightInstance> instances,
    base::bridge::cuda::BufferAccount account, cudaStream_t stream);
// See the placements of lights.
template Result<HeldPlacements> UploadPlacements(
    std::span<const contract::prim::Placement<base::math::Camera>> instances,
    base::bridge::cuda::BufferAccount account, cudaStream_t stream);
// The bytes of the placements uploaded, of lights and of cameras.
template base::quantity::Bytes PlacementsBytes(
    std::span<const contract::prim::LightInstance> instances);
// See the bytes of the placements of lights.
template base::quantity::Bytes PlacementsBytes(
    std::span<const contract::prim::Placement<base::math::Camera>> instances);

}  // namespace umbra::device::gpu::backend
