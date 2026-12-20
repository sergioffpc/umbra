// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The table of render vars, one row a source. The render delegate and the
// coordinator node read it. A row gives the var's AOV name, the source a device
// renders for it, its channels, what a film holds of it, and whether the
// denoise reads it. This file also gives the image a render product renders.
//
// Render products and render vars. A render writes render products. A render
// product is an image file, an OpenEXR file in umbra. Each product holds
// render vars. A render var is one quantity per pixel of the product's data
// window. A var is a layer of the file, named after the var. The var "color"
// gives the channels color.R, color.G, color.B and color.A.
//
// The stage authors them with the UsdRender schema:
// - A RenderSettings prim names its products, the RenderProduct prims.
// - A RenderProduct prim gives its file, camera, resolution and data window.
//   It lists its vars, the RenderVar prims, in orderedVars.
// - A RenderVar prim says where its quantity comes from, in two attributes:
//   sourceType and sourceName. umbra reads the source types raw, lpe and
//   primvar.
//
// The source types differ in what sourceName holds:
// - raw: sourceName names a quantity the renderer knows, such as "color" or
//   "depth".
// - lpe: sourceName is a light path expression. This is a regular expression
//   over the events of a light path: C the camera, R a reflection, D a
//   diffuse reflection, L a light. "C<RD>L" matches the light that reaches
//   the camera after exactly one diffuse reflection.
// - primvar: sourceName names a primvar, a value the mesh carries over its
//   surface. An example is "st", the texture coordinates. The var's dataType
//   gives its number of channels.
//
// Channels. A channel is one number per pixel, under a name. A pixel holds a
// list of channels, not one color. A photograph holds three, R, G and B, and
// often A, its alpha. An OpenEXR file holds as many channels as it is given,
// each named. A var takes the channels its quantity needs:
// - color: four, R, G, B and the alpha A;
// - albedo: three, R, G and B;
// - normal: three, X, Y and Z;
// - depth: one, Z.
//
// A product with those four vars holds eleven channels per pixel. Its file
// sorts them by name, albedo.R to normal.Z, whatever the order of the vars
// (see include/umbra/base/bridge/oiio/oiio.h).
//
// The channels beyond the color let a product serve more than display:
// - The denoiser removes the color's noise better given the albedo and the
//   normal. They tell it a true edge or texture from noise (see
//   include/umbra/coordinator/image/denoiser.h).
// - A compositor adds fog or depth of field from the depth. It relights a
//   little from the normal. Neither needs a new render.
// - A wrong normal or albedo shows a bug that the color hides.
//
// A var's channels live in a render buffer, which holds 1 to 4 float32
// channels per pixel (see
// include/umbra/render/frontend/delegate/render_pass.h). A var whose quantity
// has more components is left out. The file stores each channel as a 16-bit
// half or a 32-bit float (see ChannelType in
// include/umbra/contract/product/render_product.h).
// include/umbra/coordinator/image/channels.h names the channels.
//
// What each quantity is. Every value is per pixel: the mean of the pixel's
// samples, placed by the pixel filter (see
// include/umbra/render/backend/pixel/pixel_filter.h). Every quantity but the
// color is taken at the first hit, the first surface each camera ray hits.
// - color: the radiance L that reaches the camera through the pixel, and its
//   alpha. Radiance is the flux a ray carries per unit projected area and
//   per unit solid angle (see include/umbra/render/frontend/delegate/light.h).
//   It is in W/(m²·sr), per channel of the reference color space, ACEScg. The
//   alpha is the pixel's coverage, in [0, 1]. A film holds the color in CIE
//   XYZ. The color becomes ACEScg once the film is folded (see
//   include/umbra/coordinator/image/film_color.h). The color is the direct
//   light (include/umbra/render/backend/integrator/direct_light.h).
// - denoised: the denoised color, with the color's alpha. The denoiser
//   computes it from the color, the albedo and the normal once the whole
//   image is rendered (see include/umbra/coordinator/image/denoiser.h). No
//   device renders it.
// - depth: the distance along the camera ray to the first hit, in meters.
// - normal: the shading normal of the first hit, in world space. It is a
//   unit vector whose components are in [-1, 1].
// - albedo: the diffuse reflectance of the first hit, per channel, in
//   [0, 1]. It is the fraction of the light that a perfectly diffuse surface
//   of the hit's material would reflect.
// - lpe and primvar: umbra reads their expression or primvar's name. No
//   device renders them, so their render buffers stay at 0.
//
// The albedo and the normal are the denoise's auxiliary features. A product
// with a denoised var renders them, whether or not it has vars of them (see
// include/umbra/contract/product/buffer_layout.h).
//
// AOVs. Hydra calls what a render pass writes per pixel an AOV, an arbitrary
// output variable. Hydra binds each AOV to a render buffer by its name.
// umbra's render vars are those AOVs on the Hydra side. The render task binds
// each var's render buffer under the AOV name of the var's source. That name
// is the `name` of the source's row in kRenderVars. It is also the sourceName
// of the source's raw var.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/film_value.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// How the stage gives the vars of a source.
enum class RenderVarKind : std::uint8_t {
  // A raw var: its sourceType is raw, and its sourceName is the source's
  // name.
  kRaw,
  // An lpe or primvar var: its sourceType is the source's name. Its
  // sourceName is the var's own expression or primvar.
  kNamed,
};

