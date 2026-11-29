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
// point x towards ωo to the irradiance that arrives at x from ωi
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
// the networks: the devices receive them as they are, and the
// integrator is a placeholder.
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

#ifndef UMBRA_DELEGATE_MATERIAL_H_
#define UMBRA_DELEGATE_MATERIAL_H_

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "host_copy.h"
#include "sync_counter.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The color space of a USD color that authors none: scene-linear Rec.709,
// by its name in OpenColorIO's CG config, as USD assumes of an untagged
// color.
inline constexpr std::string_view kDefaultColorSpace = "lin_rec709_scene";

// Converts `rgb`, RGB triples one after another, in place into ACEScg from
// the color space `color_space`, kDefaultColorSpace when empty. Fails as
// ext::ocio::ConvertToAcescg does.
[[nodiscard]] std::expected<void, core::Error> ConvertColorToAcescg(
    const pxr::TfToken& color_space, std::span<float> rgb);

// The primvar a prim's display color is: a color3f per prim, face or
// vertex, in the color space its colorSpace metadata names.
inline constexpr std::string_view kDisplayColor = "displayColor";

// The names of umbra's own materials, which no prim path can be, since a
// path starts with '/': the keys they are held by in the ledger.
// The key of the fallback material (see FallbackMaterial).
inline constexpr std::string_view kFallbackMaterial = "fallback";
// The key of the display color material (see DisplayColorMaterial).
inline constexpr std::string_view kDisplayColorMaterial = "displayColor";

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

// A Material prim, synced: its network for MaterialX or the universal
// render context, translated.
class MaterialPrim final : public pxr::HdMaterial {
 public:
  // Counts its sync into `counter`, unless it is a fallback prim.
  MaterialPrim(const pxr::SdfPath& prim_id,
               SyncCounter* UMBRA_NULLABLE counter);

  // Every bit: a material translates its whole network at each sync.
  [[nodiscard]] pxr::HdDirtyBits GetInitialDirtyBitsMask() const override;
  // Translates its network (HdSprim's contract), unless it is a fallback
  // prim.
  void Sync(pxr::HdSceneDelegate* scene_delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits) override;

  // Its translation once synced, or the error that stops the render.
  [[nodiscard]] const std::expected<TranslatedMaterial, core::Error>&
  translation() const UMBRA_LIFETIMEBOUND {
    return translation_;
  }
  // Its network, its host copy, when it translates; none otherwise.
  [[nodiscard]] const host::MaterialNetwork* UMBRA_NULLABLE
  network() const UMBRA_LIFETIMEBOUND;
  // Whether it synced since its host copy was last committed.
  [[nodiscard]] bool IsChanged() const { return changed_ == Changed::kYes; }
  // Frees its host copy, once committed: it is then as before its sync.
  void FreeHostCopy();

 private:
  // Whether it synced since its host copy was last committed: the commit
  // takes only the materials that did.
  enum class Changed : std::uint8_t { kNo, kYes };

  // Where it counts its syncs; null for a fallback prim, which translates
  // nothing.
  SyncCounter* UMBRA_NULLABLE counter_;
  // See Changed.
  Changed changed_ = Changed::kNo;
  // See translation(): "not synced" before a sync and after the commit.
  std::expected<TranslatedMaterial, core::Error> translation_;
};

// The render contexts of the material networks umbra takes, the first
// authored chosen: MaterialX ("mtlx"), then the universal one, where
// UsdPreviewSurface networks are.
[[nodiscard]] const pxr::TfTokenVector& MaterialRenderContexts();

// The shader source types umbra takes, in the order Hydra prefers them for
// a shader that has several: MaterialX ("mtlx"), then OSL.
[[nodiscard]] const pxr::TfTokenVector& ShaderSourceTypes();

// The fallback material: an 18% gray diffuse, Lambert's BRDF of albedo
// 0.18 in ACEScg (MaterialX's Oren-Nayar at roughness 0) into a surface.
[[nodiscard]] host::MaterialNetwork FallbackMaterial();

// The material of meshes without one that have a display color: a
// UsdPreviewSurface whose diffuseColor is their displayColor primvar, 18%
// gray where it has none. The primvar is converted into ACEScg at the
// mesh's sync (see ConvertDisplayColor).
[[nodiscard]] host::MaterialNetwork DisplayColorMaterial();

// The absolute file `asset` resolves to, through Ar, or none when it does
// not resolve. Fails with kInvalidArgument, naming `owner`, when it is
// inside a package (.usdz), which is not a file.
[[nodiscard]] std::expected<std::optional<std::string>, core::Error>
ResolveAsset(const pxr::SdfAssetPath& asset, const pxr::SdfPath& owner);

// Whether the texels of `file` are sRGB, by USD's convention: as its
// metadata says, or else when it is 8-bit with 3 or 4 channels. The first
// tile of a UDIM set tells. Opens the file's header, so it is not cheap;
// false when the file does not open.
[[nodiscard]] bool IsSrgb(const std::string& file);

// The color space of the texels of the texture `file`, by its name in the
// OpenColorIO config: `authored`, else `fallback`. auto becomes sRGB or
// raw, as the file tells. Fails with why when the config has no such color
// space.
[[nodiscard]] std::expected<std::string, std::string> TextureColorSpace(
    const pxr::TfToken& authored, const std::string& file,
    std::string_view fallback);

// Converts the displayColor of `primvars`, those of the prim at `prim_id`,
// if any, into ACEScg from the color space Hydra gives it,
// kDefaultColorSpace when none; drops it, with a warning, when it does not
// convert.
void ConvertDisplayColor(pxr::HdSceneDelegate& delegate,
                         const pxr::SdfPath& prim_id,
                         std::vector<host::Primvar>& primvars);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_MATERIAL_H_
