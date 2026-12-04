// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The run directory: the one directory a render writes into,
// `<root>/<scene>/<settings>/<frames>/`, whose every file has a name umbra
// infers (docs/adr/0030-a-run-writes-into-its-own-directory.md). `<root>`
// is `renders/` or the directory of --root, `<scene>` the scene file's name
// without its extension, `<settings>` the name of the RenderSettings prim
// the render uses, and `<frames>` the run's frames: its first and last time
// codes and, when it is not 1, its step, `1-24` or `1-24x2`, as render farm
// schedulers (Deadline, OpenCue, Houdini) write a range. A render product's
// relative productName is resolved against the run directory, its
// checkpoint is `checkpoint` (include/umbra/resume/checkpoint_file.h), and
// the report of --stats is one `stats.<frame>.json` per frame. The movie of
// each product, of `umbra encode`, is `<product>.mp4` in the settings'
// directory, `<root>/<scene>/<settings>/`, since it joins the frames of
// every run directory there.
//
// The frames are part of a run's identity, as its checkpoint already says:
// --resume refuses a checkpoint of other frames. In the path too, the tasks
// of a render farm that each render frames of their own of one scene and
// settings, under one root on a shared disk, each get a run directory, a
// checkpoint and a report of their own, and never refuse or delete each
// other's. The name follows from the command line, and from the stage for
// a run without --frames, so that --resume and `umbra encode` find the
// directory again.
//
// A run directory belongs to umbra: a run starts only in an empty or
// missing one, and --overwrite deletes everything in it first, only once
// the run has nothing left to fail but its frames, so that a run that
// cannot start leaves the previous one's files as they were. --resume
// continues the run whose checkpoint is there instead, keeping its files.
// umbra keeps no list of the files a run wrote, so any file there, a user's
// included, means a run was there. A run directory with a checkpoint holds a
// run that has not completed: it is suspended, failed or still rendering,
// and `umbra encode` makes no movie of its frames.
//
// A product's productName may hold a frame token ($F, $F4 or $FF), which
// the render expands for each frame: see ExpandFrame in
// include/umbra/render/outputs.h. A run of several frames needs one in every
// product's name, or each frame would write over the last.

#ifndef UMBRA_RESUME_RUN_DIRECTORY_H_
#define UMBRA_RESUME_RUN_DIRECTORY_H_

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::resume {

// The root of the run directories when --root is not given, relative to
// the directory umbra runs in.
inline constexpr std::string_view kDefaultRoot = "renders";

// The name of the checkpoint in the run directory, whose file
// include/umbra/resume/checkpoint_file.h describes. Its presence means the
// run has not completed.
inline constexpr std::string_view kCheckpointFile = "checkpoint";

// The name of the run directory of a run of the default time alone, a
// stage with neither --frames nor time codes of its own.
inline constexpr std::string_view kDefaultTimeName = "default";

// The frames of a run, as its run directory names them: the range of
// --frames, or of the stage, and the step of --step, as given, not the
// frames they give. `1..10` with step 4 renders 1, 5 and 9, and is named
// `1-10x4`.
struct RunFrames {
  // The first time code, never after `last`.
  double first = 0.0;
  // The last time code.
  double last = 0.0;
  // The time codes between two frames, above 0.
  double step = 1.0;

  // Whether two runs have the same frames, and so the same name.
  friend bool operator==(const RunFrames&, const RunFrames&) = default;
};

// The name of the run directory of `frames` inside its settings':
// "<first>-<last>", then "x<step>" when the step is not 1, each time code as
// --frames takes it, in the shortest decimal that reads back to it, without
// an exponent ("1-24", "1-24x2", "-5--1x0.5"); kDefaultTimeName for none,
// the default time alone.
[[nodiscard]] std::string FramesName(const std::optional<RunFrames>& frames);

// The frames whose name is `name`, as FramesName gives it, or none when
// FramesName gives no frames that name: a name of other digits ("01-24",
// "1-24x1"), not of a range ("24-1", "1-24x0"), or not of frames at all
// ("default", "beauty.mp4"). So a name taken is one a run gave its
// directory.
[[nodiscard]] std::optional<RunFrames> ParseFramesName(std::string_view name);

// The directory of the runs of the scene at `scene` with the
// RenderSettings prim named `settings`, under `root`, which holds their run
// directories and the movies of `umbra encode`: "renders/shot010/final" for
// "renders", "shots/shot010.usda" and "final".
[[nodiscard]] std::filesystem::path SettingsDirectory(
    std::string_view root, std::string_view scene, std::string_view settings);

// The run directory of a run of `frames`, or of the default time for none,
// of the scene at `scene` with the RenderSettings prim named `settings`,
// under `root`: "renders/shot010/final/1-24" for "renders",
// "shots/shot010.usda", "final" and frames 1 to 24.
[[nodiscard]] std::filesystem::path RunDirectory(
    std::string_view root, std::string_view scene, std::string_view settings,
    const std::optional<RunFrames>& frames);

// Checks that a run of `frames` frames gives each frame files of its own:
// with more than one frame, every name of `products` holds a frame token.
// Fails with kInvalidArgument, naming the first product that does not.
[[nodiscard]] std::expected<void, core::Error> CheckFrameTokens(
    std::span<const render::PlannedProduct> products, std::uint64_t frames);

// What a run does with a run directory that holds files.
enum class Overwrite : std::uint8_t {
  // Refuses to start.
  kNo,
  // Deletes everything in it, then starts (--overwrite).
  kYes,
};

// Checks, before anything slow, that a run can start in `directory`,
// leaving it as it is: it is missing, or a directory that is empty or that
// `overwrite` lets the run empty. Fails with kInvalidArgument, naming it and
// --overwrite, when it holds anything and `overwrite` does not say so, and
// with kUnavailable when it cannot be read or is not a directory.
[[nodiscard]] std::expected<void, core::Error> CheckRunDirectory(
    const std::filesystem::path& directory, Overwrite overwrite);

// Checks, before anything slow, that `directory` holds the checkpoint of a
// run that --resume can continue. Fails with kInvalidArgument, naming it,
// when it holds none: its run completed or was cancelled, or none ran
// there.
[[nodiscard]] std::expected<void, core::Error> CheckResumable(
    const std::filesystem::path& directory);

// Makes `directory` ready for a run, once CheckRunDirectory has accepted it
// and nothing but the run's frames is left to fail: creates it, with its
// missing parents, when it does not exist. When it holds anything, deletes
// everything in it if `overwrite` says so, and otherwise fails with
// kInvalidArgument, naming it and --overwrite. Fails with kUnavailable when it
// cannot be read, created or emptied, or is not a directory.
[[nodiscard]] std::expected<void, core::Error> PrepareRunDirectory(
    const std::filesystem::path& directory, Overwrite overwrite);

// The run directories in `settings`, a settings' directory under `root`,
// whose frames `umbra encode` joins into movies: each subdirectory whose
// name ParseFramesName takes, in the order of their first frames, then of
// their last. The run of the default time alone, a still, and every other
// entry are left out. Fails with kInvalidArgument naming `settings` and
// the root when it does not exist or holds no run directory of frames, and
// naming the run directory and suggesting `umbra render --resume` when one
// holds a checkpoint, its run not completed; with kUnavailable when it
// cannot be read.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, core::Error>
CompletedRuns(const std::filesystem::path& settings, std::string_view root);

}  // namespace umbra::resume

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RESUME_RUN_DIRECTORY_H_
