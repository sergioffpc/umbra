// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Resuming a run: going on from its checkpoints. `umbra render` does so
// whenever its run directory holds any. Each checkpoint holds one frame
// (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md). This
// file owns how umbra makes sure that the checkpoint belongs to the run it is
// about to render, and where the run goes on. What a checkpoint holds is in
// include/umbra/coordinator/checkpoint/checkpoint.h.
//
// The problem. A checkpoint holds half an image: the mean of the samples
// rendered so far. The resumed run renders the other samples, and joins them
// with that mean. In between, someone may have moved a chair in the scene, or
// installed another umbra. The samples would then show two different scenes,
// and their mean would show neither: a pale chair in each place. No step would
// fail, so nobody would know why the image is wrong.
//
// The solution. The checkpoint records the identity of its run: what decides
// the values of its samples (CheckpointIdentity). Before anything renders,
// umbra works out the same identity again, and compares the two in this order
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md):
//
// 1. umbra's build: its version, then its commit, abbreviated as the checkpoint
//    records it (include/umbra/base/core/build.h);
// 2. the scene's path, then the path of its render settings prim;
// 3. the kind of device, CPU or GPU. The two do not render quite alike
//    (include/umbra/contract/metric/device_kind.h);
// 4. the digest of every layer, the files that make up the scene
//    (include/umbra/contract/stage_identity/stage_identity.h). A layer added or
//    gone counts as a change too;
// 5. the color configuration, the OpenColorIO config that says how to convert
//    the scene's colors: its digest, and where it was read from
//    (include/umbra/contract/stage_identity/stage_identity.h). The same config
//    at another path counts as a change, since a run resumes only as it was
//    started;
// 6. the size and modification time of every texture that the checkpoint lists,
//    read again from the disk.
//
// It does so for every checkpoint of the run directory. At the first
// difference, umbra refuses to resume, and says what changed. No option
// overrides the refusal. The checkpoint stays, so whoever undoes the change can
// still resume. The other choice is to remove the run directory and render
// again from the start.
//
// What the check does not see. Two things can change the image without a
// refusal:
//
// - A file that the scene names and that is not a layer, such as a texture. The
//   coordinator node, the process that directs the render, holds no texture, so
//   the checkpoints that it writes list none. Step 6 has nothing to compare.
// - A file that the color configuration names, such as a table of colors. The
//   digest covers the text of the configuration alone.
//
// Whoever changes one of them has to remove the run directory by hand.
//
// Which devices and machines render is not part of the identity, and may
// change. A sample is the same on any device of one kind, up to rounding.
//
// Where the run goes on. umbra looks for the time code of each checkpoint among
// the frames to render. The files of a frame say how far it is
// (include/umbra/coordinator/directory/run_directory.h). For example, a run of
// the frames 1001 to 1010 has the images of 1001 to 1003, and a checkpoint of
// 1004:
//
//   frame    1001  1002  1003  1004         1005  …  1010
//            finished          goes on,     rendered whole
//                              with the
//                              passes that
//                              it lacks
//
// The run skips the frames 1001 to 1003. Several frames may have a checkpoint,
// as after `umbra render --to-pass`. Each of them goes on from its own.
//
// The time code may be missing among the frames. The frames of a run are part
// of its directory's name
// (include/umbra/coordinator/directory/run_directory.h), so a run of other
// frames has another directory, and does not find this checkpoint. But a user
// may rename or copy a run directory. The resume is refused then.
//
// What happens next to the frame in progress is in
// include/umbra/coordinator/run/coordinator_node.h.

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
#include "umbra/contract/metric/device_kind.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::checkpoint {

// A checkpoint as read back from its file.
struct StoredCheckpoint {
  // The identity of the run the checkpoint belongs to.
  CheckpointIdentity identity;
  // The run's frame in progress, with the textures that the file lists.
  CheckpointFrame frame;
};

// Reads the checkpoint at `path`, as WriteCheckpoint wrote it. Fails with
// kNotFound when there is no file there. Fails with kUnavailable, naming
// the file, when it cannot be read or is not umbra's checkpoint.
[[nodiscard]] std::expected<StoredCheckpoint, base::core::Error> ReadCheckpoint(
    std::string_view path);

// Reads the checkpoint at `path` as ReadCheckpoint does, but for its pixels:
// the counts and the means are empty. So it is quick for a checkpoint of any
// size. It does not notice a damaged pixel.
[[nodiscard]] std::expected<StoredCheckpoint, base::core::Error>
ReadCheckpointHeader(std::string_view path);

// Reads the kind of device of the checkpoint at `path`: the kind that its run
// renders on. It reads the header alone, and no pixel, so it is quick for a
// checkpoint of any size. `umbra render --dry-run` lists the kinds of many
// checkpoints with it. Gives none when the header does not say, as in a
// checkpoint of another build. Fails as ReadCheckpoint does, but does not
// notice a damaged pixel.
[[nodiscard]] std::expected<std::optional<contract::metric::DeviceKind>,
                            base::core::Error>
ReadCheckpointKind(std::string_view path);

// Checks that `now` is the run of `stored`, as the file description says. `now`
// is the run as the command and the stage give it now. The function itself
// reads the size and modification time of each texture that `stored` lists.
// Fails with kInvalidArgument when anything changed. The error names the first
// thing that changed. When it is there in both runs, the error also says what
// it was and what it is.
[[nodiscard]] std::expected<void, base::core::Error> CheckSameRun(
    const StoredCheckpoint& stored, const CheckpointIdentity& now);

// The time code of the frame at an index among the frames a run renders.
// The index is below the frames' count. Returns none for the default time.
using TimeCodeAt = std::function<std::optional<base::quantity::TimeCode>(
    base::quantity::FrameIndex)>;

// Returns the index of the frame of `stored` among the frames to render. The
// run renders `count` frames, at the time codes that `time_code_at` gives.
// Fails with kInvalidArgument when the frame in progress is not among them.
[[nodiscard]] std::expected<base::quantity::FrameIndex, base::core::Error>
FrameOfCheckpoint(const StoredCheckpoint& stored,
                  base::quantity::FrameCount count,
                  const TimeCodeAt& time_code_at);

}  // namespace umbra::coordinator::checkpoint

UMBRA_ASSUME_NONNULL_END
