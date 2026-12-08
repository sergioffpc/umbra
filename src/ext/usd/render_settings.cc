// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render settings are read through UsdRender. What they hold, and
// how a product inherits from its settings, is in
// include/umbra/ext/usd/render_settings.h.
//
// 1. The settings prim is found at the path; it must be a RenderSettings.
// 2. Its framing is read attribute by attribute, each with the schema's
//    fallback when unauthored, and its camera from its first forwarded
//    target.
// 3. Each forwarded target of its products that is a RenderProduct gives a
//    product: each framing attribute it authors (HasAuthoredValue, time
//    samples included) wins, else the settings' value; its camera likewise.
//    These are the rules of usdImaging's render settings flattening, which
//    Hydra's render delegate is given.
// 4. Each forwarded target of a product's orderedVars that is a RenderVar
//    gives a var.
// 5. The samples per pixel, of the settings and of each product, are read
//    from the attribute the caller names, as the VtValue the prim holds at
//    the time code: empty is unauthored.
//
// Every attribute is read at the time code given, or at the default time:
// UsdRender's attributes are uniform, but a stage may still author time
// samples for them, which Hydra also reads at the frame.

#include "umbra/ext/usd/render_settings.h"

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
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/ext/usd/settings_prim.h"

namespace umbra::ext::usd {

namespace pxr = PXR_NS;

namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The path `text` names, or the empty path when it is not the absolute path
// of a prim.
pxr::SdfPath PrimPathOf(std::string_view text) {
  const std::string path(text);
  if (!pxr::SdfPath::IsValidPathString(path)) {
    return {};
  }
  const pxr::SdfPath parsed(path);
  return parsed.IsAbsolutePath() && parsed.IsPrimPath() ? parsed
                                                        : pxr::SdfPath();
}

// Whether `prim` is a prim, on the stage, of the schema `Schema`: an
// invalid prim, at a path the stage has none, is not.
template <typename Schema>
bool IsA(const pxr::UsdPrim& prim) {
  return prim.IsValid() && prim.IsA<Schema>();
}

// The value of `attribute` at `time`, or `fallback` when it has none.
template <typename T>
T ValueOr(const pxr::UsdAttribute& attribute, pxr::UsdTimeCode time,
          const T& fallback) {
  T value;
  return attribute.Get(&value, time) ? value : fallback;
}

// The first forwarded target of `relationship`, as text; empty for none.
std::string FirstTarget(const pxr::UsdRelationship& relationship) {
  pxr::SdfPathVector targets;
  relationship.GetForwardedTargets(&targets);
  return targets.empty() ? std::string() : targets.front().GetString();
}

// The forwarded targets of `relationship`.
pxr::SdfPathVector Targets(const pxr::UsdRelationship& relationship) {
  pxr::SdfPathVector targets;
  relationship.GetForwardedTargets(&targets);
  return targets;
}

// Where the framing attributes a prim does not author come from.
enum class Unauthored : std::uint8_t {
  // The schema's fallback, as for the settings.
  kFallback,
  // The prim's settings, as for a product.
  kInherited,
};

// The framing of `base` at `time`, each attribute it does not author as
// `unauthored` says, inherited from `inherited`.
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

// The samples per pixel of `prim` at `time`, its attribute `name`.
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

// The var of the RenderVar `var` at `time`.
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

// The product of the RenderProduct `product` at `time`, which inherits
// from `settings`, its samples per pixel the attribute `samples_name`.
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
  return TimeCodes{.start = start, .end = end};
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

std::expected<SettingsPrim, Error> ReadRenderSettings(
    const pxr::UsdStage& stage, std::string_view path,
    std::optional<double> time_code, std::string_view samples_name) {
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
  const pxr::UsdTimeCode time = time_code.has_value()
                                    ? pxr::UsdTimeCode(*time_code)
                                    : pxr::UsdTimeCode::Default();
  const pxr::UsdRenderSettings settings(prim);
  const pxr::TfToken samples{std::string(samples_name)};
  SettingsPrim read{
      .path = prim_path.GetString(),
      .camera = FirstTarget(settings.GetCameraRel()),
      .framing = FramingOf(settings, time, Framing{}, Unauthored::kFallback),
      .samples_per_pixel = SamplesOf(prim, samples, time),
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

}  // namespace umbra::ext::usd
