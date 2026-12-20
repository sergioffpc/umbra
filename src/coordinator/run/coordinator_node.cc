// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node prepares a distributed render before its first
// frame, and then runs it. include/umbra/coordinator/run/coordinator_node.h
// says what the coordinator node does. It also says why a fold of the partial
// films is the image of every pass rendered.
//
// 0. Start accepting render nodes (Members, members.h) before anything
//    slow. The coordinator node greets each render node that connects at once.
//    The render node then waits for its run. No render node gives up on a
//    welcome while the stage opens and is read.
// 1. Open the stage, with every payload loaded as a render node loads it.
//    Read all that the run needs of it (StageRead):
//    a. the RenderSettings prim the render uses;
//    b. the products of the settings at every frame's time code;
//    c. the stage's timeCodesPerSecond;
//    d. the stage identity: the digests of the layers the stage used and
//       its value clips name, and of the color configuration. The layers
//       are read as the render delegate of a render node reads them
//       (base::bridge::usd::UsedLayersOf).
//    Then close the stage. The coordinator node holds no composed scene while
//    its render nodes hold theirs, the one on its own machine among them.
// 2. Reserve each product's product film (ProductFilm) for its largest
//    frame, from the products read. A film holds the floats of the planes
//    of the render vars a device renders. The render delegate lays them out
//    (contract::product::LayoutOf, contract::film::PlanFilm; ProductFrameState,
//    product_frame_state.h).
// 3. Begin the run among the render nodes. The coordinator node sends each
//    render node that connected, or connects later, the run, with the frame
//    in progress. It accepts the render node's join when its identity is
//    the coordinator node's, and refuses it otherwise. A run without a cluster,
//    with no render node in it or joining, fails once the render node it
//    counts on has ended (RunRequest::awaited).
//
// Steps 4 to 7 run the render frame after frame: see
// src/coordinator/run/run.cc.

#include "umbra/coordinator/run/coordinator_node.h"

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
#include "umbra/base/bridge/usd/scene.h"
#include "umbra/base/bridge/usd/settings_prim.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"
#include "umbra/coordinator/checkpoint/resume.h"
#include "umbra/coordinator/run/products.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/transport/transport.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The path of the RenderSettings prim the run renders with: `given`, or the
// stage's, as base::bridge::usd::SettingsPathOf finds it. Unlike
// SettingsPathOf, it fails with kInvalidArgument and
// contract::product::kNoSettingsMessage when neither names a prim.
std::expected<std::string, Error> RunSettingsPath(
    const base::bridge::usd::Scene& stage, std::string_view given) {
  return stage.SettingsPath(given).and_then(
      [](std::optional<std::string> path) -> std::expected<std::string, Error> {
        if (!path.has_value()) {
          return std::unexpected(
              Error(ErrorCode::kInvalidArgument,
                    std::string(contract::product::kNoSettingsMessage)));
        }
        return *std::move(path);
      });
}

// The products of frame `frame` of `request`, at that frame's time code.
// The RenderSettings prim is at `settings` on `stage`. Fails as reading the
// settings or ProductsOf does.
std::expected<std::vector<contract::product::RenderProduct>, Error>
FrameProductsOf(const base::bridge::usd::Scene& stage,
                const std::string& settings, const RunRequest& request,
                base::quantity::FrameIndex frame) {
  const std::optional<base::quantity::TimeCode> time_code =
      request.time_codes.at(frame.Position());
  return stage
      .ReadSettings(settings, time_code,
                    contract::product::kSamplesPerPixelName)
      .and_then([&](const base::bridge::usd::SettingsPrim& read) {
        return ProductsOf(read, {
                                    .scene = request.scene,
                                    .directory = request.directory,
                                    .time_code = time_code,
                                });
      });
}

// Reserves the product film of each product of the run, for the product's
// largest frame over every frame of the run. `products` holds the products
// of each frame, as StageRead holds them, by their index. A product that
// some frames lack is included. Logs the memory reserved at info. Fails as
// ProductFramesOf does, and with kOutOfRange when the memory cannot be had.
std::expected<std::vector<contract::film::ProductFilm>, Error> ReserveFilms(
    const std::vector<std::vector<contract::product::RenderProduct>>&
        products) {
  std::vector<contract::film::FilmFloatCount> largest;
  for (base::quantity::FrameIndex frame; frame.Position() < products.size();
       ++frame) {
    const auto product_frames =
        ProductFramesOf(products.at(frame.Position()), frame);
    if (!product_frames.has_value()) {
      return std::unexpected(product_frames.error());
    }
    largest.resize(std::max(largest.size(), product_frames->size()));
    for (std::size_t index = 0; index < product_frames->size(); ++index) {
      largest.at(index) =
          std::max(largest.at(index), product_frames->at(index)->layout.floats);
    }
  }
  std::vector<contract::film::ProductFilm> product_films;
  base::quantity::Bytes reserved;
  for (const contract::film::FilmFloatCount floats : largest) {
    auto product_film = contract::film::ProductFilm::Reserve(floats);
    if (!product_film.has_value()) {
      return std::unexpected(
          Error(product_film.error().code(),
                std::format("cannot reserve the films of the render: {}",
                            product_film.error().message())));
    }
    reserved += product_film->reserved_bytes();
    product_films.push_back(*std::move(product_film));
  }
  UMBRA_LOG_INFO(kCluster, "Reserved {} for the films of {} {}", reserved,
                 product_films.size(),
                 product_films.size() == 1 ? "product" : "products");
  return product_films;
}

