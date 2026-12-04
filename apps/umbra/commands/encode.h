// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra encode [--settings=<prim>] [--root=<dir>] [--overwrite]
// [--layer=<name>] <scene>` reads the scene's render settings, finds the
// frames of each product in every completed run directory of frames of the
// scene and settings (include/umbra/resume/run_directory.h), the `1-24/` and
// `25-48/` of two render farm tasks alike, and encodes them into one HDR10
// AV1 movie per product, `<product>.mp4` in the settings' directory beside
// the run directories (apps/umbra/movies.h, include/umbra/movie/encode.h).
//
// 1. Check its options, then initialize the libraries.
// 2. Read the render settings from the scene's layers and check, before
//    encoding anything, its run directories, none of them or one holding a
//    checkpoint, the frames of every product, none found in two run
//    directories and none missing, and every movie's file.
// 3. Encode each movie in two passes, each ending with its summary line.

#ifndef UMBRA_APPS_UMBRA_COMMANDS_ENCODE_H_
#define UMBRA_APPS_UMBRA_COMMANDS_ENCODE_H_

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra encode`; --root is checked by ParseEncode, --layer
// by movie::ReadSequence.
inline constexpr std::array<cli::OptionSpec, 5> kEncodeOptions = {
    cli::ValueOption('\0', "settings", "prim", {},
                     "the RenderSettings prim the run rendered with "
                     "(default: the stage's)"),
    cli::ValueOption('\0', "root", "dir", {},
                     "the directory of the run directories, "
                     "<dir>/<scene>/<settings>/<frames> (default: "
                     "renders)"),
    cli::FlagOption('\0', "overwrite", "encode a movie again when it exists"),
    cli::ValueOption('\0', "layer", "name", {},
                     "the layer the movies show (default: the "
                     "denoised var, or the color var without "
                     "one)"),
    kHelpOption,
};

// `umbra encode`, as the parser and the help see it.
inline constexpr cli::CommandSpec kEncodeCommand = {
    .name = "encode",
    .summary = "Encode the frames of a run into HDR10 AV1 movies",
    .options = kEncodeOptions,
    .arguments = "<scene>",
    .argument_choices = {},
};

// Runs `encode`, the command `umbra encode`: plans its movies, then encodes
// each, ending with its summary line. Gives umbra's exit status.
int Encode(const cli::ParsedCommand& encode);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_COMMANDS_ENCODE_H_
