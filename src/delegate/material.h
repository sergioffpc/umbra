// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Materials, as Hydra gives them, translated into their host copies, neutral
// material networks (docs/adr/0008-materials-cross-as-neutral-networks.md):
// nodes that are MaterialX nodedefs or .oso shaders, their parameters as
// umbra values, with colors in ACEScg
// (docs/adr/0007-spectral-rendering-from-acescg.md) and textures resolved to
// absolute files with their color spaces, and their connections. This file
// owns what a material is: the BSDF, material networks, MaterialX and OSL.
//
// A material says how a surface scatters the light that reaches it. Its
// core is the bidirectional scattering distribution function (BSDF)
// f(x, ωi, ωo), in 1/sr: the ratio of the radiance scattered out of the
// point x toward ωo to the irradiance that arrives at x from ωi
// (radiance and irradiance are defined in src/delegate/light.h). The
// radiance leaving x is then given by the rendering equation,
//   Lo(x, ωo) = Le(x, ωo) + ∫ f(x, ωi, ωo) Li(x, ωi) |cos θi| dωi,
// over the sphere of directions ωi, with Le the radiance x emits, Li the
// radiance arriving from ωi and θi the angle between ωi and the surface's
// normal. A physical BSDF is never negative, is reciprocal
// (f(x, ωi, ωo) = f(x, ωo, ωi), for reflection), and conserves energy: its
// albedo, ∫ f(x, ωi, ωo) |cos θi| dωi, is at most 1 for every ωo. The
// BSDF's reflective half is the BRDF, its transmissive half the BTDF. The
// simplest is Lambert's diffuse BRDF, f = ρ / π, with ρ ∈ [0, 1] the
// albedo: it scatters equally in every direction, and its albedo is ρ
// since ∫ cos θi dωi = π over the hemisphere. Oren and Nayar's diffuse
// BRDF generalizes it to rough surfaces of V-shaped facets, and is
// Lambert's at roughness 0.
//
// Materials reach umbra as networks of shading nodes, a dataflow graph:
// each node computes outputs from its inputs, and an input holds either a
// value (a parameter) or a connection to another node's output. The
// network's surface terminal names the output that is the surface's
// shading. umbra takes two kinds of node:
//   - MaterialX nodes, each an instance of a nodedef (ND_<node>_<type>),
//     which declares its typed inputs and outputs. Its pbr nodes build
//     BSDFs as values: ND_oren_nayar_diffuse_bsdf outputs a BSDF, and
//     ND_surface turns a BSDF and an emission into a surfaceshader, the
//     type a surface terminal takes. UsdPreviewSurface's shaders have
//     MaterialX nodedefs of their own, so they are translated into them.
//   - OSL shaders, compiled into .oso files, whose output is a closure: a
//     weighted sum of BSDFs and emission named symbolically, left for the
//     renderer to evaluate and sample, rather than a color computed at
//     the point.
// A network's colors carry no spectral kind: a color may reach a closure
// through any number of nodes, and the closure gives it its kind
// (docs/adr/0007-spectral-rendering-from-acescg.md; color spaces in
// include/umbra/ext/ocio/ocio.h).
//
// The material network is neutral: it holds no type of OpenUSD, MaterialX
// or OSL, and no shader code, only nodedef ids and .oso paths, values and
// connections. A material that does not translate renders with the
// fallback material, Lambert's BRDF of albedo 0.18 (an 18% gray, the mean
// reflectance photographers assume of a scene), through MaterialX's
// Oren-Nayar node at roughness 0. Nothing in umbra compiles or evaluates
// the networks. The devices receive them as they are, and shade every surface
// as matte, in the network's base color (include/umbra/material/base_color.h).
//
// Sources:
// - James T. Kajiya, "The Rendering Equation", Computer Graphics 20(4)
//   (Proceedings of SIGGRAPH 86), 1986, doi:10.1145/15886.15902; the
//   rendering equation, its eq. 1, written above as an integral over
//   directions rather than, as Kajiya writes it, over surface points.
// - Michael Oren and Shree K. Nayar, "Generalization of Lambert's
//   Reflectance Model", Proceedings of SIGGRAPH 94, 1994,
//   doi:10.1145/192161.192213; the rough diffuse BRDF of V-shaped facets.
// - Doug Smythe and Jonathan Stone, "MaterialX: An Open Standard for
//   Network-Based CG Object Looks", version 1.39, 2025,
//   third_party/MaterialX/documents/Specification/
//   MaterialX.Specification.md; nodedefs and node graphs, with the
//   physically based nodes in MaterialX.PBRSpec.md.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <expected>
#include <string>
#include <vector>

#include "host_copy.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// A texture whose file does not resolve: its node renders its fallback.
struct UnresolvedTexture {
  // The path of its node's prim.
  pxr::SdfPath node;
  // The asset path, as authored.
  std::string asset;
};

// A material, translated: its network, or why it does not translate, the
// textures that do not resolve, and the terminals other than the surface
// that are connected (displacement, volume), which umbra does not take.
struct TranslatedMaterial {
  // The network, or why it does not translate, which the warning says;
  // the prim then renders with the fallback material.
  std::expected<host::MaterialNetwork, std::string> network;
  // The textures dropped because they do not resolve; their parameters
  // are left out, so their nodes render their fallback values.
  std::vector<UnresolvedTexture> unresolved;
  // The connected terminals umbra does not render ("displacement",
  // "volume"), for the warnings.
  std::vector<std::string> unsupported_terminals;
};

// Translates the surface of the material network of `network`: each node's
// shader is a MaterialX nodedef (UsdPreviewSurface's nodes become theirs:
// ND_UsdPreviewSurface_surfaceshader, ND_UsdUVTexture, ...) or else the
// .oso shader its OSL:sourceAsset names; its colors, color arrays among
// them, are converted into ACEScg from their color space; its asset
// parameters are textures, resolved by Ar with their color space (auto
// becomes sRGB or raw, as the file tells), dropped when they do not
// resolve. The network does not translate when a node has an unknown shader
// or a parameter of a type umbra does not take, a color does not convert,
// or there is no surface. Fails with kInvalidArgument for a texture or
// shader inside a package (.usdz), which is not a file.
[[nodiscard]] std::expected<TranslatedMaterial, core::Error> TranslateMaterial(
    const pxr::HdMaterialNetworkInterface& network);

// The render contexts of the material networks umbra takes, the first
// authored chosen: MaterialX ("mtlx"), then the universal one, where
// UsdPreviewSurface networks are.
[[nodiscard]] const pxr::TfTokenVector& MaterialRenderContexts();

// The shader source types umbra takes, in the order Hydra prefers them for
// a shader that has several: MaterialX ("mtlx"), then OSL.
[[nodiscard]] const pxr::TfTokenVector& ShaderSourceTypes();

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
