// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Builds the host copy of a mesh that stands for a smooth surface. Such a mesh
// gives only a coarse cage of points, and asks for the smooth surface that
// follows from it, its limit surface. The host copy holds that surface, cut
// into triangles small enough for the view.
//
// include/umbra/render/frontend/subdivision/subdivision.h explains the surface,
// and include/umbra/render/frontend/subdivision/dicing.h how small the
// triangles are.

#pragma once

#include <expected>
#include <span>
#include <string>

#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/delegate/mesh.h"
#include "umbra/render/frontend/scene/host_copy.h"
#include "umbra/render/frontend/subdivision/dicing.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

// Converts `source`, a mesh that asks for subdivision, into its host copy.
// Its lengths are scaled by `meters_per_unit`. The host copy is the mesh's
// limit surface, refined through OpenSubdiv (subdivision::Refine). The
// triangles' edges look shorter than the dicing rate of `view`, on the
// one of `instances` that looks largest. The refinement honors the creases,
// corners, holes and interpolation rules. In the host copy:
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
    const SourceMesh& source, MetersPerUnit meters_per_unit,
    const subdivision::DicingView& view,
    std::span<const scene::Instance> instances);

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
