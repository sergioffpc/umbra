// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The run directory: the one directory that a run writes its files into
// (docs/adr/0030-a-run-writes-into-its-own-directory.md). A run is one `umbra
// render` over its frames, from the first to the last, however often it stops
// and goes on. This file owns where the run directory is, what lies in it, and
// how its contents decide what the next `umbra render` does.
//
// The problem. A run writes many files: an image for each frame of each render
// product, a report for each frame, and a file from which it can go on if it
// stops. Two things can go wrong:
//
// - Files of two runs mix. A quick preview and the final render of one scene
//   both write a beauty.0001.exr. In one directory, each would replace the
//   other's.
// - A run that stopped is not found again. A render may take days, and the
//   machine may stop halfway. Somebody then has to tell umbra where the
//   unfinished work is.
//
// The solution. Each run has a directory of its own, and its path follows from
// what the run renders. Runs with other settings or other frames get other
// directories. The same command, typed again in the same place, gives the same
// directory, and so finds the work that is already there.
//
// The path. It is `<root>/<scene>/<settings>/<frames>/`:
//
// - `<root>` is `output/`, or the directory of --root. It is the one part that
//   the user chooses freely.
// - `<scene>` is the scene file's name without its directory and its
//   extension: `shot010` for shots/shot010.usda.
// - `<settings>` is the name of the RenderSettings prim that the run uses. It
//   is the object in the scene that says which images to render, how large and
//   with how many samples.
// - `<frames>` is the first and the last time code of the run
//   (include/umbra/base/quantity/time_code.h), such as `1-24`. When the step
//   from one frame to the next is not 1, the step follows: `1-24x2`. Deadline
//   and OpenCue, which share out renders among many machines, write a range
//   the same way.
//
// For example, two runs render frames 1 to 24 and 25 to 48 of one scene. The
// first has completed, and the second still renders:
//
//   output/                          the root
//   └── shot010/                     the scene
//       └── final/                   the settings' directory
//           ├── 1-24/                a run directory
//           │   ├── beauty.0001.exr
//           │   ├── stats.0001.json
//           │   └── ...              up to frame 24
//           └── 25-48/               another run directory
//               ├── beauty.0025.exr
//               ├── stats.0025.json
//               ├── ...              up to the last frame written
//               └── checkpoint.0031  the frame that renders now
//
// The files. A run directory holds:
//
// - the images. Each render product
//   (include/umbra/contract/product/render_vars.h) has a productName, the file
//   name that the scene gives it. It starts from the run directory, and may
//   not lead out of it;
// - the report, a file of figures for each frame: `stats.<frame>.json`. A run
//   of the default time, that of a scene without animation, writes
//   `stats.json`;
// - the checkpoints. A checkpoint is the file from which one unfinished frame
//   goes on (include/umbra/coordinator/checkpoint/checkpoint.h). It is named
//   after its frame, as the report is: `checkpoint.<frame>`, or `checkpoint` at
//   the default time.
//
// umbra writes each file under a temporary name first, `<name>.tmp`, and then
// gives it its own name. So if umbra is killed while it writes, a `.tmp` file
// may stay behind.
//
// A crop. A run of `umbra render --crop` renders one rectangle of the image
// (include/umbra/contract/product/crop.h). Its pixels are not those of the
// whole frames, so it writes into a directory of its own: the frames' name,
// then `.crop-` and the crop, such as `1-24.crop-256x256+812+440`. A crop
// thus never resumes or overwrites the run of the whole frames, and resumes
// its own checkpoints. Its name is no frames' name (ParseFramesName), so the
// movies of `umbra encode` and the runs that `umbra stats` reads leave it out.
//
// Movies. `umbra encode` makes a movie of each product, such as
// `shot010-beauty.mp4`. The movie lies in the settings' directory, beside the
// run directories, because it joins the frames of all of them.
//
// Why the frames are in the path. A render farm splits an animation among many
// machines. Each renders its own frames, and all write under one root on a
// shared disk. With the frames in the path, each machine has a directory, a
// checkpoint and reports of its own, and goes on by itself after it stops.
//
// What the files of a frame say. A checkpoint says that the frame lacks work,
// and an image says that there is something to see. A frame may have both
// (docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md):
//
//   the files of the frame               the frame
//   ──────────────────────────────────   ─────────────────────────────────
//   none                                 has not started
//   a checkpoint, and no image           is in progress, with nothing to see
//   a checkpoint, and its images         is in progress, and can be seen. It
//                                        has fewer passes than it will have
//   the images of all its products,
//   and no checkpoint                    is finished
//
// What the contents decide. `umbra render` has no option that says "go on" or
// "start again". It looks at what the run directory holds
// (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md):
//
//   the run directory                    the run
//   ──────────────────────────────────   ─────────────────────────────────
//   does not exist, or is empty          renders from its first frame
//   holds a checkpoint, and any others   resumes, and keeps the frames
//                                        that are finished
//   holds anything, and no checkpoint    is refused, before anything slow
//
// A checkpoint found is not yet a checkpoint that can be used. The scene may
// have changed since, or another scene of the same file name may have written
// it. The coordinator node, which directs the run, checks that later
// (include/umbra/coordinator/checkpoint/resume.h).
//
// What a checkpoint tells. A run writes the checkpoint of the frame that it
// renders every 15 minutes. It also writes one when it is suspended, when it
// fails because no render node is left, when it fails because an image cannot
// be written, and for each frame that --to-pass leaves unfinished. It deletes
// the checkpoint of a frame once the frame is finished. So a checkpoint means
// that the run has not completed: it is suspended, it was cancelled, it failed,
// it waits for the passes after --to-pass, or it still renders.
//
// The absence of a checkpoint tells less. Files without one may come from:
//
// - a run that completed;
// - a run that ended before its first checkpoint, such as one that was killed
//   or cancelled after 10 minutes;
// - a run that still renders, and has not written its first checkpoint;
// - somebody who put files of their own there.
//
// Why umbra refuses. umbra keeps no list of the files that a run wrote, so it
// cannot tell whose files they are, or whether a run still writes there. To
// render over the files, or to delete them, could destroy hours of work. So
// umbra touches nothing. The error names the directory, and says to remove it
// to render again. The user decides.
//
// How a completed run is told from another. The directory's name gives the
// first and the last time code and the step, and so every frame of the run. For
// example, `1-24x2` is the frames 1, 3, 5 and so on, up to 23. The directory
// `default` has one frame. A run has completed when both of these hold:
//
// 1. its directory holds no checkpoint;
// 2. every frame that the name gives has its files.
//
// The second finds a run that was killed after 10 minutes. Its directory `1-24`
// may hold the frames 1 to 20, and no checkpoint. It also finds a run that was
// cancelled, one that renders its first frames, and a file that somebody
// deleted.
//
// Several runs together. Two commands read every run directory of a settings'
// directory, and each looks at the files that it needs:
//
// - `umbra encode` looks for the images of each product that it encodes. It
//   refuses a run that lacks the image of a frame. A frame that is unfinished
//   and has its image goes into the movie as it is;
// - `umbra stats` counts the reports. It shows the frames written so far, and
//   names the run that has not completed.
//
// This module lists the checkpoints. It looks for the frames of `umbra encode`
// (include/umbra/coordinator/directory/product_frames.h), and `umbra stats`
// looks for its reports (apps/umbra/stats_files.h).
//
// Frame tokens. A frame's number gets into its file's name through a token
// that the scene writes, such as beauty.$F4.exr
// (include/umbra/contract/product/outputs.h). Without a token, every frame of
// a run would have the same file name, and only the last would be left. The
// same happens to two frames when the token leaves out what tells them apart:
// $F4 gives 0001 for both 1 and 1.5. So umbra refuses a run in which two frames
// give a product the same file name, before anything renders.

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
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/crop.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::directory {

// The root of the run directories when --root is not given. The path is
// relative to the directory umbra runs in.
inline constexpr std::string_view kDefaultRoot = "output";

// The name of the checkpoint of the frame at `time_code` in its run directory.
// It is "checkpoint.<frame>", with <frame> the number that the frame's stats
// file has (contract::product::FrameNumber): "checkpoint.0012". At the default
// time it is "checkpoint".
// include/umbra/coordinator/checkpoint/checkpoint_file.h says what is in the
// file.
[[nodiscard]] std::string CheckpointFileName(
    std::optional<base::quantity::TimeCode> time_code);

// The checkpoints in the run directory `directory`, sorted by their names. A
// checkpoint is a regular file with a name that CheckpointFileName gives for
// some frame. So a file that a write left behind, "checkpoint.0012.tmp", is
// none. The files are not read. Fails with kUnavailable when the directory
// cannot be read.
[[nodiscard]] std::expected<std::vector<std::filesystem::path>,
                            base::core::Error>
CheckpointsIn(const std::filesystem::path& directory);

// The name of the run directory of a run that renders the default time alone.
// Such a run has no --frames, and its scene has no range of time codes.
inline constexpr std::string_view kDefaultTimeName = "default";

// The frames of a run, as its run directory names them: a range and a step, as
// the user gave them. The range is that of --frames, or else the scene's own.
// The step is that of --step. The last time code need not be a frame of the
// run. For example, `--frames=1..10 --step=4` renders frames 1, 5 and 9, and
// its directory is `1-10x4`.
struct RunFrames {
  // The first time code. It is never after `last`.
  base::quantity::TimeCode first{0.0};
  // The last time code.
  base::quantity::TimeCode last{0.0};
  // The time codes between two frames. The step is above 0.
  base::quantity::TimeCodeInterval step{1.0};

  // Whether the range and the step are the same, and so the name.
  friend bool operator==(const RunFrames&, const RunFrames&) = default;
};

// The name of the run directory of `frames` inside its settings' directory. It
// is "<first>-<last>", then "x<step>" when the step is not 1:
// - "1-24" is frames 1 to 24;
// - "1-24x2" is every second one of them, from 1;
// - "-5--1x0.5" is from -5 to -1, in steps of a half.
// Each number is the shortest decimal that reads back to the same number,
// without an exponent. With no frames, the run renders the default time alone,
// and the name is kDefaultTimeName.
[[nodiscard]] std::string FramesName(const std::optional<RunFrames>& frames);

// The frames whose name is `name`: FramesName read backward. A settings'
// directory may also hold movies and a user's files, so ParseFramesName takes
// only a name that FramesName writes, to the letter. It returns none for:
// - frames spelled another way: "01-24", "1-24x1";
// - a range that runs backward, or a step of 0: "24-1", "1-24x0";
// - a name of something else: "default", "shot010-beauty.mp4".
[[nodiscard]] std::optional<RunFrames> ParseFramesName(std::string_view name);

// The settings' directory: the parent of the run directories of one scene and
// one RenderSettings prim. `scene` is the path of the scene's file, `settings`
// the prim's name, and `root` the root. The directory also holds the movies of
// `umbra encode`. For example, "output", "shots/shot010.usda" and "final" give
// "output/shot010/final".
//
// Only the file's name counts, and not its directory. So a/shot010.usda and
// b/shot010.usda share a settings' directory under one root.
[[nodiscard]] std::filesystem::path SettingsDirectory(
    std::string_view root, std::string_view scene, std::string_view settings);

// The run directory of a run of `frames`: the directory that FramesName names,
// in the settings' directory of `root`, `scene` and `settings`. A run with
// `crop` adds .crop- and the crop as --crop writes it. For example, "output",
// "shots/shot010.usda", "final" and frames 1 to 24 give
// "output/shot010/final/1-24", and with the crop 256x256+812+440,
// "output/shot010/final/1-24.crop-256x256+812+440".
[[nodiscard]] std::filesystem::path RunDirectory(
    std::string_view root, std::string_view scene, std::string_view settings,
    const std::optional<RunFrames>& frames,
    const std::optional<contract::product::Crop>& crop);

// Checks that every file of `products` lies in the run directory. umbra finds
// the images of a run there alone. An image elsewhere may be left from another
// run, and says nothing of this one. Fails as
// contract::product::CheckInRunDirectory does
// (include/umbra/contract/product/outputs.h), at the first product whose name
// leads out.
[[nodiscard]] std::expected<void, base::core::Error> CheckProductFiles(
    std::span<const contract::product::PlannedProduct> products);

// Checks that no two frames of a run write a product to the same file. The run
// renders the time codes `time_codes`, and `products` are its products. Without
// products, umbra writes one image named after the scene's file, `scene`, and
// the check is of that image (ImplicitProductFile in
// include/umbra/contract/product/outputs.h). A run of one frame always passes.
//
// The check works out the file name of each product at each frame, and compares
// the names. For example, $F and $F4 keep only the whole part of a time code.
// So the frames 1 and 1.5 both give beauty.0001.exr with $F4, and the run is
// refused. $FF keeps the fraction, and gives beauty.1.exr and beauty.1.5.exr.
//
// Fails with kInvalidArgument at the first product that fails:
// - when its name has no frame token. The error names the product;
// - when two frames give it one name. The error names the product, the two time
//   codes and the file, and says that $FF keeps the fraction.
[[nodiscard]] std::expected<void, base::core::Error> CheckFrameTokens(
    std::span<const contract::product::PlannedProduct> products,
    std::string_view scene,
    std::span<const std::optional<base::quantity::TimeCode>> time_codes);

// What a run does in its run directory, once ClassifyRunDirectory accepts it.
enum class RunDirectoryState : std::uint8_t {
  // The directory is missing or empty. The run renders from its first
  // frame.
  kEmpty,
  // The directory holds a checkpoint, or several. The run resumes from them,
  // once each is known to be of the same run
  // (include/umbra/coordinator/checkpoint/resume.h).
  kResumable,
};

// The advice that ends every refusal of a run directory, so that all say it in
// the same words: "remove 'output/shot010/final/1-24' to render again".
[[nodiscard]] std::string RemoveToRenderAgain(
    const std::filesystem::path& directory);

// What a run does in the run directory `directory`, from what it holds. The
// run asks before anything slow, so nobody waits for a refusal.
// ClassifyRunDirectory only looks: it creates, changes and deletes nothing.
// Returns:
// - kEmpty when the directory is missing or empty;
// - kResumable when the directory holds a checkpoint (CheckpointsIn), whatever
//   else it holds.
//
// Fails with kInvalidArgument when the directory holds anything and no
// checkpoint. The error names the directory, and says why there may be no
// checkpoint. It ends with RemoveToRenderAgain.
//
// Fails with kUnavailable when the directory cannot be read, or when the path
// is not a directory.
[[nodiscard]] std::expected<RunDirectoryState, base::core::Error>
ClassifyRunDirectory(const std::filesystem::path& directory);

// Creates `directory`, with its missing parents. A directory that exists stays
// as it is. The run calls it once ClassifyRunDirectory has accepted the
// directory, and before the scene loads. Fails with kUnavailable when the
// directory cannot be created.
[[nodiscard]] std::expected<void, base::core::Error> CreateRunDirectory(
    const std::filesystem::path& directory);

// Whether the run in a run directory has completed, as far as its checkpoints
// tell. The frames in the directory tell the rest: the top of this file says
// how.
enum class RunProgress : std::uint8_t {
  // The directory holds no checkpoint. The run has completed if the directory
  // also holds every frame that its name gives.
  kCompleted,
  // The directory holds a checkpoint: the run has an unfinished frame.
  kNotCompleted,
};

// A run directory of a settings' directory, as RunsIn finds it.
struct FoundRun {
  // The run's frames, as the directory's name gives them. None for the run
  // of the default time alone, named kDefaultTimeName.
  std::optional<RunFrames> frames;
  // The run directory.
  std::filesystem::path directory;
  // The checkpoints that it holds, as CheckpointsIn gives them. Each is of a
  // frame that is not finished. Empty as well when the directory cannot be
  // read.
  std::vector<std::filesystem::path> checkpoints;

  // Whether the run has completed, as far as its checkpoints tell.
  [[nodiscard]] RunProgress progress() const {
    return checkpoints.empty() ? RunProgress::kCompleted
                               : RunProgress::kNotCompleted;
  }
};

// Every run directory in `settings`, a settings' directory. A run directory is
// a subdirectory named kDefaultTimeName, or whose name ParseFramesName takes.
// Every other entry is left out. The order is:
// 1. the run of the default time;
// 2. the runs of frames, by their first time code. Those that start together
//    go by their last. Two that differ only in their step, such as "1-24" and
//    "1-24x2", come in either order.
// The list is empty when `settings` does not exist. Fails with kUnavailable
// when `settings` cannot be read.
[[nodiscard]] std::expected<std::vector<FoundRun>, base::core::Error> RunsIn(
    const std::filesystem::path& settings);

// The advice that ends the refusal of a settings' directory with no run in it.
// Either nobody has rendered the scene, or the runs lie under another root, so
// the advice names both ways out: "render the scene first, with 'umbra render
// shot010.usda', or give the --root it was rendered under (now 'output')".
// `render` is the command that renders the scene there, and `root` the root
// that was searched.
[[nodiscard]] std::string RenderFirst(std::string_view render,
                                      std::string_view root);

// A frame that two run directories of one settings' directory hold. For
// example, runs of frames 1 to 24 and 24 to 48 both hold frame 24. umbra does
// not choose between the two, since it cannot know which one is meant.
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

// The runs in `settings` whose frames `umbra encode` joins into movies: those
// of RunsIn, in its order. The run of the default time is left out, since a
// still makes no movie, so `frames` of each is there. `settings` is a settings'
// directory under `root`.
//
// A run may hold checkpoints, and still have an image of every frame.
// RunsOfFrames does not look for the frames of a run. FindProductFrames does
// (include/umbra/coordinator/directory/product_frames.h), since the scene's
// products give the frames their file names.
//
// Fails with kInvalidArgument when `settings` does not exist, or holds no run
// directory of frames. The error names `settings`, `render`, the command that
// renders the scene into it, and the root. Fails with kUnavailable when
// `settings` cannot be read.
[[nodiscard]] std::expected<std::vector<FoundRun>, base::core::Error>
RunsOfFrames(const std::filesystem::path& settings, std::string_view root,
             std::string_view render);

}  // namespace umbra::coordinator::directory

UMBRA_ASSUME_NONNULL_END
