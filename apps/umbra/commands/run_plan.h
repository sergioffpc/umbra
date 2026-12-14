// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The plan of a run of `umbra render`: its frames and its run directory,
// decided before anything is created.

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "commands/render_request.h"
#include "frames.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// What a run does, as its plan decides before it starts: its run directory,
// whether it resumes, and its frames.
struct RunPlan {
  // The run directory, which the products' relative files resolve against.
  std::string directory;
  // Whether it resumes from the checkpoint its run directory holds, or
  // starts anew, the directory missing or empty.
  coordinator::RunStart start = coordinator::RunStart::kNew;
  // The frames it renders.
  umbra::Frames frames;
  // The path of its render settings prim.
  std::string settings_path;
  // The scene's file, absolute and normal, as the render nodes open it.
  std::string scene;
};

// The plan of `request`: resolves its run (ResolveRun), then classifies its
// run directory, which it leaves as it is: StartRun creates it. Reports its
// error and gives its exit code when it fails: as ResolveRun does, or a
// usage error when the run directory holds files and no checkpoint, a
// failure when it or the scene's absolute path cannot be used.
[[nodiscard]] std::expected<RunPlan, int> PlanRun(const RenderRequest& request);

// The time code of each of `frames`, in their order: one none for the
// default time.
[[nodiscard]] std::vector<std::optional<double>> TimeCodesOf(
    const umbra::Frames& frames);

// `umbra render --dry-run` of `request`: resolves its run as a render does
// before it renders, and prints DryRunLine on stdout. Writes nothing,
// creates no directory and does not look at the run directory, which is
// the business of whatever runs the render; starts no render node and
// claims no cluster, and leaves --devices to the machine that renders.
// Gives 0 when the render would start, and 2, its error reported, when it
// would not.
[[nodiscard]] int DryRun(const RenderRequest& request);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
