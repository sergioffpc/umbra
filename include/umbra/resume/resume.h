// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Resuming a run from its checkpoint, which `umbra render` does when its
// run directory holds one
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md,
// docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md): the
// checkpoint read back from its file, whose format
// include/umbra/resume/checkpoint_file.h owns, the check that the run it
// belongs to is the run the command starts now, and where among the frames
// to render the resumed run starts.
//
// A resumed run must render the images the run would have rendered had it
// not stopped: its checkpoint's films hold samples of the scene as it was,
// and a film whose samples came from two versions of a scene is an image of
// neither, with nothing in it to say so. So before anything renders, the
// identity the checkpoint holds is compared with the run's now, part by
// part, and the first part that differs refuses the resume, named, with no
// override: umbra's version and the commit it was built from, the scene and
// the render settings prim, the digest of every layer of the stage, and the
// size and modification time of every texture the devices held, which are
// read again from the disk.
//
// The frames a run renders are not part of the identity its checkpoint holds:
// --frames and --step choose which frames are rendered, not what a frame looks
// like. They name the run directory instead
// (include/umbra/resume/run_directory.h), so a run of other frames finds no
// checkpoint to resume. The checkpoint's frame in progress must still be among
// them, or the resumed run would have no frame to take it up in. The frames
// before it were written, and are skipped. What the resumed run then does with
// the frame in progress is the coordinator's
// (include/umbra/coordinator/coordinator.h, RunCheckpoints).

#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/render/checkpoint.h"
#include "umbra/resume/checkpoint_file.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::resume {

// A checkpoint as read back from its file.
struct StoredCheckpoint {
  // The run it belongs to.
  CheckpointIdentity identity;
  // Its frame in progress, with the textures the devices held.
  render::CheckpointFrame frame;
};

// Reads the checkpoint at `path`, written by WriteCheckpoint. Fails with
// kNotFound when there is none, and kUnavailable, naming it, when it cannot
// be read or is not a checkpoint of umbra's.
[[nodiscard]] std::expected<StoredCheckpoint, core::Error> ReadCheckpoint(
    std::string_view path);

// Checks that `now`, the run as the command and the stage give it now, is
// the run of `stored`, and that every texture `stored` lists has the size
// and modification time it had. Fails with kInvalidArgument naming the
// first part that changed, and what it was and is, when it is not.
[[nodiscard]] std::expected<void, core::Error> CheckSameRun(
    const StoredCheckpoint& stored, const CheckpointIdentity& now);

// The time code of the frame at an index among the frames a run renders,
// below their count; none for the default time.
using FrameAt = std::function<std::optional<double>(std::uint64_t)>;

// The index, among the `count` frames a run renders, which `frame_at`
// gives, of the frame in progress of `stored`: where the resumed run
// starts. Fails with kInvalidArgument when that frame is not among them.
[[nodiscard]] std::expected<std::uint64_t, core::Error> FirstFrameToRender(
    const StoredCheckpoint& stored, std::uint64_t count,
    const FrameAt& frame_at);

}  // namespace umbra::resume

UMBRA_ASSUME_NONNULL_END
