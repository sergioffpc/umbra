// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU uploads what it holds of a prim, and words what does not apply.
// See held.h for the row-vector to column-vector conversion of transforms.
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
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "support.h"
#include "umbra/device/id_table.h"
#include "umbra/device/render_data.h"
#include "umbra/device/transforms.h"
#include "umbra/ext/cuda/owners.h"

namespace umbra::device::gpu::backend {

using ext::cuda::Replace;

namespace {

// Why an id does not apply, the end of a sentence after its kind and its
// id: one phrase per fault of device::IdFault.
std::string_view ReasonOf(device::IdFault fault) {
  switch (fault) {
    case device::IdFault::kOutOfRange:
      return "is out of range";
    case device::IdFault::kRemovedNotHeld:
      return "is removed, and not held";
    case device::IdFault::kUpdatedNotHeld:
      return "is updated, and not held";
    case device::IdFault::kUpdatedTwice:
      return "is updated twice";
    case device::IdFault::kAddedHeld:
      return "is already held";
    case device::IdFault::kHeldOutOfRange:
      return "is held, and out of range";
  }
  return "does not apply";
}

}  // namespace

std::string MessageOf(const device::IdError& error, std::string_view kind) {
  return std::format("{} {} {}", kind, error.id, ReasonOf(error.fault));
}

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
  const std::array<float, 16> numbers = device::RowMajor<float>(matrix);
  std::array<float, 12> rows{};
  for (std::size_t row = 0; row < 3; ++row) {
    for (std::size_t column = 0; column < 4; ++column) {
      rows.at((row * 4) + column) = numbers.at((column * 4) + row);
    }
  }
  return rows;
}

Result<HeldPlacements> UploadPlacements(
    std::span<const device::Instance> instances, cudaStream_t stream) {
  std::vector<KeyRange> ranges;
  ranges.reserve(instances.size());
  std::vector<std::array<float, 12>> keys;
  for (const device::Instance& instance : instances) {
    ranges.push_back({
        .first = static_cast<std::uint32_t>(keys.size()),
        .count = static_cast<std::uint32_t>(instance.object_to_world.size()),
    });
    for (const Imath::M44d& matrix : instance.object_to_world) {
      keys.push_back(RowsOf(matrix));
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

}  // namespace umbra::device::gpu::backend
