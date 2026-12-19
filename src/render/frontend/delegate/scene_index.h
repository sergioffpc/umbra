// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The prims' data in the terminal scene index of the render index. A prim
// reads there what Hydra's scene delegate API does not give, such as the
// color spaces of its parameters and primvars.
//
// Hydra hands a prim its data in two ways:
// - The scene delegate API is the older way. It is a fixed set of calls
//   (points, transform, primvars) that answers what every renderer needs.
// - Scene indices are the newer way. Each prim is a tree of data sources,
//   one per attribute. A chain of scene indices filters the tree on its way
//   to the render index. The last of the chain is the terminal scene index.
//   It holds everything usdImaging read from the stage, umbra's own
//   namespaced attributes included.

#pragma once

#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// The data source of the prim at `prim_id` in the terminal scene index of
// the render index of `delegate`. None when there is no terminal scene index
// or no such prim. Cheap: a lookup that reads no attribute yet. Each data
// source reads its value when asked.
[[nodiscard]] pxr::HdContainerDataSourceHandle PrimDataSource(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id);

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