// Whether the denoise of a denoised var reads the vars of a source.
enum class DenoiseRole : std::uint8_t {
  // The denoise does not read it.
  kNone,
  // The denoise reads it. It is the color that the denoise denoises, or an
  // auxiliary feature: the albedo or the normal. A product with a denoised
  // var renders it, whether or not the product has a var of it.
  kInput,
};

// What a render var of one source is.
struct RenderVarTraits {
  // The source this row describes: its index in kRenderVars.
  RenderVarSource source = RenderVarSource::kColor;
  // The name of the AOV that binds the source's render buffer. It is also
  // the sourceName of the source's raw var, when the source has one.
  std::string_view name;
  // How the stage gives the source's vars.
  RenderVarKind kind = RenderVarKind::kRaw;
  // The source a device renders for it. It is none when no device renders
  // the source.
  std::optional<VarSource> rendered;
  // The var's channels. It is 0 for a primvar var, whose channels are the
  // components of its dataType.
  base::quantity::ChannelCount channels;
  // What the var's plane of a film holds. The color, which measures light,
  // holds CIE XYZ (kXyz). Every other source holds its own channels.
  FilmValue film = FilmValue::kAsShown;
  // Whether the denoise of a denoised var reads it.
  DenoiseRole denoise = DenoiseRole::kNone;
  // How the var's plane of a film folds with another film's. Every source
  // of this table folds as running means. A var of ranked entries, such as
  // Cryptomatte's, folds by key (see FoldKind in
  // include/umbra/contract/product/image.h).
  FoldKind fold = FoldKind::kMean;
};

// Every source's traits, in the order of RenderVarSource. RenderVarOf finds
// a source's row by the source's value. IsInSourceOrder checks the order at
// compile time.
inline constexpr std::array<RenderVarTraits, 7> kRenderVars = {
    {
        {
            .source = RenderVarSource::kColor,
            .name = "color",
            .kind = RenderVarKind::kRaw,
            .rendered = VarSource::kColor,
            .channels = base::quantity::ChannelCount(4),
            .film = FilmValue::kXyz,
            .denoise = DenoiseRole::kInput,
        },
        {
            .source = RenderVarSource::kDenoisedColor,
            .name = "denoised",
            .kind = RenderVarKind::kRaw,
            .rendered = std::nullopt,
            .channels = base::quantity::ChannelCount(4),
            .denoise = DenoiseRole::kNone,
        },
        {
            .source = RenderVarSource::kDepth,
            .name = "depth",
            .kind = RenderVarKind::kRaw,
            .rendered = VarSource::kDepth,
            .channels = base::quantity::ChannelCount(1),
            .denoise = DenoiseRole::kNone,
        },
        {
            .source = RenderVarSource::kNormal,
            .name = "normal",
            .kind = RenderVarKind::kRaw,
            .rendered = VarSource::kNormal,
            .channels = base::quantity::ChannelCount(3),
            .denoise = DenoiseRole::kInput,
        },
        {
            .source = RenderVarSource::kAlbedo,
            .name = "albedo",
            .kind = RenderVarKind::kRaw,
            .rendered = VarSource::kAlbedo,
            .channels = base::quantity::ChannelCount(3),
            .denoise = DenoiseRole::kInput,
        },
        {
            .source = RenderVarSource::kLpe,
            .name = "lpe",
            .kind = RenderVarKind::kNamed,
            .rendered = std::nullopt,
            .channels = base::quantity::ChannelCount(3),
            .denoise = DenoiseRole::kNone,
        },
        {
            .source = RenderVarSource::kPrimvar,
            .name = "primvar",
            .kind = RenderVarKind::kNamed,
            .rendered = std::nullopt,
            .channels = base::quantity::ChannelCount(0),
            .denoise = DenoiseRole::kNone,
        },
    },
};

