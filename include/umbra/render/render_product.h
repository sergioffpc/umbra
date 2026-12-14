// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A render product as a render writes it: its file, its framing, its samples
// per pixel and its render vars; and a product rendered, its vars' pixels. The
// render delegate converts them from the stage's UsdRender prims through Hydra,
// and the coordinator of a distributed render, which holds no scene, from the
// same prims read without Hydra; both write them as
// include/umbra/render/product_file.h says.
//
// A render writes render products, image files, each holding render vars,
// one quantity per pixel of its data window each (the color, the depth, the
// normal, ...); see include/umbra/render/render_vars.h. A product sees
// through a camera, whose image plane its resolution, pixel aspect ratio,
// conform policy and data window describe; see include/umbra/device/image.h.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/math/projection.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// The quantity a render var holds per pixel.
enum class RenderVarSource : std::uint8_t {
  // The radiance, RGBA: the flux a ray carries per unit projected area and
  // solid angle, in W/(m²·sr) (see src/delegate/light.h).
  kColor,
  // The radiance denoised through Open Image Denoise from the color, the
  // albedo and the normal, RGBA, with the color's alpha.
  kDenoisedColor,
  // The distance from the camera to the first hit, in meters.
  kDepth,
  // The world-space shading normal of the first hit.
  kNormal,
  // The diffuse reflectance of the first hit.
  kAlbedo,
  // The radiance of the light paths a light path expression matches.
  kLpe,
  // A primvar of the first hit, interpolated.
  kPrimvar,
};

// The type of the channels of a render var in its file. The render buffers
// are float32 either way; this is only how the file stores them.
enum class ChannelType : std::uint8_t {
  // 16-bit floating point: about 3 decimal digits, values up to 65504,
  // enough for a color to be displayed and half the size of kFloat.
  kHalf,
  // 32-bit floating point, as rendered: for data a later step computes
  // with, such as depth or positions.
  kFloat,
};

// One quantity per pixel a render product holds: a layer of its file, named
// after the var ("color" gives color.R, color.G, ...).
struct RenderVar {
  // The layer's name in the file: the RenderVar prim's name.
  std::string name;
  // What the var holds, from its sourceType and sourceName.
  RenderVarSource source = RenderVarSource::kColor;
  // The light path expression of a kLpe var ("C<RD>L"), or the name of the
  // primvar of a kPrimvar var ("st"): its sourceName, or its name when it has
  // none; empty for the others.
  std::string source_name;
  // From its dataType: kFloat for the float types, kHalf for the half ones
  // and when it authors none.
  ChannelType type = ChannelType::kHalf;
  // The channels of its layer: 4 for color and denoised (RGBA), 1 for
  // depth, 3 for normal, albedo and lpe vars, and as many as its dataType
  // has components for a primvar var.
  std::uint32_t channels = 1;
};

// The devices' own types for the product's image and what it integrates,
// named here as the render settings read them.
using device::AspectRatioConformPolicy;
using device::DepthOfField;
using device::MotionBlur;

// The attribute, in umbra's namespace, by which a RenderSettings or
// RenderProduct prim authors the samples each pixel of a product takes: an
// int above 0, a product's own taking precedence over its settings'.
inline constexpr std::string_view kSamplesPerPixelName =
    "umbra:samplesPerPixel";

// What a render tells the person who started it when neither its command
// line nor the stage's renderSettingsPrimPath names the RenderSettings prim
// whose products it writes.
inline constexpr std::string_view kNoSettingsMessage =
    "no render settings: give --settings, or author the stage's "
    "renderSettingsPrimPath";

// An image file the render writes, an EXR whose layers are its vars.
struct RenderProduct {
  // The path of its RenderProduct prim ("/Render/beauty"), or of the
  // RenderSettings prim for the implicit product of settings that name
  // none: what names it on the wire of a distributed render.
  std::string path;
  // The file, its productName resolved against the render's directory
  // unless absolute, with its frame expanded
  // ("renders/shot010/final/beauty.0012.exr").
  std::string file;
  // The camera it sees through.
  device::CameraId camera{};
  // Its size in pixels, width then height.
  std::array<std::int32_t, 2> resolution{};
  // A pixel's width over its height, above 0: 1 for square pixels.
  float pixel_aspect_ratio = 1.0F;
  // How the camera's aperture is fitted to the image when their aspect
  // ratios differ.
  AspectRatioConformPolicy aspect_ratio_conform_policy =
      AspectRatioConformPolicy::kExpandAperture;
  // The pixels it holds, in NDC of the aperture: xmin, ymin, xmax, ymax, with
  // (0, 0) at the bottom left and (1, 1) at the top right.
  std::array<float, 4> data_window_ndc{};
  // Those pixels: those whose centers lie in data_window_ndc. Never empty.
  device::PixelWindow window;
  // Whether it integrates the shutter, from the settings'
  // disableMotionBlur.
  MotionBlur motion_blur = MotionBlur::kEnabled;
  // Whether it renders the lens's depth of field, from the settings'
  // disableDepthOfField; disabled, the camera is a pinhole.
  DepthOfField depth_of_field = DepthOfField::kEnabled;
  // The samples each pixel takes, umbra:samplesPerPixel: at least 1.
  std::uint32_t samples_per_pixel = 64;
  // Its camera's transforms at the frame, in meters, for row vectors, as
  // OpenEXR's worldToCamera and worldToNDC give them: to the camera's own
  // space, and to the NDC of its screen window, (0, 0) at the top left and
  // (1, 1) at the bottom right once divided by w. Written into the file's
  // header, so that a later step can project world points into the image.
  math::Transformd<math::World, math::Camera> world_to_camera;
  math::Projectiond<math::World> world_to_ndc;
  // The pixel aspect ratio of its file: pixel_aspect_ratio, or that which
  // the conform policy kAdjustPixelAspectRatio gives.
  float file_pixel_aspect_ratio = 1.0F;
  // At least one var.
  std::vector<RenderVar> vars;
};

// A render var of a product rendered, and its pixels: float32, `channels`
// per pixel of the product's data window, the pixels row by row from its top
// left.
struct RenderedVar {
  // The var, in its product; valid as long as `pixels`.
  const RenderVar* var;
  // The pixels, in a render buffer its renderer owns.
  std::span<const float> pixels;
};

// A render product rendered: its vars' pixels, in its order.
struct RenderedProduct {
  // The product.
  const RenderProduct* product;
  // One per var of the product, in its order.
  std::vector<RenderedVar> vars;
};

// A render var as authored, before the render converts it.
struct PlannedVar {
  // The RenderVar prim's name, its layer's name in the product's file.
  std::string name;
  // What it holds, from its sourceType and sourceName; none for a var
  // umbra leaves out.
  std::optional<RenderVarSource> source;
};

// A render product as authored, before the render converts it.
struct PlannedProduct {
  // The RenderProduct prim's path ("/Render/beauty").
  std::string path;
  // Its productName, its frame tokens unexpanded (see ExpandFrame in
  // include/umbra/render/outputs.h); empty when unauthored.
  std::string name;
  // Its orderedVars, in their order.
  std::vector<PlannedVar> vars;
};

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END
