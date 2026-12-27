// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The names of the image files that a render writes, and the checks of where
// they lie and that they can be written.
//
// Names. A run renders many frames, and each frame writes its own files. If
// frame 13 had the same file name as frame 12, its image would replace that of
// frame 12. So a file's name holds the frame's number. The scene writes the
// name with a token, such as beauty.$F4.exr, and umbra puts the number in the
// token's place: beauty.0012.exr. When the scene asks for no product by name,
// umbra names the file after the scene. The zeros in front keep the files in
// order when a program sorts them by name: 0009 comes before 0012, but 12 would
// come before 9. The number comes from the frame's time code, its place on the
// scene's timeline (include/umbra/base/quantity/time_code.h).
//
// The place. A run writes all its files into one directory, the run directory
// (include/umbra/coordinator/directory/run_directory.h). umbra looks there for
// the images of the run, so none may lie elsewhere. A name that leads out of
// the directory is refused: an absolute path, or one that climbs out with "..".
//
// The check. A frame may take hours. If its directory cannot be written, nobody
// should learn it only at the end. So the coordinator node, which writes the
// files, checks each one before the render starts.
//
// A render product is one image file; see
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

// `product_name` with its frame tokens replaced by the number of the frame at
// `time_code`. For the time code 12.5:
//
// - $FF gives the time code as it is, "12.5", and never with an exponent;
// - $F gives its whole part, "12";
// - $F4 gives that part with zeros in front, to 4 characters, "0012".
//
// A negative time code keeps its sign, also when its whole part is 0. So -0.5
// gives "-0.5", "-0" and "-000", and 0.5 gives "0.5", "0" and "0000".
//
// `time_code` is none at the default time, that of a scene without animation.
// The tokens then give the time code 0.
[[nodiscard]] std::string ExpandFrame(
    std::string_view product_name,
    std::optional<base::quantity::TimeCode> time_code);

// The number in the names of the files that umbra names itself, for the frame
// at `time_code`: the implicit product's image and the stats report. It is the
// time code's whole part with zeros in front, to 4 characters, and its
// fraction, if any ("0012", "0012.5"). The sign of a negative time code is one
// of the 4 characters, and stays when the whole part is 0: -0.5 gives "-000.5".
[[nodiscard]] std::string FrameNumber(base::quantity::TimeCode time_code);

// The file of the implicit product, the one image of settings that name no
// product (include/umbra/contract/product/settings_products.h). It is
// "<scene-stem>.<frame>.exr", with <frame> the FrameNumber of `time_code`
// ("scene.0012.exr", "scene.0012.5.exr"). At the default time it is
// "<scene-stem>.exr".
[[nodiscard]] std::string ImplicitProductFile(
    std::string_view scene_path,
    std::optional<base::quantity::TimeCode> time_code);

// Checks that the file `name` of the product `product`, a prim's path, lies in
// the run directory. `name` is a productName, with its frame tokens expanded or
// not. It is judged as text, once each "<name>/.." is taken out of it:
//
//   beauty.$F4.exr        stays inside
//   color/beauty.exr      stays inside
//   a/../beauty.exr       stays inside, as beauty.exr
//   ../beauty.exr         leads out
//   /mnt/shots/beauty.exr leads out, as every absolute path
//
// A symbolic link is not followed. An empty name passes, since umbra then names
// the file. Fails with kInvalidArgument. The error names the product and its
// productName, and says that --root chooses where the run directories go.
[[nodiscard]] std::expected<void, base::core::Error> CheckInRunDirectory(
    std::string_view product, std::string_view name);

// The relative path `file`, taken from `directory`: "<directory>/<file>", or
// `file` alone when `directory` is empty. Each "<name>/.." is taken out of
// `file`, so no directory is made only to be left again: "a/../beauty.exr" in
// "run" gives "run/beauty.exr".
[[nodiscard]] std::string InDirectory(std::string_view directory,
                                      std::string_view file);

// Checks that umbra can write `file`, an EXR file, and creates the directories
// it lacks. It writes no file. Fails with kInvalidArgument when the extension
// is not .exr, and with kUnavailable when the file could not be created or
// overwritten.
[[nodiscard]] std::expected<void, base::core::Error> PrepareOutput(
    std::string_view file);

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
