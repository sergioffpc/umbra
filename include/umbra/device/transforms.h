// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The operations on Imath's transforms that Imath has no function for, as
// the device code that still names Imath's types calls them: the affine
// image of a point, single-source, and a transform's numbers row by row,
// which the layouts of Embree, OptiX and OpenEXR are built from. They are
// umbra::math's (include/umbra/math/transform.h, which owns the theory of
// affine transforms and of normals), named here until that code is
// migrated to umbra::math's types
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).

#pragma once

#include "umbra/core/safety.h"
#include "umbra/math/transform.h"  // IWYU pragma: export

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// See umbra::math::imath::TransformPoint.
using ::umbra::math::imath::TransformPoint;

// See umbra::math::imath::RowMajor.
using ::umbra::math::imath::RowMajor;

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
