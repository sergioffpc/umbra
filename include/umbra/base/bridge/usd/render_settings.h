// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads a stage's render settings through OpenUSD's UsdRender schema,
// without Hydra, into umbra's plain types. A render node and a coordinator node
// both read the RenderSettings prim of a render this way. The render node
// reads it through its render delegate. The coordinator node has no render
// index at all.
//
// UsdRender describes a render on the stage. A RenderSettings prim names the
// render's camera and its render products. Each render product is a
// RenderProduct prim with its file, camera, framing and orderedVars. Each
// ordered var is a RenderVar prim: one quantity per pixel. Render products
// and render vars are explained in
// include/umbra/contract/product/render_vars.h. The framing of an image is
// explained in include/umbra/contract/product/image.h.
//
// A render product inherits from the render settings each framing attribute
// it does not author:
//
// - resolution;
// - pixelAspectRatio;
// - aspectRatioConformPolicy;
// - dataWindowNDC;
// - disableMotionBlur;
// - disableDepthOfField.
//
// A render product inherits its camera the same way. The render settings
// give their own value, or the schema's fallback. This reader resolves the
// inheritance as Hydra's render settings flattening does. Like Hydra, it
// leaves out a product or var whose target is not a prim of its type.
// Relationships are not animated in USD. So a stage has the same products
// and vars at every time code, and only their attributes vary.
//
// The readers of these values decide what the values mean to a render
// (docs/adr/0032-a-bridge-is-not-a-gateway.md). They decide:
//
// - which render vars umbra renders;
// - the samples a product takes when none are authored;
// - the name of the attribute that holds the samples;
// - what to tell a person when a stage names no render settings.
//
// The value types live in include/umbra/base/bridge/usd/settings_prim.h. A
// module built without OpenUSD's headers reads them through
// include/umbra/base/bridge/usd/scene.h.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/usd/common.h>

#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/bridge/usd/settings_prim.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::usd {

// The stage's startTimeCode and endTimeCode. When the stage authors only
// one, that one is both. When it authors neither, the stage has no
// animation and the result is empty.
[[nodiscard]] std::optional<TimeCodes> TimeCodesOf(
    const PXR_NS::UsdStage& stage);

// The path of the RenderSettings prim a render uses. It is `given`, or the
// stage's renderSettingsPrimPath when `given` is empty. The result is empty
// when both are empty. The caller words that case for whoever gave `given`.
// Fails with kInvalidArgument when the path is not the absolute path of a
// prim. The function does not check that a prim is at the path.
[[nodiscard]] std::expected<std::optional<std::string>, core::Error>
SettingsPathOf(const PXR_NS::UsdStage& stage, std::string_view given);

// The path of the RenderSettings prim named `name`: "final" names
// /Render/final. The prim may be anywhere among the prims the stage has
// loaded. When `name` is empty, the path is the stage's
// renderSettingsPrimPath, as SettingsPathOf gives it. Fails with
// kInvalidArgument when no RenderSettings prim has the name, and lists the
// names the stage's RenderSettings prims have. Also fails with
// kInvalidArgument when several have it, and lists their paths.
[[nodiscard]] std::expected<std::optional<std::string>, core::Error>
SettingsPathNamed(const PXR_NS::UsdStage& stage, std::string_view name);

// The RenderSettings prim at `path` of `stage`. Its attributes are read at
// `time_code`, or at the default time when `time_code` is empty. The samples
// per pixel of the settings and of each product come from the attribute
// named `samples_name`. Only the prims the stage has loaded are read, so a
// product or var in an unloaded payload is left out. Fails with kNotFound
// when no RenderSettings prim is at `path`. Fails with kInvalidArgument when
// `path` is not the absolute path of a prim.
[[nodiscard]] std::expected<SettingsPrim, core::Error> ReadRenderSettings(
    const PXR_NS::UsdStage& stage, std::string_view path,
    std::optional<quantity::TimeCode> time_code, std::string_view samples_name);

}  // namespace umbra::base::bridge::usd

UMBRA_ASSUME_NONNULL_END
