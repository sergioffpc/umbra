// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A render product as a render writes it, and a render product once
// rendered. The product gives its file, its framing, its samples per pixel
// and its render vars. The rendered product gives its vars' pixels.
//
// Two places convert products from the stage's UsdRender prims:
// - The render delegate reads the prims through Hydra.
// - The coordinator node of a distributed render holds no scene. It reads the
//   same prims without Hydra.
//
// Both write the products as include/umbra/render/product_file.h says.
//
// A render product is an image file. It holds render vars, each one
// quantity per pixel of the product's data window: the color, the depth,
// the normal, and others (see include/umbra/render/render_vars.h). A
// product sees through a camera. The product's resolution, pixel aspect
// ratio, conform policy and data window describe the camera's image plane
// (see include/umbra/device/image.h).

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
  // The radiance, RGBA, in W/(m²·sr). Radiance is the flux a ray carries
  // per unit projected area and per unit solid angle (see
  // src/delegate/light.h).
  kColor,
  // The denoised color, RGBA. Open Image Denoise computes it from the
  // color, the albedo and the normal. It keeps the color's alpha.
  kDenoisedColor,
  // The distance from the camera to the first hit, in meters.
  kDepth,
  // The world-space shading normal of the first hit.
  kNormal,
  // The diffuse reflectance of the first hit.
  kAlbedo,
  // The radiance of the light paths that a light path expression matches.
  // No device renders it, so its pixels stay 0.
  kLpe,
  // A primvar of the first hit, interpolated. No device renders it, so its
  // pixels stay 0.
  kPrimvar,
};

// The type of a render var's channels in its file. The render buffers are
// float32 either way. The type says only how the file stores the channels.
enum class ChannelType : std::uint8_t {
  // 16-bit floating point. It keeps about 3 decimal digits and values up to
  // 65504. That is enough for a color to display, at half the size of
  // kFloat.
  kHalf,
  // 32-bit floating point, as rendered. It suits data that a later step
  // computes with, such as depth or positions.
  kFloat,
};

// One quantity per pixel that a render product holds. The var is a layer of
// the product's file, named after the var. "color" gives color.R, color.G,
// and so on.
struct RenderVar {
  // The RenderVar prim's name, which names the layer in the file.
  std::string name;
  // What the var holds, from the prim's sourceType and sourceName.
  RenderVarSource source = RenderVarSource::kColor;
  // The var's sourceName, or the var's name when it authors none. It holds
  // the light path expression of a kLpe var ("C<RD>L"), or the primvar's
  // name of a kPrimvar var ("st"). It is empty for every other source.
  std::string source_name;
  // The channel type, from the var's dataType. It is kHalf for a half type
  // or no dataType, and kFloat for every other (see ChannelTypeOf in
  // include/umbra/render/render_vars.h).
  ChannelType type = ChannelType::kHalf;
  // The channels of the var's layer:
  // - 4 for color and denoised (RGBA);
  // - 3 for normal, albedo and lpe;
  // - 1 for depth;
  // - the components of its dataType, for a primvar var.
  std::uint32_t channels = 1;
};

// The devices' own types for the product's image and for what the product
// integrates. They are named here as the render settings read them.
using device::AspectRatioConformPolicy;
using device::DepthOfField;
using device::MotionBlur;

// The attribute that gives the samples each pixel of a product takes. It
// is in umbra's namespace. A RenderSettings or RenderProduct prim authors
// it as an int above 0. A product's own value wins over its settings'.
inline constexpr std::string_view kSamplesPerPixelName =
    "umbra:samplesPerPixel";

// The message a render gives when nothing names its RenderSettings prim.
// Neither the command line nor the stage's renderSettingsPrimPath named
// one.
inline constexpr std::string_view kNoSettingsMessage =
    "no render settings: give --settings, or author the stage's "
    "renderSettingsPrimPath";

// An image file that the render writes: an EXR whose layers are the
// product's vars.
struct RenderProduct {
  // The path of the RenderProduct prim ("/Render/beauty"). Settings that
  // name no product have an implicit one, whose path is the RenderSettings
  // prim's. The path names the product on the wire of a distributed render.
  std::string path;
  // The file: the productName, with its frame expanded
  // ("renders/shot010/final/beauty.0012.exr"). A relative productName is
  // resolved against the render's directory.
  std::string file;
  // The camera the product sees through.
  device::CameraId camera{};
  // The image's size in pixels, width then height.
  std::array<std::int32_t, 2> resolution{};
  // A pixel's width over its height, above 0. It is 1 for square pixels.
  float pixel_aspect_ratio = 1.0F;
  // How the camera's aperture is fitted to the image when their aspect
  // ratios differ.
  AspectRatioConformPolicy aspect_ratio_conform_policy =
      AspectRatioConformPolicy::kExpandAperture;
  // The pixels the product holds, in NDC of the aperture: xmin, ymin,
  // xmax, ymax. (0, 0) is the bottom left and (1, 1) the top right.
  std::array<float, 4> data_window_ndc{};
  // The pixels whose centers lie in data_window_ndc. It is never empty.
  device::PixelWindow window;
  // Whether the product integrates the shutter, from the settings'
  // disableMotionBlur.
  MotionBlur motion_blur = MotionBlur::kEnabled;
  // Whether the product renders the lens's depth of field, from the
  // settings' disableDepthOfField. With depth of field disabled, the camera
  // is a pinhole.
  DepthOfField depth_of_field = DepthOfField::kEnabled;
  // The samples each pixel takes, from umbra:samplesPerPixel. It is at
  // least 1.
  std::uint32_t samples_per_pixel = 64;
  // The camera's transforms at the frame, as OpenEXR's worldToCamera and
  // worldToNDC give them. They are in meters, for row vectors.
  // - world_to_camera maps world space to camera space.
  // - world_to_ndc maps world space to the NDC of the screen window. After
  //   the divide by w, (0, 0) is the top left and (1, 1) the bottom right.
  //
  // The file's header holds both. A later step can then project world
  // points into the image.
  math::Transformd<math::World, math::Camera> world_to_camera;
  math::Projectiond<math::World> world_to_ndc;
  // The pixel aspect ratio of the file. It is pixel_aspect_ratio, or the
  // ratio that the conform policy kAdjustPixelAspectRatio gives.
  float file_pixel_aspect_ratio = 1.0F;
  // At least one var.
  std::vector<RenderVar> vars;
};

// A render var of a rendered product, and its pixels. The pixels are
// float32, `channels` per pixel of the product's data window. They run row
// by row from the window's top left.
struct RenderedVar {
  // The var, in its product. It is valid as long as `pixels`.
  const RenderVar* var;
  // The pixels, in a render buffer that the renderer owns.
  std::span<const float> pixels;
};

// A rendered render product: the pixels of its vars.
struct RenderedProduct {
  // The product.
  const RenderProduct* product;
  // One per var of the product, in the product's order.
  std::vector<RenderedVar> vars;
};

// A render var as authored, before the render converts it.
struct PlannedVar {
  // The RenderVar prim's name, which names the var's layer in the file.
  std::string name;
  // What the var holds, from its sourceType and sourceName. It is none for
  // a var that umbra leaves out.
  std::optional<RenderVarSource> source;
};

// A render product as authored, before the render converts it.
struct PlannedProduct {
  // The RenderProduct prim's path ("/Render/beauty").
  std::string path;
  // The productName, with its frame tokens unexpanded (see ExpandFrame in
  // include/umbra/render/outputs.h). It is empty when unauthored.
  std::string name;
  // The product's orderedVars, in their order.
  std::vector<PlannedVar> vars;
};

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END
