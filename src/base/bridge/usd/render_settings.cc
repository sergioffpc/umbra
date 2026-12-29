// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render settings are read through UsdRender.
// include/umbra/base/bridge/usd/render_settings.h says what they hold, and how
// a render product inherits from its render settings.
//
// A prim names other prims through a relationship, such as `products`. A target
// of a relationship may be another relationship. OpenUSD follows it to the
// prims at its end, the forwarded targets.
//
// 1. The reader finds the settings prim at the path. The prim must be a
//    RenderSettings.
// 2. The reader reads the settings' framing attribute by attribute. An
//    attribute that the prim does not author takes the schema's fallback. The
//    settings' camera is the first forwarded target of their camera
//    relationship.
// 3. Each forwarded target of the settings' products that is a RenderProduct
//    gives a product. Each framing attribute that the product authors wins,
//    else the settings' value applies. An attribute with only time samples
//    counts as authored (HasAuthoredValue). The product's camera follows the
//    same rule. These are the rules by which usdImaging fills in the render
//    settings that Hydra hands the render delegate.
// 4. Each forwarded target of a product's orderedVars that is a RenderVar gives
//    a var.
// 5. The reader reads the samples per pixel, of the settings and of each
//    product, from the attribute the caller names. The attribute may hold a
//    value of any type, so the reader takes it as a VtValue, OpenUSD's value of
//    any type, and then looks at the type. An empty VtValue means unauthored.
//
// A RenderSettings prim chosen by name is found by a walk over the stage. The
// name must be its own: no other RenderSettings prim may have it.
//
// Every attribute is read at the given time code, or at the default time, the
// value that an attribute has apart from its time samples. UsdRender declares
// its attributes as unchanging, but a stage may still author time samples for
// them. Hydra reads those samples at the frame too.

#include "umbra/base/bridge/usd/render_settings.h"

#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/common.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/relationship.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdRender/product.h>
#include <pxr/usd/usdRender/settings.h>
#include <pxr/usd/usdRender/settingsBase.h>
#include <pxr/usd/usdRender/tokens.h>
#include <pxr/usd/usdRender/var.h>

#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/bridge/usd/settings_prim.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/time_code.h"

