// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a session opens a stage and renders its frames through Hydra. The
// sync-then-commit model each frame follows is in src/delegate/hydra.h.
//
// 1. ReadRenderPlan opens the stage without its payloads, finds the
//    RenderSettings prim, loads its prim and its products' alone, in case
//    payloads hold them, and reads its products' names through UsdRender
//    and the stage's time codes; nothing of Hydra is involved.
//    OpenSession opens the stage again, through the OpenUSD bridge, as the
//    phase "Loading stage", reads the IO it waited on and caused
//    (include/umbra/core/io_wait.h), sums its layers' bytes on disk, finds the
//    RenderSettings prim, and chooses the denoise device; Hydra is not
//    built yet.
// 2. The first RenderFrame builds the chain of scene indices from the
//    stage to the render index: usdImaging's at the frame's time, the
//    scene globals naming the settings and the frame, hdsi's render
//    settings and light linking filters, and implicit surfaces turned into
//    meshes. It creates the render delegate, whose committer commits
//    against the session's ledger, the render index on it, fed by the
//    chain, and the render task. Every later frame only applies the edits
//    made to the stage since the last, which usdImaging queued, and moves
//    the chain to its time, which dirties what varies over time.
// 3. Each frame queues one collection of every rprim and runs
//    HdEngine::Execute once: the prims sync, the delegate commits, and the
//    task renders the products. The sync's progress phase counts the
//    prims' syncs and ends as the commit starts, in the committer, which
//    then runs the commit as a phase of its own; each keeps its time in
//    the frame's statistics (include/umbra/delegate/frame_statistics.h),
//    and the render task its products'. As the sync ends, the session reads
//    the prims' work and dicings from the counter, and counts the
//    triangles and bytes of the host copies the commit is about to take.
// 4. The commit's result, then the task's, decide the frame: either
//    failing fails it; otherwise the session keeps the settings and frame
//    parameters committed. Every exception from OpenUSD is caught here and
//    becomes an error, as no exception leaves the render delegate.
// 5. Once the caller has written the products, EndFrame reads the peak RSS
//    and logs the frame's summary, and EndRender the render's, for more
//    than one frame (src/delegate/frame_summary.h). EndFrame also reads the
//    system's figures since RenderFrame began, and the file systems of the
//    scene and of the products' files, and evaluates the hints' rules on
//    them with the frame's statistics (include/umbra/delegate/hints.h);
//    EndRender logs each finding once, after the render's summary.
// 6. The session keeps a frame's progress for a checkpoint
//    (src/delegate/frame_progress.h): the render task tells it the products
//    and the render passes their renders, each commit the textures the
//    devices hold, and EndFrame that the frame is written. A run asked to
//    stop (include/umbra/delegate/checkpoint.h) renders no frame from then
//    on, nor start any product of the frame rendering it has not started.

#include "umbra/delegate/session.h"

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/dataSource.h>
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
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/common.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdRender/product.h>
#include <pxr/usd/usdRender/settings.h>
#include <pxr/usd/usdRender/tokens.h>
#include <pxr/usd/usdRender/var.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "commit.h"
#include "commit_products.h"
#include "denoiser.h"
#include "device_lines.h"
#include "frame_progress.h"
#include "frame_summary.h"
#include "host_copy.h"
#include "hydra.h"
#include "ies_tilt.h"
#include "ledger.h"
#include "light.h"
#include "material.h"
#include "render_task.h"
#include "sync_counter.h"
#include "sync_lines.h"
#include "umbra/core/error.h"
#include "umbra/core/io_wait.h"
#include "umbra/core/log.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/core/system_figures.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/hints.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/device.h"
#include "umbra/device/worker_figures.h"
#include "umbra/ext/usd/stage.h"

