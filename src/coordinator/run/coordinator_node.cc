// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node prepares a run, and starts it.
// include/umbra/coordinator/run/coordinator_node.h says what the coordinator
// node does in a run. Steps 5 to 7, which render the frames, are in
// src/coordinator/run/run.cc.
//
// 1. Listen for render nodes first (Members), since the steps below may take
//    minutes. A render node that connects is greeted at once, and then waits
//    for the run. Without that, it would give up. Look for a Ctrl-C from here
//    on too, on another thread (cancel_watch.h).
// 2. Open the stage, and read from it:
//    a. the path of the RenderSettings prim, which describes the images;
//    b. the products of every frame;
//    c. how many time codes make a second, which the files record;
//    d. the stage identity.
//    Then close the stage. It is opened with everything loaded, as a render
//    node opens it, so that both have the same layers to compare.
// 3. Reserve the product film of each product, for its largest frame. A run
//    that needs more memory than there is fails here, before anything renders.
//    Then find what is left to do of each frame (run_start.h).
// 4. Give Members the run, which goes to each render node, and begin with the
//    frames.

#include "umbra/coordinator/run/coordinator_node.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cancel_watch.h"
#include "checkpoints.h"
#include "frame_learning.h"
#include "members.h"
#include "product_frame_state.h"
#include "run.h"
#include "run_start.h"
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
#include "umbra/contract/product/crop.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/stage_digest/stage_digest.h"
#include "umbra/contract/stage_identity/stage_identity.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"
#include "umbra/coordinator/run/cancel_confirmation.h"
#include "umbra/coordinator/run/products.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/transport.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The path of the RenderSettings prim that the run renders with: `given`, or
// the one that the stage names when `given` is empty. Fails with
// kInvalidArgument and contract::product::kNoSettingsMessage when neither names
// one.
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

// What the settings of one frame give the run: its products, those that the
// crop leaves out, and whether it is guided.
struct FrameSettings {
  // The products that the frame renders.
  std::vector<contract::product::RenderProduct> products;
  // The paths of the products that the crop leaves without a pixel.
  std::vector<std::string> outside_crop;
  // Whether the frame is guided.
  contract::product::PathGuiding guiding = contract::product::PathGuiding::kOff;
};

// Warns once, with one line, of each product in `outside`, which the crop of
// `request` leaves without a pixel in some frame. Says nothing when `outside`
// is empty.
void WarnOfOutsideCrop(const RunRequest& request,
                       const std::vector<std::string>& outside) {
  if (!request.crop.has_value()) {
    return;
  }
  for (const std::string& path : outside) {
    UMBRA_LOG_WARNING(kCluster,
                      "{}: the crop {} holds no pixel of it, so it does not "
                      "render in this run",
                      path, contract::product::CropText(*request.crop));
  }
}

// `outside`, with each of `paths` that it does not hold yet after it.
std::vector<std::string> AddOnce(std::vector<std::string> outside,
                                 std::vector<std::string> paths) {
  for (std::string& path : paths) {
    if (!std::ranges::contains(outside, path)) {
      outside.push_back(std::move(path));
    }
  }
  return outside;
}

// The products of frame `frame` of `request`, at that frame's time code, and
// whether it is guided. The RenderSettings prim is at `settings` on `stage`.
// Fails as reading the settings, ProductsOf or PathGuidingOf does.
std::expected<FrameSettings, Error> FrameProductsOf(
    const base::bridge::usd::Scene& stage, const std::string& settings,
    const RunRequest& request, base::quantity::FrameIndex frame) {
  const std::optional<base::quantity::TimeCode> time_code =
      request.time_codes.at(frame.Position());
  return stage
      .ReadSettings(settings, time_code,
                    {
                        .samples = contract::product::kSamplesPerPixelName,
                        .guiding = contract::product::kPathGuidingName,
                        .image_tile_order = {},
                    })
      .and_then([&](const base::bridge::usd::SettingsPrim& read)
                    -> std::expected<FrameSettings, Error> {
        auto products = ProductsOf(read, {
                                             .scene = request.scene,
                                             .directory = request.directory,
                                             .time_code = time_code,
                                             .crop = request.crop,
                                         });
        if (!products.has_value()) {
          return std::unexpected(products.error());
        }
        const auto guiding = PathGuidingOf(read);
        if (!guiding.has_value()) {
          return std::unexpected(guiding.error());
        }
        return FrameSettings{
            .products = std::move(products->products),
            .outside_crop = std::move(products->outside_crop),
            .guiding = *guiding,
        };
      });
}

// The image tile order of the run of `request`, from the RenderSettings prim at
// `settings` on `stage`, read at the time code of the run's first frame. Fails
// as reading the settings or ImageTileOrderOf does.
std::expected<contract::product::ImageTileOrder, Error> RunImageTileOrder(
    const base::bridge::usd::Scene& stage, const std::string& settings,
    const RunRequest& request) {
  const std::optional<base::quantity::TimeCode> time_code =
      request.time_codes.empty() ? std::nullopt : request.time_codes.front();
  return stage
      .ReadSettings(
          settings, time_code,
          {
              .samples = contract::product::kSamplesPerPixelName,
              .guiding = {},
              .image_tile_order = contract::product::kImageTileOrderName,
          })
      .and_then([](const base::bridge::usd::SettingsPrim& read) {
        return ImageTileOrderOf(read);
      });
}

// Reserves the product film of each product of the run, for the largest frame
// of that product. `products` holds the products of each frame. A product that
// only some frames have counts too. Logs the memory at info. Fails as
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