namespace umbra::base::bridge::usd {

namespace pxr = PXR_NS;

namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The path that `text` names. The empty path when `text` is not the
// absolute path of a prim.
pxr::SdfPath PrimPathOf(std::string_view text) {
  const std::string path(text);
  if (!pxr::SdfPath::IsValidPathString(path)) {
    return {};
  }
  const pxr::SdfPath parsed(path);
  return parsed.IsAbsolutePath() && parsed.IsPrimPath() ? parsed
                                                        : pxr::SdfPath();
}

// Whether `prim` is a prim of the schema `Schema` on the stage. An invalid
// prim, at a path where the stage has none, is not.
template <typename Schema>
bool IsA(const pxr::UsdPrim& prim) {
  return prim.IsValid() && prim.IsA<Schema>();
}

// The value of `attribute` at `time`, or `fallback` when the attribute has
// no value.
template <typename T>
T ValueOr(const pxr::UsdAttribute& attribute, pxr::UsdTimeCode time,
          const T& fallback) {
  T value;
  return attribute.Get(&value, time) ? value : fallback;
}

// The first forwarded target of `relationship`, as a path string; empty
// for none.
std::string FirstTarget(const pxr::UsdRelationship& relationship) {
  pxr::SdfPathVector targets;
  relationship.GetForwardedTargets(&targets);
  return targets.empty() ? std::string() : targets.front().GetString();
}

// The forwarded targets of `relationship`: its targets, with each target
// that is itself a relationship replaced by that relationship's targets.
pxr::SdfPathVector Targets(const pxr::UsdRelationship& relationship) {
  pxr::SdfPathVector targets;
  relationship.GetForwardedTargets(&targets);
  return targets;
}

// Where the framing attributes that a prim does not author come from.
enum class Unauthored : std::uint8_t {
  // The schema's fallback, as for the render settings.
  kFallback,
  // The prim's render settings, as for a render product.
  kInherited,
};

// The framing of `base` at `time`. Each attribute that `base` does not
// author comes from where `unauthored` says. For kInherited, that is
// `inherited`.
Framing FramingOf(const pxr::UsdRenderSettingsBase& base, pxr::UsdTimeCode time,
                  const Framing& inherited, Unauthored unauthored) {
  // Whether `attribute` gives the value rather than `inherited`.
  const auto gives = [unauthored](const pxr::UsdAttribute& attribute) {
    return unauthored == Unauthored::kFallback || attribute.HasAuthoredValue();
  };
  Framing framing = inherited;
  if (const auto attribute = base.GetResolutionAttr(); gives(attribute)) {
    const auto resolution = ValueOr(attribute, time, pxr::GfVec2i(2048, 1080));
    framing.resolution = {resolution.x, resolution.y};
  }
  if (const auto attribute = base.GetPixelAspectRatioAttr(); gives(attribute)) {
    framing.pixel_aspect_ratio = ValueOr(attribute, time, 1.0F);
  }
  if (const auto attribute = base.GetAspectRatioConformPolicyAttr();
      gives(attribute)) {
    framing.aspect_ratio_conform_policy =
        ValueOr(attribute, time, pxr::UsdRenderTokens->expandAperture)
            .GetString();
  }
  if (const auto attribute = base.GetDataWindowNDCAttr(); gives(attribute)) {
    const auto window =
        ValueOr(attribute, time, pxr::GfVec4f(0.0F, 0.0F, 1.0F, 1.0F));
    framing.data_window_ndc = {window.x, window.y, window.z, window.w};
  }
  if (const auto attribute = base.GetDisableMotionBlurAttr();
      gives(attribute)) {
    framing.motion_blur = ValueOr(attribute, time, false)
                              ? MotionBlur::kDisabled
                              : MotionBlur::kEnabled;
  }
  if (const auto attribute = base.GetDisableDepthOfFieldAttr();
      gives(attribute)) {
    framing.depth_of_field = ValueOr(attribute, time, false)
                                 ? DepthOfField::kDisabled
                                 : DepthOfField::kEnabled;
  }
  return framing;
}

// The samples per pixel of `prim` at `time`, from its attribute `name`. An
// int value is kValue, a value of another type kOtherType.
AuthoredValue<std::int32_t> SamplesOf(const pxr::UsdPrim& prim,
                                      const pxr::TfToken& name,
                                      pxr::UsdTimeCode time) {
  const pxr::UsdAttribute attribute = prim.GetAttribute(name);
  pxr::VtValue value;
  if (!attribute || !attribute.Get(&value, time) || value.IsEmpty()) {
    return {};
  }
  if (!value.IsHolding<int>()) {
    return {.authored = Authored::kOtherType, .value = 0};
  }
  return {.authored = Authored::kValue, .value = value.UncheckedGet<int>()};
}

// The switch of `prim` at `time`, from its attribute `name`. A bool value is
// kValue, a value of another type kOtherType. An empty name reads nothing.
AuthoredValue<Toggle> ToggleOf(const pxr::UsdPrim& prim, std::string_view name,
                               pxr::UsdTimeCode time) {
  if (name.empty()) {
    return {};
  }
  const pxr::UsdAttribute attribute =
      prim.GetAttribute(pxr::TfToken(std::string(name)));
  pxr::VtValue value;
  if (!attribute || !attribute.Get(&value, time) || value.IsEmpty()) {
    return {};
  }
  if (!value.IsHolding<bool>()) {
    return {.authored = Authored::kOtherType, .value = Toggle::kOff};
  }
  return {
      .authored = Authored::kValue,
      .value = value.UncheckedGet<bool>() ? Toggle::kOn : Toggle::kOff,
  };
}

// The word of `prim`'s attribute `name` at `time`, a token or a string. Not
// authored when `name` is empty.
AuthoredValue<std::string> WordOf(const pxr::UsdPrim& prim,
                                  std::string_view name,
                                  pxr::UsdTimeCode time) {
  if (name.empty()) {
    return {};
  }
  const pxr::UsdAttribute attribute =
      prim.GetAttribute(pxr::TfToken(std::string(name)));
  pxr::VtValue value;
  if (!attribute || !attribute.Get(&value, time) || value.IsEmpty()) {
    return {};
  }
  if (value.IsHolding<pxr::TfToken>()) {
    return {
        .authored = Authored::kValue,
        .value = value.UncheckedGet<pxr::TfToken>().GetString(),
    };
  }
  if (value.IsHolding<std::string>()) {
    return {
        .authored = Authored::kValue,
        .value = value.UncheckedGet<std::string>(),
    };
  }
  return {.authored = Authored::kOtherType, .value = {}};
}

// The var read from the RenderVar `var` at `time`.
SettingsVar VarOf(const pxr::UsdRenderVar& var, pxr::UsdTimeCode time) {
  const pxr::UsdAttribute data_type = var.GetDataTypeAttr();
  return {
      .path = var.GetPath().GetString(),
      .name = var.GetPath().GetName(),
      .source_type =
          ValueOr(var.GetSourceTypeAttr(), time, pxr::UsdRenderTokens->raw)
              .GetString(),
      .source_name = ValueOr(var.GetSourceNameAttr(), time, std::string()),
      .data_type =
          ValueOr(data_type, time, pxr::TfToken("color3f")).GetString(),
      .data_type_authored =
          data_type.HasAuthoredValue() ? Authored::kValue : Authored::kNo,
  };
}

// The product read from the RenderProduct `product` at `time`. The product
// inherits from `settings`. Its samples per pixel come from the attribute
// `samples_name`.
SettingsProduct ProductOf(const pxr::UsdRenderProduct& product,
                          const SettingsPrim& settings,
                          const pxr::TfToken& samples_name,
                          pxr::UsdTimeCode time) {
  const pxr::UsdStagePtr stage = product.GetPrim().GetStage();
  const std::string camera = FirstTarget(product.GetCameraRel());
  SettingsProduct read{
      .path = product.GetPath().GetString(),
      .name = ValueOr(product.GetProductNameAttr(), time, pxr::TfToken())
                  .GetString(),
      .camera = camera.empty() ? settings.camera : camera,
      .framing =
          FramingOf(product, time, settings.framing, Unauthored::kInherited),
      .samples_per_pixel = SamplesOf(product.GetPrim(), samples_name, time),
      .vars = {},
  };
  for (const pxr::SdfPath& target : Targets(product.GetOrderedVarsRel())) {
    if (const pxr::UsdPrim var = stage->GetPrimAtPath(target);
        IsA<pxr::UsdRenderVar>(var)) {
      read.vars.push_back(VarOf(pxr::UsdRenderVar(var), time));
    }
  }
  return read;
}

// The RenderSettings prims of a stage, as one traversal finds them.
struct SettingsFound {
  // The names of every RenderSettings prim, in the traversal's order.
  std::vector<std::string> names;
  // The paths of those named as asked.
  std::vector<std::string> paths;
};

// The RenderSettings prims of `stage`, and the paths of those named `name`.
// The traversal is UsdPrimRange's default: the active, loaded, defined and
// concrete prims.
SettingsFound FindSettings(const pxr::UsdStage& stage, std::string_view name) {
  SettingsFound found;
  for (const pxr::UsdPrim& prim : pxr::UsdPrimRange(stage.GetPseudoRoot())) {
    if (!prim.IsA<pxr::UsdRenderSettings>()) {
      continue;
    }
    const std::string& own = prim.GetName().GetString();
    found.names.push_back(own);
    if (own == name) {
      found.paths.push_back(prim.GetPath().GetString());
    }
  }
  return found;
}

// `items`, joined by ", ". "none" when there are none.
std::string Listed(const std::vector<std::string>& items) {
  if (items.empty()) {
    return "none";
  }
  std::string listed = items.front();
  for (const std::string& item : items | std::views::drop(1)) {
    listed += ", " + item;
  }
  return listed;
}

}  // namespace

