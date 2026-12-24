// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The tags of what the figures of a render count: layers, prims, meshes,
// triangles, files, vars and checkpoints.
//
// The frame statistics hold many counts side by side
// (include/umbra/contract/metric/frame_statistics.h). If all were plain
// integers, code could store the number of triangles as the number of prims,
// and the report would show it. A tag names what a count counts, so the
// compiler refuses the mistake. include/umbra/base/quantity/index.h explains
// tags and counts. include/umbra/base/quantity/numbered.h holds the tags that
// other modules count with too.
//
// Each count is 64 bits wide.

#pragma once

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// Is the tag of a stage's layers, the files that USD composes into one scene.
struct Layer {
  using Rep = std::uint64_t;
};

// Is the tag of the prims, the objects of the scene.
struct Prim {
  using Rep = std::uint64_t;
};

// Is the tag of the meshes diced: smooth surfaces cut into triangles
// (include/umbra/render/frontend/subdivision/dicing.h).
struct DicedMesh {
  using Rep = std::uint64_t;
};

// Is the tag of the triangles of the meshes, before dicing or after it.
struct Triangle {
  using Rep = std::uint64_t;
};

// Is the tag of the files a phase writes.
struct WrittenFile {
  using Rep = std::uint64_t;
};

// Is the tag of a product's render vars, the quantities such as color or depth
// that its file holds (include/umbra/contract/product/render_vars.h).
struct WrittenVar {
  using Rep = std::uint64_t;
};

// Is the tag of the checkpoints a run writes, the files from which a stopped
// run goes on (include/umbra/coordinator/checkpoint/checkpoint_file.h).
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
