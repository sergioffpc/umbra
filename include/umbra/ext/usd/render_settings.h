// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render settings of a stage read through OpenUSD's UsdRender schema,
// without Hydra, as umbra's plain types: what a render node and a
// coordinator both read of the RenderSettings prim a render uses, the one
// through its render delegate and the other with no render index at all.
//
// UsdRender describes a render on the stage: a RenderSettings prim names
// its camera and its products, RenderProduct prims, each with its file,
// camera, framing and orderedVars, RenderVar prims, one quantity per pixel
// each. Render products and render vars are explained in
// include/umbra/render/render_vars.h, and the framing of an image in
// include/umbra/device/image.h.
//
// A product inherits each framing attribute it does not author (resolution,
// pixelAspectRatio, aspectRatioConformPolicy, dataWindowNDC,
// disableMotionBlur, disableDepthOfField) and its camera from the settings,
// which give their own value or the schema's fallback; this reader resolves
// that inheritance as Hydra's render settings flattening does, and like it
// leaves out a product or var whose target is not a prim of its type.
// Relationships are not animated in USD: a stage has the same products and
// vars at every time code, and only their attributes vary.
//
// What these values mean to a render, the vars umbra renders, the samples
// a product takes when none are authored, is decided by their readers, not
// here (docs/adr/0032-a-bridge-is-not-a-gateway.md).

#ifndef UMBRA_EXT_USD_RENDER_SETTINGS_H_
#define UMBRA_EXT_USD_RENDER_SETTINGS_H_

#include <pxr/pxr.h>
#include <pxr/usd/usd/common.h>

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::usd {

// The time codes a stage's animation spans, both included.
struct TimeCodes {
  // The first, in the stage's time codes; at most end.
  double start = 0.0;
  // The last.
  double end = 0.0;
};

// The stage's startTimeCode and endTimeCode: the one it authors for both
// when it authors only one, and none when it authors neither, a stage
// without animation.
[[nodiscard]] std::optional<TimeCodes> TimeCodesOf(
    const PXR_NS::UsdStage& stage);

// The path of the RenderSettings prim a render uses: `given`, or the
// stage's renderSettingsPrimPath when `given` is empty. Fails with
// kInvalidArgument when both are empty, or the path is not the absolute
// path of a prim. Whether a prim is there is not checked.
[[nodiscard]] std::expected<std::string, core::Error> SettingsPathOf(
    const PXR_NS::UsdStage& stage, std::string_view given);

// How a value of umbra's namespace (umbra:samplesPerPixel) is authored on a
// prim.
enum class Authored : std::uint8_t {
  // No value: the attribute is absent, or declared without one.
  kNo,
  // A value of the expected type.
  kValue,
  // A value of another type.
  kOtherType,
};

// A value of umbra's namespace as a prim authors it at a time code.
template <typename T>
struct AuthoredValue {
  // Whether it is authored, and of which type.
  Authored authored = Authored::kNo;
  // The value when authored is kValue; T's zero otherwise.
  T value{};
};

// Whether a camera integrates its shutter: its disableMotionBlur.
enum class MotionBlur : std::uint8_t {
  // The camera sees the scene over its shutter interval; the fallback.
  kEnabled,
  // The camera sees one instant.
  kDisabled,
};

// Whether a camera renders its lens's depth of field: its
// disableDepthOfField.
enum class DepthOfField : std::uint8_t {
  // Points off the focus distance blur; the fallback.
  kEnabled,
  // The camera is a pinhole.
  kDisabled,
};

// The attributes a RenderProduct shares with its RenderSettings,
// UsdRenderSettingsBase's, as resolved for one prim.
struct Framing {
  // In pixels, width then height; 2048 × 1080 is UsdRender's fallback.
  std::array<std::int32_t, 2> resolution{2048, 1080};
  // A pixel's width over its height.
  float pixel_aspect_ratio = 1.0F;
  // The conformPolicy token ("expandAperture", "cropAperture", ...), as
  // authored or the schema's fallback; how it fits the camera's aperture is
  // include/umbra/device/image.h's.
  std::string aspect_ratio_conform_policy = "expandAperture";
  // xmin, ymin, xmax, ymax in NDC of the aperture; the whole aperture by
  // default.
  std::array<float, 4> data_window_ndc{0.0F, 0.0F, 1.0F, 1.0F};
  // Whether the shutter is integrated.
  MotionBlur motion_blur = MotionBlur::kEnabled;
  // Whether the lens's depth of field is rendered.
  DepthOfField depth_of_field = DepthOfField::kEnabled;
};

// A RenderVar prim a product orders.
struct SettingsVar {
  // The prim's path ("/Render/Vars/color").
  std::string path;
  // The prim's name, the last element of its path ("color").
  std::string name;
  // Its sourceType: "raw", "primvar", "lpe" or "intrinsic".
  std::string source_type;
  // Its sourceName, empty when unauthored.
  std::string source_name;
  // Its dataType, or the schema's fallback, color3f.
  std::string data_type;
  // kValue when the prim authors its dataType, kNo when it takes the
  // fallback.
  Authored data_type_authored = Authored::kNo;
};

// A RenderProduct prim the settings name, its framing inherited.
struct SettingsProduct {
  // The prim's path ("/Render/beauty").
  std::string path;
  // Its productName, the file, its frame tokens unexpanded; empty when
  // unauthored.
  std::string name;
  // The camera it sees through, its own or the settings'; empty for none.
  std::string camera;
  // Its framing: each attribute it authors, else the settings'.
  Framing framing;
  // Its umbra:samplesPerPixel.
  AuthoredValue<std::int32_t> samples_per_pixel;
  // Its orderedVars, in their order.
  std::vector<SettingsVar> vars;
};

// A RenderSettings prim, at one time code.
struct SettingsPrim {
  // The prim's path ("/Render/final").
  std::string path;
  // The camera it names; empty for none.
  std::string camera;
  // Its own framing, which its products inherit, and which the one product
  // a render implies when it names none takes.
  Framing framing;
  // Its umbra:samplesPerPixel, which a product's own takes precedence over.
  AuthoredValue<std::int32_t> samples_per_pixel;
  // Its products, in their order; empty when it names none.
  std::vector<SettingsProduct> products;
};

// The RenderSettings prim at `path` of `stage`, its attributes evaluated at
// `time_code`, or at the default time for none. Only the prims the stage
// has loaded are read: a product or var in an unloaded payload is left out.
// Fails with kNotFound when no RenderSettings prim is at `path`, and
// kInvalidArgument when `path` is not the absolute path of a prim.
[[nodiscard]] std::expected<SettingsPrim, core::Error> ReadRenderSettings(
    const PXR_NS::UsdStage& stage, std::string_view path,
    std::optional<double> time_code);

}  // namespace umbra::ext::usd

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_USD_RENDER_SETTINGS_H_
