// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A render product, as umbra renders it: one image file, with all that decides
// what is in it. This file holds the types.
// include/umbra/contract/product/render_vars.h explains what render products,
// render vars and channels are, and include/umbra/contract/product/image.h how
// an image is framed.
//
// Who shares them. The scene describes its products in prims, the objects that
// OpenUSD builds a scene from. Two processes read those prims:
//
// - A render node, which renders, reads them through Hydra, OpenUSD's interface
//   to renderers.
// - The coordinator node, which directs the render, reads them without Hydra,
//   since it holds no scene. It alone writes the files
//   (include/umbra/coordinator/image/product_file.h).
//
// Both have to end up with the same product. So both turn what they read into
// the RenderProduct below, by the same rules
// (include/umbra/contract/product/settings_products.h).
//
// The three stages of a product. Each has a type of its own:
//
// 1. PlannedProduct is the product as the scene writes it. The plan of a run
//    reads it before any frame renders.
// 2. RenderProduct is the product of one frame, ready to render. The number of
//    the frame is in its file's name, and its data window is in pixels.
// 3. RenderedProduct is the same product with the pixels of its vars, ready to
//    be written.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// The quantity a render var holds per pixel.
// include/umbra/contract/product/render_vars.h explains each. A device renders
// only kColor, kDepth, kNormal, kAlbedo and kGuiding.
enum class RenderVarSource : std::uint8_t {
  // The light that reaches the camera, as red, green and blue, and the alpha.
  // It is a radiance in nits (include/umbra/render/frontend/delegate/light.h),
  // scaled by the camera's exposure.
  kColor,
  // The denoised color, and the color's own alpha. Open Image Denoise computes
  // it from the color, the albedo and the normal.
  kDenoisedColor,
  // The distance to the first hit along the camera's ray, in meters.
  kDepth,
  // The geometric normal of the first hit, in world space.
  kNormal,
  // The albedo of the first hit: the share of the light that it sends back.
  kAlbedo,
  // The main direction that path guiding learned at the first hit: where the
  // guiding field expects the most light to come from, in world space.
  kGuiding,
  // The light of the paths that a light path expression picks.
  // No device renders it, so its pixels stay 0.
  kLpe,
  // The value of a primvar at the first hit. No device renders it, so its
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

// A render var of a render product, ready to render.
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
  // include/umbra/contract/product/render_vars.h).
  ChannelType type = ChannelType::kHalf;
  // The channels of the var's layer:
  // - 4 for color and denoised (RGBA);
  // - 3 for normal, albedo, the guiding direction and lpe;
  // - 1 for depth;
  // - the components of its dataType, for a primvar var.
  base::quantity::ChannelCount channels{1};
};

// The attribute that gives the samples each pixel of a product takes. It
// is in umbra's namespace. A RenderSettings or RenderProduct prim authors
// it as an int above 0. A product's own value wins over its settings'.
inline constexpr std::string_view kSamplesPerPixelName =
    "umbra:samplesPerPixel";

// The attribute that turns path guiding on or off: a bool in umbra's
// namespace, on a RenderSettings prim. When it is not authored, guiding is
// off, on CPU and GPU devices alike. Only the coordinator node reads it, and
// tells the render nodes.
inline constexpr std::string_view kPathGuidingName = "umbra:pathGuiding";

// Whether the bounces of a frame's paths follow a guiding field, which a
// learning phase trains at the start of the frame
// (include/umbra/contract/pass/learning.h).
enum class PathGuiding : std::uint8_t {
  // The frame learns a field, and renders guided by it.
  kOn,
  // The bounces draw from the materials alone.
  kOff,
};

// The message a render gives when nothing names its RenderSettings prim.
// Neither the command line nor the stage's renderSettingsPrimPath named
// one.
inline constexpr std::string_view kNoSettingsMessage =
    "no render settings: give --render-settings, or author the stage's "
    "renderSettingsPrimPath";