namespace umbra::delegate {

namespace pxr = PXR_NS;

struct Session::State {
  // The stage, open for the whole session.
  pxr::UsdStageRefPtr stage;
  // The scene indices from the stage to the render index, and those of
  // them that take the time and the frame.
  pxr::HdSceneIndexBaseRefPtr chain;
  pxr::UsdImagingStageSceneIndexRefPtr stage_index;
  pxr::HdsiSceneGlobalsSceneIndexRefPtr globals;
  // What every commit reads besides the prims: the settings' path, the
  // scene file and the frame.
  internal::CommitInputs inputs;
  // The devices every frame commits to and renders on; they outlive it.
  std::span<device::Device* const> devices;
  // Where the products' color is denoised.
  internal::DenoiseDevice denoise_device;
  // What shows the products while they render, if anything.
  Display* UMBRA_NULLABLE display = nullptr;
  // What the prims count their syncs into: the phase of the frame syncing.
  internal::SyncCounter counter;
  // What the devices hold after the last commit, which the next commit's
  // change set is built against.
  internal::Ledger ledger;
  // The frames synced.
  std::size_t frames = 0;
  // The frames EndFrame ended, which the render's summary counts.
  std::size_t ended = 0;
  // Ends the sync's phase of the frame syncing, as its commit starts, with
  // the prims it synced; empty outside a frame's sync.
  std::function<void(const internal::SyncedPrims&)> end_sync;
  // See Session::load_statistics and Session::statistics.
  LoadStatistics load;
  FrameStatistics statistics;
  // The phases of the frames ended, summed for the render's summary.
  internal::PhaseSums sums;
  // When loading the stage started, and the frame rendering last.
  std::chrono::steady_clock::time_point render_start;
  std::chrono::steady_clock::time_point frame_start;
  // The state of the system since the frame rendering last started; none
  // before the first frame.
  std::optional<core::SystemMeter> system;
  // See Session::hints.
  std::vector<Hint> hints;
  // Each finding the frames ended fired, once, as the first frame to fire
  // it measured it; EndRender writes them.
  std::vector<Hint> run_hints;
  // umbra's render delegate; null until the first frame.
  std::unique_ptr<internal::RenderDelegate> delegate;
  // Destroyed before the delegate, whose prims it destroys.
  std::unique_ptr<pxr::HdRenderIndex> index;
  // What runs a frame's sync, commit and tasks.
  pxr::HdEngine engine;
  // The task, the only one Execute runs.
  std::shared_ptr<internal::RenderTask> task;
  // The task, as the list HdEngine::Execute takes.
  pxr::HdTaskSharedPtrVector tasks;
  // See Session::settings and Session::frame.
  RenderSettings settings;
  device::FrameParameters frame;
  // What asks the run to stop, if anything; it outlives the session.
  const RunControl* UMBRA_NULLABLE control = nullptr;
  // How far the frame rendering is, for a checkpoint.
  internal::FrameProgress progress;
  // How the last frame's render ended, once it did.
  FrameEnd frame_end = FrameEnd::kRendered;
  // The frame in progress of the checkpoint the run resumes from, until
  // that frame renders; none otherwise. See Session::Resume.
  std::optional<CheckpointFrame> resumed;
};

Session::Session(std::unique_ptr<State> state) : state_(std::move(state)) {}

Session::~Session() = default;

Display::~Display() = default;

const RenderSettings& Session::settings() const { return state_->settings; }

const device::FrameParameters& Session::frame() const { return state_->frame; }

namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The time of `frame`: the default time for none.
pxr::UsdTimeCode TimeOf(std::optional<double> frame) {
  return frame.has_value() ? pxr::UsdTimeCode(*frame)
                           : pxr::UsdTimeCode::Default();
}

// The name of `time` in the log and the phases: "frame 12", "frame 12.5"
// or "frame default".
std::string TimeName(pxr::UsdTimeCode time) {
  if (time.IsDefault()) {
    return "frame default";
  }
  return std::format("frame {}", time.GetValue());
}

// The prims of the stage a render traverses: active, loaded, defined and
// not abstract.
std::size_t CountPrims(const pxr::UsdStageRefPtr& stage) {
  const pxr::UsdPrimRange prims = stage->Traverse();
  return static_cast<std::size_t>(std::distance(prims.begin(), prims.end()));
}

// Gives `load` the bytes of `layers` on disk, and how many have no file: an
// anonymous layer, one in memory, or one whose real path is not a regular
// file, as a layer inside a package is.
void CountLayerBytes(const pxr::SdfLayerHandleVector& layers,
                     LoadStatistics& load) {
  for (const pxr::SdfLayerHandle& layer : layers) {
    const std::string path =
        layer->IsAnonymous() ? std::string() : layer->GetRealPath();
    std::error_code error;
    if (path.empty() || !std::filesystem::is_regular_file(path, error)) {
      ++load.fileless_layers;
      continue;
    }
    const std::uintmax_t bytes = std::filesystem::file_size(path, error);
    load.layer_bytes += error ? 0U : bytes;
  }
}

// Opens the stage of the file at `path`, as the render's first phase,
// "Loading stage", whose figures it keeps in `load`.
std::expected<pxr::UsdStageRefPtr, Error> LoadStage(std::string_view path,
                                                    LoadStatistics& load) {
  // The IO is read over the phase's span: the meter starts before it, and
  // is read as it finishes.
  const core::IoMeter meter;
  // The number of layers is known once the stage is open: OpenUSD composes
  // it in one call.
  core::ProgressPhase phase("Loading stage", "layers");
  auto stage = ext::usd::OpenStage(std::string(path));
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  const pxr::SdfLayerHandleVector layers = (*stage)->GetUsedLayers();
  phase.SetTotal(layers.size());
  phase.Add(layers.size());
  const std::size_t prims = CountPrims(*stage);
  load = {
      .time = phase.Finish({{.value = prims, .noun = "prims"}}),
      .layers = layers.size(),
      .prims = prims,
      .layer_bytes = 0,
      .fileless_layers = 0,
      .io = meter.Read(),
  };
  CountLayerBytes(layers, load);
  UMBRA_LOG_DEBUG(kUsd, "{}", internal::LayersLine(load));
  UMBRA_LOG_DEBUG(kUsd, "{}", internal::LoadIoLine(load));
  for (const pxr::SdfLayerHandle& layer : layers) {
    UMBRA_LOG_TRACE(kUsd, "layer {}", layer->GetIdentifier());
  }
  return stage;
}

// The RenderSettings prim the render uses: `given` (--settings), else the
// stage's renderSettingsPrimPath. Fails with kInvalidArgument when there is
// neither, or the path is not that of a prim.
std::expected<pxr::SdfPath, Error> SettingsPath(const pxr::UsdStage& stage,
                                                std::string_view given) {
  std::string text(given);
  if (text.empty() &&
      !stage.GetMetadata(pxr::UsdRenderTokens->renderSettingsPrimPath, &text)) {
    text.clear();
  }
  if (text.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              "no render settings: give --settings, or author the stage's "
              "renderSettingsPrimPath"));
  }
  pxr::SdfPath path = pxr::SdfPath::IsValidPathString(text) ? pxr::SdfPath(text)
                                                            : pxr::SdfPath();
  if (!path.IsAbsolutePath() || !path.IsPrimPath()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("invalid render settings path '{}': the absolute path "
                    "of a prim is expected",
                    text)));
  }
  return path;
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

