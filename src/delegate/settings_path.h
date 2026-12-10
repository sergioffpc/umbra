// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The RenderSettings prim a render uses, chosen the same way by a session
// and by a render plan (include/umbra/delegate/session.h).

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/ext/usd/render_settings.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The RenderSettings prim the render uses: see ext::usd::SettingsPathOf.
// Fails with kInvalidArgument and render::kNoSettingsMessage when neither
// `given` nor the stage names one.
inline std::expected<pxr::SdfPath, core::Error> SettingsPath(
    const pxr::UsdStage& stage, std::string_view given) {
  return ext::usd::SettingsPathOf(stage, given)
      .and_then([](const std::optional<std::string>& path)
                    -> std::expected<pxr::SdfPath, core::Error> {
        if (!path.has_value()) {
          return std::unexpected(
              core::Error(core::ErrorCode::kInvalidArgument,
                          std::string(render::kNoSettingsMessage)));
        }
        return pxr::SdfPath(*path);
      });
}

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
