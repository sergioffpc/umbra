// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a session opens a stage and renders its frames through Hydra, OpenUSD's
// framework for renderers (include/umbra/render/frontend/delegate/hydra.h).
// include/umbra/render/frontend/session/session.h says what a session is.
//
// 1. OpenSession opens the stage through the OpenUSD bridge, as the phase
//    "Loading stage". It reads the IO the load waited on and caused
//    (include/umbra/base/machine/io_wait.h). It sums the layers' bytes on disk
//    and finds the RenderSettings prim. Hydra is not built yet.
// 2. The first StartFrame builds Hydra:
//    a. It builds the chain of scene indices from the stage to the render
//       index. A scene index is a filter: it takes the prims of the one before,
//       and gives them on, changed or not (see ChainSceneIndices).
//    b. It creates the render delegate, umbra's side of Hydra. The delegate's
//       committer commits against the session's ledger, the record of what the
//       devices hold.
//    c. It creates the render index, Hydra's table of the prims, on the render
//       delegate. The chain feeds it. It also creates the render task.
//    Every later StartFrame applies the edits made to the stage since the last
//    frame, which OpenUSD queued. Then it moves the chain to the frame's time.
//    Hydra marks what varies over time as dirty, to be synced again.
// 3. StartFrame then syncs the frame:
//    a. It begins the frame in progress, the object that owns everything of
//       the frame until it ends
//       (src/render/frontend/session/frames_in_progress.h).
//    b. It runs HdEngine::Execute once. The prims sync, and the render delegate
//       builds the change set. The render task gives the frame what the build
//       gave, and holds the frame for the devices
//       (src/render/frontend/session/render_task.h). Meanwhile the frame before
//       may still render.
//    c. The sync's progress phase counts the prims' syncs. The committer ends
//       it as the build of the change set starts. The session then reads the
//       prims' work and dicings from the counter, and counts the triangles and
//       bytes of the host copies.
//    d. The committer then starts the commit's phase. The last device to commit
//       ends that phase, on its own thread. While another frame is in progress,
//       the phase shows no running line, only its "done." line. The other
//       frame's products show their own lines meanwhile.
//    e. The task's result carries the error of the build, if any, which fails
//       StartFrame.
// 4. CommitFrame hands the frame to the devices, and waits until each has
//    committed it.
// 5. FinishFrame finishes the oldest frame started, as the devices return
//    from its products. It keeps the frame's statistics, as those of the frame
//    finished last, and destroys the frame. The render node reports the
//    statistics.
//
// Exceptions. OpenUSD may throw. SyncPhase catches what the sync throws, and
// turns it into an error, because it has to clean up after the sync. Every
// public function catches at its edge what else throws
// (include/umbra/render/frontend/delegate/edge.h).

#include "umbra/render/frontend/session/session.h"

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/dependencyForwardingSceneIndex.h>
#include <pxr/imaging/hd/engine.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/repr.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/rprimCollection.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/task.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdsi/implicitSurfaceSceneIndex.h>
#include <pxr/imaging/hdsi/lightLinkingSceneIndex.h>
#include <pxr/imaging/hdsi/renderSettingsFilteringSceneIndex.h>
#include <pxr/imaging/hdsi/sceneGlobalsSceneIndex.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "frames_in_progress.h"
#include "render_task.h"
#include "settings_path.h"
#include "sync_lines.h"
#include "umbra/base/bridge/usd/scene.h"
#include "umbra/base/bridge/usd/stage.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/frontend/commit/commit.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/delegate/edge.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/light.h"
#include "umbra/render/frontend/delegate/material_prim.h"
#include "umbra/render/frontend/delegate/meters.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/ies/ies_tilt.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::session {

namespace pxr = PXR_NS;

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
};

Session::Session(std::unique_ptr<State> state) : state_(std::move(state)) {}

Session::~Session() = default;

namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// `time_code` as OpenUSD takes it. No time code gives the default time.
pxr::UsdTimeCode TimeOf(std::optional<base::quantity::TimeCode> time_code) {
  return time_code.has_value() ? pxr::UsdTimeCode(time_code->Value())
                               : pxr::UsdTimeCode::Default();
}

// The name of `time` in the log and the phases: "frame 12", "frame 12.5"
// or "frame default".
std::string TimeName(pxr::UsdTimeCode time) {
  if (time.IsDefault()) {
    return "frame default";
  }
  return std::format("frame {}", base::quantity::TimeCode(time.GetValue()));
}