// The scene indices from the stage to the render index: usdImaging's, at
// `time`, then the scene globals, which name the settings and the frame,
// hdsi's render settings and light linking filters, and its implicit
// surfaces, as meshes. The stage is given once the chain is whole: the
// light linking filter learns the lights' collections only as their prims
// are added.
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
  pxr::HdSceneIndexBaseRefPtr chain = state.globals;
  chain = pxr::HdsiRenderSettingsFilteringSceneIndex::New(chain, nullptr);
  chain = pxr::HdsiLightLinkingSceneIndex::New(chain, nullptr);
  state.chain = ImplicitSurfacesToMeshes(chain);
  state.stage_index->SetStage(state.stage);
}

// The name of `time` in a phase of the frame at it: "scene" for the first
// frame, as in "Syncing scene", "frame 12" for a later one.
std::string FrameName(std::size_t synced, pxr::UsdTimeCode time) {
  return synced == 0 ? std::string("scene") : TimeName(time);
}

// The last commit of each counted device of `devices` (see
// device::Device::IsCounted), in their order: read once every device's
// commit has returned, each having counted its own.
std::vector<DeviceCommitStatistics> CountedCommitsOf(
    std::span<device::Device* const> devices) {
  std::vector<DeviceCommitStatistics> commits;
  commits.reserve(devices.size());
  for (const device::Device* const device : devices) {
    if (device->IsCounted()) {
      commits.push_back({
          .name = std::string(device->name()),
          .figures = device->last_commit(),
      });
    }
  }
  return commits;
}

// The files of the textures `ledger` holds, each once: a file read in two
// color spaces is one file.
std::vector<std::string> TextureFilesOf(const internal::Ledger& ledger) {
  std::vector<std::string> files;
  for (const auto& [texture, held] : ledger.textures) {
    if (!std::ranges::contains(files, texture.file)) {
      files.push_back(texture.file);
    }
  }
  return files;
}