// The stage identity of `stage`, which that of each render node must equal
// (include/umbra/contract/stage_identity/stage_identity.h). The layers are read
// as a render node reads them (base::bridge::usd::UsedLayersOf).
std::expected<contract::stage_identity::StageIdentity, Error> IdentityOfStage(
    const base::bridge::usd::Scene& stage) {
  std::vector<contract::stage_identity::LayerSource> sources;
  for (base::bridge::usd::UsedLayer& layer : stage.UsedLayers()) {
    sources.push_back({
        .identifier = std::move(layer.identifier),
        .file = std::move(layer.file),
        .text = std::move(layer.text),
    });
  }
  return contract::stage_digest::IdentityOf(sources);
}

// Reads the products of every frame of `request` into `read`, and whether
// each frame is guided, from the RenderSettings prim at `read.settings` of
// `stage`. Warns of the products that the crop leaves out, and once of each
// product that umbra denoise cannot denoise (DenoiseWarnings). Fails as
// FrameProductsOf does.
std::expected<void, Error> ReadRunProducts(
    const base::bridge::usd::Scene& stage, const RunRequest& request,
    StageRead& read) {
  // The products that the crop leaves out of some frame, each once.
  std::vector<std::string> outside;
  for (base::quantity::FrameIndex frame;
       frame.Position() < request.time_codes.size(); ++frame) {
    auto products = FrameProductsOf(stage, read.settings, request, frame);
    if (!products.has_value()) {
      return std::unexpected(products.error());
    }
    read.products.push_back(std::move(products->products));
    read.guiding.push_back(products->guiding);
    outside = AddOnce(std::move(outside), std::move(products->outside_crop));
  }
  WarnOfOutsideCrop(request, outside);
  for (const std::string& warning :
       DenoiseWarnings(read.products, read.settings)) {
    UMBRA_LOG_WARNING(kCluster, "{}", warning);
  }
  return {};
}

// Opens the stage of `request`, reads what the run needs from it, and closes
// it. Fails as opening the stage, RunSettingsPath, ReadRunProducts,
// CheckGuidedFramesLearn, RunImageTileOrder and IdentityOfStage do.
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
  if (auto products = ReadRunProducts(*stage, request, read);
      !products.has_value()) {
    return std::unexpected(products.error());
  }
  if (auto learns =
          CheckGuidedFramesLearn(request, read.settings, read.guiding);
      !learns.has_value()) {
    return std::unexpected(learns.error());
  }
  const auto order = RunImageTileOrder(*stage, read.settings, request);
  if (!order.has_value()) {
    return std::unexpected(order.error());
  }
  read.image_tile_order = *order;
  read.time_codes_per_second = stage->time_codes_per_second();
  auto identity = IdentityOfStage(*stage);
  if (!identity.has_value()) {
    return std::unexpected(identity.error());
  }
  read.identity = *std::move(identity);
  return read;
}

// Which run `request` is, as its checkpoints record it. `read` is what was read
// of its stage.
checkpoint::CheckpointIdentity RunIdentityOf(const RunRequest& request,
                                             const StageRead& read) {
  return {
      .build = request.checkpoints.has_value() ? request.checkpoints->build
                                               : base::core::Build{},
      .scene = checkpoint::CanonicalScenePath(request.scene),
      .settings = read.settings,
      .kind = request.kind,
      .layers = read.identity.layers,
      .color_config = read.identity.color_config,
  };
}

// The checkpoints of the run of `request`, which starts at `start`. `read` is
// what was read of its stage. `clock` times them. Null when the request asks
// for none.
std::unique_ptr<Checkpoints> CheckpointsOf(
    const RunRequest& request, const StageRead& read, const RunStartAt& start,
    const network::protocol::Clock& clock) {
  if (!request.checkpoints.has_value()) {
    return nullptr;
  }
  return std::make_unique<Checkpoints>(
      request.directory, RunIdentityOf(request, read),
      request.checkpoints->interval, clock, start.Checkpoints());
}

// What each render node is told of the run of `request`. `read` is what was
// read of its stage.
network::protocol::RunMessage RunMessageOf(const RunRequest& request,
                                           const StageRead& read) {
  return {
      .scene = request.scene,
      .settings = read.settings,
      .kind = request.kind,
      .image_tile_order = read.image_tile_order,
      .time_codes = request.time_codes,
      .crop = request.crop,
  };
}

}  // namespace

std::expected<RunFigures, Error> Coordinate(
    network::transport::Listener& listener, const RunRequest& request,
    const network::protocol::Clock& clock) {
  // From now on, each render node that connects is greeted, and waits for the
  // run. Opening the stage may take longer than a render node waits for a
  // greeting.
  Members members(listener, clock);
  // The user may cancel from now on too. The prompt goes away as the run ends.
  CancelConfirmation confirmation;
  std::optional<CancelWatch> watch;
  if (request.control != nullptr) {
    watch.emplace(*request.control, confirmation, clock);
  }
  // ReadStage closes the stage once read, before the run begins.
  auto read = ReadStage(request);
  if (!read.has_value()) {
    return std::unexpected(read.error());
  }
  auto product_films = ReserveFilms(read->products);
  if (!product_films.has_value()) {
    return std::unexpected(product_films.error());
  }
  auto start = StartOf(request, read->products, RunIdentityOf(request, *read));
  if (!start.has_value()) {
    return std::unexpected(start.error());
  }
  LogCheckpointSpace(request, read->products, *start);
  auto checkpoints = CheckpointsOf(request, *read, *start, clock);
  members.Begin(RunMessageOf(request, *read), read->identity);
  // The rounds of the frames look for a cancel from here on.
  watch.reset();
  return Run(request, *read, members, *std::move(product_films), clock,
             *std::move(start), std::move(checkpoints), confirmation)
      .Render();
}

}  // namespace umbra::coordinator::run