// Whether kRenderVars holds each source at its own index.
[[nodiscard]] constexpr bool IsInSourceOrder() {
  for (std::size_t index = 0; index < kRenderVars.size(); ++index) {
    if (static_cast<std::size_t>(kRenderVars.at(index).source) != index) {
      return false;
    }
  }
  return true;
}
static_assert(IsInSourceOrder());

// Returns the row of kRenderVars for `source`, in constant time.
[[nodiscard]] constexpr const RenderVarTraits& RenderVarOf(
    RenderVarSource source) {
  return kRenderVars.at(static_cast<std::size_t>(source));
}

// Returns the source of the raw var named `name`. Returns none when umbra
// has no such var.
[[nodiscard]] constexpr std::optional<RenderVarSource> RawSource(
    std::string_view name) {
  for (const RenderVarTraits& var : kRenderVars) {
    if (var.kind == RenderVarKind::kRaw && var.name == name) {
      return var.source;
    }
  }
  return std::nullopt;
}

// The most channels a render buffer holds. A var whose quantity has more
// components has no buffer to render into.
inline constexpr base::quantity::ChannelCount kMaxChannels(4);

// Returns the source of a var of `source_type` whose source name is
// `source_name`. The source type is "raw", "lpe", "primvar" or
// "intrinsic". An lpe or primvar var has its source, with the name
// unchecked. A raw var has one only when umbra knows its name. An
// intrinsic var has none, since UsdRender leaves intrinsic vars
// unimplemented.
[[nodiscard]] std::optional<RenderVarSource> SourceOf(
    std::string_view source_type, std::string_view source_name);

// Returns the components of a value of USD's `data_type`:
// - a vector type: its trailing count (color3f, float2, texCoord2h);
// - an N×N matrix: N² (matrix2d, matrix4d, frame4d);
// - a quaternion: 4;
// - a scalar (float, half, int), or a trailing count outside 1 to 4: 1.
[[nodiscard]] std::uint32_t ComponentsOf(std::string_view data_type);

// Returns the channels of a var of `source` whose dataType is `data_type`.
// A source of fixed channels gives its own. A primvar, which has no fixed
// channels, gives the components of its dataType. The result is none when
// the dataType has more components than a render buffer holds (matrix3d,
// matrix4d, frame4d).
[[nodiscard]] std::optional<base::quantity::ChannelCount> VarChannels(
    RenderVarSource source, std::string_view data_type);

// Returns the type of a var's channels in its file. `authored` is the
// dataType the var's prim authors, or none.
// - kHalf: no dataType, or a half type. UsdRender spells a half type with a
//   "half" prefix or an "h" suffix (half3, color3h).
// - kFloat: every other dataType.
[[nodiscard]] ChannelType ChannelTypeOf(
    std::optional<std::string_view> authored);

// Returns the image `product` renders, as a device takes it in the frame
// parameters. The image holds the product's resolution, data window, pixel
// aspect ratio and conform policy (see include/umbra/contract/product/image.h).
[[nodiscard]] constexpr Image ImageOf(const RenderProduct& product) {
  return {
      .resolution = product.resolution,
      .window = product.window,
      .pixel_aspect_ratio = product.pixel_aspect_ratio,
      .aspect_ratio_conform_policy = product.aspect_ratio_conform_policy,
  };
}

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
