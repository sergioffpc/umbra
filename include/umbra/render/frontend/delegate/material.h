// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Translates materials, as Hydra gives them, into their host copies. The
// host copy is a neutral material network
// (docs/adr/0008-materials-cross-as-neutral-networks.md). This file owns
// what a material is: the BSDF, material networks, MaterialX and OSL.
//
// The BSDF. A material says how a surface scatters the light that reaches
// it. Its core is the bidirectional scattering distribution function
// (BSDF) f(x, ωi, ωo), in 1/sr. f is the ratio of two quantities:
//
// - the radiance scattered out of the point x toward ωo;
// - the irradiance that arrives at x from ωi.
//
// include/umbra/render/frontend/delegate/light.h defines radiance and
// irradiance. The rendering equation then gives the radiance leaving x:
//
//   Lo(x, ωo) = Le(x, ωo) + ∫ f(x, ωi, ωo) Li(x, ωi) |cos θi| dωi
//
// The integral runs over the sphere of directions ωi. Le is the radiance x
// emits, and Li the radiance arriving from ωi. θi is the angle between ωi
// and the surface's normal.
//
// A physical BSDF has three properties:
//
// - it is never negative;
// - it is reciprocal: f(x, ωi, ωo) = f(x, ωo, ωi), for reflection;
// - it conserves energy: its albedo, ∫ f(x, ωi, ωo) |cos θi| dωi, is at
//   most 1 for every ωo.
//
// The BSDF's reflective half is the BRDF, and its transmissive half the
// BTDF. The simplest BSDF is Lambert's diffuse BRDF, f = ρ / π, with
// ρ ∈ [0, 1] the albedo. It scatters equally in every direction. Its albedo
// is ρ, since ∫ cos θi dωi = π over the hemisphere. Oren and Nayar's diffuse
// BRDF generalizes Lambert's to rough surfaces of V-shaped facets. At
// roughness 0, it is Lambert's.
//
// Material networks. Materials reach umbra as networks of shading nodes, a
// dataflow graph. Each node computes outputs from its inputs. An input holds
// either a value, a parameter, or a connection to another node's output.
// The network's surface terminal names the output that shades the surface.
// umbra takes two kinds of node:
//
// - MaterialX nodes. Each is an instance of a nodedef (ND_<node>_<type>),
//   which declares its typed inputs and outputs. MaterialX's pbr nodes
//   build BSDFs as values. ND_oren_nayar_diffuse_bsdf outputs a BSDF.
//   ND_surface turns a BSDF and an emission into a surfaceshader, the type
//   a surface terminal takes. UsdPreviewSurface's shaders have MaterialX
//   nodedefs of their own, so umbra translates them into those.
// - OSL shaders, compiled into .oso files. An OSL shader's output is a
//   closure: a weighted sum of BSDFs and emission, named symbolically. The
//   renderer evaluates and samples the closure, rather than taking a color
//   computed at the point.
//
// A network's colors carry no spectral kind. A color may reach a closure
// through any number of nodes, and the closure gives the color its kind
// (docs/adr/0007-spectral-rendering-from-acescg.md). Color spaces are in
// include/umbra/base/bridge/ocio/ocio.h.
//
// The host copy. The translated network holds the nodes, their parameters
// as umbra values, and their connections. Its colors are in ACEScg. Its
// textures resolve to absolute files, each with its color space. The
// network is neutral: it holds no type of OpenUSD, MaterialX or OSL, and no
// shader code. It holds only nodedef ids and .oso paths, values and
// connections.
//
// A material that does not translate renders with the fallback material.
// The fallback is Lambert's BRDF of albedo 0.18, through MaterialX's
// Oren-Nayar node at roughness 0. 18% gray is the mean reflectance that
// photographers assume of a scene. Nothing in umbra compiles or evaluates
// the networks. The devices receive them as they are. The devices shade
// every surface as matte, in the network's base color
// (include/umbra/render/backend/material/base_color.h).
//
// Sources:
// - James T. Kajiya, "The Rendering Equation", Computer Graphics 20(4)
//   (Proceedings of SIGGRAPH 86), 1986, doi:10.1145/15886.15902. It gives
//   the rendering equation, its eq. 1. This file writes it as an integral
//   over directions, where Kajiya writes it over surface points.
// - Michael Oren and Shree K. Nayar, "Generalization of Lambert's
//   Reflectance Model", Proceedings of SIGGRAPH 94, 1994,
//   doi:10.1145/192161.192213. It gives the rough diffuse BRDF of V-shaped
//   facets.
// - Doug Smythe and Jonathan Stone, "MaterialX: An Open Standard for
//   Network-Based CG Object Looks", version 1.39, 2025,
//   third_party/MaterialX/documents/Specification/
//   MaterialX.Specification.md. It gives nodedefs and node graphs, with the
//   physically based nodes in MaterialX.PBRSpec.md.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <expected>
#include <string>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// A texture whose file does not resolve. Its node renders its fallback
// value.
struct UnresolvedTexture {
  // The path of its node's prim.
  pxr::SdfPath node;
  // The asset path, as authored.
  std::string asset;
};

// A translated material. It holds the network, or the reason it does not
// translate. It also lists the textures that do not resolve. It lists the
// connected terminals other than the surface, which umbra does not take.
struct TranslatedMaterial {
  // The network, or the reason it does not translate, which a warning
  // says. A prim whose network does not translate renders with the fallback
  // material.
  std::expected<scene::MaterialNetwork, std::string> network;
  // The textures dropped because they do not resolve. Their parameters are
  // left out, so their nodes render their fallback values.
  std::vector<UnresolvedTexture> unresolved;
  // The connected terminals that umbra does not render, such as
  // "displacement" and "volume". Warnings name them.
  std::vector<std::string> unsupported_terminals;
};

// Translates the surface of the material network `network`:
//
// - Each node's shader becomes a MaterialX nodedef, or else the .oso
//   shader its OSL:sourceAsset names. UsdPreviewSurface's nodes become
//   their nodedefs: ND_UsdPreviewSurface_surfaceshader, ND_UsdUVTexture,
//   and so on.
// - Each color, color arrays included, converts into ACEScg from its color
//   space.
// - Each asset parameter is a texture. Ar resolves it, with its color
//   space. auto becomes sRGB or raw, as the file tells. A texture that does
//   not resolve is dropped.
//
// The network does not translate in three cases:
//
// - a node has an unknown shader, or a parameter of a type umbra does not
//   take;
// - a color does not convert;
// - there is no surface.
//
// Fails with kInvalidArgument for a texture or shader inside a package
// (.usdz), which is not a file.
[[nodiscard]] std::expected<TranslatedMaterial, base::core::Error>
TranslateMaterial(const pxr::HdMaterialNetworkInterface& network);

// The render contexts of the material networks that umbra takes, in order:
// MaterialX ("mtlx"), then the universal one, which holds
// UsdPreviewSurface networks. The first context a material authors is
// chosen.
[[nodiscard]] const pxr::TfTokenVector& MaterialRenderContexts();

// The shader source types that umbra takes: MaterialX ("mtlx"), then OSL.
// Hydra prefers them in that order for a shader that has several.
[[nodiscard]] const pxr::TfTokenVector& ShaderSourceTypes();

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