std::optional<TimeCodes> TimeCodesOf(const pxr::UsdStage& stage) {
  const bool has_start =
      stage.HasAuthoredMetadata(pxr::SdfFieldKeys->StartTimeCode);
  const bool has_end =
      stage.HasAuthoredMetadata(pxr::SdfFieldKeys->EndTimeCode);
  if (!has_start && !has_end) {
    return std::nullopt;
  }
  const double start =
      has_start ? stage.GetStartTimeCode() : stage.GetEndTimeCode();
  const double end = has_end ? stage.GetEndTimeCode() : start;
  return TimeCodes{
      .start = quantity::TimeCode(start),
      .end = quantity::TimeCode(end),
  };
}

std::expected<std::optional<std::string>, Error> SettingsPathOf(
    const pxr::UsdStage& stage, std::string_view given) {
  std::string text(given);
  if (text.empty() &&
      !stage.GetMetadata(pxr::UsdRenderTokens->renderSettingsPrimPath, &text)) {
    text.clear();
  }
  if (text.empty()) {
    return std::nullopt;
  }
  if (PrimPathOf(text).IsEmpty()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("invalid render settings path '{}': the absolute path "
                    "of a prim is expected",
                    text)));
  }
  return text;
}

std::expected<std::optional<std::string>, Error> SettingsPathNamed(
    const pxr::UsdStage& stage, std::string_view name) {
  if (name.empty()) {
    return SettingsPathOf(stage, name);
  }
  SettingsFound found = FindSettings(stage, name);
  if (found.paths.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("no RenderSettings prim is named '{}'; the stage's "
                          "RenderSettings prims are named: {}",
                          name, Listed(found.names))));
  }
  if (found.paths.size() > 1) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("several RenderSettings prims are named '{}': {}",
                          name, Listed(found.paths))));
  }
  return std::move(found.paths.front());
}

