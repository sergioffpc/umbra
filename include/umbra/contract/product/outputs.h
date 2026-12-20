// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The files of the render products. This file names them, with the frame
// expanded, and resolves them against the render's directory. It also checks
// that umbra can write them before the render starts. So a render never
// spends its time on an image it cannot save. A render product is one image
// file that holds render vars; see
// include/umbra/contract/product/render_vars.h.

#pragma once

#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// `product_name` with its frame tokens expanded for the frame at
// `time_code`, none for the default time:
//
// - $FF becomes the time code as given ("12", "12.5");
// - $F becomes its whole part ("12");
// - $F4 becomes that part zero-padded to 4 digits ("0012").
//
// At the default time the tokens expand to time code 0.
[[nodiscard]] std::string ExpandFrame(
    std::string_view product_name,
    std::optional<base::quantity::TimeCode> time_code);

// The number that the files of the frame at `time_code` carry. It is the
// time code's whole part zero-padded to 4 digits, with its fraction, if any,
// kept ("0012", "0012.5"). The implicit product's file and the stats report
// of a frame both carry it.
[[nodiscard]] std::string FrameNumber(base::quantity::TimeCode time_code);

// The file of the implicit product of settings without products. It is
// "<scene-stem>.<frame>.exr", with <frame> the FrameNumber of `time_code`
// ("scene.0012.exr", "scene.0012.5.exr"). At the default time it is
// "<scene-stem>.exr".
[[nodiscard]] std::string ImplicitProductFile(
    std::string_view scene_path,
    std::optional<base::quantity::TimeCode> time_code);

// `file` resolved against `directory`. It is `file` itself when `file` is
// absolute or `directory` is empty, else "<directory>/<file>".
[[nodiscard]] std::string InDirectory(std::string_view directory,
                                      std::string_view file);

// Checks that umbra can write `file`, an EXR file. The extension must be
// .exr. PrepareOutput creates the missing directories, then checks that the
// file can be created or overwritten. Fails with kInvalidArgument for
// another extension, and with kUnavailable when the file cannot be
// written.
[[nodiscard]] std::expected<void, base::core::Error> PrepareOutput(
    std::string_view file);

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
