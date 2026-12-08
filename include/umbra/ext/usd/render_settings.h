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
// a product takes when none are authored, the name of the attribute that
// holds them, and what to tell a person when a stage names no settings, are
// decided by their readers, not here
// (docs/adr/0032-a-bridge-is-not-a-gateway.md). The values are
// include/umbra/ext/usd/settings_prim.h's, which a module built without
// OpenUSD's headers reads through include/umbra/ext/usd/scene.h.

#ifndef UMBRA_EXT_USD_RENDER_SETTINGS_H_
#define UMBRA_EXT_USD_RENDER_SETTINGS_H_

#include <pxr/pxr.h>
#include <pxr/usd/usd/common.h>

#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/ext/usd/settings_prim.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::usd {

// The stage's startTimeCode and endTimeCode: the one it authors for both
// when it authors only one, and none when it authors neither, a stage
// without animation.
[[nodiscard]] std::optional<TimeCodes> TimeCodesOf(
    const PXR_NS::UsdStage& stage);

// The path of the RenderSettings prim a render uses: `given`, or the
// stage's renderSettingsPrimPath when `given` is empty; none when both are
// empty, which the caller words for whoever gave `given`. Fails with
// kInvalidArgument when the path is not the absolute path of a prim.
// Whether a prim is there is not checked.
[[nodiscard]] std::expected<std::optional<std::string>, core::Error>
SettingsPathOf(const PXR_NS::UsdStage& stage, std::string_view given);

// The RenderSettings prim at `path` of `stage`, its attributes evaluated at
// `time_code`, or at the default time for none, the samples per pixel of
// the settings and of each product read from the attribute named
// `samples_name`. Only the prims the stage has loaded are read: a product
// or var in an unloaded payload is left out. Fails with kNotFound when no
// RenderSettings prim is at `path`, and kInvalidArgument when `path` is not
// the absolute path of a prim.
[[nodiscard]] std::expected<SettingsPrim, core::Error> ReadRenderSettings(
    const PXR_NS::UsdStage& stage, std::string_view path,
    std::optional<double> time_code, std::string_view samples_name);

}  // namespace umbra::ext::usd

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_USD_RENDER_SETTINGS_H_
