// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render delegate stops a run and takes its checkpoint from its
// devices. A run's states and what a checkpoint holds are
// include/umbra/render/checkpoint.h's; the file is
// include/umbra/resume/checkpoint_file.h's.
//
// A suspend or a cancel (render::RunControl) stops the counters of the
// products rendering (device::PassCounter::Stop), several when a device has
// moved on to the next product, or the next frame, while others finish
// one: every device finishes the batch it holds and takes no other, so the
// run stops within one batch, without losing a pass a device has rendered.
//
// At most two frames are in progress
// (docs/adr/0027-devices-run-one-frame-ahead.md): the oldest frame not
// written, and the next, which the devices that found no pass left in the
// oldest have moved to; a checkpoint holds both.
//
// While the run renders, a checkpoint is taken from copies of the devices'
// films, which each device makes on its own thread between two batches
// when asked (device::CopyRequest), with the ranges of passes the copy
// holds (device::FilmHandOff). A thread of the checkpoint's own merges the
// copies; the devices never wait for it.

#ifndef UMBRA_DELEGATE_CHECKPOINT_H_
#define UMBRA_DELEGATE_CHECKPOINT_H_

#include <cstdint>

#include "umbra/core/safety.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate {

// A run's stop requests and a checkpoint's contents, the render module's,
// named here as the session takes and gives them.
using render::CheckpointFrame;
using render::CheckpointProduct;
using render::CheckpointVar;
using render::FileStamp;
using render::RunControl;
using render::RunStop;

// How a frame's render ended, when it did not fail.
enum class FrameEnd : std::uint8_t {
  // Every product rendered: its files can be written.
  kRendered,
  // The run was asked to stop (RunControl): the products not rendered whole
  // must not be written.
  kStopped,
};

// A digest of one layer of the stage: the render module's, named here as
// a checkpoint holds it (include/umbra/render/stage_identity.h).
using render::LayerDigest;

}  // namespace umbra::delegate

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_CHECKPOINT_H_
