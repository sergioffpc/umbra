// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rules that turn a RenderSettings prim into the render products that a
// render writes, in one place. Two readers describe the prim:
//
// - the render delegate reads it through Hydra;
// - the coordinator node of a distributed render reads it through UsdRender,
//   without Hydra (include/umbra/base/bridge/usd/render_settings.h).
//
// Each reader only describes what it read as a SettingsDescription. So a
// render node's partial film of a product and the coordinator node's product
// film agree plane for plane (docs/adr/0035-only-the-render-node-renders.md).
//
// A RenderSettings prim names its camera and its products. Each product has
// its file, camera, framing and render vars. A product inherits the framing
// from the settings where it does not author it; see
// include/umbra/base/bridge/usd/render_settings.h. Both readers resolve that
// inheritance. This file holds what umbra makes of the result:
//
// - the implicit product of settings that name none;
// - the vars umbra renders (include/umbra/contract/product/render_vars.h);
// - the samples per pixel, the N of a pixel's Monte Carlo estimate
//   (include/umbra/render/backend/sampler/sampler.h);
// - the pixels of each product's data window
//   (include/umbra/contract/product/image.h).
//
// Some values only the camera model gives: a product's camera id,
// worldToCamera, worldToNDC, and its file's pixel aspect ratio under its
// conform policy. The render delegate evaluates the cameras and sets them.
// The coordinator node writes a product's file, and decides where it goes.

#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// The default of umbra:samplesPerPixel. The Monte Carlo estimate of each
// pixel averages this many camera rays
// (include/umbra/render/backend/sampler/sampler.h).
inline constexpr base::quantity::SampleCount kDefaultSamplesPerPixel(64);

// How a prim authors umbra:samplesPerPixel.
enum class SamplesAuthored : std::uint8_t {
  // No value: the attribute is absent, or declared without one.
  kNo,
  // An int, of any sign. ProductsOf checks that it is above 0.
  kInt,
  // A value of another type, which ProductsOf refuses.
  kOtherType,
};

// umbra:samplesPerPixel as a RenderSettings or RenderProduct prim authors it
// at the time code read. Nothing checks it here.
struct AuthoredSamples {
  // Whether the value is authored, and whether as an int.
  SamplesAuthored authored = SamplesAuthored::kNo;
  // The int when authored is kInt; 0 otherwise.
  std::int32_t value = 0;
};

// The attributes that a RenderProduct shares with its RenderSettings, those
// of UsdRenderSettingsBase, resolved for one prim. Each is the prim's own
// where it authors it, else the settings', else UsdRender's fallback below.
struct SettingsFraming {
  // In pixels, width then height.
  std::array<std::int32_t, 2> resolution{2048, 1080};
  // A pixel's width over its height.
  float pixel_aspect_ratio = 1.0F;
  // The conformPolicy token ("expandAperture", "cropAperture", ...). A token
  // that umbra does not know, or none, means expandAperture
  // (ConformPolicyOf).
  std::string aspect_ratio_conform_policy = "expandAperture";
  // xmin, ymin, xmax, ymax in NDC of the aperture.
  std::array<float, 4> data_window_ndc{0.0F, 0.0F, 1.0F, 1.0F};
  // From disableMotionBlur.
  MotionBlur motion_blur = MotionBlur::kEnabled;
  // From disableDepthOfField.
  DepthOfField depth_of_field = DepthOfField::kEnabled;
};

// Whether a RenderVar prim authors its dataType.
enum class DataTypeAuthored : std::uint8_t {
  // The prim takes the schema's fallback, color3f, which gives half
  // channels.
  kNo,
  // The prim authors one. ChannelTypeOf reads the channel type from it
  // (include/umbra/contract/product/render_vars.h).
  kYes,
};

// A RenderVar prim a product orders.
struct VarDescription {
  // The prim's name ("color"), which names its layer in the product's
  // file.
  std::string name;
  // The prim's sourceType: "raw", "primvar", "lpe" or "intrinsic".
  std::string source_type;
  // The prim's sourceName. It is empty when unauthored, and the var is then
  // the quantity it is named after.
  std::string source_name;
  // The prim's dataType, or the schema's fallback, color3f.
  std::string data_type;
  // Whether the prim authors its dataType.
  DataTypeAuthored data_type_authored = DataTypeAuthored::kNo;
};

// A RenderProduct prim the settings name.
struct ProductDescription {
  // The prim's path ("/Render/beauty").
  std::string path;
  // The prim's productName, its frame tokens unexpanded. It is empty when
  // unauthored.
  std::string name;
  // The path of the camera the product sees through, its own or the
  // settings'. It is empty for none.
  std::string camera;
  // The product's framing, its inheritance resolved.
  SettingsFraming framing;
  // The product's own umbra:samplesPerPixel, which takes precedence over
  // the settings'.
  AuthoredSamples samples_per_pixel;
  // The product's orderedVars, in their order.
  std::vector<VarDescription> vars;
};

// A RenderSettings prim at one time code, as a reader of the stage
// describes it, with no OpenUSD type.
struct SettingsDescription {
  // The prim's path ("/Render/final").
  std::string path;
  // The path of the camera the settings name; empty for none.
  std::string camera;
  // The settings' own framing, which the implicit product takes.
  SettingsFraming framing;
  // The settings' umbra:samplesPerPixel.
  AuthoredSamples samples_per_pixel;
  // The settings' products, in their order; empty when they name none.
  std::vector<ProductDescription> products;
};

// What names the files of a frame's products.
struct ProductNaming {
  // The scene's file. Its stem names the implicit product's file.
  std::string_view scene;
  // The frame's time code, which expands the files' frame tokens. None for
  // the default time.
  std::optional<base::quantity::TimeCode> time_code;
};

// A var that a product orders and umbra does not render. umbra leaves it
// out.
struct LeftOutVar {
  // The path of the product that orders it.
  std::string product;
  // The name of the var's source ("primId"). For a var refused for its
  // dataType, the dataType follows ("xform as matrix4d").
  std::string what;
};

// The products of a frame, and the vars left out of them.
struct SettingsProducts {
  // One product per described product, in their order. The implicit one
  // alone, when the settings describe none.
  std::vector<RenderProduct> products;
  // The vars left out, in the order in which the products order them.
  std::vector<LeftOutVar> left_out;
};

// The policy that a conformPolicy token names. A token that umbra does not
// know, or none, gives expandAperture, UsdRender's fallback.
[[nodiscard]] AspectRatioConformPolicy ConformPolicyOf(std::string_view token);

// The products that `settings` describe, at the frame that `naming` gives.
// Settings that name no product give their implicit product instead. The
// implicit product is named after the scene's file, holds one half color
// var, and is framed as the settings are. Each product gets:
//
// - its file: its productName with the frame expanded, neither resolved
//   against a directory nor prepared;
// - its window: the pixels of its data window;
// - its vars: those that umbra renders;
// - its samples per pixel: its own umbra:samplesPerPixel, else the
//   settings', else kDefaultSamplesPerPixel.
//
// Its camera id and its camera's transforms stay at their defaults. Fails
// with kInvalidArgument when:
//
// - a product has no orderedVars, no camera or no var that umbra renders;
// - settings that name no product have no camera;
// - an umbra:samplesPerPixel, a product's or the settings', is not an int
//   above 0;
// - a data window holds no pixel.
[[nodiscard]] std::expected<SettingsProducts, base::core::Error> ProductsOf(
    const SettingsDescription& settings, const ProductNaming& naming);

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
