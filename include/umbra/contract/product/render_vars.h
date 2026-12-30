// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the image files of a render hold. This file owns what a render product,
// a render var, a channel, alpha and a light path expression are. It also holds
// the table of render vars.
//
// Render products. A render product is one image file that a render writes. In
// umbra it is an OpenEXR file. A render may write several, such as one for each
// of two cameras.
//
// The problem. A color is not all that people need of an image. Someone may
// want to add fog to it later, and fog is thicker over things that are far
// away. The color alone does not say how far away anything is. The renderer
// knows, since it has followed rays to every surface seen.
//
// Render vars. So a render product may hold more than one image of the same
// view. Each is a render var: one quantity, such as the color or the distance,
// with a value for every pixel. All vars of a product cover the same pixels:
//
//   beauty.0012.exr, a render product
//     ├── color     how much light reaches each pixel
//     ├── depth     how far away the surface seen is
//     └── normal    which way that surface faces
//
// Channels. A value may take more than one number. A color takes three, one
// each for red, green and blue. A channel is one such number per pixel, under
// a name of its own. In the file, the channels of a var form a layer, and carry
// the var's name (include/umbra/coordinator/image/channels.h). A product of
// four vars holds, for example:
//
//   var       channels                              how many
//   color     color.R, color.G, color.B, color.A    4
//   albedo    albedo.R, albedo.G, albedo.B          3
//   normal    normal.X, normal.Y, normal.Z          3
//   depth     depth.Z                               1
//
// Together they are 11 channels, so 11 numbers per pixel. The file sorts them
// by name, whatever the order of the vars
// (include/umbra/base/bridge/oiio/oiio.h). It stores each as a 16-bit or a
// 32-bit float (ChannelType in
// include/umbra/contract/product/render_product.h).
//
// The quantities. A pixel takes many samples, and each follows one ray from the
// camera. The value of a var is the mean over the pixel's samples
// (include/umbra/render/backend/pixel/accumulation.h). The pixel filter says
// where around the pixel's center the samples lie
// (include/umbra/render/backend/pixel/pixel_filter.h). All but the color
// describe the first hit: the first surface that the camera's ray meets.
//
// - color: the light that reaches the camera through the pixel, and the alpha.
//   The light is a radiance, in nits, as the camera's exposure scales it
//   (include/umbra/render/frontend/delegate/light.h). It holds the direct
//   light, and the light that comes by way of other surfaces
//   (include/umbra/render/backend/integrator/indirect_light.h). The file has it
//   in ACEScg (include/umbra/base/colorimetry/colorimetry.h).
// - depth: the distance to the first hit along the ray, in meters. When any of
//   the pixel's rays meets nothing, the depth is infinite.
// - normal: the direction that the first hit faces, in world space, on the side
//   that the ray comes from. It is the normal of the shape itself, the
//   geometric normal. Each component is within [−1, 1]. The mean of several
//   normals is shorter than 1 where they differ. A ray that meets nothing
//   counts as 0.
// - albedo: the share of the light that the first hit sends back, for red,
//   green and blue. umbra takes the material's base color
//   (include/umbra/render/backend/material/base_color.h). A ray that meets
//   nothing counts as 0.
// - guiding: the direction from which path guiding expects the most light to
//   reach the first hit, in world space. Path guiding learns, for each part
//   of the scene, where its light comes from
//   (include/umbra/render/backend/guiding/guiding_field.h). The var shows the
//   main direction of what it learned, to tell whether it found the light: a
//   wall that a window lights points at the window. It points at what sends
//   the light, and that may be another wall that the light bounced off. Where
//   light comes from two sides, the var shows the stronger. Each component is
//   within [−1, 1], and the mean of several directions is shorter than 1
//   where they differ. A ray that meets nothing counts as 0, and so does a
//   sample where the field has no answer or the frame has no field.
// - denoised: the color without its noise, the grain of a render with few
//   samples. No device renders it. The coordinator node, the process that
//   directs the render, computes it once the image is whole, from the color,
//   the albedo and the normal (include/umbra/coordinator/image/denoiser.h). It
//   keeps the color's alpha.
// - lpe and primvar: see below. No device renders them, so their pixels stay 0.
//
// What they are for. The depth lets a compositor, who joins images into one
// picture, add fog or blur without a new render. The normal lets them change
// the light a little. The albedo and the normal tell the denoiser an edge or a
// texture from noise. And a wrong normal shows a mistake that the color hides.
//
// Alpha. Alpha is the share of a pixel that is covered by what the camera sees,
// from 0 to 1. A pixel half filled by the edge of a wall, with nothing behind,
// has an alpha of 0.5. A compositor who puts a picture behind the image lets
// half of it show through there. umbra takes every pixel as covered whole. Its
// alpha is 1 everywhere, also where the rays meet nothing
// (include/umbra/render/backend/integrator/pixel_sums.h).
//
// How a scene asks for them. The scene names its products and vars in prims,
// the objects that OpenUSD builds a scene from
// (include/umbra/base/bridge/usd/render_settings.h). A RenderVar prim says
// where its quantity comes from in two attributes, sourceType and sourceName:
//
//   sourceType   sourceName              example
//   raw          a quantity by its name  "depth"
//   lpe          a light path expression "C<RD>L"
//   primvar      the name of a primvar   "st"
//
// Light path expressions. Light reaches the camera along many paths: straight
// from a lamp, or by way of a wall. A light path expression picks some of them.
// It is a pattern for text, a regular expression, over what happens along a
// path. The path is read from the camera to the light:
//
// - C is the camera, and L is a light.
// - <RD> is a meeting with a surface. R says that the surface reflects the
//   light. D says that the reflection is diffuse, which spreads the light to
//   all sides, as chalk does.
//
// So C<RD>L picks the light that one diffuse reflection sends to the camera.
// C<RD><RD>L picks the light that two of them pass on. An lpe var asks for the
// light of those paths alone. umbra keeps the var and its expression, and
// leaves the pixels at 0
// (docs/adr/0046-light-path-expressions-run-as-umbras-own-tables.md).
//
// Primvars. A primvar is a named value that a mesh carries over its surface,
// such as "st", which places an image on it
// (include/umbra/render/frontend/delegate/mesh.h). The var's dataType says how
// many numbers the value has.
//
// The table. Several parts of umbra have to agree on what a var is. The render
// node, the process that renders, makes a plane of memory for it. The
// coordinator node merges the planes that the render nodes send. If one took
// the normal for three channels and the other for four, every pixel after the
// first would be read from the wrong place. So both read kRenderVars, a table
// with one row per source.
//
// Names in Hydra. Hydra is OpenUSD's interface to renderers. It calls such a
// quantity an AOV, an arbitrary output variable, and binds each AOV to the
// memory it is rendered into by its name. That memory is a render buffer
// (include/umbra/render/frontend/delegate/render_pass.h). A row's `name` is
// both the AOV's name and the sourceName of a raw var.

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
  // What a device renders for it, or none when no device renders the source.
  std::optional<VarSource> rendered;
  // The var's channels. It is 0 for a primvar var, whose channels are the
  // components of its dataType.
  base::quantity::ChannelCount channels;
  // What the var's plane of a film holds. The color measures light, so it
  // holds CIE XYZ (kXyz). Every other source holds its own channels
  // (include/umbra/contract/product/film_value.h).
  FilmValue film = FilmValue::kAsShown;
  // Whether the denoise of a denoised var reads it.
  DenoiseRole denoise = DenoiseRole::kNone;
  // How the var's plane of a film folds, that is, merges with the same plane
  // of another film (see FoldKind in
  // include/umbra/contract/product/image.h). Every source of this table folds
  // as running means.
  FoldKind fold = FoldKind::kMean;
};

