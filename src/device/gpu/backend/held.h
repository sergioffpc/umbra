// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a GPU holds of the prims committed to it, in the tables by id of
// include/umbra/device/id_table.h, whose statuses it turns into messages
// (docs/adr/0013-devices-render-from-their-own-memory.md): primvars and
// placements uploaded to the GPU's memory, and the transforms in the
// layout OptiX takes. Transforms cross from umbra's row-vector convention
// (include/umbra/device/render_data.h) to OptiX's column vectors here.

#ifndef UMBRA_DEVICE_GPU_BACKEND_HELD_H_
#define UMBRA_DEVICE_GPU_BACKEND_HELD_H_

#include <Imath/ImathMatrix.h>
#include <driver_types.h>

#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "support.h"
#include "umbra/core/safety.h"
#include "umbra/device/id_table.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/cuda/owners.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// A primvar in a GPU's memory: its values and, per corner, their indices.
// See device::Primvar (include/umbra/device/render_data.h) for what each
// rate means; this is its copy, owned by the GPU.
struct HeldPrimvar {
  // Its name, owned, since the change set's views end with the commit.
  std::string name;
  // How its values are given over the mesh: per point, face, corner or
  // for the whole mesh.
  device::PrimvarRate rate = device::PrimvarRate::kConstant;
  // The numbers of each value: 1 to 4, or 16 for a 4×4 matrix.
  std::uint32_t components = 1;
  // Its values as floats, `components` each; empty for integers.
  ext::cuda::DeviceBuffer floats;
  // Its values as 32-bit integers; empty for floats.
  ext::cuda::DeviceBuffer integers;
  // For a per-corner primvar, three indices into its values per triangle;
  // empty otherwise.
  ext::cuda::DeviceBuffer indices;
};

// Uploads `primvar` on `stream`. The upload is queued; the caller waits for
// the stream before the views of `primvar` end.
[[nodiscard]] Result<HeldPrimvar> UploadPrimvar(const device::Primvar& primvar,
                                                cudaStream_t stream);

// The 3×4 rows of `matrix` for column vectors, as OptiX takes a transform:
// `matrix` is for row vectors. A row vector is placed as p' = p·M, with M's
// bottom row the translation; OptiX places a column vector as p' = A·p + t.
// So A is the transpose of M's upper-left 3×3 and t is M's bottom row: row
// i of the result is column i of M, in float.
[[nodiscard]] std::array<float, 12> RowsOf(const Imath::M44d& matrix);

// Where each instance of a prim is in a GPU's memory: the first key and the
// number of keys of each, and every key, as RowsOf gives it. A key is an
// object-to-world transform at one motion sample; an instance that moves
// has more than one, equally spaced over the shutter.
struct HeldPlacements {
  // A KeyRange per instance, in the order of the instances.
  ext::cuda::DeviceBuffer ranges;
  // Every instance's keys, one after another: 12 floats each.
  ext::cuda::DeviceBuffer keys;
  // The number of instances.
  std::uint32_t count = 0;
};

// The first key of an instance in HeldPlacements::keys, and its number of
// keys: 1 for an instance that does not move.
struct KeyRange {
  std::uint32_t first = 0;
  std::uint32_t count = 0;
};

// Uploads the transforms of `instances` on `stream`, as RowsOf gives them:
// queued, so the caller waits for the stream before `instances` ends.
[[nodiscard]] Result<HeldPlacements> UploadPlacements(
    std::span<const device::Instance> instances, cudaStream_t stream);

// The message of `error`, an id of the prims `kind` ("prototype"): the
// kind, the id and why the id does not apply, as "prototype 7 is updated
// twice".
[[nodiscard]] std::string MessageOf(const device::IdError& error,
                                    std::string_view kind);

// Applies the ids of `changes` to `table`, of `count` ids of the prims
// `kind`, as device::ApplyIds does: fails with the message of the first id
// that does not apply.
template <typename Changes, typename T, typename Id>
[[nodiscard]] Result<void> ApplyIds(const Changes& changes, std::uint32_t count,
                                    device::IdTable<T, Id>& table,
                                    std::string_view kind) {
  return device::ApplyIds(changes, count, table)
      .transform_error(
          [&](const device::IdError& error) { return MessageOf(error, kind); });
}

// What `table`, of the prims `kind`, holds under `key`, or a message when it
// holds nothing there: the pointer lives as long as the entry in `table`.
template <typename T, typename Id>
[[nodiscard]] Result<T*> HeldIn(device::IdTable<T, Id>& table
                                    UMBRA_LIFETIMEBOUND,
                                Id key, std::string_view kind) {
  T* UMBRA_NULLABLE const held = table.Find(key);
  if (held == nullptr) {
    return std::unexpected(
        std::format("{} {} is not held", kind, std::to_underlying(key)));
  }
  T& value = *held;
  return &value;
}

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_GPU_BACKEND_HELD_H_
