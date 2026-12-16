// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a render var of each source is, in one table that the render delegate
// and the coordinator read: the name of its AOV, the source a device renders
// for it, its channels, what a film holds of it and whether the denoise reads
// it; and the image a render product renders.
//
// Render products and render vars. A render does not make one picture: it
// writes render products, each an image file (an OpenEXR file in umbra),
// and each product holds render vars, each one quantity per pixel of the
// product's data window. A var is a layer of the file, named after it
// ("color" gives the channels color.R, color.G, color.B, color.A). The
// stage authors them with UsdRender's schema: a RenderSettings prim names
// its products (RenderProduct prims, each with its file, camera,
// resolution and data window), and each product its orderedVars
// (RenderVar prims). A RenderVar says where its quantity comes from by two
// attributes: its sourceType, of which umbra reads raw, lpe and primvar,
// and its sourceName. A raw var names a quantity the renderer knows
// ("color", "depth"); an lpe var's sourceName is a light path expression,
// a regular expression over the events of a light path (C the camera, R a
// reflection, D a diffuse one, L a light: "C<RD>L" matches the light
// reaching the camera after exactly one diffuse reflection); a primvar
// var's sourceName names a primvar, a value the mesh carries over its
// surface ("st", its texture coordinates). Its dataType gives the number
// of channels of a primvar var.
//
// Channels. A channel is one number per pixel, under a name. A pixel of an
// image holds a list of channels, not one color: a photograph holds three,
// R, G and B, and often A, its alpha; an OpenEXR file holds as many as it
// is given, each named. A var takes the channels its quantity needs: four
// for color (R, G, B and the alpha A), three for the albedo (R, G, B) and
// for the normal (X, Y, Z), one for depth (Z). A product with those four
// vars holds eleven channels per pixel, which its file keeps sorted by
// name, albedo.R to normal.Z, whatever the order of its vars (see
// include/umbra/ext/oiio/oiio.h).
//
// The channels beyond the color are what lets a product serve more than
// display. The denoiser removes the color's noise better given the albedo
// and the normal, which tell it a true edge or texture from noise (see
// include/umbra/render/denoiser.h); a compositor adds fog or depth of field
// from the depth, or relights a little from the normal, without rendering
// again; and a wrong normal or albedo shows a bug the color hides.
//
// A var's channels live in a render buffer, float32 with 1 to 4 channels
// per pixel (see src/delegate/render_pass.h), so a var whose quantity has
// more components is left out. The file stores each channel as a 16-bit
// half or a 32-bit float (see ChannelType in
// include/umbra/render/render_product.h), and names it as
// include/umbra/render/channels.h does.
//
// What each quantity is. Every value is per pixel, the mean of the pixel's
// samples, placed by the pixel filter (see
// include/umbra/film/pixel_filter.h); all but the color are taken at the
// first surface each camera ray hits, the first hit:
//
// - color: the radiance L reaching the camera through the pixel, the flux
//   a ray carries per unit projected area and solid angle (see
//   src/delegate/light.h), in W/(m²·sr) per channel of the reference color
//   space, ACEScg, and its alpha, the pixel's coverage, in [0, 1]. A film
//   holds it in CIE XYZ, and it becomes ACEScg once the film is folded (see
//   include/umbra/render/film_color.h). The integrator is a placeholder, whose
//   color is not radiance (see include/umbra/integrator/placeholder.h).
// - denoised: the color, denoised from the color, the albedo and the
//   normal once the whole image is rendered, with the color's alpha (see
//   include/umbra/render/denoiser.h). No device renders it.
// - depth: the distance along the camera ray to the first hit, in meters.
// - normal: the shading normal of the first hit, in world space, a unit
//   vector whose components are in [-1, 1].
// - albedo: the diffuse reflectance of the first hit, the fraction of the
//   light a perfectly diffuse surface of its material would reflect, per
//   channel, in [0, 1].
// - lpe and primvar: read with their expression or primvar's name, but no
//   device renders them: their render buffers stay at 0.
//
// The albedo and the normal are the denoise's auxiliary features, and are
// rendered for a product with a denoised var whether or not it has
// vars of them (see include/umbra/render/buffer_layout.h).
//
// AOVs. Hydra names what a render pass writes per pixel an AOV, an
// arbitrary output variable, and binds each to a render buffer by its
// name. umbra's render vars are those AOVs on the Hydra side: the render
// task binds each var's render buffer under the AOV name of its source,
// the `name` of its row in kRenderVars, which is also the sourceName of
// its raw var.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/render/film_color.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// How the vars of a source are given on the stage.
enum class RenderVarKind : std::uint8_t {
  // A raw var, of sourceType raw, whose sourceName is the source's name.
  kRaw,
  // An lpe or primvar var, whose sourceType is the source's name and whose
  // sourceName is its own expression or primvar.
  kNamed,
};

// Whether the denoise of a denoised var reads the vars of a source.
enum class DenoiseRole : std::uint8_t {
  // The denoise does not read it.
  kNone,
  // The denoise reads it: the color it denoises, or one of its auxiliary
  // features, the albedo and the normal. A product with a denoised var
  // renders it whether or not it has a var of it.
  kInput,
};

