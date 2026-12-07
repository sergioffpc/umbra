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
// the stats report is one `stats.<frame>.json` per frame. The movie of
// each product, of `umbra encode`, is `<product>.mp4` in the settings'
// directory, `<root>/<scene>/<settings>/`, since it joins the frames of
// every run directory there.
//
// The frames are part of a run's identity, as its checkpoint already says:
// a run refuses to resume a checkpoint of other frames. In the path too,
// the tasks of a render farm that each render frames of their own of one
// scene and settings, under one root on a shared disk, each get a run
// directory, a checkpoint and a report of their own, and never refuse each
// other's. The name follows from the command line, and from the stage for
// a run without --frames, so that running the command again and
// `umbra encode` find the directory again.
//
// A run directory's contents decide what a run does
// (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md):
//
// - missing or empty, the run renders from its first frame;
// - holding a checkpoint, the run resumes from it, keeping the frames
//   written before it;
// - holding anything else, the run is refused before anything slow.
//
// umbra keeps no list of the files a run wrote, so it cannot tell an
// earlier run's finished frames from a user's files, nor from the frames of
// a run that crashed before its first checkpoint, and it deletes none of
// them: the refusal names the directory and says to remove it to render
// again. A run directory with a checkpoint holds a run that has not
// completed: it is suspended, failed or still rendering, and `umbra encode`
// makes no movie of its frames.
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

// What a run does in its run directory, as ClassifyRunDirectory finds it.
enum class RunDirectoryState : std::uint8_t {
  // It is missing or empty: the run renders from its first frame.
  kEmpty,
  // It holds a checkpoint: the run resumes from it, once the checkpoint is
  // known to be of the same run (include/umbra/resume/resume.h).
  kResumable,
};

// The advice that ends every refusal of a run directory umbra will not
// render into, so that each says it in the same words: "remove '<path>' to
// render again", as in "remove 'renders/shot010/final/1-24' to render
// again". What a user must decide to lose, umbra never deletes.
[[nodiscard]] std::string RemoveToRenderAgain(
    const std::filesystem::path& directory);

// The advice that ends `umbra encode`'s refusal of movies that exist, in
// the words of RemoveToRenderAgain, since umbra never replaces a movie
// either: "remove 'beauty.mp4' to encode it again", or, for several,
// "remove 'beauty.mp4', 'albedo.mp4' to encode them again". `movies` holds
// at least one.
[[nodiscard]] std::string RemoveToEncodeAgain(
    std::span<const std::filesystem::path> movies);

// What a run does in `directory`, found before anything slow and leaving
// it as it is: kEmpty when it is missing or empty, kResumable when it
// holds a checkpoint, a regular file named kCheckpointFile, whatever else
// it holds; whether the checkpoint can be resumed is the coordinator's to
// find. Fails with kInvalidArgument when it holds anything and no
// checkpoint: the error names it, says why there may be no checkpoint (the
// run there completed, was cancelled, or ended before its first
// checkpoint, or the files are not umbra's), and ends with
// RemoveToRenderAgain. Fails with kUnavailable when it, or its
// checkpoint's entry, cannot be read, or it is not a directory.
[[nodiscard]] std::expected<RunDirectoryState, core::Error>
ClassifyRunDirectory(const std::filesystem::path& directory);

// Creates `directory`, with its missing parents, once ClassifyRunDirectory
// has accepted it and nothing but the run's frames is left to fail; one
// that exists is left as it is. Fails with kUnavailable when it cannot be
// created.
[[nodiscard]] std::expected<void, core::Error> CreateRunDirectory(
    const std::filesystem::path& directory);

// The run directories in `settings`, a settings' directory under `root`,
// whose frames `umbra encode` joins into movies: each subdirectory whose
// name ParseFramesName takes, in the order of their first frames, then of
// their last. The run of the default time alone, a still, and every other
// entry are left out. Fails with kInvalidArgument naming `settings` and
// the root when it does not exist or holds no run directory of frames, and
// naming the run directory and suggesting `umbra render`, which resumes
// it, when one holds a checkpoint, its run not completed; with kUnavailable
// when it cannot be read.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>, core::Error>
CompletedRuns(const std::filesystem::path& settings, std::string_view root);

}  // namespace umbra::resume

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RESUME_RUN_DIRECTORY_H_
