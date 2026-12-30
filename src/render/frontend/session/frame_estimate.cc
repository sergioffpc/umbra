// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a session estimates a frame on its devices, committing nothing
// (include/umbra/render/frontend/session/session.h, Session::EstimateFrame).
//
// 1. A frame after the first forgets Hydra: the render task, the render index,
//    the render delegate and the scene indices go, and the ledger starts
//    empty, with the warnings it logged. The stage stays open.
// 2. The frame syncs as StartFrame syncs it. A session without passes has
//    its render task take what the commit gave into the frame, and prepare
//    no product. The committer records the diced meshes and the instanced
//    ones (MeshesOf), and builds the change set, with no commit phase.
// 3. Each device estimates the change set with the frame's products, one
//    after another, as the phase "Estimating memory".
// 4. The stage's paths come from the chain of scene indices: each instanced
//    prototype's outermost instancer, and that instancer's instance
//    locations, the paths of the prims that USD marks instanceable.
// 5. The frame is finished and ended at once, which frees the host copies.

#include "umbra/render/frontend/session/frame_estimate.h"

#include <pxr/base/vt/array.h>
#include <pxr/imaging/hd/dataSourceTypeDefs.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "frames_in_progress.h"
#include "session_state.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/contract/prim/prototype.h"
#include "umbra/contract/product/buffer_layout.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_vars.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/device/pipeline/memory_tree.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/mesh_prim.h"
#include "umbra/render/frontend/delegate/render_pass.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra::render::frontend::session {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The products of a frame as a device would render them.
struct EstimatedProducts {
  // The vars of each product. A var's pixels are empty, since no device
  // renders into them.
  std::vector<std::vector<contract::product::FilmVar>> vars;
  // Each product's frame parameters, which view `vars`.
  std::vector<contract::product::FrameParameters> frames;
};

// The vars of `product` that a device renders, with no pixels.
std::vector<contract::product::FilmVar> RenderedVarsOf(
    const delegate::RenderProduct& product) {
  std::vector<contract::product::FilmVar> rendered;
  for (const contract::product::BufferSlot& slot :
       contract::product::LayoutOf(product).slots) {
    if (const std::optional<contract::product::VarSource> source =
            delegate::RenderedSourceOf(delegate::AovName(slot.source))) {
      rendered.push_back({
          .source = *source,
          .pixels = {},
          .channels = slot.channels,
          .fold = slot.fold,
      });
    }
  }
  return rendered;
}

// The products of `frame` (EstimatedProducts).
EstimatedProducts ProductsOf(const FrameInProgress& frame) {
  const std::vector<delegate::RenderProduct>& products =
      frame.settings().products;
  EstimatedProducts estimated;
  for (const delegate::RenderProduct& product : products) {
    estimated.vars.push_back(RenderedVarsOf(product));
  }
  const contract::product::FrameParameters& parameters = frame.parameters();
  for (const auto& [product, rendered] :
       std::views::zip(products, estimated.vars)) {
    estimated.frames.push_back({
        .number = parameters.number,
        .shutter = parameters.shutter,
        .camera = product.camera,
        .image = contract::product::ImageOf(product),
        .image_tile_order = parameters.image_tile_order,
        .motion_blur = product.motion_blur,
        .depth_of_field = product.depth_of_field,
        .samples_per_pixel = product.samples_per_pixel,
        .vars = rendered,
        .copies = nullptr,
        .partial_films = nullptr,
    });
  }
  return estimated;
}

// The instancer that places `instancer`, and so on outwards, to the last.
// The chain of instancers ends within kMostInstancers steps.
pxr::SdfPath OutermostInstancer(const pxr::HdSceneIndexBase& chain,
                                pxr::SdfPath instancer) {
  constexpr int kMostInstancers = 64;
  for (int step = 0; step < kMostInstancers; ++step) {
    const pxr::HdSceneIndexPrim prim = chain.GetPrim(instancer);
    const pxr::HdPathArrayDataSourceHandle outer =
        pxr::HdInstancedBySchema::GetFromParent(prim.dataSource).GetPaths();
    if (outer == nullptr) {
      break;
    }
    const pxr::VtArray<pxr::SdfPath> paths = outer->GetTypedValue(0.0F);
    if (paths.empty()) {
      break;
    }
    instancer = paths.front();
  }
  return instancer;
}

// The places of the instances of `instancer`: its instance locations, the
// paths of the instanced prims, or its own path when it names none.
device::pipeline::Places PlacesOf(const pxr::HdSceneIndexBase& chain,
                                  const pxr::SdfPath& instancer) {
  device::pipeline::Places places;
  const pxr::HdSceneIndexPrim prim = chain.GetPrim(instancer);
  const pxr::HdPathArrayDataSourceHandle locations =
      pxr::HdInstancerTopologySchema::GetFromParent(prim.dataSource)
          .GetInstanceLocations();
  if (locations != nullptr) {
    for (const pxr::SdfPath& location : locations->GetTypedValue(0.0F)) {
      places.Add(location.GetString());
    }
  }
  if (places.ancestor().empty()) {
    places.Add(instancer.GetString());
  }
  return places;
}

