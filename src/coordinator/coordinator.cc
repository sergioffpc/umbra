// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator prepares a distributed render before its first
// frame, then runs it. What it does, and why a fold of the partial films is
// the image of every pass rendered, is in
// include/umbra/coordinator/coordinator.h.
//
// 0. Start accepting render nodes (Members, members.h) before anything
//    slow: each that connects is greeted at once, and waits for its run,
//    so that none gives up on a welcome while the stage opens and is read.
// 1. Open the stage, with every payload loaded as a render node loads it,
//    and read all the run needs of it (StageRead): the RenderSettings prim
//    the render uses, the products of the settings at every frame's time
//    code, its timeCodesPerSecond, and its identity, the digests of the
//    layers it used and its value clips name, read as the render delegate
//    reads a render node's (ext::usd::UsedLayersOf), and of the color
//    configuration. Then close it: the coordinator holds no composed scene
//    while its render nodes, the one on its own machine among them, hold
//    theirs.
// 2. Reserve each product's product film (ProductFilm) for its largest frame,
//    from the products read: the floats of the planes of the vars a device
//    renders, as the render delegate lays them out (render::LayoutOf,
//    device::PlanFilm; ProductFrameState, product_frame_state.h).
// 3. Begin the run among the render nodes: each that connected, or
//    connects, is sent the run, with the frame in progress, and its join is
//    accepted when its identity is the coordinator's, refused otherwise.
//    Without a cluster, a run with no render node in it or joining fails
//    once the one it counts on has ended (RunRequest::awaited).
//
// The run itself, frame after frame, steps 4 to 7: see
// src/coordinator/run.cc.

#include "umbra/coordinator/coordinator.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "checkpoints.h"
#include "members.h"
#include "product_frame_state.h"
#include "run.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/product_film.h"
#include "umbra/coordinator/products.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/ext/usd/scene.h"
#include "umbra/ext/usd/settings_prim.h"
#include "umbra/remote/liveness.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/render_product.h"
#include "umbra/render/stage_identity.h"
#include "umbra/resume/checkpoint_file.h"
#include "umbra/resume/resume.h"