// The remote workers' parts of the last commit of `devices`, in the
// devices' order.
std::vector<device::WorkerFigures> CommitWorkersOf(
    std::span<device::Device* const> devices) {
  std::vector<device::WorkerFigures> workers;
  for (const device::Device* const device : devices) {
    std::ranges::move(device->last_commit_workers(),
                      std::back_inserter(workers));
  }
  return workers;
}

// Ends the commit's `phase` with the bytes its counted devices hold after
// it, and, when remote workers took part, the bytes sent to them; gives its
// time.
std::chrono::duration<double> FinishCommit(
    core::ProgressPhase& phase, std::span<const DeviceCommitStatistics> devices,
    std::span<const device::WorkerFigures> workers) {
  std::uint64_t held_bytes = 0;
  for (const DeviceCommitStatistics& commit : devices) {
    held_bytes += commit.figures.held_bytes;
  }
  const core::PhaseSize held{
      .value = held_bytes,
      .noun = {},
      .unit = core::SizeUnit::kBytes,
  };
  if (workers.empty()) {
    return phase.Finish({held});
  }
  std::uint64_t sent_bytes = 0;
  for (const device::WorkerFigures& worker : workers) {
    sent_bytes += worker.sent_bytes;
  }
  const core::PhaseSize sent{
      .value = sent_bytes,
      .noun = "sent",
      .unit = core::SizeUnit::kBytes,
  };
  return phase.Finish({held, sent});
}

// Commits `prims` to the devices, as the frame's phase "Committing scene" or
// "Committing frame <frame>", once the sync's phase has ended; keeps its
// time, each counted device's figures (see device::Device::IsCounted) and
// each remote worker's in the frame's statistics. Its line counts those
// devices and ends with the bytes they hold, summed, then the bytes sent to
// the workers, if any; each device's and each worker's figures then go to
// the debug log, one line each.
std::expected<internal::Committed, Error> CommitPhase(
    Session::State& state, internal::SyncedPrims& prims) {
  if (state.end_sync) {
    state.end_sync(prims);
  }
  const auto devices = static_cast<std::uint64_t>(
      std::ranges::count_if(state.devices, &device::Device::IsCounted));
  // The phase ends, failed, before the error is reported.
  core::ProgressPhase phase(
      std::format("Committing {}",
                  FrameName(state.frames, TimeOf(state.inputs.frame))),
      "devices", devices);
  auto committed =
      internal::Commit(state.inputs, prims, state.ledger, state.devices);
  if (!committed.has_value()) {
    return committed;
  }
  phase.Add(devices);
  std::vector<DeviceCommitStatistics> by_device =
      CountedCommitsOf(state.devices);
  std::vector<device::WorkerFigures> workers = CommitWorkersOf(state.devices);
  state.statistics.commit = {
      .time = FinishCommit(phase, by_device, workers),
      .devices = devices,
      .by_device = std::move(by_device),
      .workers = std::move(workers),
  };
  for (const DeviceCommitStatistics& commit :
       state.statistics.commit.by_device) {
    UMBRA_LOG_DEBUG(kDevice, "{}", internal::DeviceCommitLine(commit));
  }
  for (const device::WorkerFigures& worker : state.statistics.commit.workers) {
    UMBRA_LOG_DEBUG(kDevice, "{}", internal::WorkerCommitLine(worker));
  }
  state.progress.SetFiles(TextureFilesOf(state.ledger));
  return committed;
}

