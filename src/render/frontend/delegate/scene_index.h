// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a prim reads the data that Hydra's usual interface leaves out.
//
// Hydra has two ways to hand a prim its data:
//
// - The scene delegate is the older one. It has a fixed set of functions, for
//   what every renderer needs: points, transform, primvars and so on. A prim is
//   given one at each sync.
// - Scene indices are the newer one. A scene index holds each prim as a tree of
//   data sources, with one branch per attribute. Several scene indices form a
//   chain, from the stage to the render index. Each may change what it passes
//   on. The last one is the terminal scene index.
//
//   stage ─▶ scene index ─▶ ... ─▶ terminal scene index ─▶ render index
//
// The terminal scene index holds everything that Hydra read from the stage,
// umbra's own attributes included. So the render delegate looks there for what
// the scene delegate has no function for, such as the color space of a light's
// color.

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
