// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The figures of a render: the time of each of its phases and the sizes
// that say how much work each was, and the host's peak RSS
// (docs/adr/0023-phases-are-timed-and-reported.md).
//
// The phases of a render (GLOSSARY.md) are loading the stage, once, then for
// each frame the sync, the commit, and for each render product its render,
// the merge of the devices' films, its denoise and its write. Each phase is
// timed once, by the core::ProgressPhase that writes its line
// (include/umbra/core/progress.h), and its time and sizes are kept here as
// the phase ends: the session keeps the load, the sync and the commit, the
// render pass each product's render, merge and denoise, and the caller that
// writes the products their write. Nothing here is touched while a device
// renders: a device's figures are read once its render has returned. The
// frame's summary line, the render's, and any report all read these
// figures, so they cannot disagree.
//
//   LoadStatistics       layers, prims                once per render
//   FrameStatistics      the frame's total, peak RSS  once per frame
//     SyncStatistics     prims
//     CommitStatistics   devices
//     ProductStatistics                               once per product
//       RenderStatistics   samples per pixel, pixels
//       MergeStatistics
//       DenoiseStatistics  pixels                     if it denoises
//       WriteStatistics    files

#ifndef UMBRA_DELEGATE_FRAME_STATISTICS_H_
#define UMBRA_DELEGATE_FRAME_STATISTICS_H_

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate {

// The time a phase took, in seconds, from the start to the end its
// core::ProgressPhase measured.
using PhaseTime = std::chrono::duration<double>;

// Loading the stage: opening and composing its layers, once per render.
struct LoadStatistics {
  // Its time: opening the stage, counting its prims included.
  PhaseTime time{};
  // The layers composed into the stage.
  std::uint64_t layers = 0;
  // The prims a render traverses: active, loaded, defined, not abstract.
  std::uint64_t prims = 0;
};

// The sync of a frame: Hydra's prims converting what changed into host
// copies (src/delegate/hydra.h).
struct SyncStatistics {
  // Its time: every prim's sync, until the commit starts.
  PhaseTime time{};
  // The prims counted: every prim on the first frame, those that synced
  // again on a later one.
  std::uint64_t prims = 0;
};

// The commit of a frame: the change set copied into every device's memory,
// and their acceleration structures updated (src/delegate/commit.h).
struct CommitStatistics {
  // Its time: from the change set's build to the slowest device's end.
  PhaseTime time{};
  // The devices committed to.
  std::uint64_t devices = 0;
};

// The render of a product: its sample passes, taken by every device from
// one counter (include/umbra/device/device.h).
struct RenderStatistics {
  // Its time: from the first pass taken to the slowest device's end.
  PhaseTime time{};
  // The sample passes rendered, one sample of every pixel each.
  std::uint64_t samples_per_pixel = 0;
  // The pixels of the product's data window.
  std::uint64_t pixels = 0;
};

// The merge of a product's films, one per device, into its render buffers,
// each weighted by its count of passes. No line shows it; the frame's total
// includes it.
struct MergeStatistics {
  // Its time: every film merged, and the display updated once more.
  PhaseTime time{};
};

// The denoise of a product's color from its albedo and normal
// (src/delegate/denoiser.h).
struct DenoiseStatistics {
  // Its time: Open Image Denoise's filter, and the copies into the
  // other denoisedColor vars.
  PhaseTime time{};
  // The pixels denoised: the whole data window.
  std::uint64_t pixels = 0;
};

// The write of a product's file.
struct WriteStatistics {
  // Its time: the OpenEXR file encoded and written.
  PhaseTime time{};
  // The files written.
  std::uint64_t files = 0;
};

// The phases of one render product of a frame.
struct ProductStatistics {
  // The product's file, as its lines name it ("beauty.exr").
  std::string file;
  // Its sample passes on every device.
  RenderStatistics render;
  // Its devices' films merged into its render buffers.
  MergeStatistics merge;
  // None for a product with no denoisedColor var, which is not denoised.
  std::optional<DenoiseStatistics> denoise;
  // Its file, written by the caller of the session once the frame has
  // rendered.
  WriteStatistics write;
};

// The figures of one frame, from the start of its sync to the end of its
// last write.
struct FrameStatistics {
  // The frame's time code; none for the default time.
  std::optional<double> frame;
  // The frame's whole time, from the start of its sync to the end of its
  // last write: its phases and what runs between them, the merges included.
  PhaseTime time{};
  // The prims that changed, into host copies.
  SyncStatistics sync;
  // The host copies, into every device's memory.
  CommitStatistics commit;
  // One per render product, in the render settings' order.
  std::vector<ProductStatistics> products;
  // The host's peak resident set size since umbra started, read once as
  // the frame ends, so never below an earlier frame's.
  std::uint64_t peak_rss_bytes = 0;
};

}  // namespace umbra::delegate

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_FRAME_STATISTICS_H_