// Builds the render index on umbra's delegate, populated from the chain at
// `time`, whose prims count their syncs into `phase`.
std::expected<void, Error> BuildRenderIndex(Session::State& state,
                                            pxr::UsdTimeCode time,
                                            core::ProgressPhase& phase) {
  ChainSceneIndices(state, time);
  state.delegate = std::make_unique<internal::RenderDelegate>(
      state.counter, *state.stage,
      internal::StageConventions{
          .meters_per_unit = pxr::UsdGeomGetStageMetersPerUnit(state.stage),
          .up_axis =
              pxr::UsdGeomGetStageUpAxis(state.stage) == pxr::UsdGeomTokens->z
                  ? internal::UpAxis::kZ
                  : internal::UpAxis::kY,
      },
      [&state](internal::SyncedPrims& prims) {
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
  state.task = std::make_shared<internal::RenderTask>(
      *state.delegate, state.inputs.settings, state.denoise_device,
      state.statistics, state.display);
  state.task->SetTracking(&state.progress, state.control);
  state.tasks = {state.task};
  return {};
}

// Moves the chain to `time`, with the edits made to the stage since the last
// frame: usdImaging queues the stage's change notices as they come, and turns
// them into prims added, removed and dirtied only when asked to, here, so
// that the frame syncs the stage as it now is. Then it dirties what varies
// over time.
void SetTime(const Session::State& state, pxr::UsdTimeCode time) {
  state.stage_index->ApplyPendingUpdates();
  state.stage_index->SetTime(time);
  if (!time.IsDefault()) {
    state.globals->SetCurrentFrame(time.GetValue());
  }
}

// Runs HdEngine::Execute once: the prims that changed sync, the delegate
// commits them to the devices, and the task renders the products. Gives what
// the debug line says was committed.
std::expected<std::string, Error> Execute(Session::State& state) {
  // Hydra syncs the rprims of the collections queued, in their reprs, and
  // empties the queue: one collection of every rprim, whose repr umbra never
  // draws, queued again for each frame.
  state.index->EnqueueCollectionToSync(pxr::HdRprimCollection(
      pxr::HdTokens->geometry, pxr::HdReprSelector(pxr::HdReprTokens->hull)));
  state.engine.Execute(state.index.get(), &state.tasks);
  std::optional<std::expected<internal::Committed, Error>> committed =
      state.delegate->TakeCommitted();
  if (!committed.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "Hydra did not commit the prims"));
  }
  if (!committed->has_value()) {
    return std::unexpected(std::move(committed->error()));
  }
  std::optional<std::expected<FrameEnd, Error>> rendered =
      state.task->TakeResult();
  if (!rendered.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "Hydra did not render the products"));
  }
  if (!rendered->has_value()) {
    return std::unexpected(std::move(rendered->error()));
  }
  state.frame_end = **rendered;
  state.settings = std::move((*committed)->settings);
  state.frame = (*committed)->frame;
  return std::move((*committed)->description);
}

// Syncs the stage at `frame` through Hydra, in `phase`, commits what changed
// to the devices, and renders the products.
std::expected<std::string, Error> Sync(Session::State& state,
                                       std::optional<double> frame,
                                       core::ProgressPhase& phase) {
  const pxr::UsdTimeCode time = TimeOf(frame);
  state.inputs.frame = frame;
  if (state.index == nullptr) {
    if (auto built = BuildRenderIndex(state, time, phase); !built.has_value()) {
      return std::unexpected(built.error());
    }
  } else {
    SetTime(state, time);
  }
  state.task->SetFrame(frame);
  // The frame a resumed run takes up starts from its checkpoint, once.
  const bool resumes =
      state.resumed.has_value() && state.resumed->frame == frame;
  state.task->SetResumed(resumes ? &*state.resumed : nullptr);
  auto executed = Execute(state);
  state.task->SetResumed(nullptr);
  if (resumes) {
    state.resumed.reset();
  }
  return executed;
}

// Gives `sync` the triangles of the meshes' host copies and the bytes of
// every host copy of `prims`, by kind, as the commit starts.
void CountHostCopies(const internal::SyncedPrims& prims, SyncStatistics& sync) {
  HostCopyStatistics bytes{};
  std::uint64_t triangles = 0;
  for (internal::MeshPrim* const mesh : prims.meshes | std::views::values) {
    triangles += mesh->mesh().triangles.size();
    internal::host::AddBytes(mesh->mesh(), bytes);
    internal::host::AddBytes(mesh->instances(), bytes);
  }
  for (const internal::LightPrim* const light :
       prims.lights | std::views::values) {
    internal::host::AddBytes(light->light(), bytes);
  }
  for (const internal::CameraPrim* const camera :
       prims.cameras | std::views::values) {
    internal::host::AddBytes(camera->camera(), bytes);
  }
  for (const internal::MaterialPrim* const material :
       prims.materials | std::views::values) {
    if (const internal::host::MaterialNetwork* network = material->network();
        network != nullptr) {
      internal::host::AddBytes(*network, bytes);
    }
  }
  sync.triangles = triangles;
  sync.host_copies = bytes;
  sync.host_copy_bytes = bytes.points + bytes.indices + bytes.primvars +
                         bytes.instances + bytes.materials + bytes.lights +
                         bytes.cameras;
}

