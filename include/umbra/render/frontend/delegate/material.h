// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Materials, and how each one is translated into its host copy. This file owns
// what a material is: what a BSDF and an albedo are, what a network of shading
// nodes is, and what MaterialX and OSL are.
//
// The problem. Chalk, gold and glass send light on in different ways, and there
// is no end to the surfaces that an artist may want. So a scene does not pick a
// material from a list. It builds one from small parts. umbra has to take that
// construction from USD in a form that its devices can use, with nothing of USD
// left in it.
//
// The BSDF. What a surface does with light is a function, the bidirectional
// scattering distribution function, BSDF for short. It is written f(ωᵢ, ωₒ). It
// takes two directions: ωᵢ, where the light comes from, and ωₒ, where it goes.
// It says how much of the light from ωᵢ the surface sends toward ωₒ:
//
//         ωᵢ                ωₒ
//           ╲              ╱
//             ╲          ╱
//               ╲      ╱
//    ─────────────●───────────────   the surface
//
// More exactly, it is the radiance that leaves toward ωₒ divided by the
// irradiance that arrives from ωᵢ.
// include/umbra/render/frontend/delegate/light.h explains both. Its unit is
// 1/sr. For a mirror, f is large for one ωₒ and 0 for the rest. For chalk, it
// is the same for all of them. The part of f for light that bounces off is
// called the BRDF, and the part for light that goes through is the BTDF.
//
// The BSDF of a real surface has three properties:
//
// - It is never negative.
// - It is reciprocal: for light that bounces off, swapping ωᵢ and ωₒ changes
//   nothing.
// - It conserves energy. The share of the arriving light that leaves again,
//   over all directions together, is called the albedo. It is at most 1.
//
// The integrator adds up the light that a BSDF sends toward the camera, by the
// rendering equation (include/umbra/render/backend/integrator/direct_light.h).
//
// Two matte BSDFs. The simplest is Lambert's, which sends light evenly to all
// sides (include/umbra/render/backend/material/lambert.h). Oren and Nayar's is
// for rough matte surfaces, such as clay. It treats the surface as covered in
// tiny V-shaped grooves, whose walls shadow and light each other. Its roughness
// says how steep they are. At a roughness of 0, the grooves are flat and it is
// Lambert's.
//
// Material networks. A material comes as a network of nodes. Each node is a
// small calculation with named inputs and outputs. An input holds a value, or
// is connected to the output of another node. For example, a matte wall with an
// image on it may be three nodes:
//
//   ┌─ image ────────┐      ┌─ matte BSDF ───┐      ┌─ surface ──┐
//   │ file: wall.png │      │                │      │            │
//   │            out ├─────▶│ color      out ├─────▶│ bsdf   out ├──▶
//   └────────────────┘      │ roughness: 0   │      └────────────┘
//                           └────────────────┘
//
// The last output, on the right, is the surface terminal. It is the one that
// the mesh takes its look from. Many meshes can share one material.
//
// umbra takes nodes from two systems:
//
// - MaterialX is an open standard for such networks. It declares each kind of
//   node, with its inputs, outputs and their types, in a nodedef.
//   ND_oren_nayar_diffuse_bsdf is one. Its output is a BSDF. ND_surface takes a
//   BSDF and the light that the surface itself gives off, and its output is
//   what a surface terminal takes.
// - OSL, the Open Shading Language, is a programming language for nodes. A
//   compiled OSL shader is an .oso file. Its output is a closure: a list of
//   BSDFs and emissions with a weight each, and not a finished color. The
//   renderer then chooses the directions to evaluate them in.
//
// USD also has a small system of its own, UsdPreviewSurface. MaterialX has
// nodedefs for its nodes, so umbra translates them into those.
//
// The host copy. The translated network holds what is needed and no type of
// USD, MaterialX or OSL (docs/adr/0008-materials-cross-as-neutral-networks.md).
// It holds the nodedef id or the .oso path of each node, its values, and its
// connections. The colors are in ACEScg, and each texture is an absolute path
// with the color space of its file (include/umbra/base/bridge/ocio/ocio.h). A
// color can pass through many nodes before it reaches a BSDF or an emission.
// Only there is it known whether it is the color of a surface or of a light, so
// the network does not say which it is
// (docs/adr/0007-spectral-rendering-from-acescg.md).
//
// What renders. umbra neither compiles nor runs the networks. Every surface
// renders as matte, in one color that is read from the network
// (include/umbra/render/backend/material/base_color.h). A material that does
// not translate gives its meshes the fallback material, a gray that sends back
// 18% of the light (include/umbra/render/frontend/delegate/own_materials.h).
//
// Sources:
// - James T. Kajiya, "The Rendering Equation", Computer Graphics 20(4)
//   (Proceedings of SIGGRAPH 86), 1986, doi:10.1145/15886.15902; the rendering
//   equation, eq. 1.
// - Michael Oren and Shree K. Nayar, "Generalization of Lambert's Reflectance
//   Model", Proceedings of SIGGRAPH 94, 1994, doi:10.1145/192161.192213; the
//   BRDF of rough matte surfaces with V-shaped facets.
// - Doug Smythe and Jonathan Stone, "MaterialX: An Open Standard for
//   Network-Based CG Object Looks", version 1.39, 2025,
//   third_party/MaterialX/documents/Specification/MaterialX.Specification.md;
//   nodedefs and node graphs, with the physically based nodes in
//   MaterialX.PBRSpec.md.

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

// A translated material: the network, or the reason it does not translate, with
// what umbra leaves out of it.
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
// - Each node's shader becomes a MaterialX nodedef, or else the .oso shader its
//   OSL:sourceAsset names. UsdPreviewSurface's nodes become their nodedefs:
//   ND_UsdPreviewSurface_surfaceshader, ND_UsdUVTexture, and so on.
// - Each color, color arrays included, converts into ACEScg from its color
//   space.
// - Each asset parameter is a texture. Ar, the part of OpenUSD that finds
//   files, gives its path. The texture keeps the name of its color space.
//   "auto" becomes sRGB or raw, as the file tells. A texture whose file is not
//   found is dropped.
//
// The network does not translate in three cases:
//
// - a node has an unknown shader, or a parameter of a type umbra does not take;
// - a color does not convert;
// - there is no surface.
//
// Fails with kInvalidArgument for a texture or shader inside a package (.usdz),
// which is not a file.
[[nodiscard]] std::expected<TranslatedMaterial, base::core::Error>
TranslateMaterial(const pxr::HdMaterialNetworkInterface& network);

// The render contexts of the material networks that umbra takes. A material may
// hold one network for each renderer or system, and the render context names
// which. umbra takes MaterialX's ("mtlx") first, then the universal one, which
// holds UsdPreviewSurface networks. The first context a material authors is
// chosen.
[[nodiscard]] const pxr::TfTokenVector& MaterialRenderContexts();

// The shader source types that umbra takes: MaterialX ("mtlx"), then OSL.
// Hydra prefers them in that order for a shader that has several.
[[nodiscard]] const pxr::TfTokenVector& ShaderSourceTypes();

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