// What a render var of one source is.
struct RenderVarTraits {
  // The source this row describes: its index in kRenderVars.
  RenderVarSource source = RenderVarSource::kColor;
  // The name of the AOV that binds its render buffer, which is also the
  // sourceName of its raw var, if it has one.
  std::string_view name;
  // How its vars are given on the stage.
  RenderVarKind kind = RenderVarKind::kRaw;
  // The source a device renders for it: none for those no device renders.
  std::optional<device::VarSource> rendered;
  // Its channels: 0 for a primvar var, which has as many as its dataType
  // has components.
  std::uint32_t channels = 0;
  // What its plane of a film holds: light, of the sources that measure it.
  FilmValue film = FilmValue::kAsShown;
  // Whether the denoise of a denoised var reads it.
  DenoiseRole denoise = DenoiseRole::kNone;
  // How its plane of a film folds with another film's: every source's
  // vars are running means; Cryptomatte's and a deep pixel's will be
  // ranked entries (see FoldKind in include/umbra/device/image.h).
  device::FoldKind fold = device::FoldKind::kMean;
};

// Every source's traits, in the order of RenderVarSource, so that
// RenderVarOf finds a source's row by its value; IsInSourceOrder checks it
// at compile time.
inline constexpr std::array<RenderVarTraits, 7> kRenderVars = {
    {
        {
            .source = RenderVarSource::kColor,
            .name = "color",
            .kind = RenderVarKind::kRaw,
            .rendered = device::VarSource::kColor,
            .channels = 4,
            .film = FilmValue::kXyz,
            .denoise = DenoiseRole::kInput,
        },
        {
            .source = RenderVarSource::kDenoisedColor,
            .name = "denoised",
            .kind = RenderVarKind::kRaw,
            .rendered = std::nullopt,
            .channels = 4,
            .denoise = DenoiseRole::kNone,
        },
        {
            .source = RenderVarSource::kDepth,
            .name = "depth",
            .kind = RenderVarKind::kRaw,
            .rendered = device::VarSource::kDepth,
            .channels = 1,
            .denoise = DenoiseRole::kNone,
        },
        {
            .source = RenderVarSource::kNormal,
            .name = "normal",
            .kind = RenderVarKind::kRaw,
            .rendered = device::VarSource::kNormal,
            .channels = 3,
            .denoise = DenoiseRole::kInput,
        },
        {
            .source = RenderVarSource::kAlbedo,
            .name = "albedo",
            .kind = RenderVarKind::kRaw,
            .rendered = device::VarSource::kAlbedo,
            .channels = 3,
            .denoise = DenoiseRole::kInput,
        },
        {
            .source = RenderVarSource::kLpe,
            .name = "lpe",
            .kind = RenderVarKind::kNamed,
            .rendered = std::nullopt,
            .channels = 3,
            .denoise = DenoiseRole::kNone,
        },
        {
            .source = RenderVarSource::kPrimvar,
            .name = "primvar",
            .kind = RenderVarKind::kNamed,
            .rendered = std::nullopt,
            .channels = 0,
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

// What a render var of `source` is: its row of kRenderVars, found in
// constant time.
[[nodiscard]] constexpr const RenderVarTraits& RenderVarOf(
    RenderVarSource source) {
  return kRenderVars.at(static_cast<std::size_t>(source));
}

// The quantity of a raw var named `name`, or none when umbra has no such
// var.
[[nodiscard]] constexpr std::optional<RenderVarSource> RawSource(
    std::string_view name) {
  for (const RenderVarTraits& var : kRenderVars) {
    if (var.kind == RenderVarKind::kRaw && var.name == name) {
      return var.source;
    }
  }
  return std::nullopt;
}

// The most channels a render buffer holds: a var whose quantity has more
// components has no buffer to be rendered into.
inline constexpr std::uint32_t kMaxChannels = 4;

// The quantity of a var of `source_type` ("raw", "lpe", "primvar",
// "intrinsic") whose source is `source_name`, or none when umbra has no
// such var: an lpe or primvar var, unchecked, or a raw var umbra knows. An
// intrinsic var, which UsdRender leaves unimplemented, has none.
[[nodiscard]] std::optional<RenderVarSource> SourceOf(
    std::string_view source_type, std::string_view source_name);

// The components of a value of USD's `data_type`: its trailing count
// (color3f, float2, texCoord2h), N² for an N×N matrix (matrix2d, matrix4d,
// frame4d), 4 for a quaternion, or 1 for a scalar (float, half, int) or a
// count outside 1 to 4.
[[nodiscard]] std::uint32_t ComponentsOf(std::string_view data_type);

// The channels of a var of `source` whose dataType is `data_type`: those
// umbra's var of that source has, or, for a source of no fixed channels
// (primvar), those of its dataType; none when its dataType has more
// components than a render buffer holds (matrix3d, matrix4d, frame4d).
[[nodiscard]] std::optional<std::uint32_t> VarChannels(
    RenderVarSource source, std::string_view data_type);

// The type of the channels a var takes in its file, from the dataType its
// prim authors, `authored`, none when it authors none: kHalf for none, and
// for the half types, which UsdRender spells with a "half" prefix or an "h"
// suffix (half3, color3h); kFloat for every other.
[[nodiscard]] ChannelType ChannelTypeOf(
    std::optional<std::string_view> authored);

// The image `product` renders, as a device takes it in the frame
// parameters: its resolution, its data window, its pixel aspect ratio and
// its conform policy (see include/umbra/device/image.h).
[[nodiscard]] constexpr device::Image ImageOf(const RenderProduct& product) {
  return {
      .resolution = product.resolution,
      .window = product.window,
      .pixel_aspect_ratio = product.pixel_aspect_ratio,
      .aspect_ratio_conform_policy = product.aspect_ratio_conform_policy,
  };
}

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END
