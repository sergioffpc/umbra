// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a run of the coordinator node did, as Coordinate returns it
// (include/umbra/coordinator/run/coordinator_node.h): the product frames it
// folded, the render nodes that took part or were turned away, and the report
// of every frame. umbra's stats report and its hints are made from them.

#pragma once

#include <chrono>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// What the coordinator node folded of one product frame.
struct ProductFrameFigures {
  // The product's file.
  std::string file;
  // The frame's number in the run, and the product's index in the
  // RenderSettings' order.
  base::quantity::FrameIndex frame;
  base::quantity::ProductIndex product;
  // The passes folded, in each zone. They are every pass of the product,
  // unless the run stopped the frame at an earlier one.
  contract::film::ZonePasses folded;
  // The fewest passes that a pixel holds in `folded`.
  base::quantity::PassCount passes_folded;
  contract::film::PartialFilmCount films;  // The partial films folded.
};

// What the coordinator node keeps of a render node that took part in the run.
// The render node's figures of each frame are in that frame's report.
struct RenderNodeRun {
  // The render node's number in the run, from 1. The log names the render
  // node by it.
  base::identity::RenderNodeId number = base::identity::kNoRenderNode;
  // Its host, as its hello named it, and its devices, as it joined with them.
  base::identity::HostName host;
  std::vector<network::protocol::NodeDevice> devices;
  // How long the render node took to open the stage.
  std::chrono::nanoseconds load_time{};
  // The render node's commit of each frame, in frame order: which devices had
  // room for the frame, and the memory that each held. One for each frame at
  // most, the first that the render node sent of it.
  std::vector<network::protocol::CommittedFrame> commits;
  // Why the render node took no part in the rest of the run, when it was
  // lost or left before the end. Empty when it stayed to the end.
  std::string gone;
};

// A render node that took no part in the run. It was refused, or could not
// open the stage.
struct TurnedAway {
  // The render node's number in the run.
  base::identity::RenderNodeId number = base::identity::kNoRenderNode;
  // The render node's host, as its hello named it. Empty when the hello
  // named none.
  base::identity::HostName host;
  // Why it took no part, as both ends warned of it.
  std::string reason;
};

// What a run did.
struct RunFigures {
  // Every product frame, frame after frame, and each frame's products in
  // their order.
  std::vector<ProductFrameFigures> products;
  // The render nodes that joined, in the order they joined.
  std::vector<RenderNodeRun> render_nodes;
  // The report of every frame that the run wrote, in frame order.
  std::vector<FrameReport> frames;
  // How many frames are left unfinished when the run stops at a pass
  // (RunRequest::to_pass). Each has its checkpoint, and its images so far.
  base::quantity::FrameCount unfinished;
  // The render nodes refused or unable to open the stage, in the order the
  // coordinator node turned them away.
  std::vector<TurnedAway> turned_away;
  // The bytes reserved for the product film of each product, by product
  // index. Each is twice the film of the product's largest frame.
  std::vector<base::quantity::Bytes> film_bytes;
  // How the run stopped before its last frame. kNone means that it went through
  // every frame, and completed unless some are `unfinished`. kSuspend means
  // that it was suspended with its checkpoint written, and kCancel that it was
  // cancelled.
  checkpoint::RunStop stopped = checkpoint::RunStop::kNone;
  // The checkpoints written.
  contract::metric::CheckpointStatistics checkpoints;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
