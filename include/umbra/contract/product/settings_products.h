// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rules that turn the render settings of a scene into the render products
// that umbra renders.
//
// The problem. A scene says which images it wants in prims, the objects that
// OpenUSD builds a scene from
// (include/umbra/base/bridge/usd/render_settings.h). Two processes read them. A
// render node, which renders, reads them through Hydra, OpenUSD's interface to
// renderers. The coordinator node, which directs the render, reads them with
// UsdRender, OpenUSD's own description of renders, and without Hydra. The
// render nodes then send films, which are bare numbers, plane after plane.
// Suppose that one side left out a var that the other kept. Every plane after
// it would be taken for another var.
//
// The solution. Each reader only describes what it read, as a
// SettingsDescription, a plain type that knows nothing of OpenUSD. One
// function, ProductsOf, applies the rules to it:
//
//   prims ──▶ Hydra ─────▶ SettingsDescription ──┐
//                                                ├─▶ ProductsOf ──▶ products
//   prims ──▶ UsdRender ─▶ SettingsDescription ──┘
//
// So the films of the two sides agree plane for plane
// (docs/adr/0035-only-the-render-node-renders.md).
//
// What the readers do. A product takes from the settings what it does not say
// itself, such as the resolution
// (include/umbra/base/bridge/usd/render_settings.h). Both readers work that out
// before they describe the product.
//
// What the rules decide:
//
// - The implicit product. Settings that name no product still give one image,
//   the implicit product. It holds the color, and is named after the scene.
// - Which vars umbra renders (include/umbra/contract/product/render_vars.h),
//   and which names a var may not take, since umbra keeps them for its own
//   layers (IsReservedVarName).
// - The samples per pixel: how many camera rays each pixel averages
//   (include/umbra/render/backend/sampler/sampler.h).
// - The pixels of the data window (include/umbra/contract/product/image.h),
//   and those that the crop of a run leaves
//   (include/umbra/contract/product/crop.h). The coordinator node sends the
//   crop to the render nodes with the run, so both sides apply it alike.
// - Which settings cannot be rendered.
// - The image tile order, umbra:imageTileOrder
//   (include/umbra/contract/product/image_tiles.h). Only the coordinator node
//   reads it, and sends it to the render nodes with the run.
//
// What is left open. Some values need the camera itself, which only a render
// node holds: the camera's id, the matrices worldToCamera and worldToNDC, and
// the pixel aspect ratio of the file. The render delegate, umbra's side of
// Hydra, sets them later. And the coordinator node, which writes the files,
// decides in which directory they go.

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
#include "umbra/contract/product/crop.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// The samples per pixel of a product when neither it nor its settings author
// umbra:samplesPerPixel.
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

// How a RenderSettings prim authors umbra:pathGuiding.
enum class GuidingAuthored : std::uint8_t {
  // No value: the attribute is absent, or declared without one.
  kNo,
  // A bool.
  kBool,
  // A value of another type, which PathGuidingOf refuses.
  kOtherType,
};

// umbra:pathGuiding as a RenderSettings prim authors it at the time code
// read. Nothing checks it here.
struct AuthoredGuiding {
  // Whether the value is authored, and whether as a bool.
  GuidingAuthored authored = GuidingAuthored::kNo;
  // The bool when authored is kBool: kOn for true. kOff otherwise.
  PathGuiding value = PathGuiding::kOff;
};

// How a prim authors a setting whose value is a word.
enum class TextAuthored : std::uint8_t {
  // No value: the attribute is absent, or declared without one.
  kNo,
  // A token or a string.
  kText,
  // A value of another type.
  kOtherType,
};

// A setting whose value is a word, as a prim authors it. Nothing checks it
// here.
struct AuthoredText {
  // Whether the value is authored, and whether as a token or a string.
  TextAuthored authored = TextAuthored::kNo;
  // The word when authored is kText; empty otherwise.
  std::string text;
};

// The image tile order that umbra:imageTileOrder chooses, as the RenderSettings
// prim at `settings_path` authors it. It is kHilbert when the prim authors
// none. Fails with kInvalidArgument, naming the prim and the three values,
// when the value is another word or of another type.
[[nodiscard]] std::expected<ImageTileOrder, base::core::Error> ImageTileOrderOf(
    const AuthoredText& authored, std::string_view settings_path);

// How the image of one prim is framed: the attributes that a RenderProduct and
// a RenderSettings prim both have, those of UsdRenderSettingsBase. Each value
// is the prim's own where it authors one, else that of its settings, else
// UsdRender's fallback, the default below.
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
  // The paths of the products that the run's crop leaves without a pixel, in
  // their order. They are not among `products`.
  std::vector<std::string> outside_crop;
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
// - its window: the pixels of its data window, and of `crop` when the run has
//   one. Its scene window is the pixels of its data window alone. A product
//   that the crop leaves without a pixel is not among the products, and is
//   named in outside_crop;
// - its vars: those that umbra renders;
// - its samples per pixel: its own umbra:samplesPerPixel, else the
//   settings', else kDefaultSamplesPerPixel.
//
// Its camera id and its camera's transforms stay at their defaults. Fails
// with kInvalidArgument when:
//
// - a var has a name that umbra keeps for its own layers (IsReservedVarName in
//   include/umbra/contract/product/render_vars.h);
// - a product has no orderedVars, no camera or no var that umbra renders;
// - settings that name no product have no camera;
// - an umbra:samplesPerPixel, a product's or the settings', is not an int
//   above 0;
// - a data window holds no pixel;
// - the crop leaves every product without a pixel. The error names the crop
//   and the settings' resolution, in whose pixels it counts
//   (include/umbra/contract/product/crop.h).
[[nodiscard]] std::expected<SettingsProducts, base::core::Error> ProductsOf(
    const SettingsDescription& settings, const ProductNaming& naming,
    const std::optional<Crop>& crop);

// Whether a frame is guided, as the RenderSettings prim at `path` authors
// umbra:pathGuiding, `authored`: on or off as it authors, and off when it
// authors nothing. Fails with kInvalidArgument, naming the prim, when the value
// is not a bool.
[[nodiscard]] std::expected<PathGuiding, base::core::Error> PathGuidingOf(
    const AuthoredGuiding& authored, std::string_view path);

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