// An image file that the render writes: an EXR whose layers are the
// product's vars.
struct RenderProduct {
  // The path of the RenderProduct prim ("/Render/beauty"). Settings that
  // name no product have an implicit one, whose path is the RenderSettings
  // prim's. The path names the product on the wire of a distributed render.
  std::string path;
  // The file: the productName, with its frame expanded
  // ("output/shot010/final/beauty.0012.exr"). A relative productName is
  // resolved against the render's directory.
  std::string file;
  // The camera the product sees through.
  prim::CameraId camera{};
  // The path of that camera's prim ("/cameras/main"). Products of one camera
  // prim see the scene alike, whatever their framing, so a learning phase
  // traces each camera prim once.
  std::string camera_prim;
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
  // The pixels whose centers lie in data_window_ndc. It is never empty. With
  // a crop, it holds the pixels that the crop and the data window that the
  // scene gives both cover (include/umbra/contract/product/crop.h).
  PixelWindow window;
  // The pixels of the data window that the scene gives, whatever the crop. It
  // is `window` without a crop. The learning phase of path guiding traces it
  // (include/umbra/contract/pass/learning.h).
  PixelWindow scene_window;
  // Whether what moves while the shutter is open blurs, from the settings'
  // disableMotionBlur.
  MotionBlur motion_blur = MotionBlur::kEnabled;
  // Whether the product renders the lens's depth of field, from the
  // settings' disableDepthOfField. With depth of field disabled, the camera
  // is a pinhole.
  DepthOfField depth_of_field = DepthOfField::kEnabled;
  // The samples each pixel takes, from umbra:samplesPerPixel. It is at
  // least 1.
  base::quantity::SampleCount samples_per_pixel{64};
  // Where the camera stands at the frame, and what it sees, as two matrices in
  // meters, for row vectors (include/umbra/base/math/transform.h):
  // - world_to_camera takes a point from world space to camera space;
  // - world_to_ndc takes it to its place in the image. After the divide by w,
  //   (0, 0) is the image's top left and (1, 1) its bottom right
  //   (include/umbra/base/math/projection.h).
  //
  // The file's header holds both, as OpenEXR's worldToCamera and worldToNDC. A
  // later step can then find which pixel shows a point of the scene.
  base::math::Transformd<base::math::World, base::math::Camera> world_to_camera;
  base::math::Projectiond<base::math::World> world_to_ndc;
  // The pixel aspect ratio of the file. It is pixel_aspect_ratio, or the
  // ratio that the conform policy kAdjustPixelAspectRatio gives.
  float file_pixel_aspect_ratio = 1.0F;
  // At least one var.
  std::vector<RenderVar> vars;
};

// A render var of a rendered product, and its pixels.
struct RenderedVar {
  // The var, in its product, which outlives the RenderedVar.
  const RenderVar* var;
  // The pixels, in memory that the caller owns. They are float32, with the
  // var's `channels` per pixel. They cover the product's data window, row by
  // row from its top left.
  std::span<const float> pixels;
};

// A rendered render product: the pixels of its vars.
struct RenderedProduct {
  // The product.
  const RenderProduct* product;
  // One per var of the product, in the product's order.
  std::vector<RenderedVar> vars;
  // How many passes the pixels hold. It is below the product's samples per
  // pixel for an image that is not finished.
  base::quantity::PassCount passes;
};

// A render var as the scene writes it, before the render converts it.
struct PlannedVar {
  // The RenderVar prim's name, which names the var's layer in the file.
  std::string name;
  // What the var holds, from its sourceType and sourceName. It is none for
  // a var that umbra leaves out.
  std::optional<RenderVarSource> source;
};

// A render product as the scene writes it, before the render converts it.
struct PlannedProduct {
  // The RenderProduct prim's path ("/Render/beauty").
  std::string path;
  // The productName, with its frame tokens unexpanded (see ExpandFrame in
  // include/umbra/contract/product/outputs.h). It is empty when unauthored.
  std::string name;
  // The product's orderedVars, in their order.
  std::vector<PlannedVar> vars;
};

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