// The prims of the stage a render traverses: active, loaded, defined and
// not abstract.
std::size_t CountPrims(const pxr::UsdStageRefPtr& stage) {
  const pxr::UsdPrimRange prims = stage->Traverse();
  return static_cast<std::size_t>(std::distance(prims.begin(), prims.end()));
}

// Gives `load` the bytes of `layers` on disk, and how many layers have no
// file. A layer has no file when it is anonymous, in memory, or its real
// path is not a regular file, as for a layer inside a package.
void CountLayerBytes(const pxr::SdfLayerHandleVector& layers,
                     contract::metric::LoadStatistics& load) {
  for (const pxr::SdfLayerHandle& layer : layers) {
    const std::string path =
        layer->IsAnonymous() ? std::string() : layer->GetRealPath();
    std::error_code error;
    if (path.empty() || !std::filesystem::is_regular_file(path, error)) {
      load.fileless_layers += contract::metric::LayerCount(1);
      continue;
    }
    const std::uintmax_t bytes = std::filesystem::file_size(path, error);
    load.layer_bytes += base::quantity::Bytes(error ? 0U : bytes);
  }
}

// Opens the stage of the file at `path`, as the render's first phase,
// "Loading stage". It keeps the phase's figures in `load`.
std::expected<pxr::UsdStageRefPtr, Error> LoadStage(
    std::string_view path, contract::metric::LoadStatistics& load) {
  // The IO is read over the phase's span. The meter starts before the phase,
  // and is read as the phase finishes.
  const base::machine::IoMeter meter;
  // The number of layers is known only once the stage is open. OpenUSD
  // composes the stage in one call.
  base::diagnostic::ProgressPhase phase("Loading stage", "layers");
  auto stage = base::bridge::usd::OpenStage(std::string(path));
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  const pxr::SdfLayerHandleVector layers = (*stage)->GetUsedLayers();
  phase.SetTotal(layers.size());
  phase.Add(layers.size());
  const std::size_t prims = CountPrims(*stage);
  load = {
      .time = phase.Finish({{.value = prims, .noun = "prims"}}),
      .layers = contract::metric::LayerCount(layers.size()),
      .prims = contract::metric::PrimCount(prims),
      .layer_bytes = {},
      .fileless_layers = contract::metric::LayerCount(),
      .io = meter.Read(),
  };
  CountLayerBytes(layers, load);
  UMBRA_LOG_DEBUG(kUsd, "{}", session::LayersLine(load));
  UMBRA_LOG_DEBUG(kUsd, "{}", session::LoadIoLine(load));
  for (const pxr::SdfLayerHandle& layer : layers) {
    UMBRA_LOG_TRACE(kUsd, "layer {}", layer->GetIdentifier());
  }
  return stage;
}

// The implicit surfaces (capsules, cones, cubes, cylinders, planes and
// spheres), turned into meshes.
pxr::HdSceneIndexBaseRefPtr ImplicitSurfacesToMeshes(
    const pxr::HdSceneIndexBaseRefPtr& input) {
  const pxr::HdDataSourceBaseHandle to_mesh =
      pxr::HdRetainedTypedSampledDataSource<pxr::TfToken>::New(
          pxr::HdsiImplicitSurfaceSceneIndexTokens->toMesh);
  const pxr::HdContainerDataSourceHandle args =
      pxr::HdRetainedContainerDataSource::New(
          pxr::HdPrimTypeTokens->capsule, to_mesh, pxr::HdPrimTypeTokens->cone,
          to_mesh, pxr::HdPrimTypeTokens->cube, to_mesh,
          pxr::HdPrimTypeTokens->cylinder, to_mesh,
          pxr::HdPrimTypeTokens->plane, to_mesh, pxr::HdPrimTypeTokens->sphere,
          to_mesh);
  return pxr::HdsiImplicitSurfaceSceneIndex::New(input, args);
}

