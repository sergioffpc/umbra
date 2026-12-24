// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Which RenderSettings prim a render uses. That prim of the stage says what to
// render: the camera, and the image files
// (include/umbra/base/bridge/usd/render_settings.h). A stage may hold several,
// such as one for a quick look and one for the final images.
//
// The prim is chosen in two steps
// (include/umbra/render/frontend/session/session.h):
//
// 1. A person gives its name on the command line, such as "final", or nothing.
//    FindRenderSettings finds the prim (SettingsPathNamed). With nothing given,
//    it takes the prim that the stage itself names.
// 2. The render plan and the session take the prim's path, such as
//    "/Render/final", from step 1. SettingsPath checks for the session that it
//    is written as the path of a prim.
//
// The OpenUSD bridge does the search. The functions here turn "none found" into
// an error that says how to name one.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/bridge/usd/render_settings.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/delegate/render_settings.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

namespace pxr = PXR_NS;

// The path `found` holds. Fails with kInvalidArgument and
// contract::product::kNoSettingsMessage when it holds none.
inline std::expected<pxr::SdfPath, base::core::Error> RequiredSettings(
    const std::optional<std::string>& found) {
  if (!found.has_value()) {
    return std::unexpected(
        base::core::Error(base::core::ErrorCode::kInvalidArgument,
                          std::string(contract::product::kNoSettingsMessage)));
  }
  return pxr::SdfPath(*found);
}

// The RenderSettings prim the render uses: see
// base::bridge::usd::SettingsPathOf. Fails with kInvalidArgument and
// contract::product::kNoSettingsMessage when neither `given` nor the stage
// names one.
inline std::expected<pxr::SdfPath, base::core::Error> SettingsPath(
    const pxr::UsdStage& stage, std::string_view given) {
  return base::bridge::usd::SettingsPathOf(stage, given)
      .and_then(RequiredSettings);
}

// The RenderSettings prim named `name`: see
// base::bridge::usd::SettingsPathNamed. Fails as SettingsPath does when
// neither `name` nor the stage names one.
inline std::expected<pxr::SdfPath, base::core::Error> SettingsPathNamed(
    const pxr::UsdStage& stage, std::string_view name) {
  return base::bridge::usd::SettingsPathNamed(stage, name)
      .and_then(RequiredSettings);
}

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
