// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Resuming a run from its checkpoint, `umbra render --resume`
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md): the checkpoint read
// back from its file, whose format checkpoint.h owns, and the check that the
// run it belongs to is the run the command starts now.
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
// What the resumed run then does with the checkpoint's frames in progress,
// at most two, is the render delegate's (include/umbra/delegate/session.h,
// Session::Resume): the frames before them were written, and are skipped.

#ifndef UMBRA_APPS_UMBRA_RESUME_H_
#define UMBRA_APPS_UMBRA_RESUME_H_

#include <expected>
#include <string_view>

#include "checkpoint.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// A checkpoint as read back from its file.
struct StoredCheckpoint {
  // The run it belongs to.
  CheckpointIdentity identity;
  // Its frames in progress, the oldest first, one or two, each with the
  // textures the devices held.
  std::vector<delegate::CheckpointFrame> frames;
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

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_RESUME_H_
