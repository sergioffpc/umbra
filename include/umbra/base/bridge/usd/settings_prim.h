// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The values that include/umbra/base/bridge/usd/render_settings.h reads of a
// stage's render settings, as umbra's plain types. That file explains what the
// values mean. No OpenUSD type is among them, so a module that cannot include
// OpenUSD's headers, since it is built without exceptions and RTTI, can still
// use them. It reads them through include/umbra/base/bridge/usd/scene.h.

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::usd {

// The time codes that a stage's animation spans, both ends included.
struct TimeCodes {
  // The first time code; at most end.
  quantity::TimeCode start{0.0};
  // The last time code.
  quantity::TimeCode end{0.0};
};

// How a prim authors a value of umbra's namespace, such as the samples per
// pixel.
enum class Authored : std::uint8_t {
  // No value: the attribute is absent, or declared without a value.
  kNo,
  // A value of the expected type.
  kValue,
  // A value of another type.
  kOtherType,
};

// A value of umbra's namespace as a prim authors it at a time code.
template <typename T>
struct AuthoredValue {
  // Whether the prim authors the value, and with which type.
  Authored authored = Authored::kNo;
  // The value when authored is kValue; T's zero value otherwise.
  T value{};
};

// A switch that a prim authors as a bool.
enum class Toggle : std::uint8_t {
  // false.
  kOff,
  // true.
  kOn,
};

// Whether what moves during the exposure is blurred
// (include/umbra/render/frontend/delegate/motion.h). It is the prim's
// disableMotionBlur, inverted.
enum class MotionBlur : std::uint8_t {
  // The camera sees the scene for as long as its shutter is open. This is the
  // fallback.
  kEnabled,
  // The camera sees one instant.
  kDisabled,
};

// Whether what lies out of focus is blurred
// (include/umbra/render/backend/camera/camera_rays.h). It is the prim's
// disableDepthOfField, inverted.
enum class DepthOfField : std::uint8_t {
  // Points away from the focus distance blur. This is the fallback.
  kEnabled,
  // The camera is a pinhole: everything is in focus.
  kDisabled,
};

// The attributes that a RenderProduct shares with its RenderSettings, those
// of UsdRenderSettingsBase, as resolved for one prim.
struct Framing {
  // The image size in pixels, width then height. UsdRender's fallback is
  // 2048 × 1080.
  std::array<std::int32_t, 2> resolution{2048, 1080};
  // A pixel's width over its height.
  float pixel_aspect_ratio = 1.0F;
  // The aspectRatioConformPolicy token ("expandAperture", "cropAperture",
  // ...), as authored, or the schema's fallback. How the policy fits the
  // camera's aperture is explained in include/umbra/contract/product/image.h.
  std::string aspect_ratio_conform_policy = "expandAperture";
  // The part of the camera's aperture that the image covers: its left, bottom,
  // right and top edges (xmin, ymin, xmax, ymax), as fractions of the
  // aperture's width and height (normalized device coordinates, NDC). The
  // default is the whole aperture. See include/umbra/contract/product/image.h.
  std::array<float, 4> data_window_ndc{0.0F, 0.0F, 1.0F, 1.0F};
  // Whether what moves is blurred.
  MotionBlur motion_blur = MotionBlur::kEnabled;
  // Whether what is out of focus is blurred.
  DepthOfField depth_of_field = DepthOfField::kEnabled;
};

// A RenderVar prim a product orders.
struct SettingsVar {
  // The prim's path ("/Render/Vars/color").
  std::string path;
  // The prim's name, the last element of the path ("color").
  std::string name;
  // The var's sourceType: "raw", "primvar", "lpe" or "intrinsic".
  std::string source_type;
  // The var's sourceName; empty when unauthored.
  std::string source_name;
  // The var's dataType, or the schema's fallback, color3f.
  std::string data_type;
  // kValue when the prim authors its dataType. kNo when the dataType is the
  // fallback.
  Authored data_type_authored = Authored::kNo;
};

// A RenderProduct prim that the render settings name, with its inherited
// framing resolved.
struct SettingsProduct {
  // The prim's path ("/Render/beauty").
  std::string path;
  // The product's productName: its file, with the frame tokens unexpanded.
  // Empty when unauthored.
  std::string name;
  // The path of the camera the product sees through: its own, or the
  // settings'. Empty for none.
  std::string camera;
  // The product's framing: each attribute it authors, else the settings'.
  Framing framing;
  // The product's samples per pixel, from the attribute its reader names.
  AuthoredValue<std::int32_t> samples_per_pixel;
  // The product's orderedVars, in their order.
  std::vector<SettingsVar> vars;
};

// The names of the attributes of a RenderSettings prim that its reader reads
// besides the standard ones of UsdRender. An empty name is not read, and its
// value is not authored.
struct SettingNames {
  // The int of the samples per pixel, read on the settings and on each
  // product.
  std::string_view samples;
  // The bool that switches path guiding.
  std::string_view guiding;
  // The token or string of the image tile order.
  std::string_view image_tile_order;
};

// A RenderSettings prim, read at one time code.
struct SettingsPrim {
  // The prim's path ("/Render/final").
  std::string path;
  // The path of the camera the settings name; empty for none.
  std::string camera;
  // The settings' own framing, which their products inherit. When the
  // settings name no product, a render implies one, which takes this
  // framing.
  Framing framing;
  // The settings' samples per pixel, from the attribute their reader names.
  // A product's own samples per pixel take precedence.
  AuthoredValue<std::int32_t> samples_per_pixel;
  // The settings' switch of path guiding, from the attribute their reader
  // names. kNo when the reader names none.
  AuthoredValue<Toggle> path_guiding;
  // The settings' image tile order, from the attribute their reader names: a
  // token or a string. Not authored when the reader names none.
  AuthoredValue<std::string> image_tile_order;
  // The settings' products, in their order; empty when they name none.
  std::vector<SettingsProduct> products;
};

}  // namespace umbra::base::bridge::usd

UMBRA_ASSUME_NONNULL_END
