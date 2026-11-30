// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The run directory: the one directory a render writes into,
// `<root>/<scene>/<settings>/`, whose every file has a name umbra infers
// (docs/adr/0030-a-run-writes-into-its-own-directory.md). `<root>` is
// `renders/` or the directory of --root, `<scene>` the scene file's name
// without its extension, and `<settings>` the name of the RenderSettings
// prim the render uses. A render product's relative productName is resolved
// against it, the report of --stats is its `stats.jsonl`, and the movie of
// each product, of `umbra encode`, its `<product>.mp4` (movies.h).
//
// A run directory belongs to umbra: a run starts only in an empty or
// missing one, and --overwrite deletes everything in it first, only once
// the run has nothing left to fail but its frames, so that a run that
// cannot start leaves the previous one's files as they were. --resume
// continues the run whose checkpoint is there instead, keeping its files. umbra
// keeps no list of the files a run wrote, so any file there, a user's included,
// means a run was there.
//
// A product's productName may hold a frame token ($F, $F4 or $FF), which
// the render expands for each frame: see ExpandFrame in
// src/delegate/outputs.h. A run of several frames needs one in every
// product's name, or each frame would write over the last.

#ifndef UMBRA_APPS_UMBRA_RUN_DIRECTORY_H_
#define UMBRA_APPS_UMBRA_RUN_DIRECTORY_H_

#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// The root of the run directories when --root is not given, relative to
// the directory umbra runs in.
inline constexpr std::string_view kDefaultRoot = "renders";

// The name of the report of --stats in the run directory.
inline constexpr std::string_view kStatsFile = "stats.jsonl";

// The name of the checkpoint in the run directory
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md): an OpenEXR file
// without the .exr suffix, so that a glob of the run's images never takes it
// for a frame. Its presence means the run has not completed.
inline constexpr std::string_view kCheckpointFile = "checkpoint";

// The run directory of a run of the scene at `scene` with the
// RenderSettings prim named `settings`, under `root`:
// "renders/shot010/final" for "renders", "shots/shot010.usda" and "final".
[[nodiscard]] std::filesystem::path RunDirectory(std::string_view root,
                                                 std::string_view scene,
                                                 std::string_view settings);

// Checks that a run of `frames` frames gives each frame files of its own:
// with more than one frame, every name of `products` holds a frame token.
// Fails with kInvalidArgument, naming the first product that does not.
[[nodiscard]] std::expected<void, core::Error> CheckFrameTokens(
    std::span<const delegate::PlannedProduct> products, std::uint64_t frames);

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

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_RUN_DIRECTORY_H_