std::expected<SettingsPrim, Error> ReadRenderSettings(
    const pxr::UsdStage& stage, std::string_view path,
    std::optional<quantity::TimeCode> time_code, const SettingNames& names) {
  const pxr::SdfPath prim_path = PrimPathOf(path);
  if (prim_path.IsEmpty()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("invalid render settings path '{}': the absolute path "
                    "of a prim is expected",
                    path)));
  }
  const pxr::UsdPrim prim = stage.GetPrimAtPath(prim_path);
  if (!IsA<pxr::UsdRenderSettings>(prim)) {
    return std::unexpected(Error(
        ErrorCode::kNotFound,
        std::format("no RenderSettings prim at {}", prim_path.GetString())));
  }
  // OpenUSD takes a time code as a double, and no time code as its default
  // time.
  const pxr::UsdTimeCode time = time_code.has_value()
                                    ? pxr::UsdTimeCode(time_code->Value())
                                    : pxr::UsdTimeCode::Default();
  const pxr::UsdRenderSettings settings(prim);
  const pxr::TfToken samples{std::string(names.samples)};
  SettingsPrim read{
      .path = prim_path.GetString(),
      .camera = FirstTarget(settings.GetCameraRel()),
      .framing = FramingOf(settings, time, Framing{}, Unauthored::kFallback),
      .samples_per_pixel = SamplesOf(prim, samples, time),
      .path_guiding = ToggleOf(prim, names.guiding, time),
      .image_tile_order = WordOf(prim, names.image_tile_order, time),
      .products = {},
  };
  for (const pxr::SdfPath& target : Targets(settings.GetProductsRel())) {
    if (const pxr::UsdPrim product = stage.GetPrimAtPath(target);
        IsA<pxr::UsdRenderProduct>(product)) {
      read.products.push_back(
          ProductOf(pxr::UsdRenderProduct(product), read, samples, time));
    }
  }
  return read;
}

}  // namespace umbra::base::bridge::usd
