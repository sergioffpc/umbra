// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The state of a session, which holds OpenUSD's types, and what the session's
// sources share of it. src/render/frontend/session/session.cc opens the stage
// and renders the frames from this state. frame_estimate.cc estimates the
// frames of a session that renders none (Session::EstimateFrame).

#pragma once

#include <pxr/imaging/hd/engine.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/task.h>
#include <pxr/imaging/hdsi/sceneGlobalsSceneIndex.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>

#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "frames_in_progress.h"
#include "render_task.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/frontend/commit/commit.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/session/session.h"
#include "umbra/render/frontend/subdivision/dicing.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

namespace pxr = PXR_NS;

// What the sync of an estimated frame finds of its meshes, as its commit
// starts (Session::EstimateFrame).
struct EstimatedMeshes {
  // The meshes that the sync diced, by their paths.
  std::vector<std::string> diced;
  // The dicing rate of the frame.
  subdivision::Pixels<double> rate{1.0};
  // The meshes that an instancer places: each mesh's path, and that of its
  // instancer.
  std::vector<std::pair<std::string, pxr::SdfPath>> instanced;
};

struct Session::State {
  // The state of a session that renders on `rendering_on`, with its stage
  // not open yet. The devices outlive the state.
  explicit State(std::span<device::pipeline::Device* const> rendering_on)
      : devices(rendering_on), in_progress(rendering_on, [this] {
          if (delegate != nullptr) {
            delegate->FreeHostCopies();
          }
        }) {}

  // The stage, open for the whole session.
  pxr::UsdStageRefPtr stage;
  // The last of the scene indices from the stage to the render index, which
  // feeds the render index. stage_index and globals are two before it, which
  // take the time and the frame.
  pxr::HdSceneIndexBaseRefPtr chain;
  pxr::UsdImagingStageSceneIndexRefPtr stage_index;
  pxr::HdsiSceneGlobalsSceneIndexRefPtr globals;
  // What every commit reads besides the prims: the settings' path, the
  // scene file and the frame.
  commit::CommitInputs inputs;
  // The devices every frame commits to and renders on. They outlive the
  // session.
  std::span<device::pipeline::Device* const> devices;
  // Where the products' passes come from and their films go: see
  // LoadOptions::passes. OpenSession sets it.
  contract::pass::ProductPasses* UMBRA_NULLABLE passes = nullptr;
  // What the prims count their syncs into: the phase of the frame that
  // syncs.
  delegate::SyncCounter counter;
  // The ledger: what the devices hold after the last commit. The next
  // commit builds its change set against it.
  commit::Ledger ledger;
  // The frames synced.
  base::quantity::FrameCount frames;
  // Ends the sync's phase of the frame that syncs, as its commit starts,
  // with the prims it synced. Empty outside a frame's sync.
  std::function<void(const delegate::SyncedPrims&)> end_sync;
  // See Session::load_statistics.
  contract::metric::LoadStatistics load;
  // umbra's render delegate. Null until the first frame.
  std::unique_ptr<delegate::RenderDelegate> delegate;
  // Destroyed before the delegate, whose prims it destroys.
  std::unique_ptr<pxr::HdRenderIndex> index;
  // The frames in progress, which free the render delegate's host copies.
  // They are destroyed after the render task, whose devices' threads report
  // into them. They are destroyed before the render index and the render
  // delegate, whose render passes and host copies they hold.
  FramesInProgress in_progress;
  // The figures of the frame finished last, kept once its frame in progress
  // is destroyed. The render node reports them. See Session::statistics.
  contract::metric::FrameStatistics ended_statistics;
  // The settings synced() gives with no frame in progress. They are empty.
  delegate::RenderSettings no_settings;
  // What runs a frame's sync, commit and tasks.
  pxr::HdEngine engine;
  // The task, the only one Execute runs.
  std::shared_ptr<RenderTask> task;
  // The task, as the list HdEngine::Execute takes.
  pxr::HdTaskSharedPtrVector tasks;
  // What the sync of a frame that EstimateFrame estimates found of its
  // meshes, as its commit starts. Empty outside such a sync.
  std::optional<EstimatedMeshes> estimated;
};

// See Session::StartFrame. src/render/frontend/session/session.cc defines it.
[[nodiscard]] std::expected<void, base::core::Error> StartFrameOf(
    Session::State& state, base::quantity::FrameIndex number,
    std::optional<base::quantity::TimeCode> time_code);

// What `prims` holds of the meshes, for a frame that the session estimates.
// src/render/frontend/session/frame_estimate.cc defines it, and the rest
// below.
[[nodiscard]] EstimatedMeshes MeshesOf(const delegate::SyncedPrims& prims);

// See Session::EstimateFrame.
[[nodiscard]] std::expected<FrameEstimate, base::core::Error> EstimateFrameOf(
    Session::State& state, base::quantity::FrameIndex number,
    std::optional<base::quantity::TimeCode> time_code);

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