// Logs the debug lines of `sync` (src/delegate/sync_lines.h): its prims by
// type, their work, its dicing when any mesh was diced, and its host copies.
void LogSync(const SyncStatistics& sync) {
  UMBRA_LOG_DEBUG(kUsd, "{}", internal::SyncCountsLine(sync));
  UMBRA_LOG_DEBUG(kUsd, "{}", internal::SyncWorkLine(sync));
  if (sync.dicing.meshes > 0) {
    UMBRA_LOG_DEBUG(kUsd, "{}", internal::DicingLine(sync.dicing));
  }
  UMBRA_LOG_DEBUG(kUsd, "{}", internal::HostCopiesLine(sync));
}

// Ends the sync's `phase`, its counting ended, as the commit of `prims`
// starts: keeps its figures in the frame's statistics, with the triangles
// and bytes on its line, and logs them.
void EndSync(Session::State& state, const internal::SyncedPrims& prims,
             core::ProgressPhase& phase) {
  SyncStatistics& sync = state.statistics.sync;
  state.counter.Read(sync);
  CountHostCopies(prims, sync);
  sync.time = phase.Finish({
      {.value = sync.triangles, .noun = "triangles"},
      {
          .value = sync.host_copy_bytes,
          .noun = "",
          .unit = core::SizeUnit::kBytes,
      },
  });
  sync.prims = phase.Work();
  LogSync(sync);
}

// Ends the counting of syncs into a phase when it goes out of scope.
class CountingInto {
 public:
  // Starts counting `counter`'s syncs into `phase`.
  CountingInto(internal::SyncCounter& counter UMBRA_LIFETIMEBOUND,
               core::ProgressPhase& phase)
      : counter_(&counter) {
    counter_->Begin(phase);
  }
  CountingInto(const CountingInto&) = delete;
  CountingInto& operator=(const CountingInto&) = delete;
  CountingInto(CountingInto&&) = delete;
  CountingInto& operator=(CountingInto&&) = delete;
  ~CountingInto() { counter_->End(); }

 private:
  // The counter it ends; outlives it.
  internal::SyncCounter* counter_;
};

// The time codes `stage` spans: see RenderPlan::time_codes.
std::optional<TimeCodes> TimeCodesOf(const pxr::UsdStage& stage) {
  const bool has_start =
      stage.HasAuthoredMetadata(pxr::SdfFieldKeys->StartTimeCode);
  const bool has_end =
      stage.HasAuthoredMetadata(pxr::SdfFieldKeys->EndTimeCode);
  if (!has_start && !has_end) {
    return std::nullopt;
  }
  const double start =
      has_start ? stage.GetStartTimeCode() : stage.GetEndTimeCode();
  const double end = has_end ? stage.GetEndTimeCode() : start;
  return TimeCodes{.start = start, .end = end};
}

// The orderedVars of `product`, each with its source as the render reads
// it: a var without a sourceName is the quantity it is named after. Each
// var's prim is loaded first, without its descendants, in case a payload
// holds it.
std::vector<PlannedVar> PlannedVars(pxr::UsdStage& stage,
                                    const pxr::UsdRenderProduct& product) {
  pxr::SdfPathVector targets;
  product.GetOrderedVarsRel().GetForwardedTargets(&targets);
  std::vector<PlannedVar> vars;
  vars.reserve(targets.size());
  for (const pxr::SdfPath& target : targets) {
    stage.Load(target, pxr::UsdLoadWithoutDescendants);
    const pxr::UsdRenderVar var(stage.GetPrimAtPath(target));
    std::string source_name;
    var.GetSourceNameAttr().Get(&source_name);
    pxr::TfToken source_type;
    var.GetSourceTypeAttr().Get(&source_type);
    std::string name = target.GetName();
    const auto source = internal::SourceOf(
        source_type, source_name.empty() ? name : source_name);
    vars.push_back({.name = std::move(name), .source = source});
  }
  return vars;
}

