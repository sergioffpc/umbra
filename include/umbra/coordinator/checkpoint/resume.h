// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Resuming a run from its checkpoint. `umbra render` resumes when its run
// directory holds a checkpoint
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
// docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md). This
// file reads the checkpoint back from its file, whose format
// include/umbra/coordinator/checkpoint/checkpoint_file.h owns. It checks that
// the checkpoint's run is the run the command starts now. It finds the frame
// where the resumed run starts.
//
// A resumed run must render the images the run would have rendered had it
// not stopped. The checkpoint's films hold samples of the scene as it was.
// A film with samples from two versions of a scene is an image of neither,
// and nothing in it says so. So before anything renders, umbra compares the
// identity in the checkpoint with the run's identity now, part by part:
// 1. umbra's build: its version, and its commit, abbreviated as the
//    checkpoint records it (include/umbra/base/core/build.h);
// 2. the scene and the render settings prim;
// 3. the digest of every layer of the stage;
// 4. the size and modification time of every texture the devices held,
//    read again from the disk.
// The first part that differs refuses the resume. The refusal names the
// part, and nothing overrides it.
//
// The identity in a checkpoint leaves out the frames the run renders. The
// frames name its run directory instead
// (include/umbra/coordinator/directory/run_directory.h). The checkpoint's frame
// in progress must be among them, or the resumed run has no frame to take it up
// in. umbra checks it all the same, since a user may copy or rename a run
// directory. The frames before it were written, and the resumed run skips
// them. The coordinator node decides what the resumed run does with the frame
// in progress (include/umbra/coordinator/run/coordinator_node.h,
// RunCheckpoints).
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::checkpoint {

// A checkpoint as read back from its file.
struct StoredCheckpoint {
  // The identity of the run the checkpoint belongs to.
  CheckpointIdentity identity;
  // The run's frame in progress, with the textures the devices held.
  CheckpointFrame frame;
};

// Reads the checkpoint at `path`, as WriteCheckpoint wrote it. Fails with
// kNotFound when there is no file there. Fails with kUnavailable, naming
// the file, when it cannot be read or is not umbra's checkpoint.
[[nodiscard]] std::expected<StoredCheckpoint, base::core::Error> ReadCheckpoint(
    std::string_view path);

// Checks that `now` is the run of `stored`. `now` is the run as the
// command and the stage give it now. Also checks that every texture
// `stored` lists has the size and modification time it had. Fails with
// kInvalidArgument when any part changed. The error names the first part
// that changed, and what it was and is.
[[nodiscard]] std::expected<void, base::core::Error> CheckSameRun(
    const StoredCheckpoint& stored, const CheckpointIdentity& now);

// The time code of the frame at an index among the frames a run renders.
// The index is below the frames' count. Returns none for the default time.
using TimeCodeAt = std::function<std::optional<base::quantity::TimeCode>(
    base::quantity::FrameIndex)>;

// The frame where the resumed run starts: the index of the frame in
// progress of `stored`. The run renders `count` frames, at the time codes
// `time_code_at` gives. Fails with kInvalidArgument when the frame in
// progress is not among them.
[[nodiscard]] std::expected<base::quantity::FrameIndex, base::core::Error>
FirstFrameToRender(const StoredCheckpoint& stored,
                   base::quantity::FrameCount count,
                   const TimeCodeAt& time_code_at);

}  // namespace umbra::coordinator::checkpoint

UMBRA_ASSUME_NONNULL_END
