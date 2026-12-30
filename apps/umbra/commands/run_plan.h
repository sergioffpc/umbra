// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The plan of a run of `umbra render`: which frames it renders, into which run
// directory, and whether it resumes.
//
// The problem. A render may take hours. A name that no RenderSettings prim has,
// or a run directory that holds other files, must stop it at once, before it
// creates or replaces anything.
//
// The solution. PlanRun decides all of this first, from the scene's layers and
// the run directory, and changes nothing. DryRun does the part that does not
// depend on the run directory, and prints it with the kinds of the checkpoints,
// for `umbra render --dry-run`.

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "commands/render_request.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/coordinator/run/coordinator_node.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// What a run does, as its plan decides before the run starts: its run
// directory, whether it resumes, and its frames.
struct RunPlan {
  // The run directory. The render products' relative files resolve
  // against it.
  std::string directory;
  // Whether the run resumes from the checkpoints in its run directory. The
  // run starts anew when the run directory is missing or empty.
  coordinator::run::RunStart start = coordinator::run::RunStart::kNew;
  // The frames the run renders.
  coordinator::directory::Frames frames;
  // The path of the run's render settings prim.
  std::string settings_path;
  // The scene's file, as an absolute, normal path. The render nodes open
  // this path.
  std::string scene;
};

// The plan of `request`. PlanRun resolves the run (ResolveRun), then
// classifies the run directory. It leaves the run directory as it is, and
// StartRun creates it. On failure, PlanRun reports the error and returns
// the exit status:
// - as ResolveRun does, for the run;
// - a usage error when the run directory holds files and no checkpoint;
// - a failure when the run directory or the scene's absolute path cannot
//   be used.
[[nodiscard]] std::expected<RunPlan, int> PlanRun(const RenderRequest& request);

// The time code of each of `frames`, in order. A frame at the default
// time has none.
[[nodiscard]] std::vector<std::optional<base::quantity::TimeCode>> TimeCodesOf(
    const coordinator::directory::Frames& frames);

// Runs `umbra render --dry-run` for `request`. DryRun resolves the run as
// a render does before it renders, and prints DryRunLine on stdout. It
// writes nothing and creates no directory. It does not judge the run
// directory, which belongs to whatever runs the render. It only lists the run
// directories of the scene's settings that hold a checkpoint, each with its
// kind of device, for a render farm to compare with the kind of its job. It
// starts no render node and claims no cluster. It leaves --devices to the
// machine that renders. Returns 0 when the render would start. Returns 2, with
// the error reported, when the run does not resolve. Returns 1 when the
// libraries fail to initialize, the settings' directory cannot be read or
// the line fails to serialize.
[[nodiscard]] int DryRun(const RenderRequest& request);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
