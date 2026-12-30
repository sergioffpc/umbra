// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The plan of `umbra denoise`: which frames of a scene's runs it denoises, and
// what it refuses before it writes anything
// (docs/adr/0100-umbra-denoise-denoises-the-frames-on-disk.md).
// include/umbra/denoise/denoise.h denoises the frames of the plan, and
// include/umbra/denoise/denoiser.h explains what a denoise is.
//
// The problem. The runs of a scene leave their frames in run directories, one
// OpenEXR file per frame and product. A denoise reads three layers of a frame's
// file: the color, the albedo and the normal. A product may lack the two last,
// a frame may already be denoised, and a long animation is denoised in parts.
// The command has to know all of that before it starts, since a denoise of
// thousands of frames takes hours, and a mistake found at the last frame wastes
// them.
//
// The solution. The plan checks the products' vars first, which needs no file:
// a product with a color var and without a var of the albedo or of the normal
// is refused there. Then it reads the header of every frame's file within
// --frames, a few kilobytes each, and decides about every frame first:
//
//   every product of the settings
//   ├── left out by --exclude-product              named in the summary
//   ├── without a color var                        named in the summary
//   ├── without a var of the albedo or the normal  refused, before any file
//   │                                              is read
//   └── with the three vars: each frame in the run directories
//       ├── outside --frames                       not looked at
//       ├── not on disk                            counted as not found
//       ├── without the color, the albedo or the
//       │   normal                                 refused, before any write
//       ├── with the umbraDenoise layer            skipped and counted, unless
//       │                                          --overwrite
//       └── the rest                               denoised
//
// So the check of the color, the albedo and the normal covers the frames
// within --frames alone. A frame outside it that lacks one refuses nothing.
//
// One kind of device in a product. The CPU and the GPU need not give the same
// denoised color: the two run other code, and round otherwise. An animation
// whose frames are denoised on both may then change from frame to frame where
// nothing moves. So a product's frames are all denoised on one kind of device.
// A frame's file names its kind in the attribute kDenoiseDeviceAttribute
// (include/umbra/denoise/denoise.h). The plan refuses a product when it
// denoises some of its frames on one kind, and keeps others that hold the
// layer of the other kind: frames outside --frames, or skipped for their
// layer. There are two ways out: the same kind, or --overwrite over all the
// product's frames, which denoises every one of them again on the new kind.
//
// The frames of a product are found as `umbra encode` finds them
// (include/umbra/coordinator/directory/product_frames.h), with or without a
// frame token, and in the run of the default time too. A frame that two run
// directories hold is refused, since either could be the right one.
//
// The umbraDenoise layer. The denoised color goes into a layer of the frame's
// own file, named kDenoiseLayer. Its name starts with `umbra` and an uppercase
// letter, which a run refuses as the name of a var
// (IsReservedVarName in include/umbra/contract/product/render_vars.h), so it
// never takes the place of a layer that a run writes. A layer named
// `denoised`, as frames of an earlier build hold, is another layer: a frame
// that holds it is not yet denoised by this command.
//
// Frames that are not finished. A run leaves the images of a frame before all
// its passes are rendered, after --to-pass or a suspend
// (docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md). Its run
// directory then holds the frame's checkpoint
// (include/umbra/coordinator/directory/run_directory.h). Such a frame is
// denoised too, and counted apart, since its image still changes when its run
// goes on.

#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/coordinator/directory/run_directory.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::denoise {

// The name of the layer that holds the denoised color in a frame's file.
inline constexpr std::string_view kDenoiseLayer = "umbraDenoise";

// Whether frames that already have the umbraDenoise layer are denoised again.
enum class Overwrite : std::uint8_t {
  // They are skipped and counted.
  kSkip,
  // They are denoised again, and the layer is replaced (--overwrite).
  kDenoiseAgain,
};

// What `umbra denoise` is asked to denoise.
struct DenoiseRequest {
  // The products of the settings. Empty for settings without a product,
  // whose one product is the implicit one, which holds the color alone.
  std::span<const contract::product::PlannedProduct> products;
  // The path of the scene's file, which names the implicit product's files.
  std::string_view scene;
  // The settings' directory, which holds the run directories.
  std::filesystem::path settings;
  // The runs in it, the run of the default time included
  // (coordinator::directory::RunsIn).
  std::span<const coordinator::directory::FoundRun> runs;
  // The time codes of --frames, both included. None for every frame.
  std::optional<coordinator::directory::FrameRange> frames;
  // The productNames of --exclude-product.
  std::span<const std::string_view> excluded;
  // What --overwrite says.
  Overwrite overwrite = Overwrite::kSkip;
  // The kind of device that denoises the frames, which --devices says.
  contract::metric::DeviceKind device = contract::metric::DeviceKind::kCpu;
};

