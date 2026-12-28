// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads what a stage asks a render for: which images, of what size, through
// which camera. OpenUSD calls this the render settings, and stores them as
// prims, described by its UsdRender schema.
//
// Who reads them. The coordinator node reads the render settings with this
// file. It renders nothing, so it has no Hydra, OpenUSD's interface to
// renderers. A render node finds the settings prim and the stage's time codes
// with this file too. Its render delegate then reads the values through Hydra
// (include/umbra/contract/product/settings_products.h). See
// include/umbra/base/bridge/usd/stage.h for what a stage is.
//
// The prims. Three kinds of prim describe a render:
//
//   RenderSettings "final"           the render
//     ├── RenderProduct "beauty"     one image file
//     │     ├── RenderVar "color"    what each pixel of it holds
//     │     └── RenderVar "depth"
//     └── RenderProduct "aux"        another image file
//           └── RenderVar "depth"
//
// - A RenderSettings prim names the render's camera and its render products.
// - A RenderProduct prim is one image file. It has a file name, a camera, and a
//   framing: the image's size, and how the camera's view fits it
//   (include/umbra/contract/product/image.h).
// - A RenderVar prim is one quantity that every pixel of the image holds, such
//   as a color or a depth. include/umbra/contract/product/render_vars.h
//   explains render products and render vars.
//
// Inheritance. Most images of a render share their size and their camera. So a
// stage gives them once, on the render settings, and a render product takes
// from there each one that it does not give itself. For example, when the
// settings have a resolution of 640 × 480 and a camera, a product that only
// gives a resolution of 320 × 240 has that resolution and the settings' camera.
// A product inherits its camera this way, and these attributes:
//
// - resolution;
// - pixelAspectRatio;
// - aspectRatioConformPolicy;
// - dataWindowNDC;
// - disableMotionBlur;
// - disableDepthOfField.
//
// When the settings do not give an attribute either, it has the fallback that
// the schema states. The result is the one that Hydra gives, so that a render
// node and a coordinator node agree. Like Hydra, this reader leaves out a
// product or a var whose target is not a prim of its type.
//
// Time. An attribute may change over time, so it is read at one time code. The
// products and the vars themselves do not change, since OpenUSD does not
// animate which prim names which.
//
// What the reader does not decide. It reads the values. What they mean to a
// render is for its callers (docs/adr/0032-a-bridge-is-not-a-gateway.md):
//
// - which render vars umbra renders;
// - how many samples a pixel takes when the stage does not say;
// - the name of the attribute that holds the number of samples;
// - what to tell a person when a stage names no render settings.
//
// The value types are in include/umbra/base/bridge/usd/settings_prim.h. A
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
// named `samples_name`. The settings' switch of path guiding comes from the
// bool attribute named `guiding_name`, and is not read when the name is
// empty. Only the prims the stage has loaded are read, so a product or var in
// an unloaded payload is left out. Fails with kNotFound when no
// RenderSettings prim is at `path`. Fails with kInvalidArgument when `path`
// is not the absolute path of a prim.
[[nodiscard]] std::expected<SettingsPrim, core::Error> ReadRenderSettings(
    const PXR_NS::UsdStage& stage, std::string_view path,
    std::optional<quantity::TimeCode> time_code, std::string_view samples_name,
    std::string_view guiding_name = {});

}  // namespace umbra::base::bridge::usd

UMBRA_ASSUME_NONNULL_END