// Builds the scene indices from the stage to the render index, each reading
// the one before (src/render/frontend/delegate/scene_index.h). They are
// OpenUSD's, from its libraries usdImaging and hdsi. In order:
// 1. usdImaging's own, which read the stage at `time`;
// 2. the scene globals, which say which render settings are active, and the
//    frame;
// 3. the render settings filter, which works out whether each settings prim is
//    the active one;
// 4. the dependency forwarding. Some prims are made from others, as the render
//    settings hold what their products and vars say. When one of those changes,
//    by an edit or with the time, this index marks the settings dirty too, so
//    they sync again;
// 5. the light linking filter, which works out the prims that a light is
//    linked to;
// 6. the implicit surfaces filter, which turns a sphere given by its radius
//    into a mesh, and the other shapes likewise.
// The stage is given last, once the chain is whole. The light linking filter
// learns the lights' collections only as their prims are added.
void ChainSceneIndices(Session::State& state, pxr::UsdTimeCode time) {
  const pxr::UsdImagingSceneIndices indices = pxr::UsdImagingCreateSceneIndices(
      pxr::UsdImagingCreateSceneIndicesInfo());
  state.stage_index = indices.stageSceneIndex;
  state.stage_index->SetTime(time);
  state.globals = pxr::HdsiSceneGlobalsSceneIndex::New(indices.finalSceneIndex);
  state.globals->SetActiveRenderSettingsPrimPath(state.inputs.settings);
  if (!time.IsDefault()) {
    state.globals->SetCurrentFrame(time.GetValue());
  }
  const pxr::HdSceneIndexBaseRefPtr filtered =
      pxr::HdsiRenderSettingsFilteringSceneIndex::New(state.globals, nullptr);
  const pxr::HdSceneIndexBaseRefPtr forwarded =
      pxr::HdDependencyForwardingSceneIndex::New(filtered);
  state.chain = ImplicitSurfacesToMeshes(
      pxr::HdsiLightLinkingSceneIndex::New(forwarded, nullptr));
  state.stage_index->SetStage(state.stage);
}

// The name of `time` in a phase of the frame at that time. It is "scene" for
// the first frame, as in "Syncing scene", and "frame 12" for a later one.
std::string FrameName(base::quantity::FrameCount synced,
                      pxr::UsdTimeCode time) {
  return synced == base::quantity::FrameCount() ? std::string("scene")
                                                : TimeName(time);
}

}  // namespace

namespace {

// Ends the sync's phase, then builds the change set of `prims` for the devices.
// The build starts the frame's phase "Committing scene" or "Committing frame
// <frame>".
// - The phase ends once every device has committed the change set. The frame in
//   progress counts them, and keeps the phase's time and each device's figures.
// - Its line counts the devices, and ends with the bytes they hold, summed.
//   Then each device's figures go to the debug log, one line each.
// - While another frame is in progress, the line shows only once the phase
//   is done.
std::expected<delegate::Committed, Error> CommitPhase(
    Session::State& state, delegate::SyncedPrims& prims) {
  if (state.end_sync) {
    state.end_sync(prims);
  }
  const auto devices = static_cast<std::uint64_t>(state.devices.size());
  // On an error, the phase ends failed before the error is reported.
  auto phase = std::make_unique<base::diagnostic::ProgressPhase>(
      std::format("Committing {}",
                  FrameName(state.frames, TimeOf(state.inputs.time_code))),
      "devices", devices, base::diagnostic::ProgressRate::kHidden,
      state.in_progress.Unfinished() > 1
          ? base::diagnostic::ProgressLine::kLater
          : base::diagnostic::ProgressLine::kWritten);
  auto committed = commit::Commit(state.inputs, prims, state.ledger);
  if (!committed.has_value()) {
    return committed;
  }
  if (FrameInProgress* const UMBRA_NULLABLE frame = state.in_progress.Newest();
      frame != nullptr) {
    frame->StartCommit(std::move(phase));
  }
  return committed;
}

// Builds the render index on umbra's render delegate, populated from the
// chain at `time`. The prims count their syncs into `phase`.
std::expected<void, Error> BuildRenderIndex(
    Session::State& state, pxr::UsdTimeCode time,
    base::diagnostic::ProgressPhase& phase) {
  ChainSceneIndices(state, time);
  state.delegate = std::make_unique<delegate::RenderDelegate>(
      state.counter, *state.stage,
      delegate::StageConventions{
          .meters_per_unit = delegate::MetersPerUnit(
              pxr::UsdGeomGetStageMetersPerUnit(state.stage)),
          .up_axis =
              pxr::UsdGeomGetStageUpAxis(state.stage) == pxr::UsdGeomTokens->z
                  ? ies::UpAxis::kZ
                  : ies::UpAxis::kY,
      },
      [&state](delegate::SyncedPrims& prims) {
        return CommitPhase(state, prims);
      },
      state.devices);
  state.index.reset(pxr::HdRenderIndex::New(state.delegate.get(), {}));
  if (state.index == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "Hydra: no render index"));
  }
  state.index->InsertSceneIndex(state.chain, pxr::SdfPath::AbsoluteRootPath(),
                                /*needsPrefixing=*/false);
  phase.SetTotal(state.delegate->PrimCount());
  if (state.passes == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "the session has no passes to render"));
  }
  state.task = std::make_shared<RenderTask>(
      *state.delegate, state.inputs.settings, *state.passes);
  state.tasks = {state.task};
  return {};
}

