// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rules that turn a RenderSettings prim into the render products a
// render writes, in one place: the render delegate reads the prim through
// Hydra and the coordinator of a distributed render through UsdRender
// without Hydra (include/umbra/ext/usd/render_settings.h), and each only
// describes what it read as a SettingsDescription, so that a render node's
// film of a product and the coordinator's agree plane for plane
// (docs/adr/0035-only-the-render-node-renders.md).
//
// A RenderSettings prim names its camera and its products, each with its
// file, camera, framing and render vars, the framing inherited from the
// settings where a product does not author it; see
// include/umbra/ext/usd/render_settings.h. Both readers resolve that
// inheritance; what is left here is what umbra makes of it: the implicit
// product of settings that name none, the vars umbra renders
// (include/umbra/render/render_vars.h), the samples per pixel, the N of a
// pixel's Monte Carlo estimate (include/umbra/device/sampler.h), and the
// pixels of each product's data window (include/umbra/device/image.h).
//
// What only the camera model gives, a product's camera id, worldToCamera,
// worldToNDC and its file's pixel aspect ratio under its conform policy, is
// left to the render delegate, which evaluates the cameras; where a
// product's file is written, to the coordinator, which writes it.

#ifndef UMBRA_RENDER_SETTINGS_PRODUCTS_H_
#define UMBRA_RENDER_SETTINGS_PRODUCTS_H_

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// The default of umbra:samplesPerPixel: the Monte Carlo estimate of each
// pixel averages this many camera rays (include/umbra/device/sampler.h).
inline constexpr std::uint32_t kDefaultSamplesPerPixel = 64;

// How a prim authors umbra:samplesPerPixel.
enum class SamplesAuthored : std::uint8_t {
  // No value: the attribute is absent, or declared without one.
  kNo,
  // An int, of any sign: ProductsOf checks that it is above 0.
  kInt,
  // A value of another type, which ProductsOf refuses.
  kOtherType,
};

// umbra:samplesPerPixel as a RenderSettings or RenderProduct prim authors it
// at the time code read, unchecked.
struct AuthoredSamples {
  // Whether it is authored, and as an int.
  SamplesAuthored authored = SamplesAuthored::kNo;
  // The int when authored is kInt; 0 otherwise.
  std::int32_t value = 0;
};

// The attributes a RenderProduct shares with its RenderSettings,
// UsdRenderSettingsBase's, resolved for one prim: its own where it authors
// them, else the settings', else UsdRender's fallbacks below.
struct SettingsFraming {
  // In pixels, width then height.
  std::array<std::int32_t, 2> resolution{2048, 1080};
  // A pixel's width over its height.
  float pixel_aspect_ratio = 1.0F;
  // The conformPolicy token ("expandAperture", "cropAperture", ...); one
  // umbra does not know, or none, is expandAperture (ConformPolicyOf).
  std::string aspect_ratio_conform_policy = "expandAperture";
  // xmin, ymin, xmax, ymax in NDC of the aperture.
  std::array<float, 4> data_window_ndc{0.0F, 0.0F, 1.0F, 1.0F};
  // From disableMotionBlur.
  device::MotionBlur motion_blur = device::MotionBlur::kEnabled;
  // From disableDepthOfField.
  device::DepthOfField depth_of_field = device::DepthOfField::kEnabled;
};

// Whether a RenderVar prim authors its dataType.
enum class DataTypeAuthored : std::uint8_t {
  // It takes the schema's fallback, color3f, which gives half channels.
  kNo,
  // It authors one, which gives the channel type ChannelTypeOf reads of it
  // (include/umbra/render/render_vars.h).
  kYes,
};

// A RenderVar prim a product orders.
struct VarDescription {
  // The prim's name ("color"), its layer's name in the product's file.
  std::string name;
  // Its sourceType: "raw", "primvar", "lpe" or "intrinsic".
  std::string source_type;
  // Its sourceName; empty when unauthored, and the var is then the quantity
  // it is named after.
  std::string source_name;
  // Its dataType, or the schema's fallback, color3f.
  std::string data_type;
  // Whether the prim authors its dataType.
  DataTypeAuthored data_type_authored = DataTypeAuthored::kNo;
};

// A RenderProduct prim the settings name.
struct ProductDescription {
  // The prim's path ("/Render/beauty").
  std::string path;
  // Its productName, its frame tokens unexpanded; empty when unauthored.
  std::string name;
  // The path of the camera it sees through, its own or the settings';
  // empty for none.
  std::string camera;
  // Its framing, inheritance resolved.
  SettingsFraming framing;
  // Its own umbra:samplesPerPixel, which takes precedence over the
  // settings'.
  AuthoredSamples samples_per_pixel;
  // Its orderedVars, in their order.
  std::vector<VarDescription> vars;
};

// A RenderSettings prim at one time code, as a reader of the stage
// describes it with no OpenUSD type.
struct SettingsDescription {
  // The prim's path ("/Render/final").
  std::string path;
  // The path of the camera it names; empty for none.
  std::string camera;
  // Its own framing, which the implicit product takes.
  SettingsFraming framing;
  // Its umbra:samplesPerPixel.
  AuthoredSamples samples_per_pixel;
  // Its products, in their order; empty when it names none.
  std::vector<ProductDescription> products;
};

// What names the files of a frame's products.
struct ProductNaming {
  // The scene's file, whose stem names the implicit product's file.
  std::string_view scene;
  // The frame, which expands the files' frame tokens; none for the default
  // time.
  std::optional<double> frame;
};

// A var a product orders that umbra does not render, and so leaves out.
struct LeftOutVar {
  // The path of the product that orders it.
  std::string product;
  // Its source's name ("primId"), and for a primvar refused for its
  // dataType, that dataType too ("xform as matrix4d").
  std::string what;
};

// The products of a frame, and the vars left out of them.
struct SettingsProducts {
  // One per described product, in their order, or the implicit one alone
  // when the settings describe none.
  std::vector<RenderProduct> products;
  // In the order the products order them.
  std::vector<LeftOutVar> left_out;
};

// The policy a conformPolicy token names: expandAperture, UsdRender's
// fallback, for one umbra does not know or none.
[[nodiscard]] device::AspectRatioConformPolicy ConformPolicyOf(
    std::string_view token);

// The products `settings` describe at the frame `naming` gives, or their
// implicit one when they name none: named after the scene's file, of one
// half color var, framed as the settings are. Each product's file is its
// productName with the frame expanded, not yet resolved against a directory
// nor prepared; its window is the pixels of its data window, its vars those
// umbra renders, and its samples per pixel its own umbra:samplesPerPixel,
// else the settings', else kDefaultSamplesPerPixel. Its camera id and its
// camera's transforms are left at their defaults. Fails with
// kInvalidArgument when a product has no camera, no orderedVars or no var
// umbra renders, settings that name no product have no camera, a data
// window holds no pixel, or an umbra:samplesPerPixel, a product's or the
// settings', is not an int above 0.
[[nodiscard]] std::expected<SettingsProducts, core::Error> ProductsOf(
    const SettingsDescription& settings, const ProductNaming& naming);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_SETTINGS_PRODUCTS_H_