// The identity of `stage`, which a render node's stage identity must match
// (include/umbra/contract/provenance/stage_identity.h). The layers are read as
// the render delegate of a render node reads its own
// (base::bridge::usd::UsedLayersOf).
std::expected<contract::provenance::StageIdentity, Error> IdentityOfStage(
    const base::bridge::usd::Scene& stage) {
  std::vector<contract::provenance::LayerSource> sources;
  for (base::bridge::usd::UsedLayer& layer : stage.UsedLayers()) {
    sources.push_back({
        .identifier = std::move(layer.identifier),
        .file = std::move(layer.file),
        .text = std::move(layer.text),
    });
  }
  return contract::provenance::IdentityOf(sources);
}

// Opens the stage of `request`, reads what the run needs of it, and closes
// it. Every payload is loaded as a render node loads it. The identity thus
// digests the same layers as a render node's. Fails as opening the stage,
// RunSettingsPath, FrameProductsOf and IdentityOfStage do.
std::expected<StageRead, Error> ReadStage(const RunRequest& request) {
  const auto stage = base::bridge::usd::Scene::Open(request.scene);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  StageRead read;
  auto settings = RunSettingsPath(*stage, request.settings);
  if (!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  read.settings = *std::move(settings);
  for (base::quantity::FrameIndex frame;
       frame.Position() < request.time_codes.size(); ++frame) {
    auto products = FrameProductsOf(*stage, read.settings, request, frame);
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

// Where the run of `request` starts. `checkpoints` are the run's
// checkpoints, and `identity` is the run's identity. A new run starts at its
// first frame. A resumed run starts at its checkpoint's frame, and takes up
// the checkpoint's frame in progress. Fails, as NotResumable, when the
// checkpoint cannot be read or is of another run. It also fails when the
// checkpoint's frame is not among the run's.
std::expected<RunStartAt, Error> StartOf(
    const RunRequest& request, const RunCheckpoints& checkpoints,
    const checkpoint::CheckpointIdentity& identity) {
  if (checkpoints.start == RunStart::kNew) {
    return RunStartAt{};
  }
  auto stored = checkpoint::ReadCheckpoint(checkpoints.path);
  if (!stored.has_value()) {
    return std::unexpected(NotResumable(stored.error().message()));
  }
  if (auto same = checkpoint::CheckSameRun(*stored, identity);
      !same.has_value()) {
    return std::unexpected(NotResumable(same.error().message()));
  }
  const auto first = checkpoint::FirstFrameToRender(
      *stored,
      base::quantity::FrameCount(
          static_cast<std::uint32_t>(request.time_codes.size())),
      [&request](base::quantity::FrameIndex index) {
        return request.time_codes.at(index.Position());
      });
  if (!first.has_value()) {
    return std::unexpected(NotResumable(first.error().message()));
  }
  const checkpoint::CheckpointFrame& in_progress = stored->frame;
  UMBRA_LOG_INFO(kCluster,
                 "Resuming the run in '{}' from its checkpoint, at {}, which "
                 "holds {}",
                 request.directory,
                 in_progress.time_code.has_value()
                     ? std::format("frame {}", *in_progress.time_code)
                     : std::string("the default time"),
                 HeldPasses(in_progress));
  return RunStartAt{
      .frame = *first,
      .resumed = std::move(stored->frame),
  };
}

// The checkpoints of the run of `request`, and where the run starts, as
// StartOf gives it. The run's RenderSettings prim is at `settings`, its
// stage identity is `identity`, and `clock` times its checkpoints. When the
// request asks for no checkpoints, the run is new and has none. Fails as
// StartOf does.
std::expected<std::pair<RunStartAt, std::unique_ptr<Checkpoints>>, Error>
CheckpointsOf(const RunRequest& request, const std::string& settings,
              const contract::provenance::StageIdentity& identity,
              const network::protocol::Clock& clock) {
  if (!request.checkpoints.has_value()) {
    return std::pair(RunStartAt{}, std::unique_ptr<Checkpoints>());
  }
  const RunCheckpoints& asked = *request.checkpoints;
  checkpoint::CheckpointIdentity run{
      .build = asked.build,
      .scene = checkpoint::CanonicalScenePath(request.scene),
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

std::expected<RunFigures, Error> Coordinate(
    network::transport::Listener& listener, const RunRequest& request,
    const network::protocol::Clock& clock) {
  // The coordinator node greets render nodes from now on, while the stage
  // opens. Opening may take longer than a render node waits for its welcome.
  // Each render node then waits for its run.
  Members members(listener, clock);
  // ReadStage closes the stage once read, before the run begins.
  auto read = ReadStage(request);
  if (!read.has_value()) {
    return std::unexpected(read.error());
  }
  auto product_films = ReserveFilms(read->products);
  if (!product_films.has_value()) {
    return std::unexpected(product_films.error());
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
  return Run(request, *read, members, *std::move(product_films), clock,
             std::move(start), std::move(checkpoints))
      .Render();
}

}  // namespace umbra::coordinator::run
