// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file builds the host copy of a mesh that asks for subdivision. The
// host copy is the mesh's limit surface, refined into triangles for the
// dicing view. Subdivision is explained in src/delegate/subdivision.h, and
// dicing in src/delegate/dicing.h.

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

// Converts `source`, a mesh that asks for subdivision, into its host copy.
// Its lengths are scaled by `meters_per_unit`. The host copy is the mesh's
// limit surface, refined through OpenSubdiv (subdivision::Refine). The
// triangles' edges look shorter than the dicing rate of `view`, on the
// closest of `instances`. The refinement honors the creases, corners, holes
// and interpolation rules. In the host copy:
// - the points are one array per motion sample;
// - the normals are the limit surface's, at the frame, at each corner of a
//   face's tessellation;
// - vertex primvars are refined smoothly, as the points are;
// - varying primvars are refined linearly;
// - face-varying primvars follow faceVaryingLinearInterpolation;
// - uniform and constant primvars are kept, per source face and whole.
//
// Authored normals are ignored. Primvars of integers, other than uniform and
// constant ones, are dropped with a debug message. RefineMesh fails as
// ConvertMesh does. It fails too, with the reason, when OpenSubdiv cannot
// refine the mesh.
[[nodiscard]] std::expected<ConvertedMesh, std::string> RefineMesh(
    const SourceMesh& source, double meters_per_unit, const DicingView& view,
    std::span<const host::Instance> instances);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