// Moves the chain to `time`, with the edits made to the stage since the last
// frame. usdImaging queues each edit of the stage as it is made. Only when
// asked, here, does it tell the chain which prims are added, removed or
// changed. So the frame syncs the stage as it now is. Then SetTime marks as
// dirty what varies over time.
void SetTime(const Session::State& state, pxr::UsdTimeCode time) {
  state.stage_index->ApplyPendingUpdates();
  state.stage_index->SetTime(time);
  if (!time.IsDefault()) {
    state.globals->SetCurrentFrame(time.GetValue());
  }
}

// Runs HdEngine::Execute once. The prims that changed sync, and the render
// delegate builds their change set. The task gives the frame the change set and
// the products, and holds it for the devices. Returns what the debug line says
// was committed.
std::expected<std::string, Error> Execute(Session::State& state) {
  // Hydra syncs the meshes, its rprims, only when a queued collection asks for
  // them, and then empties the queue. So one collection of every rprim is
  // queued again for each frame. A collection also names a repr, a way to draw
  // the rprims, such as solid or as wires. umbra makes no use of it.
  state.index->EnqueueCollectionToSync(pxr::HdRprimCollection(
      pxr::HdTokens->geometry, pxr::HdReprSelector(pxr::HdReprTokens->hull)));
  state.engine.Execute(state.index.get(), &state.tasks);
  // The task takes what the commit gave into the frame, and its error.
  std::optional<std::expected<std::string, Error>> handed =
      state.task->TakeResult();
  if (!handed.has_value()) {
    // Nothing is left for the next frame's task to take.
    static_cast<void>(state.delegate->TakeCommitted());
    return std::unexpected(
        Error(ErrorCode::kInternal, "Hydra did not render the products"));
  }
  return *std::move(handed);
}

// Syncs the stage at `time_code` through Hydra, in `phase`. Builds the change
// set of what changed. The frame begun last then holds it and the products for
// the devices.
std::expected<std::string, Error> Sync(
    Session::State& state, std::optional<base::quantity::TimeCode> time_code,
    base::diagnostic::ProgressPhase& phase) {
  const pxr::UsdTimeCode time = TimeOf(time_code);
  state.inputs.time_code = time_code;
  if (state.index == nullptr) {
    if (auto built = BuildRenderIndex(state, time, phase); !built.has_value()) {
      return std::unexpected(built.error());
    }
  } else {
    SetTime(state, time);
  }
  FrameInProgress* const UMBRA_NULLABLE newest = state.in_progress.Newest();
  if (newest == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "no frame is in progress to sync"));
  }
  state.task->SetFrame(*newest);
  return Execute(state);
}

// Gives `sync` the triangles of the meshes' host copies and the bytes of
// every host copy of `prims`, by kind, as the commit starts.
void CountHostCopies(const delegate::SyncedPrims& prims,
                     contract::metric::SyncStatistics& sync) {
  contract::metric::HostCopyStatistics bytes{};
  std::uint64_t triangles = 0;
  for (delegate::MeshPrim* const mesh : prims.meshes | std::views::values) {
    triangles += mesh->mesh().triangles.size();
    scene::AddBytes(mesh->mesh(), bytes);
    scene::AddBytes(mesh->instances(), bytes);
  }
  for (const delegate::LightPrim* const light :
       prims.lights | std::views::values) {
    scene::AddBytes(light->light(), bytes);
  }
  for (const delegate::CameraPrim* const camera :
       prims.cameras | std::views::values) {
    scene::AddBytes(camera->camera(), bytes);
  }
  for (const delegate::MaterialPrim* const material :
       prims.materials | std::views::values) {
    if (const scene::MaterialNetwork* const network = material->network();
        network != nullptr) {
      scene::AddBytes(*network, bytes);
    }
  }
  sync.triangles = contract::metric::TriangleCount(triangles);
  sync.host_copies = bytes;
  sync.host_copy_bytes = bytes.points + bytes.indices + bytes.primvars +
                         bytes.instances + bytes.materials + bytes.lights +
                         bytes.cameras;
}