// Every source's traits, in the order of RenderVarSource. RenderVarOf finds
// a source's row by the source's value. IsInSourceOrder checks the order at
// compile time.
inline constexpr std::array<RenderVarTraits, 8> kRenderVars = {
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
            .source = RenderVarSource::kGuiding,
            .name = "guiding",
            .kind = RenderVarKind::kRaw,
            .rendered = VarSource::kGuiding,
            .channels = base::quantity::ChannelCount(3),
            .denoise = DenoiseRole::kNone,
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
// has no buffer to render into, and umbra leaves it out.
inline constexpr base::quantity::ChannelCount kMaxChannels(4);

// Returns the source of a var of `source_type` whose source name is
// `source_name`. The source type decides:
// - "lpe" and "primvar" have a source of their own. The function does not
//   check the name;
// - "raw" has a source only when umbra knows the name;
// - "intrinsic" has none, since UsdRender says that it is unimplemented. Nor
//   has any other type.
[[nodiscard]] std::optional<RenderVarSource> SourceOf(
    std::string_view source_type, std::string_view source_name);

// Returns how many numbers a value of USD's `data_type` holds:
// - a vector type: the count at the end of its name (3 for color3f, 2 for
//   float2 and texCoord2h);
// - an N×N matrix: N² (matrix2d, matrix4d, frame4d);
// - a quaternion: 4;
// - a single number (float, half, int), or a count outside 1 to 4: 1.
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
      .scene_window = product.scene_window,
      .pixel_aspect_ratio = product.pixel_aspect_ratio,
      .aspect_ratio_conform_policy = product.aspect_ratio_conform_policy,
  };
}

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
