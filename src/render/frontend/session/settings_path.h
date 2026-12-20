// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The RenderSettings prim a render uses. A render plan finds it by its name,
// as the command line gives it. A session finds it at the path the plan
// found (include/umbra/render/frontend/session/session.h).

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