// Logs the debug lines of `sync` (src/render/frontend/session/sync_lines.h):
// its prims by type, their work, its dicing when any mesh was diced, and its
// host copies.
void LogSync(const contract::metric::SyncStatistics& sync) {
  UMBRA_LOG_DEBUG(kUsd, "{}", session::SyncCountsLine(sync));
  UMBRA_LOG_DEBUG(kUsd, "{}", session::SyncWorkLine(sync));
  if (sync.dicing.meshes > contract::metric::DicedMeshCount()) {
    UMBRA_LOG_DEBUG(kUsd, "{}", session::DicingLine(sync.dicing));
  }
  UMBRA_LOG_DEBUG(kUsd, "{}", session::HostCopiesLine(sync));
}

// Ends the sync's `phase`, whose counting has ended, as the commit of
// `prims` starts. Keeps the phase's figures in the frame's `sync`, with the
// triangles and bytes on its line, and logs them.
void EndSync(const Session::State& state,
             contract::metric::SyncStatistics& sync,
             const delegate::SyncedPrims& prims,
             base::diagnostic::ProgressPhase& phase) {
  state.counter.Read(sync);
  CountHostCopies(prims, sync);
  sync.time = phase.Finish({
      {.value = sync.triangles.Value(), .noun = "triangles"},
      {.value = sync.host_copy_bytes, .noun = ""},
  });
  sync.prims = contract::metric::PrimCount(phase.Work());
  LogSync(sync);
}

// Ends the counting of syncs into a phase when it goes out of scope.
class CountingInto {
 public:
  // Starts counting `counter`'s syncs into `phase`.
  CountingInto(delegate::SyncCounter& counter UMBRA_LIFETIMEBOUND,
               base::diagnostic::ProgressPhase& phase)
      : counter_(&counter) {
    counter_->Begin(phase);
  }
  CountingInto(const CountingInto&) = delete;
  CountingInto& operator=(const CountingInto&) = delete;
  CountingInto(CountingInto&&) = delete;
  CountingInto& operator=(CountingInto&&) = delete;
  ~CountingInto() { counter_->End(); }

 private:
  // The counter it ends. The counter outlives it.
  delegate::SyncCounter* counter_;
};

}  // namespace

const contract::metric::FrameStatistics& Session::statistics() const {
  return state_->ended_statistics;
}

const contract::metric::LoadStatistics& Session::load_statistics() const {
  return state_->load;
}

const delegate::RenderSettings& Session::synced() const {
  const FrameInProgress* const UMBRA_NULLABLE newest =
      state_->in_progress.Newest();
  return newest != nullptr ? newest->settings() : state_->no_settings;
}

contract::metric::HostCopyStatistics Session::synced_host_copies() const {
  const FrameInProgress* const UMBRA_NULLABLE newest =
      state_->in_progress.Newest();
  return newest != nullptr ? newest->statistics().sync.host_copies
                           : contract::metric::HostCopyStatistics();
}

