// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The run directory is the one directory a run writes into
// (docs/adr/0030-a-run-writes-into-its-own-directory.md). Its path is
// `<root>/<scene>/<settings>/<frames>/`, and umbra infers the name of every
// file in it.
//
// The parts of the path:
// - `<root>` is `output/`, or the directory of --root;
// - `<scene>` is the scene file's name without its extension;
// - `<settings>` is the name of the RenderSettings prim the run uses;
// - `<frames>` is the run's frames: its first and last time codes, then its
//   step when the step is not 1.
//
// The frames read `1-24` or `1-24x2`. Render farm schedulers (Deadline,
// OpenCue, Houdini) write a range the same way.
//
// The files in a run directory:
// - each render product, whose relative productName resolves against the
//   run directory;
// - the checkpoint, named `checkpoint`
//   (include/umbra/coordinator/checkpoint/checkpoint_file.h);
// - the stats report, one `stats.<frame>.json` per frame.
//
// The movie of each product is `<product>.mp4`, which `umbra encode` writes.
// It sits in the settings' directory, `<root>/<scene>/<settings>/`. A movie
// joins the frames of every run directory there.
//
// The path carries the run's frames, and the checkpoint does not
// (include/umbra/coordinator/checkpoint/resume.h). A run of other frames thus
// has its own run directory, and never finds another run's checkpoint. Consider
// the tasks of a render farm, each rendering its own frames of one scene and
// settings, under one root on a shared disk. Each task gets its own run
// directory, checkpoint and report. The command line names the directory,
// or the stage does for a run without --frames. Running the command again,
// or `umbra encode`, thus finds the same directory.
//
// A run directory's contents decide what a run does
// (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md):
// - missing or empty: the run renders from its first frame;
// - holding a checkpoint: the run resumes from it, and keeps the frames
//   written before it;
// - holding anything else: umbra refuses the run before anything slow.
//
// umbra keeps no list of the files a run wrote. So umbra cannot tell the
// finished frames of an earlier run from a user's files. Nor can it tell
// them from the frames of a run that crashed before its first checkpoint.
// umbra deletes none of these files. The refusal names the directory, and
// says to remove it to render again.
//
// A run directory with a checkpoint holds a run that has not completed. The
// run is suspended, failed or still rendering. `umbra encode` makes no movie
// of its frames. `umbra stats` shows the frames it has written, and names
// the run.
//
// A product's productName may hold a frame token: $F, $F4 or $FF. The render
// expands the token for each frame (ExpandFrame in
// include/umbra/contract/product/outputs.h). A run of several frames needs a
// token in every product's name. Without one, each frame would write over the
// last.

#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::directory {

// The root of the run directories when --root is not given. The path is
// relative to the directory umbra runs in.
inline constexpr std::string_view kDefaultRoot = "output";

// The name of the checkpoint in the run directory. The file's layout is in
// include/umbra/coordinator/checkpoint/checkpoint_file.h. A checkpoint there
// means the run has not completed.
inline constexpr std::string_view kCheckpointFile = "checkpoint";

// The name of the run directory of a run of the default time alone. Such a
// run has no --frames, and its stage has no time codes of its own.
inline constexpr std::string_view kDefaultTimeName = "default";

// The frames of a run, as its run directory names them. RunFrames holds the
// range of --frames, or of the stage, and the step of --step, as given. It
// does not hold the frames they give. For example, `1..10` with step 4
// renders 1, 5 and 9, and its name is `1-10x4`.
struct RunFrames {
  // The first time code. It is never after `last`.
  base::quantity::TimeCode first{0.0};
  // The last time code.
  base::quantity::TimeCode last{0.0};
  // The time codes between two frames. The step is above 0.
  base::quantity::TimeCodeInterval step{1.0};

  // Whether two runs have the same frames. Runs of the same frames have the
  // same name.
  friend bool operator==(const RunFrames&, const RunFrames&) = default;
};

// The name of the run directory of `frames` inside its settings'
// directory. The name is "<first>-<last>", then "x<step>" when the step is
// not 1. Each time code is written as --frames takes it: the shortest
// decimal that reads back to it, without an exponent. Examples are "1-24",
// "1-24x2" and "-5--1x0.5". With no frames, the run renders the default time
// alone, and the name is kDefaultTimeName.
[[nodiscard]] std::string FramesName(const std::optional<RunFrames>& frames);

// The frames whose name is `name`, as FramesName gives it. Returns none
// when FramesName gives no frames that name:
// - a name of other digits: "01-24", "1-24x1";
// - a name that is not a range: "24-1", "1-24x0";
// - a name that is not of frames at all: "default", "beauty.mp4".
// So every name ParseFramesName takes is a name a run gave its directory.
[[nodiscard]] std::optional<RunFrames> ParseFramesName(std::string_view name);

// The settings' directory: the directory of the runs of the scene at
// `scene` with the RenderSettings prim named `settings`, under `root`. It
// holds their run directories and the movies of `umbra encode`. For
// example, "output", "shots/shot010.usda" and "final" give
// "output/shot010/final".
[[nodiscard]] std::filesystem::path SettingsDirectory(
    std::string_view root, std::string_view scene, std::string_view settings);

// The run directory of a run of `frames` of the scene at `scene`, with the
// RenderSettings prim named `settings`, under `root`. With no frames, the
// run renders the default time. For example, "output",
// "shots/shot010.usda", "final" and frames 1 to 24 give
// "output/shot010/final/1-24".
[[nodiscard]] std::filesystem::path RunDirectory(
    std::string_view root, std::string_view scene, std::string_view settings,
    const std::optional<RunFrames>& frames);