namespace umbra::coordinator {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The path of the RenderSettings prim the run renders with, `given` or the
// stage's, as ext::usd::SettingsPathOf finds it. Unlike it, fails with
// kInvalidArgument and render::kNoSettingsMessage when neither names one.
std::expected<std::string, Error> RunSettingsPath(const ext::usd::Scene& stage,
                                                  std::string_view given) {
  return stage.SettingsPath(given).and_then(
      [](std::optional<std::string> path) -> std::expected<std::string, Error> {
        if (!path.has_value()) {
          return std::unexpected(
              Error(ErrorCode::kInvalidArgument,
                    std::string(render::kNoSettingsMessage)));
        }
        return *std::move(path);
      });
}

// The products of the frame at `time_code`, frame `frame` of `request`,
// whose RenderSettings prim on `stage` is at `settings`; fails as reading
// the settings or ProductsOf does.
std::expected<std::vector<render::RenderProduct>, Error> FrameProductsOf(
    const ext::usd::Scene& stage, const std::string& settings,
    const RunRequest& request, std::uint32_t frame) {
  const std::optional<double> time_code = request.time_codes.at(frame);
  return stage.ReadSettings(settings, time_code, render::kSamplesPerPixelName)
      .and_then([&](const ext::usd::SettingsPrim& read) {
        return ProductsOf(read, {
                                    .scene = request.scene,
                                    .directory = request.directory,
                                    .time_code = time_code,
                                });
      });
}

// Reserves the product film of each product of the run, for its largest
// frame over every frame of the run: `products` are those of each frame,
// as StageRead holds them, by their index, a product that some frames lack
// included. Logs the memory reserved at info. Fails as FilmsOf does, and
// with kOutOfRange when the memory cannot be had.
std::expected<std::vector<ProductFilm>, Error> ReserveFilms(
    const std::vector<std::vector<render::RenderProduct>>& products) {
  std::vector<std::uint64_t> largest;
  for (std::size_t frame = 0; frame < products.size(); ++frame) {
    const auto films =
        FilmsOf(products.at(frame), static_cast<std::uint32_t>(frame));
    if (!films.has_value()) {
      return std::unexpected(films.error());
    }
    largest.resize(std::max(largest.size(), films->size()), 0);
    for (std::size_t index = 0; index < films->size(); ++index) {
      largest.at(index) =
          std::max(largest.at(index), films->at(index)->layout.floats);
    }
  }
  std::vector<ProductFilm> folds;
  std::uint64_t bytes = 0;
  for (const std::uint64_t floats : largest) {
    auto fold = ProductFilm::Reserve(floats);
    if (!fold.has_value()) {
      return std::unexpected(
          Error(fold.error().code(),
                std::format("cannot reserve the films of the render: {}",
                            fold.error().message())));
    }
    bytes += fold->reserved_bytes();
    folds.push_back(*std::move(fold));
  }
  UMBRA_LOG_INFO(kCluster, "Reserved {} for the films of {} {}",
                 core::FormatBytes(bytes), folds.size(),
                 folds.size() == 1 ? "product" : "products");
  return folds;
}

// The identity of `stage`, which a render node's must match: see
// include/umbra/render/stage_identity.h. Its layers are read as a render
// node's delegate reads its own (ext::usd::UsedLayersOf).
std::expected<render::StageIdentity, Error> IdentityOfStage(
    const ext::usd::Scene& stage) {
  std::vector<render::LayerSource> sources;
  for (ext::usd::UsedLayer& layer : stage.UsedLayers()) {
    sources.push_back({
        .identifier = std::move(layer.identifier),
        .file = std::move(layer.file),
        .text = std::move(layer.text),
    });
  }
  return render::IdentityOf(sources);
}

// Opens the stage of `request`, every payload loaded as a render node loads
// it, so that its identity digests the layers a render node's does, reads
// what the run needs of it, and closes it. Fails as opening the stage,
// RunSettingsPath, FrameProductsOf and IdentityOfStage do.
std::expected<StageRead, Error> ReadStage(const RunRequest& request) {
  const auto stage = ext::usd::Scene::Open(request.scene);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  StageRead read;
  auto settings = RunSettingsPath(*stage, request.settings);
  if (!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  read.settings = *std::move(settings);
  for (std::size_t frame = 0; frame < request.time_codes.size(); ++frame) {
    auto products = FrameProductsOf(*stage, read.settings, request,
                                    static_cast<std::uint32_t>(frame));
    if (!products.has_value()) {
      return std::unexpected(products.error());
    }
    read.products.push_back(*std::move(products));
  }
  read.time_codes_per_second = stage->time_codes_per_second();
  auto identity = IdentityOfStage(*stage);
  if (!identity.has_value()) {
    return std::unexpected(identity.error());
  }
  read.identity = *std::move(identity);
  return read;
}

// Where the run of `request`, whose checkpoints are `checkpoints`, and
// which `identity` is, starts: at its first frame, or, when it resumes, at
// its checkpoint's frame, taking up the checkpoint's frame in progress.
// Fails, as NotResumable, when the checkpoint cannot be read, is not of
// this run, or its frame is not among the run's.
std::expected<RunStartAt, Error> StartOf(
    const RunRequest& request, const RunCheckpoints& checkpoints,
    const resume::CheckpointIdentity& identity) {
  if (checkpoints.start == RunStart::kNew) {
    return RunStartAt{};
  }
  auto stored = resume::ReadCheckpoint(checkpoints.path);
  if (!stored.has_value()) {
    return std::unexpected(NotResumable(stored.error().message()));
  }
  if (auto same = resume::CheckSameRun(*stored, identity); !same.has_value()) {
    return std::unexpected(NotResumable(same.error().message()));
  }
  const auto first = resume::FirstFrameToRender(
      *stored, request.time_codes.size(),
      [&request](std::uint64_t index) { return request.time_codes.at(index); });
  if (!first.has_value()) {
    return std::unexpected(NotResumable(first.error().message()));
  }
  const render::CheckpointFrame& in_progress = stored->frame;
  UMBRA_LOG_INFO(kCluster,
                 "Resuming the run in '{}' from its checkpoint, at {}, which "
                 "holds {}",
                 request.directory,
                 in_progress.time_code.has_value()
                     ? std::format("frame {}", *in_progress.time_code)
                     : std::string("the default time"),
                 HeldPasses(in_progress));
  return RunStartAt{
      .frame = static_cast<std::uint32_t>(*first),
      .resumed = std::move(stored->frame),
  };
}

// The checkpoints of the run of `request`, whose RenderSettings prim is at
// `settings` and whose stage is `identity`, timed by `clock`, and where the
// run starts, as StartOf gives it; a new run with none when the request
// asks for none. Fails as StartOf does.
std::expected<std::pair<RunStartAt, std::unique_ptr<Checkpoints>>, Error>
CheckpointsOf(const RunRequest& request, const std::string& settings,
              const render::StageIdentity& identity,
              const remote::Clock& clock) {
  if (!request.checkpoints.has_value()) {
    return std::pair(RunStartAt{}, std::unique_ptr<Checkpoints>());
  }
  const RunCheckpoints& asked = *request.checkpoints;
  resume::CheckpointIdentity run{
      .umbra = asked.version,
      .commit = asked.commit,
      .scene = resume::CanonicalScenePath(request.scene),
      .settings = settings,
      .layers = identity.layers,
  };
  auto start = StartOf(request, asked, run);
  if (!start.has_value()) {
    return std::unexpected(start.error());
  }
  return std::pair(*std::move(start),
                   std::make_unique<Checkpoints>(asked.path, std::move(run),
                                                 asked.interval, clock));
}

}  // namespace

std::expected<RunFigures, Error> Coordinate(cluster::Listener& listener,
                                            const RunRequest& request,
                                            const remote::Clock& clock) {
  // Render nodes are greeted from now on, while the stage opens, which may
  // take longer than a render node waits for its welcome: each then waits
  // for its run.
  Members members(listener, clock);
  // The stage is closed once read, before the run begins.
  auto read = ReadStage(request);
  if (!read.has_value()) {
    return std::unexpected(read.error());
  }
  auto folds = ReserveFilms(read->products);
  if (!folds.has_value()) {
    return std::unexpected(folds.error());
  }
  auto started = CheckpointsOf(request, read->settings, read->identity, clock);
  if (!started.has_value()) {
    return std::unexpected(started.error());
  }
  auto& [start, checkpoints] = *started;
  members.Begin(
      {
          .scene = request.scene,
          .settings = read->settings,
          .time_codes = request.time_codes,
          .current_frame = start.frame,
      },
      read->identity);
  return Run(request, *read, members, *std::move(folds), clock,
             std::move(start), std::move(checkpoints))
      .Render();
}

}  // namespace umbra::coordinator