namespace {

// Syncs the stage at `time_code`, the time of the frame `state` began last.
// The sync is the phase "Syncing scene" or "Syncing frame <frame>". Builds
// the change set. The frame then holds it and the products for the devices.
// Returns what the debug line says was committed.
std::expected<std::string, Error> SyncPhase(
    Session::State& state, std::optional<base::quantity::TimeCode> time_code) {
  const pxr::UsdTimeCode time = TimeOf(time_code);
  std::expected<std::string, Error> committed;
  // The phase ends as the commit starts. On an error, it ends failed before
  // the error is reported.
  base::diagnostic::ProgressPhase phase(
      std::format("Syncing {}", FrameName(state.frames, time)), "prims");
  std::optional<CountingInto> counting(std::in_place, state.counter, phase);
  state.end_sync = [&](const delegate::SyncedPrims& prims) {
    counting.reset();
    FrameInProgress* const UMBRA_NULLABLE newest = state.in_progress.Newest();
    if (newest != nullptr) {
      EndSync(state, newest->statistics().sync, prims, phase);
    }
  };
  // The sync is caught here, not only at StartFrame's edge. end_sync refers
  // to this phase. Whether the sync threw or not, end_sync is forgotten
  // before the phase is destroyed.
  committed =
      delegate::AtEdge("Hydra", [&] { return Sync(state, time_code, phase); });
  state.end_sync = {};
  return committed;
}

// See Session::StartFrame.
std::expected<void, Error> StartFrameOf(
    Session::State& state, base::quantity::FrameIndex number,
    std::optional<base::quantity::TimeCode> time_code) {
  state.inputs.number = number;
  if (const auto begun = state.in_progress.Begin(time_code);
      !begun.has_value()) {
    return std::unexpected(begun.error());
  }
  const std::expected<std::string, Error> committed =
      SyncPhase(state, time_code);
  if (!committed.has_value()) {
    return std::unexpected(committed.error());
  }
  UMBRA_LOG_DEBUG(kUsd, "{} committed: {}",
                  FrameName(state.frames, TimeOf(time_code)), *committed);
  state.frames += base::quantity::FrameCount(1);
  return {};
}

// See Session::FinishFrame.
std::expected<void, Error> FinishFrameOf(Session::State& state) {
  FrameInProgress* const UMBRA_NULLABLE finished =
      state.in_progress.FinishNext();
  if (finished == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "no frame is left to finish"));
  }
  auto ended = state.task->Finish(*finished);
  contract::metric::FrameStatistics& statistics = finished->statistics();
  statistics.commit = finished->TakeCommitStatistics();
  state.ended_statistics = statistics;
  state.in_progress.End();
  return ended;
}

// See Session::CommitFrame.
std::expected<contract::metric::CommitStatistics, Error> CommitFrameOf(
    Session::State& state) {
  FrameInProgress* const UMBRA_NULLABLE newest = state.in_progress.Newest();
  if (newest == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "no frame was started to commit"));
  }
  newest->Hand();
  state.in_progress.AwaitNewestCommitted();
  return newest->ReadCommitStatistics();
}

// See Session::Layers.
std::vector<LayerSource> LayersOf(const pxr::UsdStage& stage) {
  std::vector<LayerSource> sources;
  for (base::bridge::usd::UsedLayer& layer :
       base::bridge::usd::UsedLayersOf(stage)) {
    sources.push_back({
        .identifier = std::move(layer.identifier),
        .file = std::move(layer.file),
        .text = std::move(layer.text),
    });
  }
  return sources;
}

// See OpenSession.
std::expected<std::unique_ptr<Session>, Error> OpenSessionOf(
    std::string_view path, const LoadOptions& options,
    std::span<device::pipeline::Device* const> devices) {
  contract::metric::LoadStatistics load;
  auto stage = LoadStage(path, load);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  const auto settings = SettingsPath(**stage, options.settings);
  if (!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  auto state = std::make_unique<Session::State>(devices);
  state->stage = std::move(*stage);
  state->passes = options.passes;
  state->load = load;
  state->inputs = {
      .settings = *settings,
      .scene_path = std::string(path),
      .time_code = std::nullopt,
      .number = {},
      .image_tile_order = options.image_tile_order,
      .crop = options.crop,
  };
  return std::make_unique<Session>(std::move(state));
}

}  // namespace

// Each public function below runs its body at the render delegate's edge.
// The edge turns an exception into an error
// (include/umbra/render/frontend/delegate/edge.h).

std::expected<void, Error> Session::StartFrame(
    base::quantity::FrameIndex number,
    std::optional<base::quantity::TimeCode> time_code) {
  return delegate::AtEdge(
      "Hydra", [&] { return StartFrameOf(*state_, number, time_code); });
}

std::expected<void, Error> Session::FinishFrame() {
  return delegate::AtEdge("Hydra", [&] { return FinishFrameOf(*state_); });
}

std::expected<contract::metric::CommitStatistics, Error>
Session::CommitFrame() {
  return delegate::AtEdge("Hydra", [&] { return CommitFrameOf(*state_); });
}

std::expected<std::vector<LayerSource>, Error> Session::Layers() const {
  return delegate::AtEdge(
      "OpenUSD", [&] -> std::expected<std::vector<LayerSource>, Error> {
        return LayersOf(*state_->stage);
      });
}

std::expected<std::unique_ptr<Session>, Error> OpenSession(
    std::string_view path, const LoadOptions& options,
    std::span<device::pipeline::Device* const> devices) {
  return delegate::AtEdge(
      "OpenUSD", [&] { return OpenSessionOf(path, options, devices); });
}

}  // namespace umbra::render::frontend::session
