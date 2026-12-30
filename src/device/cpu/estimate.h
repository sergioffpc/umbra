// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device estimates what a frame would take in its memory, without a
// commit (include/umbra/device/pipeline/memory_estimate.h).
//
// Most of what a CPU device holds is known to the byte before the commit:
//
// - The copies of the prims. A storage that measures lays out each copy's
//   arrays in chunks as the commit would, and counts the chunks
//   (src/device/cpu/copies.h). The records that hold the copies have a fixed
//   size.
// - The tables by id, such as the base color of each material, which have one
//   entry per id.
// - The film and the tables it is sampled with, from the largest product's
//   film layout, and the buffers of paths, one per thread of the arena. A
//   buffer of paths has the same size whatever it holds (paths.h), so the
//   paths are known to the byte.
//
// Two parts are known only within a range:
//
// - The lists the commit grows one entry at a time: the placements of the TLAS
//   and the emitters of the lights. A list that doubles its room when it is
//   full holds its entries, and at most as much room again.
// - Embree's BVHs, whose bytes Embree decides. Their range follows from the
//   counts of triangles and instances, as estimate.cc explains.

#pragma once

#include <cstdint>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/memory_estimate.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Is the tag of the threads of a device's arena (src/device/cpu/arena.h).
struct ArenaThread {
  using Rep = std::uint32_t;
};

// How many threads a device's arena has. Each holds a buffer of paths once a
// product renders.
using ArenaThreadCount = base::quantity::Count<ArenaThread>;

// Fills in the bytes of each prim of `estimate`, which ListPrims made from
// `changes`, and the bytes of no prim. They are the bytes that a CPU device
// with `threads` threads, which holds nothing, would hold once it had
// committed `changes` and rendered each of `products` (see the top of this
// file). It allocates nothing of the copies' size, and changes no device.
void EstimateHeld(const contract::prim::ChangeSet& changes,
                  std::span<const contract::product::FrameParameters> products,
                  ArenaThreadCount threads, pipeline::MemoryEstimate& estimate);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
