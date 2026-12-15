// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The files of the render products: their names, with the frame expanded
// and resolved against the render's directory, and the check that umbra can
// write them before the render starts, so that a render never spends its
// time on an image it cannot save. A render product is one image file
// holding render vars; see include/umbra/render/render_vars.h.

#pragma once

#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// `product_name` with $FF, $F4 and $F expanded for the frame at `time_code`,
// none for the default time: $FF to the time code as given ("12", "12.5"),
// $F to its whole part ("12") and $F4 to that part zero-padded to 4 digits
// ("0012"). At the default time they expand to time code 0.
[[nodiscard]] std::string ExpandFrame(std::string_view product_name,
                                      std::optional<double> time_code);

// The number the files of the frame at `time_code` carry: the time code's
// whole part zero-padded to 4 digits, and its fraction, if any, kept
// ("0012", "0012.5"). The implicit product's file and the stats report of a
// frame both carry it.
[[nodiscard]] std::string FrameNumber(double time_code);

// The file of the implicit product of settings without products:
// "<scene-stem>.<frame>.exr", <frame> being the FrameNumber of `time_code`
// ("scene.0012.exr", "scene.0012.5.exr"), or "<scene-stem>.exr" at the
// default time.
[[nodiscard]] std::string ImplicitProductFile(std::string_view scene_path,
                                              std::optional<double> time_code);

// `file` resolved against `directory`: `file` itself when it is absolute
// or `directory` is empty, else "<directory>/<file>".
[[nodiscard]] std::string InDirectory(std::string_view directory,
                                      std::string_view file);

// Checks that umbra can write `file`, an EXR file: its extension is .exr,
// its missing directories are created, and it can be created or
// overwritten. Fails with kInvalidArgument for another extension, and
// kUnavailable when it cannot be written.
[[nodiscard]] std::expected<void, core::Error> PrepareOutput(
    std::string_view file);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END
