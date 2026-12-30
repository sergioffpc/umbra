// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra encode` makes movies of the frames that a scene's runs have rendered:
//
//   umbra encode [--render-settings=<name>] [--root=<dir>]
//                [--layer=<name>] [--overwrite] [--dry-run] <scene>
//
// The problem. A render of an animation leaves many image files. The tasks of a
// render farm leave them in several run directories, such as `1-24/` and
// `25-48/`. People want to watch one movie.
//
// The solution. The command takes the scene, the settings' name and the root as
// `umbra render` does, so it finds the directories that the runs wrote
// (include/umbra/coordinator/directory/run_directory.h). For each render
// product, it joins the frames of every run into one movie,
// `<scene>-<product>.mp4`. The movie goes in the settings' directory, beside
// the run directories. include/umbra/movie/movie_plan.h owns the movie's name,
// and include/umbra/movie/encode.h explains the movie, which is HDR10 AV1.
//
// A movie to review. Frames that are not finished have images too, with noise,
// after a render with --to-pass or a suspended one
// (apps/umbra/commands/render.h). They make a movie as finished ones do, under
// the same name. The command warns how many they are.
//
// A movie that exists. The command replaces nothing without --overwrite: a
// movie that exists is a usage error, found before anything is encoded. With
// --overwrite, the new movie replaces the old one once it is complete. Until
// then the old movie stays.
//
// The dry run. A render farm wants to know that a job can encode before it
// queues it, perhaps before the frames are rendered. With --dry-run, the
// command makes every check that needs no frame. It opens the stage and its
// render settings without payloads, and checks the products, their frame
// tokens, the names of their movies, and that no movie exists, unless
// --overwrite is given. It reads no run directory and no frame, and writes
// nothing. Then it prints one line of JSON on stdout, as
// `umbra render --dry-run` does, broken here to fit:
//
//   {"version":"0.5.0","commit":"0fcdbdb02ceb9c4e1d2a7b3f8e6d5c4b3a291807",
//    "scene":"shot010","settings":"final",
//    "directory":"/mnt/renders/shot010/final",
//    "movies":["/mnt/renders/shot010/final/shot010-beauty.mp4"]}
//
// `directory` is the settings' directory, and `movies` holds the file of each
// movie, both as absolute paths. The dry run exits with 0 when the checks pass,
// and with 2 and the message of the command when they do not, also for a scene
// that cannot be read. It exits with 1 when the libraries fail to initialize or
// the line fails to serialize.
//
// Exit statuses and signals. A render farm reads the exit status to know what
// to do next:
//
//   status   when
//   0        every movie was written
//   75       SIGTERM or SIGINT stopped the encode
//   1        a failure midway
//   2        a usage error, found before anything is encoded
//
// On SIGTERM or SIGINT, the command stops (apps/umbra/stop_signals.h). During
// the plan, it stops after the step in progress, and writes nothing. During an
// encode, it stops the movie that it is encoding before its next frame, and
// removes its temporary file. The movies that are complete stay, and the same
// command with --overwrite encodes them all again. A second signal changes
// nothing: it prints "already stopping; Ctrl-\ ends at once". Only Ctrl-\
// (SIGQUIT) ends umbra at once (apps/umbra/thread_stacks.h). A temporary file
// may then be left, but no movie is ever half written.
//
// An encode takes long, so the command checks everything first:
//
// 1. Check the options, then initialize the libraries.
// 2. Read the render settings from the scene's layers. Then check that:
//    a. every product with a frame token names its movie, and no two name the
//       same one;
//    b. no movie's file exists, unless --overwrite is given;
//    c. every product has its frames, each in one run directory only, and every
//       frame that the name of a run directory gives has its image;
//    d. the frames of every product have the umbraDenoise layer all or none,
//       unless --layer is given (include/umbra/movie/movie_plan.h). A product
//       with the layer in some frames only is refused, and the error lists the
//       frames without it. A movie of a product without it shows the color, and
//       a warning says that the movie has its noise.
//    The dry run stops after b.
// 3. Encode each movie in two passes. A summary line ends each movie.
// 4. Write the figures of the movies into `stats.encode.json`, in the
//    settings' directory (include/umbra/movie/encode_stats.h). The file holds
//    the movies of this command alone. When a movie fails, or a signal stops
//    one, the file holds those before it. A command refused in steps 1 and 2,
//    one stopped before its first movie is complete, and a dry run, leave the
//    file as it was.

#pragma once

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra encode`. ParseEncode checks --root, and
// movie::ReadSequence checks --layer. --layer, when given, decides the layer of
// every movie, without movie::ChooseLayer's look at the frames.
inline constexpr std::array<cli::OptionSpec, 6> kEncodeOptions = {
    cli::ValueOption('\0', "render-settings", "name", {},
                     "the name of the RenderSettings prim the run rendered "
                     "with, final for /Render/final (default: the stage's)"),
    cli::ValueOption('\0', "root", "dir", {},
                     "the directory of the run directories, "
                     "<dir>/<scene>/<settings>/<frames> (default: "
                     "output)"),
    cli::ValueOption('\0', "layer", "name", {},
                     "the layer the movies show (default: "
                     "umbraDenoise when every frame of a product has "
                     "it, the color var when none has)"),
    cli::FlagOption('\0', "overwrite",
                    "replace the movies that exist, once each new one is "
                    "complete"),
    cli::FlagOption('\0', "dry-run",
                    "check the encode without reading a frame, and print its "
                    "movies as one line of JSON"),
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

// Runs `encode`, the command line of `umbra encode`. It plans the movies,
// encodes each and ends it with a summary line, then writes their figures.
// With --dry-run, it checks
// the movies and prints their line instead. Returns umbra's exit status: 0, 1,
// 2, or 75 when SIGTERM or SIGINT stops the encode.
int Encode(const cli::ParsedCommand& encode);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
