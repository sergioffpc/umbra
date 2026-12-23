// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a GPU holds of the prims committed to it, in its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). The GPU holds
// primvars and placements, uploaded to the GPU's memory. The placements'
// transforms are in the layout OptiX takes (rows.h).

#pragma once

#include <driver_types.h>

#include <cstdint>
#include <span>
#include <string>

#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/core/safety.h"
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

// Uploads `primvar` on `stream`: its values as primvars, and its indices as
// indices. The upload is queued. The caller waits for
// the stream before the views of `primvar` end.
[[nodiscard]] Result<HeldPrimvar> UploadPrimvar(
    const contract::prim::Primvar& primvar, cudaStream_t stream);

// Where each instance of a prim is, in a GPU's memory. It holds the first
// key and the count of keys of each instance, and every key, as RowsOf
// gives it. A key is an object-to-world transform at one motion sample. An
// instance that moves has more than one key, equally spaced over the
// shutter.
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

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
