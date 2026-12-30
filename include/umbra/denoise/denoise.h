// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The denoise of the frames on disk, one frame at a time, into each frame's own
// file (docs/adr/0100-umbra-denoise-denoises-the-frames-on-disk.md).
// include/umbra/denoise/denoise_plan.h chooses the frames, and
// include/umbra/coordinator/image/denoiser.h explains what a denoise is.
//
// The problem. A frame's file holds hours of rendering. Writing into it must
// never spoil it, and must keep every layer and every attribute that it holds:
// a compositor and `umbra encode` read them later. And the file is not the
// command's alone. A render that goes on from a checkpoint writes the frame
// again, and may do so while the command denoises the old one.
//
// The solution. Each frame goes through these steps:
//
//   read the file's color, albedo and normal ──▶ denoise ──▶ add the layer
//          │                                                    │
//          └─ note which file it is                 check that it is the
//                                                   same file, then replace
//
// - The new file holds every channel and attribute of the old one, with the
//   same values, and the umbraDenoise layer. A layer of that name from an
//   earlier denoise is replaced. The attribute kDenoiseDeviceAttribute says
//   where the frame was denoised: on the CPU or on a GPU.
// - The new file is written beside the old one and renamed over it, as umbra
//   writes all its files (include/umbra/base/bridge/oiio/oiio.h). A crash
//   leaves one of the two whole.
// - Before the rename, the command checks that the file is still the one that
//   it read: the same file on the same disk, of the same size, last changed at
//   the same time. A render that wrote the frame again in the meantime made a
//   new file. The command then drops its result, keeps the new file, and counts
//   the frame as changed. A later command denoises it. A file that is gone
//   when its denoise starts is counted as not found.
//
// The check is not atomic: a write in the instant between the check and the
// rename is lost. A run replaces its files by a rename too, so such a frame is
// written again whole by the run's next image of it.
//
// Several denoisers. A machine with several GPUs denoises on all of them at
// once, one denoiser on each. The frames wait in one list, and each denoiser
// takes the next frame of the list as soon as it is done with its own. So a
// faster GPU denoises more frames, and none waits while frames are left:
//
//   frames      1   2   3   4   5   6   7 ...
//   gpu0        1 ──────▶ 3 ──────▶ 5 ──▶ ...
//   gpu1        2 ──────────▶ 4 ──────────▶ ...
//
// The CPU has one denoiser, which already shares each frame out among all its
// threads.
//
// A failure. A file that cannot be read or written, or a denoiser that fails,
// ends the denoise. The frames that are denoised by then keep their layer.
// The other denoisers finish the frame that each holds, and take no other.
// The frames left are left as they were.
//
// A stop. A render farm stops a job with SIGTERM, and runs it again later
// (docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md). Once a
// stop is requested, each denoiser finishes the frame that it is denoising,
// writes it, and takes no other. The frames left keep their files as they
// were, and the next command denoises them, since it skips the frames that
// have the umbraDenoise layer. A frame's file is replaced only once its
// result is whole, so a process that ends at once leaves every file whole too,
// and its frames in progress are denoised again by the next command.

#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/coordinator/image/denoiser.h"
#include "umbra/denoise/denoise_plan.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::denoise {

// The attribute of a frame's file that names the kind of device that denoised
// it: "cpu" or "gpu" (contract::metric::DeviceKindName).
inline constexpr std::string_view kDenoiseDeviceAttribute =
    "umbra:denoiseDevice";

// Denoises the images of one frame into their output, counting the pixels into
// the phase, as coordinator::image::Denoiser::Denoise does. It is the seam
// between the frames' files and Open Image Denoise: the command passes a
// Denoiser's Denoise, and the tests pass a stand-in that runs without Open
// Image Denoise, so that they check the files alone.
using DenoiseFunction = std::function<std::expected<void, base::core::Error>(
    const coordinator::image::DenoiseImages& images,
    base::diagnostic::ProgressPhase& phase)>;

// What happened to one frame.
enum class FrameOutcome : std::uint8_t {
  // It was denoised, and its file holds the layer.
  kDenoised,
  // Its file changed during its denoise, and was kept as it is.
  kChanged,
  // Its file was gone when its denoise started.
  kNotFound,
};

// What the denoise did with one frame of a plan. The file of figures takes its
// entries from these (include/umbra/denoise/denoise_stats.h).
struct FrameResult {
  // The frame's product as messages name it, as PlannedFrame::product.
  std::string product;
  // The frame's time code. None for the frame of the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // Whether its run has finished it.
  FrameState state = FrameState::kFinished;
  // What happened to it.
  FrameOutcome outcome = FrameOutcome::kDenoised;
  // The kind of device that denoised it.
  contract::metric::DeviceKind device = contract::metric::DeviceKind::kCpu;
  // The time of its read, its denoise and its write.
  std::chrono::duration<double> time{};
};

// What the denoise of a plan's frames did.
struct DenoiseSummary {
  // The frames denoised, those not finished among them.
  base::quantity::FrameCount denoised;
  // The frames denoised that are not finished.
  base::quantity::FrameCount unfinished;
  // The frames whose file changed during their denoise, whose result was
  // dropped.
  base::quantity::FrameCount changed;
  // The frames whose file was gone when their denoise started.
  base::quantity::FrameCount not_found;
  // The frames that a stop request left before their denoise started.
  base::quantity::FrameCount left;
  // The time from the first frame to the last.
  std::chrono::duration<double> time{};
  // Each frame that the denoise took, in the order of the plan.
  std::vector<FrameResult> results;
};

// The denoisers of a denoise, all on one kind of device.
struct Denoisers {
  // The kind of their device, which each frame's file records.
  contract::metric::DeviceKind kind = contract::metric::DeviceKind::kCpu;
  // One function for each denoiser, at least one. Each denoises one frame at
  // a time, on a thread of its own when there are several.
  std::span<const DenoiseFunction> functions;
};

// Denoises `frames` with `denoisers`, each denoiser taking the next frame of
// `frames` in their order. Each frame is a phase of its own, "Denoising <file>
// (3 of 24)", which names its place among `frames` and is counted in pixels.
// Fails at the first frame whose file cannot be read or written, or whose
// denoise fails, with the error, the file named: kUnavailable when the system
// or OpenImageIO fails, and the denoiser's code when it fails. The frames
// denoised by then stay denoised. Once `stop` is requested, no denoiser takes
// another frame, and the summary counts the frames left.
[[nodiscard]] std::expected<DenoiseSummary, base::core::Error> DenoiseFrames(
    std::span<const PlannedFrame> frames, const Denoisers& denoisers,
    const std::stop_token& stop);

// Denoises `frames` in order with `denoise`, one denoiser on the CPU, as the
// overload above does. It serves a caller with a single denoiser, such as a
// test's stand-in.
[[nodiscard]] std::expected<DenoiseSummary, base::core::Error> DenoiseFrames(
    std::span<const PlannedFrame> frames, const DenoiseFunction& denoise,
    const std::stop_token& stop);

}  // namespace umbra::denoise

UMBRA_ASSUME_NONNULL_END