// Checks that a run of `frames` frames gives each frame its own files. With
// more than one frame, every name of `products` must hold a frame token.
// Fails with kInvalidArgument, naming the first product that does not.
[[nodiscard]] std::expected<void, base::core::Error> CheckFrameTokens(
    std::span<const contract::product::PlannedProduct> products,
    base::quantity::FrameCount frames);

// What a run does in its run directory, as ClassifyRunDirectory finds it.
enum class RunDirectoryState : std::uint8_t {
  // The directory is missing or empty. The run renders from its first
  // frame.
  kEmpty,
  // The directory holds a checkpoint. The run resumes from it, once the
  // checkpoint is known to be of the same run
  // (include/umbra/coordinator/checkpoint/resume.h).
  kResumable,
};

// The advice that ends every refusal of a run directory. Every refusal thus
// says it in the same words: "remove '<path>' to render again". An example
// is "remove 'output/shot010/final/1-24' to render again". umbra never
// deletes what a user must decide to lose.
[[nodiscard]] std::string RemoveToRenderAgain(
    const std::filesystem::path& directory);

// The advice that ends `umbra encode`'s refusal of movies that exist. umbra
// never replaces a movie either, so the words follow RemoveToRenderAgain:
// - one movie: "remove 'beauty.mp4' to encode it again";
// - several: "remove 'beauty.mp4', 'albedo.mp4' to encode them again".
// `movies` holds at least one movie.
[[nodiscard]] std::string RemoveToEncodeAgain(
    std::span<const std::filesystem::path> movies);

// What a run does in `directory`. The run finds it before anything slow,
// and leaves the directory as it is. Returns:
// - kEmpty when the directory is missing or empty;
// - kResumable when the directory holds a checkpoint, whatever else it
//   holds. A checkpoint is a regular file named kCheckpointFile.
// Whether the checkpoint can be resumed is for the coordinator node to find.
//
// Fails with kInvalidArgument when the directory holds anything and no
// checkpoint. The error names the directory. It says why there may be no
// checkpoint:
// - the run there completed, was cancelled, or ended before its first
//   checkpoint;
// - or the files are not umbra's.
// The error ends with RemoveToRenderAgain.
//
// Fails with kUnavailable when the directory, or its checkpoint's entry,
// cannot be read, or when the path is not a directory.
[[nodiscard]] std::expected<RunDirectoryState, base::core::Error>
ClassifyRunDirectory(const std::filesystem::path& directory);

// Creates `directory`, with its missing parents. The run calls it once
// ClassifyRunDirectory has accepted the directory, and only the run's frames
// are left to fail. A directory that exists stays as it is. Fails with
// kUnavailable when the directory cannot be created.
[[nodiscard]] std::expected<void, base::core::Error> CreateRunDirectory(
    const std::filesystem::path& directory);

// Whether the run in a run directory has completed.
enum class RunProgress : std::uint8_t {
  // The directory holds no checkpoint: the run completed, or was cancelled.
  kCompleted,
  // The directory holds a checkpoint: the run is suspended, failed or still
  // rendering.
  kNotCompleted,
};

// A run directory of a settings' directory, as RunsIn finds it.
struct FoundRun {
  // The run's frames, as the directory's name gives them. None for the run
  // of the default time alone, named kDefaultTimeName.
  std::optional<RunFrames> frames;
  // The run directory.
  std::filesystem::path directory;
  // Whether the run has completed.
  RunProgress progress = RunProgress::kCompleted;
};

// Every run directory in `settings`, a settings' directory: each
// subdirectory named kDefaultTimeName, or whose name ParseFramesName takes.
// The run of the default time comes first. The runs of frames follow, in
// the order of their first frames, then of their last. Every other entry
// is left out. The list is empty when `settings` does not exist. Fails with
// kUnavailable when `settings` cannot be read.
[[nodiscard]] std::expected<std::vector<FoundRun>, base::core::Error> RunsIn(
    const std::filesystem::path& settings);

// The advice that ends the refusal of a settings' directory with no run in
// it. `render` is the command that renders the scene into it, and `root`
// the root it was looked for under: "render the scene first, with
// 'umbra render shot010.usda', or give the --root it was rendered under
// (now 'output')".
[[nodiscard]] std::string RenderFirst(std::string_view render,
                                      std::string_view root);

// A frame that two run directories of one settings' directory hold.
struct FrameHeldTwice {
  // The frame's file below each run directory: "beauty.0024.exr".
  std::string name;
  // The run directory where the frame was found first.
  std::filesystem::path first;
  // The other run directory that holds the frame.
  std::filesystem::path second;
};

// The frames `twice`, as the refusals of `umbra encode` and `umbra stats`
// list them: "'beauty.0024.exr' in 'output/a/final/1-24' and
// 'output/a/final/24-48'", separated by "; ". The first ten are named, and
// the rest counted: "; and 3 more".
[[nodiscard]] std::string HeldTwiceList(std::span<const FrameHeldTwice> twice);

// The run directories in `settings` whose frames `umbra encode` joins into
// movies. `settings` is a settings' directory under `root`. The result holds
// the runs of frames of RunsIn, in its order. The run of the default time
// alone, a still, is left out.
//
// Fails with kInvalidArgument when:
// - `settings` does not exist, or holds no run directory of frames. The
//   error names `settings`, `render`, the command that renders the scene
//   into it, and the root;
// - a run directory holds a checkpoint, so its run has not completed. The
//   error names the run directory, and suggests `umbra render`, which
//   resumes it.
// Fails with kUnavailable when `settings` cannot be read.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>,
                            base::core::Error>
CompletedRuns(const std::filesystem::path& settings, std::string_view root,
              std::string_view render);

}  // namespace umbra::coordinator::directory

UMBRA_ASSUME_NONNULL_END
