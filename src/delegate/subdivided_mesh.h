// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The host copy of a mesh that asks for subdivision: its limit surface,
// refined into triangles for the view that dices it (see
// src/delegate/subdivision.h and src/delegate/dicing.h).

#pragma once

#include <expected>
#include <span>
#include <string>

#include "dicing.h"
#include "host_copy.h"
#include "mesh.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// Converts `source`, a mesh that asks for subdivision, into its host copy,
// with its lengths scaled by `meters_per_unit`: its limit surface, refined
// through OpenSubdiv into triangles whose edges look shorter than the dicing
// rate of `view` on the closest of `instances`, with its creases, corners,
// holes and interpolation rules (subdivision::Refine). Its points are one
// array per motion sample; its normals, at each corner of a face's
// tessellation, are the limit surface's, at the frame; its vertex and
// varying primvars are refined as its points are, smoothly and linearly,
// its face-varying ones as faceVaryingLinearInterpolation says, and its
// uniform and constant ones kept, per source face and whole. Its authored
// normals are ignored, and its primvars of integers but uniform and
// constant ones dropped with a debug message. Fails as ConvertMesh does,
// and with the reason OpenSubdiv cannot refine it.
[[nodiscard]] std::expected<ConvertedMesh, std::string> RefineMesh(
    const SourceMesh& source, double meters_per_unit, const DicingView& view,
    std::span<const host::Instance> instances);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