// Each product `settings` renders, in its order, with its productName as
// authored, its frame tokens unexpanded, and its vars. Each product's prim
// is loaded first, without its descendants, in case a payload holds it.
std::vector<PlannedProduct> PlannedProducts(
    pxr::UsdStage& stage, const pxr::UsdRenderSettings& settings) {
  pxr::SdfPathVector targets;
  settings.GetProductsRel().GetForwardedTargets(&targets);
  std::vector<PlannedProduct> products;
  products.reserve(targets.size());
  for (const pxr::SdfPath& target : targets) {
    stage.Load(target, pxr::UsdLoadWithoutDescendants);
    const pxr::UsdRenderProduct product(stage.GetPrimAtPath(target));
    pxr::TfToken name;
    product.GetProductNameAttr().Get(&name);
    products.push_back({
        .path = target.GetString(),
        .name = name.GetString(),
        .vars = PlannedVars(stage, product),
    });
  }
  return products;
}

}  // namespace

double Session::time_codes_per_second() const {
  return state_->stage->GetTimeCodesPerSecond();
}

std::vector<RenderedProduct> Session::Rendered() const {
  const State& state = *state_;
  std::vector<RenderedProduct> rendered;
  if (state.task == nullptr) {
    return rendered;
  }
  const std::span<const internal::ProductBuffers> buffers =
      state.task->buffers();
  for (const auto& [product, product_buffers] :
       std::views::zip(state.settings.products, buffers)) {
    RenderedProduct& out = rendered.emplace_back(&product);
    for (const auto& [var, buffer] :
         std::views::zip(product.vars, product_buffers)) {
      out.vars.push_back({.var = &var, .pixels = buffer->pixels()});
    }
  }
  return rendered;
}

FrameStatistics& Session::statistics() { return state_->statistics; }

const FrameStatistics& Session::statistics() const {
  return state_->statistics;
}

const LoadStatistics& Session::load_statistics() const { return state_->load; }

std::expected<FrameEnd, Error> Session::RenderFrame(
    std::optional<double> frame) {
  State& state = *state_;
  if (state.control != nullptr &&
      state.control->requested() != RunStop::kNone) {
    return FrameEnd::kStopped;
  }
  const pxr::UsdTimeCode time = TimeOf(frame);
  state.frame_start = std::chrono::steady_clock::now();
  state.system.emplace();
  state.statistics = FrameStatistics();
  state.statistics.frame = frame;
  std::expected<std::string, Error> committed;
  {
    // The phase ends, failed, before the error is reported; it ends as the
    // commit starts.
    core::ProgressPhase phase(
        std::format("Syncing {}", FrameName(state.frames, time)), "prims");
    std::optional<CountingInto> counting(std::in_place, state.counter, phase);
    state.end_sync = [&](const internal::SyncedPrims& prims) {
      counting.reset();
      EndSync(state, prims, phase);
    };
    try {
      committed = Sync(state, frame, phase);
    } catch (const std::exception& error) {
      committed = std::unexpected(
          Error(ErrorCode::kInternal, std::format("Hydra: {}", error.what())));
    } catch (...) {
      committed = std::unexpected(
          Error(ErrorCode::kInternal, "Hydra: an unknown exception"));
    }
    state.end_sync = {};
  }
  if (!committed.has_value()) {
    return std::unexpected(std::move(committed.error()));
  }
  UMBRA_LOG_DEBUG(kUsd, "{} committed: {}", FrameName(state.frames, time),
                  *committed);
  ++state.frames;
  return state.frame_end;
}

std::optional<CheckpointFrame> Session::Checkpoint(
    std::optional<double> frame, const std::stop_token& stop) {
  return state_->progress.Checkpoint(frame, stop);
}

void Session::Resume(CheckpointFrame resumed) {
  state_->resumed = std::move(resumed);
}

void Session::SetRunControl(const RunControl& control) {
  state_->control = &control;
}

std::vector<LayerSource> Session::Layers() const {
  std::vector<LayerSource> sources;
  for (const pxr::SdfLayerHandle& layer : state_->stage->GetUsedLayers()) {
    LayerSource& source = sources.emplace_back();
    source.identifier = layer->GetIdentifier();
    const std::string path =
        layer->IsAnonymous() ? std::string() : layer->GetRealPath();
    std::error_code error;
    if (!path.empty() && std::filesystem::is_regular_file(path, error)) {
      source.file = path;
    } else {
      layer->ExportToString(&source.text);
    }
  }
  return sources;
}