// The layers of a frame's file that its denoise reads.
struct DenoiseLayers {
  // The layer of the color, with its channels R, G, B and, when it has one,
  // A.
  std::string color;
  // The layer of the albedo, with its channels R, G and B.
  std::string albedo;
  // The layer of the normal, with its channels X, Y and Z.
  std::string normal;
};

// Whether the run of a frame has rendered all its passes.
enum class FrameState : std::uint8_t {
  // The run has no checkpoint of the frame: its image is final.
  kFinished,
  // The run has a checkpoint of the frame: it has more passes to render.
  kUnfinished,
};

// A frame to denoise.
struct PlannedFrame {
  // Its product as messages name it: its prim's path, or "the implicit
  // product".
  std::string product;
  // The path of its file.
  std::filesystem::path file;
  // The layers that its denoise reads.
  DenoiseLayers layers;
  // The format of its color's channels, which the umbraDenoise layer takes.
  base::bridge::oiio::ChannelFormat format =
      base::bridge::oiio::ChannelFormat::kHalf;
  // Whether its run has finished it.
  FrameState state = FrameState::kFinished;
  // Its time code, as its file's header gives it. None for the frame of the
  // default time.
  std::optional<base::quantity::TimeCode> time_code;
};

// Why a product is left out of the denoise.
enum class LeftOutReason : std::uint8_t {
  // --exclude-product names it.
  kExcluded,
  // It has no color var, so there is nothing to denoise.
  kWithoutColor,
};

// A product that the denoise leaves out.
struct LeftOutProduct {
  // The product as messages name it.
  std::string product;
  // Why.
  LeftOutReason reason = LeftOutReason::kExcluded;
};

// The frames that `umbra denoise` denoises, and what it counts before it
// starts.
struct DenoisePlan {
  // The settings' directory, which holds the run directories and the file of
  // figures (include/umbra/denoise/denoise_stats.h).
  std::filesystem::path settings;
  // The frames to denoise, product after product, each product's in the order
  // of their paths.
  std::vector<PlannedFrame> frames;
  // The frames skipped because they have the umbraDenoise layer.
  base::quantity::FrameCount skipped;
  // The frames that the names of the run directories give, within --frames,
  // and that are not on disk.
  base::quantity::FrameCount not_found;
  // The products left out, in the settings' order.
  std::vector<LeftOutProduct> left_out;
};

// The name by which --exclude-product leaves out the implicit product of the
// scene `scene`, which has no productName: the name of its files,
// "<scene-stem>.$FF.exr".
[[nodiscard]] std::string ImplicitProductName(std::string_view scene);

// Checks the products of `request` as PlanDenoise does before it reads a
// file, for `umbra denoise --dry-run`. It reads only the products, the scene
// and the settings' directory of `request`, and no file. Fails with
// kInvalidArgument, a usage error, when:
// - a name of --exclude-product names no product, naming it and the
//   products;
// - a product with a color var, not left out, has no var of the albedo or of
//   the normal, naming each such product, what it lacks, and
//   --exclude-product.
[[nodiscard]] std::expected<void, base::core::Error> CheckDenoiseProducts(
    const DenoiseRequest& request);

// Plans the denoise of `request`. It checks the products first, as
// CheckDenoiseProducts does, then reads the header of every frame's file of the
// products that have a color var. Fails with kInvalidArgument, a usage error,
// when:
// - CheckDenoiseProducts fails, with its error;
// - two run directories hold one frame of a product, naming the frames and
//   the directories;
// - a frame within --frames of a product with a color var lacks the color, the
//   albedo or the normal, naming each such product, what it lacks, and
//   --exclude-product;
// - the plan denoises frames of a product on the kind `request.device`, and
//   keeps other frames of it that hold the layer of the other kind, naming
//   each such product and the two ways out.
// Fails with kUnavailable when a directory or a file's header cannot be read.
[[nodiscard]] std::expected<DenoisePlan, base::core::Error> PlanDenoise(
    const DenoiseRequest& request);

}  // namespace umbra::denoise

UMBRA_ASSUME_NONNULL_END