// The stage's paths for the memory tree of `changes`: its default prim, and
// the places of the prototypes that `meshes` says an instancer places.
device::pipeline::StagePaths StagePathsOf(
    const Session::State& state, const contract::prim::ChangeSet& changes,
    const EstimatedMeshes& meshes) {
  device::pipeline::StagePaths stage;
  if (const pxr::UsdPrim prim = state.stage->GetDefaultPrim(); prim) {
    stage.default_prim = prim.GetPath().GetString();
  }
  std::map<std::string_view, contract::prim::PrototypeId> ids;
  for (const contract::prim::Prototype& prototype : changes.prototypes.added) {
    ids.emplace(prototype.path, prototype.id);
  }
  for (const auto& [mesh, instancer] : meshes.instanced) {
    const auto found = ids.find(mesh);
    if (found == ids.end() || state.chain == nullptr) {
      continue;
    }
    stage.places.push_back({
        .prim = found->second,
        .places =
            PlacesOf(*state.chain, OutermostInstancer(*state.chain, instancer)),
    });
  }
  return stage;
}

// Forgets Hydra, so that the next frame builds it anew and syncs every prim.
// The stage stays open, and the ledger keeps the warnings logged.
void ForgetHydra(Session::State& state) {
  state.task.reset();
  state.tasks.clear();
  state.index.reset();
  state.delegate.reset();
  state.chain.Reset();
  state.globals.Reset();
  state.stage_index.Reset();
  std::set<std::string> warnings = std::move(state.ledger.warnings);
  state.ledger = commit::Ledger();
  state.ledger.warnings = std::move(warnings);
}

// Has each of the session's devices estimate `frame`.
std::vector<std::expected<device::pipeline::MemoryEstimate, Error>> EstimatesOf(
    const Session::State& state, const FrameInProgress& frame) {
  std::vector<std::expected<device::pipeline::MemoryEstimate, Error>> estimates;
  const contract::prim::ChangeSet* const UMBRA_NULLABLE changes =
      frame.changes();
  const EstimatedProducts products = ProductsOf(frame);
  base::diagnostic::ProgressPhase phase(
      "Estimating memory", "devices",
      static_cast<std::uint64_t>(state.devices.size()));
  for (device::pipeline::Device* const device : state.devices) {
    if (changes == nullptr) {
      estimates.emplace_back(std::unexpected(
          Error(ErrorCode::kInternal, "the frame has no change set")));
    } else {
      estimates.push_back(device->EstimateMemory(*changes, products.frames));
    }
    phase.Add(1);
  }
  static_cast<void>(phase.Finish({}));
  return estimates;
}

}  // namespace

EstimatedMeshes MeshesOf(const delegate::SyncedPrims& prims) {
  EstimatedMeshes meshes{
      .diced = {},
      .rate = prims.dicing.rate,
      .instanced = {},
  };
  for (const auto& [path, mesh] : prims.meshes) {
    if (mesh->IsRefined()) {
      meshes.diced.push_back(path.GetString());
    }
    if (const pxr::SdfPath& instancer = mesh->GetInstancerId();
        !instancer.IsEmpty()) {
      meshes.instanced.emplace_back(path.GetString(), instancer);
    }
  }
  return meshes;
}

std::expected<FrameEstimate, Error> EstimateFrameOf(
    Session::State& state, base::quantity::FrameIndex number,
    std::optional<base::quantity::TimeCode> time_code) {
  if (state.passes != nullptr) {
    return std::unexpected(Error(ErrorCode::kFailedPrecondition,
                                 "a session that renders estimates no frame"));
  }
  if (state.in_progress.Newest() != nullptr) {
    return std::unexpected(Error(
        ErrorCode::kInternal, "a frame is estimated while one is in progress"));
  }
  if (state.index != nullptr) {
    ForgetHydra(state);
  }
  state.estimated.reset();
  if (auto started = StartFrameOf(state, number, time_code);
      !started.has_value()) {
    static_cast<void>(state.in_progress.FinishNext());
    state.in_progress.End();
    return std::unexpected(started.error());
  }
  FrameInProgress* const UMBRA_NULLABLE frame = state.in_progress.Newest();
  if (frame == nullptr || frame->changes() == nullptr ||
      !state.estimated.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "the estimated frame has no change set"));
  }
  FrameEstimate estimate{
      .devices = EstimatesOf(state, *frame),
      .stage = StagePathsOf(state, *frame->changes(), *state.estimated),
      .diced = std::move(state.estimated->diced),
      .dicing_rate = state.estimated->rate,
  };
  static_cast<void>(state.in_progress.FinishNext());
  state.in_progress.End();
  state.estimated.reset();
  return estimate;
}

}  // namespace umbra::render::frontend::session