namespace {

// What the hint rules read of the frame `state` is ending, besides its
// statistics: the system since the frame started, the load for the first
// frame, and the file systems of the scene's file and the products'.
HintContext HintContextOf(const Session::State& state) {
  HintContext context;
  if (state.system.has_value()) {
    context.system = state.system->Read();
  }
  if (state.ended == 0) {
    context.load = state.load;
    context.scene_file_system =
        core::NetworkFileSystemOf(state.inputs.scene_path);
  }
  for (const ProductStatistics& product : state.statistics.products) {
    context.product_file_systems.emplace_back(
        core::NetworkFileSystemOf(product.file));
  }
  return context;
}

// Whether `kept` holds the finding of `hint`.
bool HasFinding(std::span<const Hint> kept, const Hint& hint) {
  return std::ranges::any_of(
      kept, [&hint](const Hint& other) { return IsSameFinding(hint, other); });
}

// The hints of `run_hints`, then each of `hints` whose finding they do not
// hold yet.
std::vector<Hint> KeepFindings(std::vector<Hint> run_hints,
                               std::span<const Hint> hints) {
  for (const Hint& hint : hints) {
    if (!HasFinding(run_hints, hint)) {
      run_hints.push_back(hint);
    }
  }
  return run_hints;
}

}  // namespace

const std::vector<Hint>& Session::hints() const { return state_->hints; }

void Session::EndFrame() {
  State& state = *state_;
  FrameStatistics& statistics = state.statistics;
  statistics.peak_rss_bytes = internal::PeakRssBytes();
  const auto end = std::chrono::steady_clock::now();
  statistics.time = end - state.frame_start;
  statistics.end = end - state.render_start;
  UMBRA_LOG_INFO(kUsd, "{}", internal::FrameSummary(statistics));
  state.hints = HintsOf(statistics, HintContextOf(state));
  state.run_hints = KeepFindings(std::move(state.run_hints), state.hints);
  internal::Accumulate(state.sums, internal::SumsOf(statistics));
  ++state.ended;
  state.progress.EndFrame();
}

void Session::EndRender() const {
  const State& state = *state_;
  if (state.ended >= 2) {
    const PhaseTime total =
        std::chrono::steady_clock::now() - state.render_start;
    UMBRA_LOG_INFO(
        kUsd, "{}",
        internal::RenderSummary(state.ended, total, state.load, state.sums,
                                state.statistics.peak_rss_bytes));
  }
  for (const Hint& hint : state.run_hints) {
    UMBRA_LOG_INFO(kCore, "{}", HintLine(hint));
  }
}

std::expected<RenderPlan, Error> ReadRenderPlan(std::string_view path,
                                                const LoadOptions& options) {
  const auto stage =
      ext::usd::OpenStage(std::string(path), ext::usd::Payloads::kUnloaded);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  const auto settings_path = SettingsPath(**stage, options.settings);
  if (!settings_path.has_value()) {
    return std::unexpected(settings_path.error());
  }
  // A payload may hold the settings: their prim is loaded, alone.
  (*stage)->Load(*settings_path, pxr::UsdLoadWithoutDescendants);
  const pxr::UsdRenderSettings settings =
      pxr::UsdRenderSettings::Get(*stage, *settings_path);
  if (!settings) {
    return std::unexpected(
        Error(ErrorCode::kNotFound, std::format("no RenderSettings prim at {}",
                                                settings_path->GetString())));
  }
  return RenderPlan{
      .settings = settings_path->GetName(),
      .settings_path = settings_path->GetString(),
      .products = PlannedProducts(**stage, settings),
      .time_codes = TimeCodesOf(**stage),
  };
}

std::expected<std::unique_ptr<Session>, Error> OpenSession(
    std::string_view path, const LoadOptions& options,
    std::span<device::Device* const> devices, std::span<const Gpu> gpus,
    Display* UMBRA_NULLABLE display) {
  const auto start = std::chrono::steady_clock::now();
  LoadStatistics load;
  auto stage = LoadStage(path, load);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  const auto settings = SettingsPath(**stage, options.settings);
  if (!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  auto state = std::make_unique<Session::State>();
  state->stage = std::move(*stage);
  state->devices = devices;
  state->denoise_device = internal::DenoiseDeviceOf(gpus);
  state->display = display;
  state->load = load;
  state->render_start = start;
  state->inputs = {
      .settings = *settings,
      .scene_path = std::string(path),
      .directory = options.directory,
      .frame = std::nullopt,
  };
  return std::make_unique<Session>(std::move(state));
}

}  // namespace umbra::delegate
