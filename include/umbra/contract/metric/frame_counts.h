// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The tags of what the figures of a render count, beside those that other
// components count too (include/umbra/base/quantity/numbered.h). A frame's
// statistics count a stage's layers and prims, the meshes diced and their
// triangles, and the files, vars and checkpoints written
// (include/umbra/contract/metric/frame_statistics.h). Each tag is 64 bits
// wide, as its count was before it had a tag.

#pragma once

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// Is the tag of a stage's layers, composed into the stage.
struct Layer {
  using Rep = std::uint64_t;
};

// Is the tag of the prims of a stage, as a render traverses or syncs them.
struct Prim {
  using Rep = std::uint64_t;
};

// Is the tag of the meshes diced from their limit surfaces.
struct DicedMesh {
  using Rep = std::uint64_t;
};

// Is the tag of the triangles of the meshes: of their cages, or diced.
struct Triangle {
  using Rep = std::uint64_t;
};

// Is the tag of the files a phase writes.
struct WrittenFile {
  using Rep = std::uint64_t;
};

// Is the tag of a product's render vars, each a layer of its file.
struct WrittenVar {
  using Rep = std::uint64_t;
};

// Is the tag of the checkpoints a run writes.
struct Checkpoint {
  using Rep = std::uint64_t;
};

// How many layers there are.
using LayerCount = base::quantity::Count<Layer>;
// How many prims there are.
using PrimCount = base::quantity::Count<Prim>;
// How many meshes were diced.
using DicedMeshCount = base::quantity::Count<DicedMesh>;
// How many triangles there are.
using TriangleCount = base::quantity::Count<Triangle>;
// How many files were written.
using WrittenFileCount = base::quantity::Count<WrittenFile>;
// How many vars a file holds.
using WrittenVarCount = base::quantity::Count<WrittenVar>;
// How many checkpoints were written.
using CheckpointCount = base::quantity::Count<Checkpoint>;

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
