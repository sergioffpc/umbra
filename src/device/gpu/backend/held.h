// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a GPU holds of the prims committed to it, in its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md): the values that a
// prim carries, called primvars, and the transforms that place its instances.
//
// A C++ vector of vectors means nothing in the GPU's memory. So the placements
// are laid out flat, in two arrays. One holds the transforms of all the
// instances, one after another. The other says where the transforms of each
// instance start, and how many there are. Here a second instance of three
// moves, and has three motion keys (instances.h):
//
//   ranges   {first 0, count 1}   {first 1, count 3}   {first 4, count 1}
//              ▼                    ▼                    ▼
//   keys     key 0                key 1  key 2  key 3  key 4
//
// The transforms are in the layout that OptiX takes (rows.h).

#pragma once

#include <driver_types.h>

#include <cstdint>
#include <span>
#include <string>

#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// A primvar in a GPU's memory: its values and, per corner, their indices.
// It is the GPU's own copy of a contract::prim::Primvar. See
// include/umbra/contract/prim/primvar.h for what each rate means.
struct HeldPrimvar {
  // The primvar's name. HeldPrimvar owns it, since the change set's views
  // end with the commit.
  std::string name;
  // How the values are given over the mesh: per point, face or corner, or
  // for the whole mesh.
  contract::prim::PrimvarRate rate = contract::prim::PrimvarRate::kConstant;
  // The count of numbers in each value: 1 to 4, or 16 for a 4×4 matrix.
  std::uint32_t components = 1;
  // The values as floats, `components` each. It is empty for integers.
  base::bridge::cuda::DeviceBuffer floats;
  // The values as 32-bit integers. It is empty for floats.
  base::bridge::cuda::DeviceBuffer integers;
  // For a per-corner primvar, three indices into the values per triangle.
  // It is empty otherwise.
  base::bridge::cuda::DeviceBuffer indices;
};

// Uploads `primvar` on `stream`. Its values count as primvars in the device's
// figures, and its indices as indices (accounts.h). The upload is queued. The
// caller waits for the stream before the views of `primvar` end.
[[nodiscard]] Result<HeldPrimvar> UploadPrimvar(
    const contract::prim::Primvar& primvar, cudaStream_t stream);

// The bytes that UploadPrimvar holds of `primvar`: its values under
// kPrimvars, and its indices under kIndices.
[[nodiscard]] contract::metric::HeldByKind PrimvarBytes(
    const contract::prim::Primvar& primvar);

// Where each instance of a prim is, in a GPU's memory. A key is an
// object-to-world transform at one moment of the shutter, as RowsOf gives it.
// An instance that moves has more than one key, at equal steps from the
// shutter's open to its close.
struct HeldPlacements {
  // A KeyRange per instance, in the order of the instances.
  base::bridge::cuda::DeviceBuffer ranges;
  // Every instance's keys, one after another: 12 floats each.
  base::bridge::cuda::DeviceBuffer keys;
  // The number of instances.
  std::uint32_t count = 0;
};

// The first key of an instance in HeldPlacements::keys, and its count of
// keys. The count is 1 for an instance that does not move.
struct KeyRange {
  // Counts whole keys of 12 floats, not floats.
  std::uint32_t first = 0;
  std::uint32_t count = 0;
};

// Uploads the transforms of `instances`, of a light or of a camera, on
// `stream`, as RowsOf gives them, into buffers of `account`. The upload is
// queued. The caller waits for the stream before `instances` ends.
template <typename Space>
[[nodiscard]] Result<HeldPlacements> UploadPlacements(
    std::span<const contract::prim::Placement<Space>> instances,
    base::bridge::cuda::BufferAccount account, cudaStream_t stream);

// The bytes that UploadPlacements holds of `instances`: a KeyRange each, and
// 12 floats per key.
template <typename Space>
[[nodiscard]] base::quantity::Bytes PlacementsBytes(
    std::span<const contract::prim::Placement<Space>> instances);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
