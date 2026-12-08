// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator runs a distributed render. What it does, and why a
// fold of the partial films is the image of every pass rendered, is in
// include/umbra/coordinator/coordinator.h.
//
// 0. Start accepting render nodes (Members, members.h) before anything
//    slow: each that connects is greeted at once, and waits for its run,
//    so that none gives up on a welcome while the stage opens.
// 1. Open the stage, with every payload loaded as a render node loads it,
//    find the RenderSettings prim the render uses, and compute the stage's
//    identity: the digests of the layers it used, read as the render
//    delegate reads a render node's, and of the color configuration.
// 2. Read the settings at every frame's time code, and reserve each
//    product's two films (FilmFold) for its largest frame: the floats of
//    the planes of the vars a device renders, as the render delegate lays
//    them out (render::LayoutOf, device::PlanFilm).
// 3. Begin the run among the render nodes: each that connected, or
//    connects, is sent the run, with the frame in progress, and its join is
//    accepted when its identity is the coordinator's, refused otherwise.
//    Without a cluster, a run with no render node in it or joining fails
//    once the one it counts on has ended (RunRequest::awaited).
// 4. For each frame: read the settings at its time code and convert their
//    products; give each a ledger of passes and a progress line. Announce
//    the frame with its products' paths to every render node, and to each
//    as it is accepted, then answer each block request, whichever render
//    node's, from the oldest product with passes to hand out, returned
//    passes first, a block sized by the render node's rate on the product and
//    its T, which the block carries, or of one pass per device that fit the
//    frame (kCommitted) without a rate; a request the frame has none left
//    for waits. Let each film due go once its product's films are free
//    (kFilmReady, kFilmSend), and fold it chunk by chunk as it arrives,
//    timing the folds; once whole, its passes are no more its render
//    node's to hold, and the rate is measured from it, and its cost, from
//    its grant to now, with the time its folds took.
//    Once a product holds every pass, send every render node an empty
//    block of it, which ends that product alone, and one that joined
//    later as it asks, and answer the requests that waited. Until every product
//    holds every pass. Rates carry from frame to frame. A product's films
//    start on the frame only once the frame before's write has freed them
//    (FilmRelease): until then its films due wait, and the loop looks again
//    at each round. Count each heartbeat's finished passes and each film
//    folded into the product frame's progress, and show the oldest product
//    frame not yet whole: its line and, on the display, its film, copied
//    after each fold.
// 4a. Choose each render node's T (film_interval.h) as one of its films
//    changes its cost, and every render node's as one joins or leaves the
//    run; log at debug each T that changes.
// 4b. At each round, Members loses the render nodes that are silent and
//    those whose connection closed. A render node heard is not judged by
//    its films: a device that fails makes it leave, and one slow to render
//    is waited for. A render node lost, or that leaves (kLeave), is
//    removed: the passes it held return to their ledgers, its film arriving
//    is dropped and the next film let go, its unsent passes leave the
//    progress, and the requests that waited are answered again. Without a
//    render node left, wait for one with a cluster, fail without.
// 4c. Once every render node in the run, none joining, has committed the
//    frame and none has a device it fits, fail the run, naming the frame:
//    none of them would ask for a pass of it.
// 5. Once every product of the frame holds every pass, wait for the frame
//    before's write to end, then write this frame on a thread of its own
//    (FrameWrite) while the next frame is announced and renders: denoise
//    each product with a denoised var on the host, from the color, albedo
//    and normal planes of its film, write its file from its film's planes
//    where they lie, and free its films. The write's thread is the only
//    user of the denoiser, one write at a time. A product that cannot be
//    written ends the write there, its films and those of the products
//    after it still held: the loop finds it at its next round, reports no
//    such frame, writes the checkpoint of that frame and fails the run.
// 6. Keep the figures each render node sends of each frame (kFigures, or
//    with a clean kLeave), and what the coordinator measured of each over
//    the frame: the passes and films folded, the bytes received, the rate,
//    the passes returned, and whether it was lost or left. Once a frame's
//    write has ended and every render node of it still in the run has sent
//    its figures, which the loop looks at each round, or at the latest once
//    the next frame has rendered, report the frame (FrameReport): its
//    summary line, its hints, and the request's frame_ended.
// 7. Once the last write has ended, end the run (kEnd) for every render
//    node accepted, wait for their figures of the last frame, at most
//    kSilence of the clock, report it, log the cluster map
//    (include/umbra/coordinator/cluster_map.h), then each finding of the
//    run's hints once, and close every connection.

#include "umbra/coordinator/coordinator.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "checkpoints.h"
#include "film_display.h"
#include "members.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/cancel_confirmation.h"
#include "umbra/coordinator/cluster_map.h"
#include "umbra/coordinator/film_fold.h"
#include "umbra/coordinator/film_interval.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/coordinator/pass_ledger.h"
#include "umbra/coordinator/product_progress.h"
#include "umbra/coordinator/products.h"
#include "umbra/core/error.h"
#include "umbra/core/io_wait.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/core/system_figures.h"
#include "umbra/core/thread_setup.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/ext/usd/scene.h"
#include "umbra/ext/usd/settings_prim.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/buffer_layout.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/denoiser.h"
#include "umbra/render/display.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/frame_summary.h"
#include "umbra/render/hints.h"
#include "umbra/render/product_file.h"
#include "umbra/render/render_product.h"
#include "umbra/render/render_vars.h"
#include "umbra/render/stage_identity.h"
#include "umbra/resume/checkpoint_file.h"
#include "umbra/resume/resume.h"

namespace umbra::coordinator {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The rate of each render node on each product, in passes per second, by
// the render node's number and the product's index in the RenderSettings'
// order: kept from frame to frame, so that a product frame starts from
// the rate of the same product at the frame before.
using Rates = std::map<std::pair<std::uint32_t, std::uint32_t>, double>;

// What sizes the render nodes' blocks: their rates, and the clock that
// times their films; each render node's T is its own (Member).
struct Pace {
  // Kept from frame to frame.
  Rates rates;
  // Outlives the run.
  const remote::Clock* clock;
};

// The number a product frame's progress counts the passes of the
// checkpoint it resumes from under: no render node's, which number from 1.
constexpr std::uint32_t kCheckpointNode = 0;

// A failure of the run with the render node: kUnavailable with `message`.
Error Lost(std::string_view message) {
  return {ErrorCode::kUnavailable, std::string(message)};
}

// What was wrong with a message of an accepted render node, which loses
// that render node and not the run (see Losses and leaving in
// include/umbra/coordinator/coordinator.h): the reason its loss gives.
using Fault = std::string;

// One product frame on the coordinator: its ledger of passes, and its
// films, into which the partial films fold.
struct ProductFilm {
  // The product, as written.
  render::RenderProduct product;
  // The sources and channels of the render buffers of its layout
  // (render::LayoutOf), in order: its vars' first, then the denoise's
  // inputs.
  std::vector<render::BufferSlot> slots;
  // How its film lays out the planes of the slots a device renders, in
  // their order.
  device::FilmLayout layout;
  // Where each of its passes is: not yet handed out, held by a render
  // node, returned, or folded; made with the product.
  std::unique_ptr<PassLedger> ledger;
  // Its two films, reserved for the run; null until the frame starts.
  FilmFold* UMBRA_NULLABLE fold = nullptr;
  // The checkpoint's product it resumes from, which holds some of its
  // passes; null for a product frame rendered from nothing.
  const render::CheckpointProduct* UMBRA_NULLABLE resumed = nullptr;
  // What has been folded, its file, frame and product.
  ProductFrameFigures figures;
  // The passes of the partial film arriving, from its header: one at a
  // time per product (FilmFold).
  device::PassRanges arriving;
  // When the film granted last was let go (kFilmSend), on the
  // coordinator's clock, and the time its chunks took to fold so far:
  // what its cost is measured from once it is whole
  // (include/umbra/coordinator/film_interval.h).
  std::chrono::steady_clock::time_point granted;
  std::chrono::duration<double> folding{0.0};
  // Whether every render node has been told that it has no pass left,
  // every pass of it folded: an empty block of it went to each.
  enum class Told : std::uint8_t { kNo, kYes };
  Told ended = Told::kNo;
  // Where each render node's next rate on the product is measured from,
  // by its number: when its first block was handed, then when its last
  // film arrived whole; none before its first block.
  std::map<std::uint32_t, std::chrono::steady_clock::time_point> since;
  // Its "Rendering <file>" phase, and the progress that counts into it,
  // from the frame's start.
  std::unique_ptr<core::ProgressPhase> phase;
  ProductProgress progress;

  // Whether every pass of the product is folded.
  [[nodiscard]] bool IsDone() const {
    return fold != nullptr &&
           fold->folded().passes() >= product.samples_per_pixel;
  }
};

// The film of `product`, the `index`th product of frame `frame`, ready to
// hand out; its films are given when the frame starts. Fails with
// kInvalidArgument when the product has no film layout (device::PlanFilm):
// more vars than a film holds, or more samples per pixel than it counts.
std::expected<std::unique_ptr<ProductFilm>, Error> FilmOf(
    render::RenderProduct product, std::uint32_t frame, std::size_t index) {
  auto film = std::make_unique<ProductFilm>();
  film->product = std::move(product);
  film->slots = render::LayoutOf(film->product).slots;
  std::vector<device::FilmVar> planes;
  for (const render::BufferSlot& slot : film->slots) {
    if (const auto rendered = render::RenderVarOf(slot.source).rendered) {
      planes.push_back({
          .source = *rendered,
          .pixels = {},
          .channels = slot.channels,
          .fold = slot.fold,
      });
    }
  }
  device::FrameParameters parameters;
  parameters.image = render::ImageOf(film->product);
  parameters.samples_per_pixel = film->product.samples_per_pixel;
  parameters.vars = planes;
  const auto planned = device::PlanFilm(parameters);
  if (!planned.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("{}: more vars than a film holds, or more samples per "
                    "pixel than it counts ({})",
                    film->product.file, device::kMostSamplesCounted)));
  }
  film->layout = *planned;
  film->ledger = std::make_unique<PassLedger>(film->product.samples_per_pixel);
  film->figures.file = film->product.file;
  film->figures.frame = frame;
  film->figures.product = static_cast<std::uint32_t>(index);
  return film;
}

// The films of `products`, those of frame `frame`, in their order; fails as
// FilmOf does.
std::expected<std::vector<std::unique_ptr<ProductFilm>>, Error> FilmsOf(
    std::vector<render::RenderProduct> products, std::uint32_t frame) {
  std::vector<std::unique_ptr<ProductFilm>> films;
  for (std::size_t index = 0; index < products.size(); ++index) {
    auto film = FilmOf(std::move(products.at(index)), frame, index);
    if (!film.has_value()) {
      return std::unexpected(film.error());
    }
    films.push_back(*std::move(film));
  }
  return films;
}

// The pixels of `product`'s data window.
std::size_t PixelsOf(const render::RenderProduct& product) {
  return static_cast<std::size_t>(product.window.width()) *
         static_cast<std::size_t>(product.window.height());
}

// One plane of a product frame's film: the slot of the render buffer it
// holds, by its index among the product's slots, and where it lies.
struct SlotPlane {
  std::size_t slot = 0;
  device::FilmPlane plane;
};

// The planes of `film`'s film, one per slot a device renders, in order.
std::vector<SlotPlane> PlanesOf(const ProductFilm& film) {
  std::vector<SlotPlane> planes;
  std::size_t plane = 0;
  for (std::size_t slot = 0; slot < film.slots.size(); ++slot) {
    if (render::RenderVarOf(film.slots.at(slot).source).rendered.has_value()) {
      planes.push_back({.slot = slot, .plane = film.layout.storage.at(plane)});
      ++plane;
    }
  }
  return planes;
}

// The name a checkpoint gives the var of the `slot`th render buffer of
// `film`'s product, as the render delegate's does: its var's, or, for an
// input of the denoise that no var holds, its AOV's.
std::string CheckpointVarName(const ProductFilm& film, std::size_t slot) {
  return slot < film.product.vars.size()
             ? film.product.vars.at(slot).name
             : std::string(
                   render::RenderVarOf(film.slots.at(slot).source).name);
}

// Keeps in `out` the count plane and the vars' planes of `film`'s product
// frame from `folded`, its current film; zeros when `folded` is empty, a
// film of no pass.
void KeepPlanes(const ProductFilm& film, std::span<const float> folded,
                render::CheckpointProduct& out) {
  const std::size_t pixels = PixelsOf(film.product);
  out.samples = std::vector<float>(pixels, 0.0F);
  if (!folded.empty()) {
    std::ranges::copy(folded.first(pixels), out.samples.begin());
  }
  for (const SlotPlane& plane : PlanesOf(film)) {
    const std::size_t floats = pixels * plane.plane.channels;
    render::CheckpointVar& var = out.vars.emplace_back(render::CheckpointVar{
        .name = CheckpointVarName(film, plane.slot),
        .channels = plane.plane.channels,
        .means = std::vector<float>(floats, 0.0F),
    });
    if (!folded.empty()) {
      std::ranges::copy(
          folded.subspan(static_cast<std::size_t>(plane.plane.offset), floats),
          var.means.begin());
    }
  }
}

// `film`'s product frame as a checkpoint holds it: its current film, with
// the passes folded into it, read between two folds; the checkpoint's it
// resumes from, when its films have not started yet; no pass otherwise.
render::CheckpointProduct CheckpointProductOf(const ProductFilm& film) {
  const render::RenderProduct& product = film.product;
  render::CheckpointProduct out{
      .file = product.file,
      .resolution = product.resolution,
      .data_origin = {product.window.x_min, product.window.y_min},
      .data_size = {product.window.width(), product.window.height()},
      .samples_per_pixel = product.samples_per_pixel,
      .ranges = {},
      .samples = {},
      .vars = {},
  };
  if (film.fold == nullptr && film.resumed != nullptr) {
    out.ranges = film.resumed->ranges;
    out.samples = film.resumed->samples;
    out.vars = film.resumed->vars;
    return out;
  }
  std::span<const float> folded;
  if (film.fold != nullptr) {
    out.ranges = film.fold->folded();
    folded = film.fold->film();
  }
  KeepPlanes(film, out.ranges.passes() > 0 ? folded : std::span<const float>(),
             out);
  return out;
}

// The checkpoint of the frame at `time_code`, whose product frames are
// `films`, as CheckpointProductOf takes each.
render::CheckpointFrame CheckpointOf(
    std::optional<double> time_code,
    const std::vector<std::unique_ptr<ProductFilm>>& films) {
  render::CheckpointFrame frame{
      .frame = time_code,
      .products = {},
      .files = {},
  };
  for (const std::unique_ptr<ProductFilm>& film : films) {
    frame.products.push_back(CheckpointProductOf(*film));
  }
  return frame;
}

// A refusal to resume, for `why`: kFailedPrecondition, which Coordinate
// gives for nothing else, "the checkpoint cannot be resumed: <why>".
Error NotResumable(std::string_view why) {
  return {ErrorCode::kFailedPrecondition,
          std::format("the checkpoint cannot be resumed: {}", why)};
}

// The passes `frame`, a frame of a checkpoint, holds of each of its
// products, as the resume line says them: "4 of the 6 passes of
// beauty.0002.exr, 1 of the 3 passes of second.0002.exr"; a product whose
// file is not named yet is named by its index in the render settings.
std::string HeldPasses(const render::CheckpointFrame& frame) {
  std::string held;
  for (std::size_t index = 0; index < frame.products.size(); ++index) {
    const render::CheckpointProduct& product = frame.products.at(index);
    held += std::format(
        "{}{} of the {} passes of {}", index == 0 ? "" : ", ",
        product.ranges.passes(), product.samples_per_pixel,
        product.file.empty() ? std::format("product {}", index) : product.file);
  }
  return held;
}

// Has `film` resume from `resumed`, a product of the checkpoint: its ledger
// hands out only the passes the checkpoint lacks, and its films start from
// the checkpoint's (ResumedFilmOf). A product of no pass in the checkpoint
// renders from nothing. Fails with kInvalidArgument, naming the product,
// when `resumed` is not its product, as NotResumable: another file, samples
// per pixel or data window, or other vars, or no count per pixel.
std::expected<void, Error> Resume(ProductFilm& film,
                                  const render::CheckpointProduct& resumed) {
  if (resumed.ranges.passes() == 0) {
    return {};
  }
  const render::RenderProduct& product = film.product;
  const std::vector<SlotPlane> planes = PlanesOf(film);
  const std::size_t pixels = PixelsOf(product);
  const std::array<std::int32_t, 2> size{
      product.window.width(),
      product.window.height(),
  };
  bool matches =
      resumed.file == product.file &&
      resumed.samples_per_pixel == product.samples_per_pixel &&
      resumed.data_size == size && resumed.samples.size() == pixels &&
      resumed.vars.size() == planes.size() &&
      (resumed.ranges.ranges().empty() ||
       resumed.ranges.ranges().back().end <= product.samples_per_pixel);
  for (std::size_t index = 0; matches && index < planes.size(); ++index) {
    const render::CheckpointVar& var = resumed.vars.at(index);
    const device::FilmPlane& plane = planes.at(index).plane;
    matches = var.channels == plane.channels &&
              var.means.size() == pixels * plane.channels;
  }
  if (!matches) {
    return std::unexpected(NotResumable(
        std::format("its product {} is not the scene's: its file, samples, "
                    "data window or vars changed",
                    product.file)));
  }
  film.resumed = &resumed;
  film.ledger =
      std::make_unique<PassLedger>(product.samples_per_pixel, resumed.ranges);
  return {};
}

// The film `film`, resumed, starts from: the checkpoint's counts in the
// count plane, and the means of its vars, each in its plane.
std::vector<float> ResumedFilmOf(const ProductFilm& film) {
  std::vector<float> floats(static_cast<std::size_t>(film.layout.floats), 0.0F);
  std::ranges::copy(film.resumed->samples, floats.begin());
  const std::vector<SlotPlane> planes = PlanesOf(film);
  for (std::size_t index = 0; index < planes.size(); ++index) {
    const std::vector<float>& means = film.resumed->vars.at(index).means;
    std::ranges::copy(
        means, floats.begin() +
                   static_cast<std::ptrdiff_t>(planes.at(index).plane.offset));
  }
  return floats;
}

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

// The films of the products of the frame at `time_code`, frame `frame` of
// `request`, whose RenderSettings prim on `stage` is at `settings`; fails
// as reading the settings, ProductsOf or FilmsOf does.
std::expected<std::vector<std::unique_ptr<ProductFilm>>, Error> FrameFilmsOf(
    const ext::usd::Scene& stage, const std::string& settings,
    const RunRequest& request, std::uint32_t frame) {
  const std::optional<double> time_code = request.frames.at(frame);
  return stage.ReadSettings(settings, time_code, render::kSamplesPerPixelName)
      .and_then([&](const ext::usd::SettingsPrim& read) {
        return ProductsOf(read, {
                                    .scene = request.scene,
                                    .directory = request.directory,
                                    .frame = time_code,
                                });
      })
      .and_then([&](std::vector<render::RenderProduct> made) {
        return FilmsOf(std::move(made), frame);
      });
}

// Reserves the two films of each product of `request`, for its largest
// frame over every frame of the run: the products are those of the
// RenderSettings prim at `settings` on `stage`, by their index, a product
// that some frames lack included. Logs the memory reserved at info. Fails
// as FrameFilmsOf does, and with kOutOfRange when the memory cannot be
// had.
std::expected<std::vector<FilmFold>, Error> ReserveFilms(
    const ext::usd::Scene& stage, const std::string& settings,
    const RunRequest& request) {
  std::vector<std::uint64_t> largest;
  for (std::size_t frame = 0; frame < request.frames.size(); ++frame) {
    const auto films = FrameFilmsOf(stage, settings, request,
                                    static_cast<std::uint32_t>(frame));
    if (!films.has_value()) {
      return std::unexpected(films.error());
    }
    largest.resize(std::max(largest.size(), films->size()), 0);
    for (std::size_t index = 0; index < films->size(); ++index) {
      largest.at(index) =
          std::max(largest.at(index), films->at(index)->layout.floats);
    }
  }
  std::vector<FilmFold> folds;
  std::uint64_t bytes = 0;
  for (const std::uint64_t floats : largest) {
    auto fold = FilmFold::Reserve(floats);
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

// Which products' films a frame being written still holds: the films of
// a product are free for the next frame's folds once its frame's film is in
// its file. A write that fails frees no film it did not write, so that the
// frame stays in the run's films, for its checkpoint. Thread-safe.
class FilmRelease {
 public:
  // Nothing held.
  FilmRelease() = default;
  // The films of `products` products held until released.
  explicit FilmRelease(std::size_t products) : held_(products, Films::kHeld) {}

  // Whether the films of the `index`th product are free.
  [[nodiscard]] bool IsFree(std::size_t index) const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return index >= held_.size() || held_.at(index) == Films::kFree;
  }

  // Whether every product's films are free: every product of its frame is
  // in its file. Never, once the write has failed.
  [[nodiscard]] bool IsAllFree() const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return std::ranges::all_of(
        held_, [](Films films) { return films == Films::kFree; });
  }

  // Frees the films of the `index`th product, one of the frame's, held.
  void Free(std::size_t index) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    UMBRA_ASSERT(index < held_.size(),
                 "a write frees the films of its own frame's products only");
    UMBRA_ASSERT(held_.at(index) == Films::kHeld,
                 "a write frees a product's films once, as its file is "
                 "written: freed before, the next frame would fold into "
                 "films not yet in their file");
    held_.at(index) = Films::kFree;
  }

 private:
  // Whether a product's films are held.
  enum class Films : std::uint8_t { kHeld, kFree };
  mutable std::mutex mutex_;
  // One per product, by index.
  std::vector<Films> held_ UMBRA_GUARDED_BY(mutex_);
};

// The figures the render nodes sent, by frame and render node, until the
// frame's report takes them.
class FrameBook {
 public:
  // Keeps `figures`, of render node `number`.
  void Keep(std::uint32_t number, remote::RenderNodeFigures figures) {
    const std::uint32_t frame = figures.frame;
    figures_.insert_or_assign({frame, number}, std::move(figures));
  }

  // Whether render node `number` has sent its figures of frame `frame`.
  [[nodiscard]] bool Has(std::uint32_t frame, std::uint32_t number) const {
    return figures_.contains({frame, number});
  }

  // The figures of frame `frame` of render node `number`, which it keeps
  // no more; none when it sent none.
  [[nodiscard]] std::optional<remote::RenderNodeFigures> Take(
      std::uint32_t frame, std::uint32_t number) {
    const auto found = figures_.find({frame, number});
    if (found == figures_.end()) {
      return std::nullopt;
    }
    remote::RenderNodeFigures figures = std::move(found->second);
    figures_.erase(found);
    return figures;
  }

 private:
  std::map<std::pair<std::uint32_t, std::uint32_t>, remote::RenderNodeFigures>
      figures_;
};

// What the run does between two rounds of a frame's loop: reports the frame
// before, once it is over. Fails when that frame could not be written, with
// the write's error.
using Settle = std::function<std::expected<void, Error>()>;

// What a frame shares with its run: the two films of each product, by
// index, reserved for the run, which of them the frame before's write
// still holds, what sizes the blocks from frame to frame, whether render
// nodes may join from a cluster, which the run then waits for once it has
// none, and whether the one it counts on without a cluster may still join,
// what asks the run to stop, if anything, and what confirms its
// cancel, its checkpoints, if any,
// where the render nodes' figures go, and what the run does between two
// rounds.
struct FrameShares {
  std::vector<FilmFold>* folds;
  const FilmRelease* previous;
  Pace* pace;
  Cluster cluster;
  const RenderNodeAwaited* awaited;
  render::RunControl* UMBRA_NULLABLE control;
  CancelConfirmation* confirmation;
  Checkpoints* UMBRA_NULLABLE checkpoints;
  FrameBook* book;
  const Settle* settle;
};

// How a frame's hand-out ended, when it did not fail.
enum class FrameEnd : std::uint8_t {
  // Every product holds every pass: the frame can be written.
  kRendered,
  // The run was asked to suspend, and every render node has left, or is
  // lost, its films folded.
  kSuspended,
  // The run was asked to cancel.
  kCancelled,
  // The last render node was lost, or left, without a cluster to wait on:
  // the run fails, as FrameRun::abandoned() says.
  kAbandoned,
};

// Whether a render node gone from the run was lost, or left.
enum class Loss : std::uint8_t { kLost, kLeft };

// One frame of the run, as the coordinator hands it out and folds it.
class FrameRun {
 public:
  // Frame `frame` of `films`, announced as `announced`, rendered by the
  // render nodes of `members`, its products' films given from `shares`'
  // folds as each is freed, its blocks sized by, and its rates measured
  // into, `shares`' pace, shown on `display`, if any; all outlive it.
  // NOLINTNEXTLINE(readability-function-size): the frame's inputs, each its
  // own.
  FrameRun(
      const remote::FrameAnnouncement& announced UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<std::unique_ptr<ProductFilm>>& films
          UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const FrameShares& shares,
      render::Display* UMBRA_NULLABLE display UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(announced.frame),
        announced_(&announced),
        members_(&members),
        films_(&films),
        folds_(shares.folds),
        previous_(shares.previous),
        pace_(shares.pace),
        cluster_(shares.cluster),
        awaited_(shares.awaited),
        control_(shares.control),
        confirmation_(shares.confirmation),
        checkpoints_(shares.checkpoints),
        book_(shares.book),
        settle_(shares.settle),
        display_(display) {}

  // Hands out and folds the frame's passes until every product holds
  // every pass, showing them meanwhile, and announcing the frame to each
  // render node that joins, and writing the periodic checkpoint when it is
  // due; or until the run is asked to stop, or has no render node left
  // without a cluster.
  [[nodiscard]] std::expected<FrameEnd, Error> Run() {
    StartTakingLive();
    while (true) {
      const auto ended = Round();
      if (!ended.has_value()) {
        return std::unexpected(ended.error());
      }
      if (ended->has_value()) {
        return **ended;
      }
    }
  }

  // Why the run has no render node left, once it is abandoned
  // (FrameEnd::kAbandoned): kUnavailable, naming the last render node.
  [[nodiscard]] const std::optional<Error>& abandoned() const
      UMBRA_LIFETIMEBOUND {
    return abandoned_;
  }

  // The render nodes that took part in the frame, in the order they
  // joined, with what the coordinator measured of each, once the frame has
  // run: their figures are the report's to add.
  [[nodiscard]] std::vector<RenderNodeFrame> Result() {
    std::vector<RenderNodeFrame> nodes;
    for (const Member* const member : members_->accepted()) {
      const auto taking = taking_.find(member->figures.number);
      if (taking == taking_.end()) {
        continue;
      }
      if (taking->second.open == Open::kYes) {
        StopTaking(*member, taking->second);
      }
      RenderNodeFrame& node = nodes.emplace_back();
      node.number = member->figures.number;
      node.host = member->figures.host;
      node.devices = member->figures.devices;
      node.fit = FitOf(*member);
      node.measures = taking->second.measures;
      node.lost =
          taking->second.loss == Loss::kLost && !taking->second.gone.empty()
              ? RenderNodeFrame::Lost::kYes
              : RenderNodeFrame::Lost::kNo;
      node.gone = taking->second.gone;
    }
    return nodes;
  }

 private:
  // Whether a render node's measures of the frame are still being taken.
  enum class Open : std::uint8_t { kNo, kYes };

  // What the coordinator measures of a render node over the frame.
  struct Taking {
    // Its connection's received bytes and link as the frame started for it.
    std::uint64_t received = 0;
    std::optional<cluster::LinkFigures> link;
    // The measures so far, and the passes and times its rate is of.
    NodeMeasures measures;
    std::uint64_t rated_passes = 0;
    double rated_seconds = 0.0;
    // The T of the blocks handed to it, in seconds, summed, and those
    // blocks; the costs of its films folded and of their folds, in seconds,
    // summed, and those films.
    double interval_seconds = 0.0;
    std::uint64_t blocks = 0;
    double film_seconds = 0.0;
    double fold_seconds = 0.0;
    std::uint64_t films_timed = 0;
    // Whether it is still measured, and whether it was lost or left, and
    // why, once it went.
    Open open = Open::kYes;
    Loss loss = Loss::kLost;
    std::string gone;
  };

  // Starts measuring each render node in the run over the frame.
  void StartTakingLive() {
    for (const Member* const member : members_->accepted()) {
      if (member->IsLive()) {
        StartTaking(*member);
      }
    }
  }

  // One round of Run: does what the run does between two rounds, starts
  // what it can, ends the frame when it is done
  // or stops, and acts on the next event among the render nodes. Gives how
  // the frame ended, when it did; none while it goes on.
  [[nodiscard]] std::expected<std::optional<FrameEnd>, Error> Round() {
    if (auto begun = BeginRound(); !begun.has_value()) {
      return std::unexpected(begun.error());
    }
    if (std::ranges::all_of(*films_,
                            [](const auto& film) { return film->IsDone(); })) {
      return FrameEnd::kRendered;
    }
    if (const std::optional<FrameEnd> stopped = Stop(); stopped.has_value()) {
      return stopped;
    }
    AbandonIfTheAwaitedIsGone();
    if (abandoned_.has_value()) {
      return FrameEnd::kAbandoned;
    }
    CheckpointIfDue();
    if (auto heard = Listen(); !heard.has_value()) {
      return std::unexpected(heard.error());
    }
    if (abandoned_.has_value()) {
      return FrameEnd::kAbandoned;
    }
    if (auto fits = CheckSomeDeviceFits(); !fits.has_value()) {
      return std::unexpected(fits.error());
    }
    return std::nullopt;
  }

  // Fails with kResourceExhausted, naming the frame, once every live render
  // node has committed it with no device that fits (a fit of 0; one not
  // known yet is none); not while one joins, which may fit it, nor while the
  // run stops, its render nodes leaving.
  [[nodiscard]] std::expected<void, Error> CheckSomeDeviceFits() const {
    if (IsStopping() || !members_->HasLive() || members_->HasJoining()) {
      return {};
    }
    const auto unfit = [](const Member* member) {
      return !member->IsLive() || member->fit == 0U;
    };
    if (!std::ranges::all_of(members_->accepted(), unfit)) {
      return {};
    }
    return std::unexpected(Error(
        ErrorCode::kResourceExhausted,
        std::format("{} fits no device of any render node in the run: every "
                    "device sat it out, its memory too small for the frame's "
                    "render data",
                    announced_->time_code.has_value()
                        ? std::format("frame {}", *announced_->time_code)
                        : std::string("the frame at the default time"))));
  }

  // Begins a round: does what the run does between two rounds, moves the
  // display and the progress lines on, and starts the films freed; fails as
  // those do.
  [[nodiscard]] std::expected<void, Error> BeginRound() {
    if (auto settled = (*settle_)(); !settled.has_value()) {
      return settled;
    }
    Advance();
    return StartFree();
  }

  // Acts on the next event among the render nodes, waiting a moment for
  // one; fails as Members::Next does.
  [[nodiscard]] std::expected<void, Error> Listen() {
    const auto event = members_->Next();
    if (!event.has_value()) {
      return std::unexpected(event.error());
    }
    Handle(*event);
    return {};
  }

  // Acts on what the run was asked: takes the interrupts counted since
  // the last round, which may confirm a cancel
  // (include/umbra/coordinator/cancel_confirmation.h); a cancel ends the
  // frame at once; a suspend, the first time, asks every render node to
  // stop (kStop), and ends the frame once none is left, every film it sent
  // folded. None while the frame goes on.
  [[nodiscard]] std::optional<FrameEnd> Stop() {
    if (control_ != nullptr) {
      confirmation_->Look(*control_, (*pace_->clock)());
    }
    const render::RunStop asked =
        control_ != nullptr ? control_->requested() : render::RunStop::kNone;
    if (asked == render::RunStop::kCancel) {
      return FrameEnd::kCancelled;
    }
    if (asked != render::RunStop::kSuspend) {
      return std::nullopt;
    }
    if (suspending_ == Suspending::kNo) {
      StartSuspending();
    }
    if (members_->HasLive()) {
      return std::nullopt;
    }
    return FrameEnd::kSuspended;
  }

  // Starts suspending the run: no block goes out from now on, the
  // requests that waited are dropped, and every render node is asked to
  // stop (kStop).
  void StartSuspending() {
    suspending_ = Suspending::kYes;
    waiting_requests_.clear();
    UMBRA_LOG_INFO(kCluster,
                   "Suspending: each render node sends its films and leaves");
    for (Member* const member : members_->accepted()) {
      if (member->IsLive()) {
        members_->SendEmpty(*member, MessageKind::kStop);
      }
    }
  }

  // Abandons the run when it waits for a render node that will never
  // come: without a cluster, with none in the run and none joining it, the
  // one it counts on is gone (RunRequest::awaited). A render node that
  // ends before it joins closes no connection the coordinator holds, so
  // nothing else tells it.
  void AbandonIfTheAwaitedIsGone() {
    if (cluster_ == Cluster::kYes || abandoned_.has_value() ||
        *awaited_ == nullptr || members_->HasLive() || members_->HasJoining() ||
        (*awaited_)() == Awaited::kMayJoin) {
      return;
    }
    abandoned_ = Lost(
        "no render node is left to join the run: the one it started ended "
        "without joining it");
  }

  // Whether the run has been asked to stop, suspended or cancelled.
  [[nodiscard]] bool IsStopping() const {
    return control_ != nullptr &&
           control_->requested() != render::RunStop::kNone;
  }

  // Writes the periodic checkpoint, when it is due, from the frame's
  // films, read between two folds: only once the frame before is written
  // whole, so that the checkpoint holds every frame not in its files.
  void CheckpointIfDue() {
    if (checkpoints_ == nullptr || !previous_->IsAllFree() ||
        !checkpoints_->IsDue()) {
      return;
    }
    checkpoints_->WriteLater(CheckpointOf(announced_->time_code, *films_));
  }

  // Starts measuring `member` over the frame, unless it is already.
  void StartTaking(const Member& member) {
    const cluster::Connection& connection = *member.link.control;
    taking_.try_emplace(member.figures.number,
                        Taking{
                            .received = connection.figures().received_bytes,
                            .link = connection.link(),
                            .measures = {},
                            .rated_passes = 0,
                            .rated_seconds = 0.0,
                            .interval_seconds = 0.0,
                            .blocks = 0,
                            .film_seconds = 0.0,
                            .fold_seconds = 0.0,
                            .films_timed = 0,
                            .open = Open::kYes,
                            .loss = Loss::kLost,
                            .gone = {},
                        });
  }

  // Stops measuring `member`, `taking`'s: what crossed its connection
  // since the frame started for it.
  static void StopTaking(const Member& member, Taking& taking) {
    const cluster::Connection& connection = *member.link.control;
    NodeMeasures& measures = taking.measures;
    measures.received_bytes =
        connection.figures().received_bytes - taking.received;
    if (const auto link = connection.link(); link.has_value()) {
      const cluster::LinkFigures before = taking.link.value_or(*link);
      measures.segments_sent = link->segments_sent - before.segments_sent;
      measures.segments_retransmitted =
          link->segments_retransmitted - before.segments_retransmitted;
      measures.receive_buffer_ceiling = link->receive_buffer_ceiling;
    }
    if (taking.rated_seconds > 0.0) {
      measures.rate =
          static_cast<double>(taking.rated_passes) / taking.rated_seconds;
    }
    if (taking.blocks > 0) {
      measures.film_interval_seconds =
          taking.interval_seconds / static_cast<double>(taking.blocks);
    }
    if (taking.films_timed > 0) {
      const auto films = static_cast<double>(taking.films_timed);
      measures.film_seconds = taking.film_seconds / films;
      measures.film_fold_seconds = taking.fold_seconds / films;
    }
    taking.open = Open::kNo;
  }

  // The devices that fit the frame on `member`, as its kCommitted said;
  // none when it did not commit it.
  [[nodiscard]] std::optional<std::uint32_t> FitOf(const Member& member) const {
    for (const remote::CommittedFrame& committed : member.figures.commits) {
      if (committed.frame == frame_) {
        return static_cast<std::uint32_t>(
            std::ranges::count(committed.devices, remote::DeviceFit::kFits,
                               &remote::DeviceCommit::fit));
      }
    }
    return std::nullopt;
  }

  // The measures of `member` over the frame, started if they were not.
  [[nodiscard]] Taking& TakingOf(const Member& member) {
    StartTaking(member);
    return taking_.at(member.figures.number);
  }

  // Acts on `event`: announces the frame to a render node that joined, acts
  // on an accepted one's message, and returns the passes of one lost, or
  // of one whose message is at fault, warning of it.
  void Handle(const MemberEvent& event) {
    switch (event.kind) {
      case MemberEvent::Kind::kNone:
        return;
      case MemberEvent::Kind::kJoined:
        StartTaking(*event.member);
        Retime();
        if (suspending_ == Suspending::kYes) {
          members_->SendEmpty(*event.member, MessageKind::kStop);
        } else {
          Announce(*event.member);
        }
        return;
      case MemberEvent::Kind::kLost:
        Lose(*event.member, event.reason);
        return;
      case MemberEvent::Kind::kMessage:
        if (auto acted = Act(*event.member, event.received);
            !acted.has_value()) {
          Lose(*event.member, acted.error());
        }
        return;
    }
  }

  // `member` is lost, as `why` says: warns of it, and has it gone.
  void Lose(Member& member, std::string_view why) {
    UMBRA_LOG_WARNING(kCluster, "Lost {}: {}", member.Name(), why);
    Gone(member, why, Loss::kLost);
  }

  // Announces the frame to `member`, which has just joined: it syncs it
  // straight from its load.
  void Announce(Member& member) const { members_->Send(member, *announced_); }

  // Starts the films of each product whose films the frame before's write
  // has freed, on the product's two films, then answers the films that
  // waited for them. Fails with kInternal for a product the reservation
  // did not see, and as FilmFold::Start does for a frame larger than it
  // reserved.
  [[nodiscard]] std::expected<void, Error> StartFree() {
    for (std::size_t index = 0; index < films_->size(); ++index) {
      ProductFilm& film = *films_->at(index);
      if (film.fold != nullptr || !previous_->IsFree(index)) {
        continue;
      }
      if (index >= folds_->size()) {
        return std::unexpected(
            Error(ErrorCode::kInternal,
                  std::format("{} products, films reserved for {}",
                              films_->size(), folds_->size())));
      }
      film.fold = &folds_->at(index);
      if (auto started = film.fold->Start(film.layout); !started.has_value()) {
        return std::unexpected(Error(ErrorCode::kInternal,
                                     std::format("{}: {}", film.product.file,
                                                 started.error().message())));
      }
      if (auto resumed = Resumed(film); !resumed.has_value()) {
        return resumed;
      }
    }
    AnswerWaiting();
    return {};
  }

  // Has `film`, whose films have just started, hold the film of the
  // checkpoint it resumes from, if any, shown on the display when it is
  // the product frame shown, and ends it when that holds every pass.
  // Fails with kInternal when the checkpoint's film does not fit.
  [[nodiscard]] std::expected<void, Error> Resumed(ProductFilm& film) {
    if (film.resumed == nullptr) {
      return {};
    }
    if (auto resumed =
            film.fold->Resume(film.resumed->ranges, ResumedFilmOf(film));
        !resumed.has_value()) {
      return std::unexpected(Error(
          ErrorCode::kInternal,
          std::format("{}: {}", film.product.file, resumed.error().message())));
    }
    if (film.figures.product == shown_ && shown_film_.has_value()) {
      shown_film_.value().Show(film.fold->film());
    }
    if (film.IsDone() && film.ended == ProductFilm::Told::kNo) {
      End(film);
    }
    return {};
  }

  // Answers the films ready that waited for their products' films, now
  // started; those whose films are not yet wait on.
  void AnswerWaiting() {
    const std::vector<WaitingFilm> waiting = std::exchange(waiting_, {});
    for (const WaitingFilm& film : waiting) {
      Member* const sender = members_->Find(film.sender);
      if (sender == nullptr) {
        continue;
      }
      if (films_->at(film.product.product)->fold == nullptr) {
        waiting_.push_back(film);
        continue;
      }
      Ready(*sender, film.product);
    }
  }

  // Acts on one message of `member`; fails with what was wrong with it.
  [[nodiscard]] std::expected<void, Fault> Act(
      Member& member, const cluster::Received& received) {
    switch (received.kind) {
      case MessageKind::kCommitted:
        return Committed(member, received.payload);
      case MessageKind::kBlockRequest:
        return Answer(member, received.payload);
      case MessageKind::kFilmReady:
        return Authorize(member, received.payload);
      case MessageKind::kFilmHeader:
        return Begin(member, received.payload);
      case MessageKind::kFilmChunk:
        return Take(member, received.payload);
      case MessageKind::kLeave:
        return Left(member, received.payload);
      case MessageKind::kHeartbeat:
        return Hear(member, received.payload);
      case MessageKind::kFigures:
        return Figures(member, received.payload);
      default:
        UMBRA_LOG_DEBUG(kCluster, "a {} message of {} ignored",
                        cluster::MessageKindName(received.kind), member.Name());
        return {};
    }
  }

  // Keeps `member`'s commit of the frame, each device's fit, and logs it;
  // the first commit of the frame that carries its products' views gives
  // them to the products, for their files. Fails when it does not decode.
  [[nodiscard]] std::expected<void, Fault> Committed(
      Member& member, std::span<const std::byte> payload) {
    auto committed = remote::ReadCommitted(payload);
    if (!committed.has_value()) {
      return std::unexpected(Fault(committed.error().message()));
    }
    const std::vector<remote::NodeDevice>& devices = member.figures.devices;
    std::string line;
    for (std::size_t index = 0; index < committed->devices.size(); ++index) {
      const remote::DeviceCommit& device = committed->devices.at(index);
      const std::string_view name =
          index < devices.size() ? std::string_view(devices.at(index).name)
                                 : std::string_view("?");
      line +=
          std::format("{}{} {}", line.empty() ? "" : ", ", name,
                      device.fit == remote::DeviceFit::kFits
                          ? std::format("fit, {} held",
                                        core::FormatBytes(device.held_bytes))
                          : std::string("sat out"));
    }
    UMBRA_LOG_DEBUG(kCluster, "commit: {}, frame {}: {}", member.Name(),
                    committed->frame, line);
    if (committed->frame == frame_) {
      member.fit = static_cast<std::uint32_t>(
          std::ranges::count(committed->devices, remote::DeviceFit::kFits,
                             &remote::DeviceCommit::fit));
      View(committed->views);
    }
    member.figures.commits.push_back(*std::move(committed));
    return {};
  }

  // Gives each product of the frame its view, from `views`, a render
  // node's of the frame, once: every render node's sync evaluates the same
  // cameras of the same stage. Views of another count of products are not
  // the frame's, and are left.
  void View(const std::vector<remote::ProductView>& views) {
    if (viewed_ == Viewed::kYes || views.size() != films_->size()) {
      return;
    }
    for (std::size_t index = 0; index < views.size(); ++index) {
      render::RenderProduct& product = films_->at(index)->product;
      const remote::ProductView& view = views.at(index);
      product.world_to_camera = view.world_to_camera;
      product.world_to_ndc = view.world_to_ndc;
      product.file_pixel_aspect_ratio = view.file_pixel_aspect_ratio;
    }
    viewed_ = Viewed::kYes;
  }

  // Keeps `member`'s figures of a frame, for the frame's report. Fails
  // when they do not decode.
  [[nodiscard]] std::expected<void, Fault> Figures(
      const Member& member, std::span<const std::byte> payload) {
    auto figures = remote::ReadFigures(payload);
    if (!figures.has_value()) {
      return std::unexpected(Fault(figures.error().message()));
    }
    UMBRA_LOG_DEBUG(kCluster, "figures: {}, frame {}", member.Name(),
                    figures->frame);
    book_->Keep(member.figures.number, *std::move(figures));
    return {};
  }

  // `member` leaves the run, its films sent: a warning when a failure made
  // it leave, a line at info otherwise; the passes it held return. The
  // figures of a clean leave are kept for the frame's report. Fails when
  // its leave does not decode.
  [[nodiscard]] std::expected<void, Fault> Left(
      Member& member, std::span<const std::byte> payload) {
    auto left = remote::ReadLeave(payload);
    if (!left.has_value()) {
      return std::unexpected(Fault(left.error().message()));
    }
    if (left->figures.has_value()) {
      book_->Keep(member.figures.number, *std::move(left->figures));
    }
    std::string why = left->reason;
    if (!left->message.empty()) {
      why += ": " + left->message;
      UMBRA_LOG_WARNING(kCluster, "{} left the run: {}", member.Name(), why);
    } else {
      UMBRA_LOG_INFO(kCluster, "{} left the run: {}", member.Name(), why);
    }
    Gone(member, "left: " + why, Loss::kLeft);
    return {};
  }

  // `member` is gone, lost or left, as `why` says: it is removed from the
  // run, every pass it held of the frame returns, to be handed out again
  // first, its film arriving, if any, is discarded, the next film waiting
  // for its product's films is let go, and its unsent passes count no more
  // in the progress. Without a render node left, the run waits for one
  // with a cluster, and the frame is abandoned without; a run suspending
  // waits for none.
  void Gone(Member& member, std::string_view why, Loss loss) {
    if (!member.IsLive()) {
      return;
    }
    member.figures.gone = std::string(why);
    Taking& taking = TakingOf(member);
    StopTaking(member, taking);
    taking.loss = loss;
    taking.gone = std::string(why);
    members_->Remove(member);
    Retime();
    taking.measures.passes_returned += ReturnHeld(member);
    UMBRA_LOG_DEBUG(kCluster, "leave: {}, {}, {} passes returned",
                    member.Name(), why, taking.measures.passes_returned);
    AnswerWaitingRequests();
    if (members_->HasLive() || suspending_ == Suspending::kYes) {
      return;
    }
    if (cluster_ == Cluster::kNo) {
      abandoned_ = Lost(
          std::format("lost the last render node, {}: {}", member.Name(), why));
      return;
    }
    UMBRA_LOG_INFO(kCluster, "Waiting for a render node to join");
  }

  // Has every pass `member`, gone, held of each product frame return, drops
  // its film arriving, if any, lets the next film waiting go, takes its
  // unsent passes off the progress, and forgets what it waited for; gives
  // the passes that returned.
  [[nodiscard]] std::uint64_t ReturnHeld(const Member& member) {
    const std::uint32_t number = member.figures.number;
    std::uint64_t passes = 0;
    for (const std::unique_ptr<ProductFilm>& film : *films_) {
      const device::PassRanges returned = film->ledger->Return(number);
      passes += returned.passes();
      if (returned.passes() > 0) {
        UMBRA_LOG_DEBUG(kCluster, "returned: {}, {} passes of {}",
                        member.Name(), returned.passes(), film->product.file);
      }
      film->progress.Lost(number);
      if (film->fold != nullptr) {
        static_cast<void>(film->fold->Drop(number));
        GrantNext(*film);
      }
    }
    std::erase_if(waiting_, [number](const WaitingFilm& film) {
      return film.sender == number;
    });
    std::erase(waiting_requests_, number);
    return passes;
  }

  // Answers `member`'s block request, unless it is of another frame, which
  // waits for its own: see Serve. Fails when it does not decode.
  [[nodiscard]] std::expected<void, Fault> Answer(
      Member& member, std::span<const std::byte> payload) {
    const auto request = remote::ReadPassRequest(payload);
    if (!request.has_value()) {
      return std::unexpected(Fault(request.error().message()));
    }
    if (request->frame == frame_) {
      Serve(member);
    }
    return {};
  }

  // Answers a block request of `member` with passes of the oldest product
  // that has passes to hand out, returned passes first, as many as
  // BlockSize gives: a product whose passes are all handed out, but not
  // yet folded, holds up no request, and the render node's devices move
  // on to the next, to come back to it if passes of it return. A product
  // folded whole that `member` was not told of, as it joined after it
  // ended, is told first (an empty block). When no product has passes to
  // hand out, the request waits: for passes returned by a render node
  // lost or leaving, or for the next frame. A run asked to stop answers
  // none, from the moment it is asked.
  void Serve(Member& member) {
    if (IsStopping()) {
      return;
    }
    TellEnded(member);
    if (HandBlock(member) != nullptr) {
      return;
    }
    const std::uint32_t number = member.figures.number;
    UMBRA_LOG_DEBUG(kCluster,
                    "assign: {}, frame {}, no pass left; the request waits",
                    member.Name(), frame_);
    if (std::ranges::find(waiting_requests_, number) ==
        waiting_requests_.end()) {
      waiting_requests_.push_back(number);
    }
  }

  // Tells `member` of each product of the frame ended that it was not told
  // of, as it joined after the end went to every render node.
  void TellEnded(Member& member) {
    for (const std::unique_ptr<ProductFilm>& film : *films_) {
      if (film->ended == ProductFilm::Told::kYes &&
          told_ended_.emplace(member.figures.number, film->figures.product)
              .second) {
        SendEnd(member, *film);
      }
    }
  }

  // Hands `member` a block of the oldest product with passes to hand out;
  // gives that product's film, null when none has passes.
  ProductFilm* UMBRA_NULLABLE HandBlock(Member& member) {
    for (const std::unique_ptr<ProductFilm>& film : *films_) {
      if (film->ended == ProductFilm::Told::kYes) {
        continue;
      }
      const device::PassBatch passes =
          film->ledger->Take(member.figures.number, BlockSize(member, *film));
      if (!passes.IsEmpty()) {
        Hand(member, *film, passes);
        return film.get();
      }
    }
    return nullptr;
  }

  // Tells `member` that `film`'s product frame has no pass left: an empty
  // block of it, which ends its feed there.
  void SendEnd(Member& member, const ProductFilm& film) {
    members_->Send(member, remote::PassBlock{
                               .product =
                                   {
                                       .frame = frame_,
                                       .product = film.figures.product,
                                   },
                               .passes = {.first = 0, .end = 0},
                               .film_interval = member.film_interval.interval,
                           });
  }

  // Serves the requests that waited, in the order they came; those it
  // cannot answer wait on.
  void AnswerWaitingRequests() {
    const std::vector<std::uint32_t> waiting =
        std::exchange(waiting_requests_, {});
    for (const std::uint32_t number : waiting) {
      if (Member* const member = members_->Find(number); member != nullptr) {
        Serve(*member);
      }
    }
  }

  // The passes `member` renders in its T at its rate on `film`'s product, at
  // least 1; without a rate, one per device that fit the frame, as its
  // kCommitted says, or per device before it says. The ledger cuts it to
  // the passes left.
  [[nodiscard]] std::uint32_t BlockSize(const Member& member,
                                        const ProductFilm& film) const {
    const auto rate =
        pace_->rates.find({member.figures.number, film.figures.product});
    if (rate == pace_->rates.end()) {
      return std::max<std::uint32_t>(
          member.fit.value_or(
              static_cast<std::uint32_t>(member.figures.devices.size())),
          1);
    }
    const double passes =
        std::floor(rate->second * member.film_interval.interval.count());
    constexpr auto kMost =
        static_cast<double>(std::numeric_limits<std::uint32_t>::max());
    return static_cast<std::uint32_t>(std::clamp(passes, 1.0, kMost));
  }

  // Hands `passes` of `film`'s product frame to `member`, with its T,
  // which the frame's measures of it count. The render node's first block
  // of it starts the measure of its rate.
  void Hand(Member& member, ProductFilm& film, device::PassBatch passes) {
    const std::uint32_t number = member.figures.number;
    const auto now = (*pace_->clock)();
    film.since.try_emplace(number, now);
    const auto rate = pace_->rates.find({number, film.figures.product});
    const FilmInterval& interval = member.film_interval;
    UMBRA_LOG_DEBUG(
        kCluster,
        "assign: {}, frame {}, product {}, passes {} to {}, {}, T {:.3g} s; "
        "{} left",
        member.Name(), frame_, film.figures.product, passes.first, passes.end,
        rate == pace_->rates.end()
            ? std::string("no rate yet")
            : std::format("at {:.3g} passes/s", rate->second),
        interval.interval.count(), film.ledger->PassesLeft());
    CountInterval(TakingOf(member), interval);
    members_->Send(member, remote::PassBlock{
                               .product =
                                   {
                                       .frame = frame_,
                                       .product = film.figures.product,
                                   },
                               .passes = passes,
                               .film_interval = interval.interval,
                           });
  }

  // Counts `interval`, the T of a block handed, into `taking`'s: its mean
  // T, and the T held at the longest whose budget asked most, if it was.
  static void CountInterval(Taking& taking, const FilmInterval& interval) {
    taking.interval_seconds += interval.interval.count();
    ++taking.blocks;
    NoteHeld(taking, interval);
  }

  // Keeps `interval` as the frame's T held at the longest of `taking`'s
  // render node if the longest held it and its budget asked more than any
  // before: the film-interval hint's figures (frame_report.h), whether a
  // block carries it or the frame ends first.
  static void NoteHeld(Taking& taking, const FilmInterval& interval) {
    std::optional<FilmInterval>& held = taking.measures.film_interval_held;
    if (interval.IsHeld() &&
        (!held.has_value() || interval.wanted > held->wanted)) {
      held = interval;
    }
  }

  // Every pass of `film`'s product frame is folded, so none can come back:
  // tells every render node that it has none left of it (an empty block),
  // which ends its feed of that product alone, and serves the requests
  // that waited. A render node that has not committed the frame yet may
  // drop the block, its feeds not begun: Serve tells it again as it asks.
  void End(ProductFilm& film) {
    film.ended = ProductFilm::Told::kYes;
    for (Member* const member : members_->accepted()) {
      if (!member->IsLive()) {
        continue;
      }
      SendEnd(*member, film);
      if (FitOf(*member).has_value()) {
        told_ended_.emplace(member->figures.number, film.figures.product);
      }
    }
    AnswerWaitingRequests();
  }

  // The film of the product frame `product`; fails when it is not of this
  // frame.
  [[nodiscard]] std::expected<ProductFilm*, Fault> FilmOf(
      remote::ProductFrame product) const {
    if (product.frame != frame_ || product.product >= films_->size()) {
      return std::unexpected(
          std::format("a film of frame {}, product {}, not rendering",
                      product.frame, product.product));
    }
    return films_->at(product.product).get();
  }

  // A film of a product frame is due on `member`: lets it go at once when
  // the product's films are free, else once those before it have folded;
  // a film of a product whose films the frame before's write still holds
  // waits for them. Fails when it does not decode or is not of a product
  // of this frame.
  [[nodiscard]] std::expected<void, Fault> Authorize(
      Member& member, std::span<const std::byte> payload) {
    const auto ready = remote::ReadFilmReady(payload);
    if (!ready.has_value()) {
      return std::unexpected(Fault(ready.error().message()));
    }
    const auto film = FilmOf(ready->product);
    if (!film.has_value()) {
      return std::unexpected(film.error());
    }
    if ((*film)->fold == nullptr) {
      UMBRA_LOG_DEBUG(kCluster,
                      "film: {}, frame {}, product {} waits for the frame "
                      "before's write",
                      member.Name(), ready->product.frame,
                      ready->product.product);
      waiting_.push_back(
          {.sender = member.figures.number, .product = ready->product});
      return {};
    }
    Ready(member, ready->product);
    return {};
  }

  // `member`'s film of `product`, whose films are started, is ready: lets
  // it go now, or once those before it have folded.
  void Ready(Member& member, remote::ProductFrame product) {
    FilmFold& fold = *films_->at(product.product)->fold;
    if (fold.Ready(member.figures.number) == FilmFold::Answer::kWait) {
      return;
    }
    Grant(member, product);
  }

  // Lets `member` send its film of `product`: its cost runs from now.
  void Grant(Member& member, remote::ProductFrame product) {
    ProductFilm& film = *films_->at(product.product);
    film.granted = (*pace_->clock)();
    film.folding = {};
    members_->Send(member, remote::FilmGrant{.product = product});
  }

  // Lets the next film of `film`'s product go, if one waits and none is
  // granted.
  void GrantNext(const ProductFilm& film) {
    const std::optional<std::uint32_t> next = film.fold->GrantNext();
    if (!next.has_value()) {
      return;
    }
    if (Member* const sender = members_->Find(*next); sender != nullptr) {
      Grant(*sender, {.frame = frame_, .product = film.figures.product});
    }
  }

  // Begins a partial film of `member`, from its header: it must fit its
  // product, hold no pass folded before, and have been let go; fails
  // otherwise, or when it does not decode.
  [[nodiscard]] std::expected<void, Fault> Begin(
      const Member& member, std::span<const std::byte> payload) {
    auto head = remote::ReadFilmHead(payload);
    if (!head.has_value()) {
      return std::unexpected(Fault(head.error().message()));
    }
    const auto film = FilmOf(head->product);
    if (!film.has_value()) {
      return std::unexpected(film.error());
    }
    ProductFilm& into = **film;
    if (into.fold == nullptr) {
      return std::unexpected(
          std::format("a film of {} that was not let go", into.product.file));
    }
    const bool beyond =
        !head->ranges.ranges().empty() &&
        head->ranges.ranges().back().end > into.product.samples_per_pixel;
    auto begun = beyond ? std::expected<void, Error>(std::unexpected(Error(
                              ErrorCode::kInvalidArgument,
                              std::format("passes beyond {}",
                                          into.product.samples_per_pixel))))
                        : into.fold->Begin(member.figures.number, head->ranges,
                                           head->floats);
    if (!begun.has_value()) {
      return std::unexpected(std::format("a film of {} that does not fold: {}",
                                         into.product.file,
                                         begun.error().message()));
    }
    into.arriving = std::move(head->ranges);
    return {};
  }

  // Folds the next chunk of a partial film of `member`; once the film is
  // whole, measures the render node's rate from it, and lets the next film
  // of the product go, if one waits. Fails when it does not decode, or does
  // not fold: of no film let go, or beyond its film.
  [[nodiscard]] std::expected<void, Fault> Take(
      Member& member, std::span<const std::byte> payload) {
    const auto chunk = remote::ReadFilmChunk(payload);
    if (!chunk.has_value()) {
      return std::unexpected(Fault(chunk.error().message()));
    }
    const auto film = FilmOf(chunk->product);
    if (!film.has_value()) {
      return std::unexpected(film.error());
    }
    ProductFilm& into = **film;
    if (into.fold == nullptr) {
      return std::unexpected(
          std::format("a chunk of {} that was not let go", into.product.file));
    }
    const std::uint64_t before = into.fold->folded().passes();
    const auto start = (*pace_->clock)();
    const auto whole = into.fold->Fold(member.figures.number, chunk->bytes);
    into.folding += (*pace_->clock)() - start;
    if (!whole.has_value()) {
      return std::unexpected(std::format("a chunk of a film of {}: {}",
                                         into.product.file,
                                         whole.error().message()));
    }
    if (*whole) {
      Folded(member, into, chunk->product, before);
    }
    return {};
  }

  // A film of `product` from `member`, `into`'s, has folded whole into it,
  // which held `before` passes: its passes are no more `member`'s to hold;
  // measures the render node's rate and the film's cost from it, counts it
  // into the progress and the display, lets the next film of the product
  // go, if one waits, and ends the product frame once every pass of it is
  // folded.
  void Folded(Member& member, ProductFilm& into, remote::ProductFrame product,
              std::uint64_t before) {
    const std::uint32_t number = member.figures.number;
    UMBRA_LOG_DEBUG(kCluster, "fold: {}, {} of {} passes, {} films, from {}",
                    into.product.file, into.fold->folded().passes(),
                    into.product.samples_per_pixel, into.fold->films(),
                    member.Name());
    into.ledger->Folded(number, into.arriving);
    NodeMeasures& measures = TakingOf(member).measures;
    measures.passes += into.arriving.passes();
    ++measures.films;
    Measure(member, into);
    Cost(member, into);
    into.progress.Folded(number, into.fold->folded().passes() - before);
    if (product.product == shown_ && shown_film_.has_value()) {
      shown_film_.value().Show(into.fold->film());
    }
    Advance();
    GrantNext(into);
    if (into.IsDone() && into.ended == ProductFilm::Told::kNo) {
      End(into);
    }
  }

  // Measures `member`'s rate on `film`'s product from its film of the
  // passes of `film.arriving` that has just folded whole: its passes over
  // the time since its last film, or its first block. A film that took no
  // time measures nothing.
  void Measure(const Member& member, ProductFilm& film) {
    const auto now = (*pace_->clock)();
    const auto since = film.since.try_emplace(member.figures.number, now).first;
    const std::chrono::duration<double> elapsed = now - since->second;
    since->second = now;
    if (film.arriving.passes() == 0 || elapsed.count() <= 0.0) {
      return;
    }
    const double rate =
        static_cast<double>(film.arriving.passes()) / elapsed.count();
    pace_->rates[{member.figures.number, film.figures.product}] = rate;
    Taking& taking = TakingOf(member);
    taking.rated_passes += film.arriving.passes();
    taking.rated_seconds += elapsed.count();
    UMBRA_LOG_DEBUG(kCluster, "rate: {}, product {}, {:.3g} passes/s",
                    member.Name(), film.figures.product, rate);
  }

  // Measures what `member`'s film of `film`'s product, just folded whole,
  // cost the coordinator: the time from its grant until now, of which its
  // folds took `film.folding`. Adds it to the render node's film costs and
  // to the frame's measures of it, and chooses T again.
  void Cost(Member& member, const ProductFilm& film) {
    const std::chrono::duration<double> cost = (*pace_->clock)() - film.granted;
    member.film_costs.Add(film.figures.product, cost);
    Taking& taking = TakingOf(member);
    taking.film_seconds += cost.count();
    taking.fold_seconds += film.folding.count();
    ++taking.films_timed;
    Retime();
  }

  // Chooses T again for each render node in the run whose films have a
  // cost, among the render nodes in the run now
  // (include/umbra/coordinator/film_interval.h): as a film changes a
  // render node's cost, and as one joins or leaves, which changes their
  // number. Each T that changes is logged at debug; its next block carries
  // it. A T the longest held counts into the frame's measures at once, so
  // that the hint fires though no block follows.
  void Retime() {
    const auto live = static_cast<std::size_t>(
        std::ranges::count_if(members_->accepted(), &Member::IsLive));
    for (Member* const member : members_->accepted()) {
      const auto cost = member->film_costs.PerInterval();
      if (!member->IsLive() || !cost.has_value()) {
        continue;
      }
      const FilmInterval chosen = FilmIntervalOf(*cost, live);
      if (chosen.interval != member->film_interval.interval) {
        LogInterval(*member, chosen);
      }
      member->film_interval = chosen;
      NoteHeld(TakingOf(*member), chosen);
    }
  }

  // Logs at debug that `member`'s T is now `chosen`'s, with the cost and
  // the number of render nodes it was chosen from, and what the budget
  // asked for when the longest held it.
  static void LogInterval(const Member& member, const FilmInterval& chosen) {
    const std::string held =
        chosen.IsHeld()
            ? std::format(", held from {:.3g} s", chosen.wanted.count())
            : std::string();
    UMBRA_LOG_DEBUG(
        kCluster, "film interval: {}, film cost {:.3g} s, {} {}, T {:.3g} s{}",
        member.Name(), chosen.cost.count(), chosen.render_nodes,
        chosen.render_nodes == 1 ? "render node" : "render nodes",
        chosen.interval.count(), held);
  }

  // A heartbeat of `member`: counts the passes it says it has finished of
  // each product frame of this frame into their progress; one of another
  // frame counts nothing. Fails when it does not decode.
  [[nodiscard]] std::expected<void, Fault> Hear(
      const Member& member, std::span<const std::byte> payload) {
    const auto heartbeat = remote::ReadHeartbeat(payload);
    if (!heartbeat.has_value()) {
      return std::unexpected(Fault(heartbeat.error().message()));
    }
    if (heartbeat->frame != frame_) {
      return {};
    }
    const std::size_t products =
        std::min(heartbeat->finished.size(), films_->size());
    for (std::size_t index = 0; index < products; ++index) {
      films_->at(index)->progress.Heard(member.figures.number,
                                        heartbeat->finished.at(index));
    }
    return {};
  }

  // Moves the display and the progress lines on to the oldest product frame
  // not yet whole: shows its line and its film, if any is folded yet, after
  // ending those of each product frame before it that is whole.
  void Advance() {
    while (shown_ < films_->size()) {
      ProductFilm& film = *films_->at(shown_);
      if (turn_ == Turn::kWaiting) {
        StartShowing(film);
      }
      if (!film.IsDone()) {
        return;
      }
      static_cast<void>(film.phase->Finish());
      shown_film_.reset();
      turn_ = Turn::kWaiting;
      ++shown_;
    }
  }

  // Shows `film`'s line, and its film on the display, if any, with what is
  // folded of it so far.
  void StartShowing(const ProductFilm& film) {
    turn_ = Turn::kShowing;
    film.phase->ShowLine();
    if (display_ == nullptr) {
      return;
    }
    // Its films not yet free, it shows once its first film folds.
    FilmDisplay& shown =
        shown_film_.emplace(*display_, film.product, film.slots, film.layout);
    if (film.fold != nullptr && film.fold->folded().passes() > 0) {
      shown.Show(film.fold->film());
    }
  }

  // A film ready whose product's films the frame before's write still
  // held: whose, and of which product frame.
  struct WaitingFilm {
    std::uint32_t sender = 0;
    remote::ProductFrame product;
  };

  std::uint32_t frame_;
  const remote::FrameAnnouncement* announced_;
  Members* members_;
  std::vector<std::unique_ptr<ProductFilm>>* films_;
  std::vector<FilmFold>* folds_;
  const FilmRelease* previous_;
  Pace* pace_;
  // Whether render nodes may join from a cluster, and, without one,
  // whether the render node the run counts on may still join.
  Cluster cluster_;
  const RenderNodeAwaited* awaited_;
  // What asks the run to stop, and its checkpoints; null for none.
  render::RunControl* UMBRA_NULLABLE control_;
  // What confirms a cancel, over the run's frames.
  CancelConfirmation* confirmation_;
  Checkpoints* UMBRA_NULLABLE checkpoints_;
  FrameBook* book_;
  const Settle* settle_;
  render::Display* UMBRA_NULLABLE display_;
  // Whether the products have their views of the frame, from a render
  // node's commit of it.
  enum class Viewed : std::uint8_t { kNo, kYes };
  Viewed viewed_ = Viewed::kNo;
  // Whether the run is suspending: every render node has been asked to
  // stop, and no block goes out.
  enum class Suspending : std::uint8_t { kNo, kYes };
  Suspending suspending_ = Suspending::kNo;
  // Why the run has no render node left, once it has none without a
  // cluster.
  std::optional<Error> abandoned_;
  // What it measures of each render node that takes part in the frame, by
  // its number.
  std::map<std::uint32_t, Taking> taking_;
  // The films ready of products whose films the frame before's write
  // still held, in the order they came.
  std::vector<WaitingFilm> waiting_;
  // The render nodes whose block request waits, by number, in the order
  // they asked.
  std::vector<std::uint32_t> waiting_requests_;
  // The products, by index, whose end a render node, by number, was told
  // of once its feeds of the frame had begun.
  std::set<std::pair<std::uint32_t, std::uint32_t>> told_ended_;
  // The index of the product frame shown: its line, and its film on the
  // display, if any.
  std::size_t shown_ = 0;
  // Whether that product frame's line and film are shown yet.
  enum class Turn : std::uint8_t { kWaiting, kShowing };
  Turn turn_ = Turn::kWaiting;
  // Its film on the display, while it shows; none without a display.
  std::optional<FilmDisplay> shown_film_;
};

// Whether `film`'s product has a denoised var.
bool HasDenoisedVar(const ProductFilm& film) {
  return std::ranges::any_of(film.slots, [](const render::BufferSlot& slot) {
    return slot.source == render::RenderVarSource::kDenoisedColor;
  });
}

// The pixels of each of a product frame's render buffers, for its denoise
// and its file: the planes of the slots a device renders, viewed in its
// folded film, and the denoised slots' own buffers.
struct FrameBuffers {
  // One per slot, in order.
  std::vector<std::span<const float>> pixels;
  // The denoised slots' storage, in order: the first holds the denoise's
  // output, which the others copy.
  std::vector<std::vector<float>> denoised;
};

// The buffers of `film`, folded whole, over `planes`, its folded film.
FrameBuffers BuffersOf(const ProductFilm& film, std::span<const float> planes) {
  const auto pixels = static_cast<std::size_t>(film.product.window.width()) *
                      static_cast<std::size_t>(film.product.window.height());
  FrameBuffers buffers;
  buffers.denoised.reserve(film.slots.size());
  std::size_t plane = 0;
  for (const render::BufferSlot& slot : film.slots) {
    const std::size_t floats = pixels * slot.channels;
    if (render::RenderVarOf(slot.source).rendered.has_value()) {
      const device::FilmPlane& placed = film.layout.storage.at(plane);
      buffers.pixels.push_back(
          planes.subspan(static_cast<std::size_t>(placed.offset), floats));
      ++plane;
    } else {
      buffers.pixels.emplace_back(buffers.denoised.emplace_back(floats, 0.0F));
    }
  }
  return buffers;
}

// The first of `film`'s buffers in `buffers` of `source`; empty when it has
// none.
std::span<const float> BufferOf(const ProductFilm& film,
                                const FrameBuffers& buffers,
                                render::RenderVarSource source) {
  for (std::size_t index = 0; index < film.slots.size(); ++index) {
    if (film.slots.at(index).source == source) {
      return buffers.pixels.at(index);
    }
  }
  return {};
}

// Copies the first of `buffers`' denoised buffers, the denoise's output,
// into the others.
void CopyDenoised(FrameBuffers& buffers) {
  const std::span<const float> output = buffers.denoised.front();
  for (std::vector<float>& other : std::span(buffers.denoised).subspan(1)) {
    std::ranges::copy(output, other.begin());
  }
}

// Denoises `film`'s color into its denoised buffers, which it has, with
// `denoiser`, as a phase of its own, "Denoising <file>", one image,
// denoised once, in every denoised var; gives its figures.
std::expected<render::DenoiseStatistics, Error> DenoiseFilm(
    const ProductFilm& film, FrameBuffers& buffers,
    render::Denoiser& denoiser) {
  using enum render::RenderVarSource;
  const std::span<const float> color = BufferOf(film, buffers, kColor);
  const std::span<const float> albedo = BufferOf(film, buffers, kAlbedo);
  const std::span<const float> normal = BufferOf(film, buffers, kNormal);
  if (color.empty() || albedo.empty() || normal.empty() ||
      buffers.denoised.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("{}: no buffer to denoise", film.product.file)));
  }
  const std::span<float> output = buffers.denoised.front();
  const render::RenderProduct& product = film.product;
  const std::uint64_t pixels =
      static_cast<std::uint64_t>(product.window.width()) *
      static_cast<std::uint64_t>(product.window.height());
  core::ProgressPhase phase(std::format("Denoising {}", product.file), "pixels",
                            pixels);
  if (auto denoised = denoiser.Denoise(
          {
              .width = product.window.width(),
              .height = product.window.height(),
              .color = color,
              .albedo = albedo,
              .normal = normal,
              .output = output,
          },
          phase);
      !denoised.has_value()) {
    return std::unexpected(
        Error(denoised.error().code(),
              std::format("{}: {}", product.file, denoised.error().message())));
  }
  CopyDenoised(buffers);
  return render::DenoiseStatistics{
      .time = phase.Finish(),
      .pixels = pixels,
      .device = "cpu",
  };
}

// Writes `film`'s product, of frame `frame`, from `buffers`, whose stage
// counts `time_codes_per_second`; gives the write's figures, its time and
// IO measured over it.
std::expected<render::WriteStatistics, Error> Write(
    const ProductFilm& film, const FrameBuffers& buffers,
    std::optional<double> frame, double time_codes_per_second) {
  const core::IoMeter meter;
  const auto start = std::chrono::steady_clock::now();
  render::RenderedProduct rendered{.product = &film.product, .vars = {}};
  for (std::size_t index = 0; index < film.product.vars.size(); ++index) {
    rendered.vars.push_back({
        .var = &film.product.vars.at(index),
        .pixels = buffers.pixels.at(index),
    });
  }
  const auto written =
      render::WriteProduct(rendered, frame, time_codes_per_second);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  render::WriteStatistics statistics{
      .time = std::chrono::steady_clock::now() - start,
      .files = 1,
      .bytes = written->bytes,
      .vars = film.product.vars.size(),
      .channels = written->channels,
      .compression = std::string(ext::oiio::kExrCompression),
      .io = meter.Read(),
  };
  UMBRA_LOG_INFO(kCluster, "Wrote {}", film.product.file);
  return statistics;
}

// The denoiser of a run, created on the host's CPU the first time a
// product needs it, and kept for the run; used by one write at a time.
class RunDenoiser {
 public:
  // The denoiser; fails as render::Denoiser::Create does.
  [[nodiscard]] std::expected<render::Denoiser*, Error> Get() {
    if (denoiser_ == nullptr) {
      auto created = render::Denoiser::Create(render::DenoiseDeviceOf({}));
      if (!created.has_value()) {
        return std::unexpected(created.error());
      }
      denoiser_ = *std::move(created);
    }
    return denoiser_.get();
  }

 private:
  // Null until a product with a denoised var is written.
  std::unique_ptr<render::Denoiser> denoiser_;
};

// Denoises `film`, folded whole, if it asks for it, with `denoiser`, and
// writes it, a product of the frame at `time_code` of a stage that counts
// `time_codes_per_second`; gives its report.
std::expected<ProductReport, Error> Finish(ProductFilm& film,
                                           std::optional<double> time_code,
                                           double time_codes_per_second,
                                           RunDenoiser& denoiser) {
  FrameBuffers buffers = BuffersOf(film, film.fold->film());
  ProductReport report{
      .file = film.product.file,
      .pixels = static_cast<std::uint64_t>(film.product.window.width()) *
                static_cast<std::uint64_t>(film.product.window.height()),
      .samples_per_pixel = film.product.samples_per_pixel,
      .films = film.fold->films(),
      .denoise = std::nullopt,
      .write = {},
  };
  if (HasDenoisedVar(film)) {
    const auto made = denoiser.Get();
    if (!made.has_value()) {
      return std::unexpected(made.error());
    }
    auto denoised = DenoiseFilm(film, buffers, **made);
    if (!denoised.has_value()) {
      return std::unexpected(denoised.error());
    }
    report.denoise = *std::move(denoised);
  }
  film.figures.folded = film.fold->folded();
  film.figures.passes_folded = film.fold->folded().passes();
  film.figures.films = film.fold->films();
  auto written = Write(film, buffers, time_code, time_codes_per_second);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  report.write = *std::move(written);
  return report;
}

// Which frame a write writes, and how its files are stamped.
struct WrittenFrame {
  // Its number in the run.
  std::uint32_t frame = 0;
  // Its time code; none for the default time.
  std::optional<double> time_code;
  // The stage's timeCodesPerSecond.
  double time_codes_per_second = 0.0;
};

// The write of one frame, folded whole, on a thread of its own, while the
// next frame renders: denoises and writes each product in turn from its
// current film, then frees the product's films for the next frame. When a
// product cannot be written, the write ends there, failed: that product's
// films and those after it stay the frame's, which a checkpoint then holds
// (CheckpointOfFailed), since a frame is in its files or in the
// checkpoint, never lost between them
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
class FrameWrite {
 public:
  // Writes `films`, of `frame`, with `denoiser`, after calling `writing`,
  // if any, with the frame's number; `denoiser` outlives it.
  FrameWrite(const WrittenFrame& frame,
             std::vector<std::unique_ptr<ProductFilm>> films,
             RunDenoiser& denoiser UMBRA_LIFETIME_CAPTURE_BY_THIS,
             const FrameWriting& writing)
      : films_(std::move(films)), release_(films_.size()) {
    thread_ = std::jthread([this, frame, &denoiser, writing] {
      core::ConfigureThread("write");
      if (writing) {
        writing(frame.frame);
      }
      WriteAll(frame, denoiser);
      ended_ = std::chrono::steady_clock::now();
      done_.store(true, std::memory_order_release);
    });
  }
  FrameWrite(const FrameWrite&) = delete;
  FrameWrite& operator=(const FrameWrite&) = delete;
  FrameWrite(FrameWrite&&) = delete;
  FrameWrite& operator=(FrameWrite&&) = delete;
  ~FrameWrite() = default;

  // Which products' films the write still holds.
  [[nodiscard]] const FilmRelease& release() const UMBRA_LIFETIMEBOUND {
    return release_;
  }

  // Whether the write has ended: Join then returns at once.
  [[nodiscard]] bool IsDone() const {
    return done_.load(std::memory_order_acquire);
  }

  // Once it has ended: why a product could not be written; none when every
  // product is in its file.
  [[nodiscard]] std::optional<Error> failure() const {
    return result_.has_value() ? std::nullopt
                               : std::optional<Error>(result_.error());
  }

  // Once it has ended, failed: the frame, at `time_code`, as a checkpoint
  // holds it. The products written before the failure hold no pass, since
  // their films are the next frame's by now, and a resumed run renders them
  // again; the product that failed and those after it hold their films,
  // folded whole, which a resumed run only writes.
  [[nodiscard]] render::CheckpointFrame CheckpointOfFailed(
      std::optional<double> time_code) {
    for (std::size_t index = 0; index < reports_.size(); ++index) {
      films_.at(index)->fold = nullptr;
      films_.at(index)->resumed = nullptr;
    }
    return CheckpointOf(time_code, films_);
  }

  // Once it has ended: when, and each product's report, in order; those
  // written before an error only.
  [[nodiscard]] std::chrono::steady_clock::time_point ended() const {
    return ended_;
  }
  [[nodiscard]] const std::vector<ProductReport>& reports() const
      UMBRA_LIFETIMEBOUND {
    return reports_;
  }

  // Waits for the write to end, and gives its products' figures, in
  // order; fails with the first product's error.
  [[nodiscard]] std::expected<std::vector<ProductFrameFigures>, Error> Join() {
    if (thread_.joinable()) {
      thread_.join();
    }
    if (!result_.has_value()) {
      return std::unexpected(result_.error());
    }
    return figures_;
  }

 private:
  // Denoises and writes each product of `frame` in turn with `denoiser`,
  // freeing its films once written; stops at the first error, kept, with
  // the films of that product and of those after it still held.
  void WriteAll(const WrittenFrame& frame, RunDenoiser& denoiser) {
    for (std::size_t index = 0; index < films_.size(); ++index) {
      ProductFilm& film = *films_.at(index);
      auto finished =
          Finish(film, frame.time_code, frame.time_codes_per_second, denoiser);
      if (!finished.has_value()) {
        result_ = std::unexpected(finished.error());
        return;
      }
      reports_.push_back(*std::move(finished));
      figures_.push_back(film.figures);
      release_.Free(index);
    }
  }

  std::vector<std::unique_ptr<ProductFilm>> films_;
  FilmRelease release_;
  // Written by the write's thread alone, read once it is done.
  std::expected<void, Error> result_;
  std::vector<ProductFrameFigures> figures_;
  std::vector<ProductReport> reports_;
  std::chrono::steady_clock::time_point ended_;
  // Set once the rest is written.
  std::atomic<bool> done_{false};
  // Declared last, so that it is joined before what it writes goes.
  std::jthread thread_;
};

// Where a run starts: the index of its first frame to render, and the
// frame in progress of the checkpoint it resumes from, that frame's; none
// for a new run.
struct RunStartAt {
  std::uint32_t frame = 0;
  std::optional<render::CheckpointFrame> resumed;
};

// A frame that has rendered and is not reported yet: its report so far,
// the coordinator's system from its announcement, and when that was.
struct PendingReport {
  FrameReport report;
  core::SystemMeter meter;
  std::chrono::steady_clock::time_point announced;
};

// Whether a frame is reported even though figures of it may be missing.
enum class Force : std::uint8_t { kNo, kYes };

// A run of `request`: the frames one after another, each announced once
// the one before is folded, handed out and folded, then denoised and
// written while the next renders, and reported once its write has ended
// and its figures are in; and its checkpoints.
class Run {
 public:
  // The run of `request`, on `stage`, with the RenderSettings prim at
  // `settings`, rendered by the render nodes of `members`, its films' rates
  // timed by `clock`; all outlive it. The films of the products are
  // `folds`, reserved for the run. It starts at `from`, and writes its
  // checkpoints with `checkpoints`, if any.
  // NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
  Run(const RunRequest& request UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const ext::usd::Scene& stage UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const std::string& settings UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<FilmFold> folds,
      const remote::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS,
      RunStartAt from, std::unique_ptr<Checkpoints> checkpoints)
      : request_(&request),
        stage_(&stage),
        settings_(&settings),
        members_(&members),
        folds_(std::move(folds)),
        pace_{
            .rates = {},
            .clock = &clock,
        },
        from_(std::move(from)),
        checkpoints_(std::move(checkpoints)),
        settle_([this] { return Settled(); }) {}

  // Renders every frame, then ends the run, waits for the last frame's
  // figures, reports it, and closes the connections; or stops it as it is
  // asked: suspended, its checkpoint written, or cancelled. Deletes the
  // checkpoint of a run that completes or is cancelled.
  [[nodiscard]] std::expected<RunFigures, Error> Render() {
    RunFigures figures;
    for (const FilmFold& fold : folds_) {
      figures.film_bytes.push_back(fold.reserved_bytes());
    }
    auto rendered = RenderAll(figures);
    if (rendered.has_value()) {
      members_->End();
      if (auto last = AwaitLastFigures(); !last.has_value()) {
        rendered = std::unexpected(last.error());
      }
    }
    members_->Close();
    if (auto ended = EndCheckpoints(rendered, figures); !ended.has_value()) {
      return std::unexpected(ended.error());
    }
    if (!rendered.has_value()) {
      return std::unexpected(rendered.error());
    }
    figures.stopped = *rendered;
    LogRunEnd();
    for (const Member* const member : members_->accepted()) {
      figures.render_nodes.push_back(member->figures);
    }
    figures.turned_away = members_->turned_away();
    figures.frames = std::move(reports_);
    return figures;
  }

 private:
  // Ends the run's checkpoints, if any, once it ended as `rendered` says:
  // deletes the checkpoint of a run that completed or was cancelled, and
  // keeps their figures in `figures`. Fails as the removal does.
  [[nodiscard]] std::expected<void, Error> EndCheckpoints(
      const std::expected<render::RunStop, Error>& rendered,
      RunFigures& figures) {
    if (checkpoints_ == nullptr) {
      return {};
    }
    if (rendered.has_value() && *rendered != render::RunStop::kSuspend) {
      if (auto removed = checkpoints_->Remove(); !removed.has_value()) {
        return removed;
      }
    }
    figures.checkpoints = checkpoints_->Statistics();
    return {};
  }

  // Renders and writes every frame from the first to render, each frame's
  // products' figures into `figures`, each frame reported but the last;
  // the last write has ended when it returns. Gives how the run stopped:
  // kNone when every frame is written.
  [[nodiscard]] std::expected<render::RunStop, Error> RenderAll(
      RunFigures& figures) {
    const FilmRelease none;
    for (std::size_t index = from_.frame; index < request_->frames.size();
         ++index) {
      const auto frame = static_cast<std::uint32_t>(index);
      auto films = FilmsOfFrame(frame);
      if (!films.has_value()) {
        // The frame's error comes first.
        [[maybe_unused]] const auto joined = Joined(figures);
        return std::unexpected(films.error());
      }
      auto ran = RunFrame(frame, *films,
                          writing_ != nullptr ? writing_->release() : none);
      // Every film of the frame before is free once the frame has
      // rendered, or stopped: its write has ended, or ends now; it is
      // reported then, its figures in or not.
      if (auto joined = JoinedAndReported(figures); !joined.has_value()) {
        return std::unexpected(joined.error());
      }
      if (!ran.has_value()) {
        return std::unexpected(ran.error());
      }
      if (ran->end != FrameEnd::kRendered) {
        return Stopped(*ran, frame, *films);
      }
      pending_ = std::move(ran->pending);
      writing_ = WriteOf(frame, *std::move(films));
    }
    if (auto joined = Joined(figures); !joined.has_value()) {
      return std::unexpected(joined.error());
    }
    return render::RunStop::kNone;
  }

  // The films of the products of frame `frame`, resumed from the
  // checkpoint's when the frame is its frame in progress; fails as
  // FrameFilmsOf and ResumeFrame do.
  [[nodiscard]] std::expected<std::vector<std::unique_ptr<ProductFilm>>, Error>
  FilmsOfFrame(std::uint32_t frame) {
    auto films = FrameFilmsOf(*stage_, *settings_, *request_, frame);
    if (!films.has_value()) {
      return films;
    }
    if (auto resumed = ResumeFrame(frame, *films); !resumed.has_value()) {
      return std::unexpected(resumed.error());
    }
    return films;
  }

  // Has the product frames of `films`, frame `frame`'s, resume from the
  // checkpoint's, when the run resumes and the frame is its frame in
  // progress. Fails as Resume does.
  [[nodiscard]] std::expected<void, Error> ResumeFrame(
      std::uint32_t frame, std::vector<std::unique_ptr<ProductFilm>>& films) {
    if (!from_.resumed.has_value() || frame != from_.frame) {
      return {};
    }
    const render::CheckpointFrame& resumed = *from_.resumed;
    const std::size_t products =
        std::min(films.size(), resumed.products.size());
    for (std::size_t index = 0; index < products; ++index) {
      if (auto taken = Resume(*films.at(index), resumed.products.at(index));
          !taken.has_value()) {
        return taken;
      }
    }
    return {};
  }

  // The run is suspended at frame `frame`, of `films`, every render node
  // gone, the frame before written: writes the checkpoint of the frame,
  // when the run has checkpoints. Gives kSuspend; fails as the write does.
  [[nodiscard]] std::expected<render::RunStop, Error> Suspend(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFilm>>& films) {
    if (checkpoints_ == nullptr) {
      UMBRA_LOG_INFO(kCluster,
                     "Suspended, with no checkpoint: the frame in progress "
                     "is lost");
      return render::RunStop::kSuspend;
    }
    if (auto written = checkpoints_->WriteNow(
            CheckpointOf(request_->frames.at(frame), films));
        !written.has_value()) {
      return std::unexpected(written.error());
    }
    UMBRA_LOG_INFO(kCluster,
                   "Suspended: the checkpoint is {}; running the same "
                   "command again resumes the run",
                   checkpoints_->path());
    return render::RunStop::kSuspend;
  }

  // The run has no render node left at frame `frame`, of `films`, for
  // `why`, without a cluster to wait for another, the frame before
  // written: writes the checkpoint of the frame, when the run has
  // checkpoints, so that it resumes. Gives the run's error: `why`, saying
  // where the checkpoint is, or why it could not be written.
  [[nodiscard]] Error Abandon(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFilm>>& films,
      const Error& why) {
    if (checkpoints_ == nullptr) {
      return why;
    }
    if (auto written = checkpoints_->WriteNow(
            CheckpointOf(request_->frames.at(frame), films));
        !written.has_value()) {
      return {why.code(),
              std::format("{}; and its checkpoint could not be written: {}",
                          why.message(), written.error().message())};
    }
    return {why.code(),
            std::format("{}; the run resumes from its checkpoint, {}",
                        why.message(), checkpoints_->path())};
  }

  // How a frame's hand-out ended: as FrameRun gives it, with why the run
  // has no render node left, when it is abandoned, and the frame's report
  // so far, to be finished once it is written.
  struct FrameRan {
    FrameEnd end = FrameEnd::kRendered;
    std::optional<Error> why;
    PendingReport pending;
  };

  // The run stops at frame `frame`, of `films`, as `ran` says, the frame
  // before written: suspended, cancelled, or abandoned. Gives how, or the
  // run's error.
  [[nodiscard]] std::expected<render::RunStop, Error> Stopped(
      const FrameRan& ran, std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFilm>>& films) {
    switch (ran.end) {
      case FrameEnd::kSuspended:
        return Suspend(frame, films);
      case FrameEnd::kCancelled:
        UMBRA_LOG_INFO(kCluster,
                       "Cancelled: the frame in progress is not written, "
                       "and the frames written before it stay");
        return render::RunStop::kCancel;
      case FrameEnd::kAbandoned:
      case FrameEnd::kRendered:
        break;
    }
    return std::unexpected(
        Abandon(frame, films,
                ran.why.value_or(Error(ErrorCode::kInternal,
                                       "the run stopped for no reason"))));
  }

  // The frame rendered last could not be written, for `why`: writes the
  // checkpoint of that frame, when the run has checkpoints, so that the
  // run resumes at it and no later frame's checkpoint leaves it behind.
  // What the frame after it rendered meanwhile is given up. Gives the run's
  // error: `why`, saying where the checkpoint is, or why it could not be
  // written.
  [[nodiscard]] Error Unwritten(const Error& why) {
    if (checkpoints_ == nullptr) {
      return why;
    }
    if (auto kept = checkpoints_->WriteNow(
            writing_->CheckpointOfFailed(request_->frames.at(written_)));
        !kept.has_value()) {
      return {why.code(),
              std::format("{}; and its checkpoint could not be written: {}",
                          why.message(), kept.error().message())};
    }
    return {why.code(),
            std::format("{}; the run resumes from its checkpoint, {}",
                        why.message(), checkpoints_->path())};
  }

  // Waits for the write under way, if any, as Joined does, and reports
  // its frame, its figures in or not; fails as either does.
  [[nodiscard]] std::expected<void, Error> JoinedAndReported(
      RunFigures& figures) {
    if (auto joined = Joined(figures); !joined.has_value()) {
      return joined;
    }
    return SettleReport(Force::kYes);
  }

  // Waits for the render nodes' figures of the last frame, which they send
  // as the run ends, at most kSilence of the clock that judges a render
  // node silent, then reports it.
  [[nodiscard]] std::expected<void, Error> AwaitLastFigures() {
    const remote::Clock& clock = *pace_.clock;
    const auto until = clock() + remote::kSilence;
    while (pending_.has_value() && members_->HasLive() && clock() < until) {
      if (auto settled = SettleReport(Force::kNo); !settled.has_value()) {
        return settled;
      }
      const auto event = members_->Next();
      if (!event.has_value()) {
        break;
      }
      if (event->kind == MemberEvent::Kind::kLost) {
        members_->Remove(*event->member);
      } else if (event->kind == MemberEvent::Kind::kMessage) {
        KeepFigures(*event->member, event->received);
      }
    }
    return SettleReport(Force::kYes);
  }

  // Keeps the figures `received` carries from `member`, if any: kFigures,
  // or a clean kLeave, after which it is gone.
  void KeepFigures(Member& member, const cluster::Received& received) {
    if (received.kind == MessageKind::kFigures) {
      if (auto figures = remote::ReadFigures(received.payload)) {
        book_.Keep(member.figures.number, *std::move(figures));
      }
    } else if (received.kind == MessageKind::kLeave) {
      if (auto left = remote::ReadLeave(received.payload);
          left.has_value() && left->figures.has_value()) {
        book_.Keep(member.figures.number, *std::move(left->figures));
      }
      members_->Remove(member);
    }
  }

  // What the run does between two rounds of a frame's loop. A frame whose
  // write has failed is not written, so it is not reported: fails then,
  // with the write's error, which ends the frame that renders meanwhile,
  // and the run, whose error Joined gives. Reports the frame that rendered
  // last otherwise, once it is over, as SettleReport does.
  [[nodiscard]] std::expected<void, Error> Settled() {
    if (writing_ != nullptr && writing_->IsDone()) {
      if (const std::optional<Error> failure = writing_->failure()) {
        return std::unexpected(*failure);
      }
    }
    return SettleReport(Force::kNo);
  }

  // Reports the frame that rendered last, if it is not yet, once its write
  // has ended and every render node of it still in the run has sent its
  // figures; with kYes, its write joined, even though some are missing.
  // Its write did not fail (Settled, Joined): a frame that could not be
  // written is never reported. Fails as the request's frame_ended may not:
  // never.
  [[nodiscard]] std::expected<void, Error> SettleReport(Force force) {
    if (!pending_.has_value() || writing_ == nullptr) {
      return {};
    }
    if (force == Force::kNo &&
        (!writing_->IsDone() || !HasAllFigures(pending_->report))) {
      return {};
    }
    FrameReport report = std::move(pending_->report);
    const PendingReport& pending = *pending_;
    report.products = writing_->reports();
    report.time = writing_->ended() - pending.announced;
    report.end = writing_->ended() - start_;
    for (RenderNodeFrame& node : report.render_nodes) {
      if (node.lost == RenderNodeFrame::Lost::kNo) {
        node.figures = book_.Take(report.frame, node.number);
      }
    }
    report.peak_rss_bytes = render::PeakRssBytes();
    report.system = pending.meter.Read();
    report.hints = ReportHints(report);
    pending_.reset();
    UMBRA_LOG_INFO(kCluster, "{}", SummaryLine(report));
    if (request_->frame_ended) {
      request_->frame_ended(report);
    }
    reports_.push_back(std::move(report));
    return {};
  }

  // Whether every render node of `report` still in the run has sent its
  // figures of the frame: those lost or gone send none, but for a clean
  // leave's, sent with it.
  [[nodiscard]] bool HasAllFigures(const FrameReport& report) const {
    return std::ranges::all_of(
        report.render_nodes, [&](const RenderNodeFrame& node) {
          return !node.gone.empty() || members_->Find(node.number) == nullptr ||
                 book_.Has(report.frame, node.number);
        });
  }

  // Logs what the run's end says at info: the cluster map, then the
  // findings of its hints.
  void LogRunEnd() const {
    LogClusterMap();
    LogFindings();
  }

  // Logs the cluster map of the frames reported at info, in one message,
  // after the last frame's summary line; nothing when none was.
  void LogClusterMap() const {
    if (!reports_.empty()) {
      UMBRA_LOG_INFO(kCluster, "{}", ClusterMapText(ClusterMapOf(reports_)));
    }
  }

  // Logs at info each finding the frames' hints fired, once, as the first
  // frame to fire it measured it.
  void LogFindings() const {
    std::vector<render::Hint> logged;
    for (const FrameReport& report : reports_) {
      std::ranges::copy_if(report.hints, std::back_inserter(logged),
                           [&logged](const render::Hint& hint) {
                             return !IsLogged(logged, hint);
                           });
    }
    for (const render::Hint& hint : logged) {
      UMBRA_LOG_INFO(kCluster, "{}", render::HintLine(hint));
    }
  }

  // Whether `hint` is the same finding as one of `logged`.
  [[nodiscard]] static bool IsLogged(const std::vector<render::Hint>& logged,
                                     const render::Hint& hint) {
    return std::ranges::any_of(logged, [&](const render::Hint& other) {
      return render::IsSameFinding(hint, other);
    });
  }

  // The report of frame `frame`, of `films`, as it is announced: its
  // number, its time code, the run's count of frames and the file systems
  // its products are written to.
  [[nodiscard]] PendingReport PendingOf(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFilm>>& films) const {
    PendingReport pending{
        .report = {},
        .meter = {},
        .announced = std::chrono::steady_clock::now(),
    };
    pending.report.frame = frame;
    pending.report.time_code = request_->frames.at(frame);
    pending.report.run_frames = request_->frames.size();
    for (const std::unique_ptr<ProductFilm>& film : films) {
      pending.report.product_file_systems.emplace_back(
          core::NetworkFileSystemOf(film->product.file));
    }
    return pending;
  }

  // Announces frame `frame`, of `films`, and hands it out and folds it
  // until every product holds every pass, its products' films started as
  // `previous`, the frame before's write, frees them, or until the run
  // stops; gives how it ended, with its report so far.
  [[nodiscard]] std::expected<FrameRan, Error> RunFrame(
      std::uint32_t frame, std::vector<std::unique_ptr<ProductFilm>>& films,
      const FilmRelease& previous) {
    PendingReport pending = PendingOf(frame, films);
    BeginProgress(films);
    const remote::FrameAnnouncement announced = AnnouncementOf(frame, films);
    members_->SetCurrentFrame(frame);
    Announce(announced);
    FrameRun run(announced, *members_, films,
                 {
                     .folds = &folds_,
                     .previous = &previous,
                     .pace = &pace_,
                     .cluster = request_->cluster,
                     .awaited = &request_->awaited,
                     .control = request_->control,
                     .confirmation = &confirmation_,
                     .checkpoints = checkpoints_.get(),
                     .book = &book_,
                     .settle = &settle_,
                 },
                 request_->display);
    const auto ended = run.Run();
    if (!ended.has_value()) {
      return std::unexpected(ended.error());
    }
    pending.report.render =
        std::chrono::steady_clock::now() - pending.announced;
    pending.report.render_nodes = run.Result();
    return FrameRan{
        .end = *ended,
        .why = run.abandoned(),
        .pending = std::move(pending),
    };
  }

  // The write of `films`, frame `frame`'s, folded whole, started.
  [[nodiscard]] std::unique_ptr<FrameWrite> WriteOf(
      std::uint32_t frame, std::vector<std::unique_ptr<ProductFilm>> films) {
    written_ = frame;
    return std::make_unique<FrameWrite>(
        WrittenFrame{
            .frame = frame,
            .time_code = request_->frames.at(frame),
            .time_codes_per_second = stage_->time_codes_per_second(),
        },
        std::move(films), denoiser_, request_->writing);
  }

  // Waits for the write under way, if any, to end, and adds its products'
  // figures to `figures`; it stays, done, for the frame's report. Fails
  // when the frame could not be written, as Unwritten says.
  [[nodiscard]] std::expected<void, Error> Joined(RunFigures& figures) {
    if (writing_ == nullptr || joined_ == writing_.get()) {
      return {};
    }
    joined_ = writing_.get();
    auto written = writing_->Join();
    if (!written.has_value()) {
      return std::unexpected(Unwritten(written.error()));
    }
    figures.products.insert(figures.products.end(), written->begin(),
                            written->end());
    return {};
  }

  // Gives each of `films`, a frame's products, its "Rendering <file>"
  // line, shown in its turn, and the progress that counts into it, which
  // starts from the passes of the checkpoint it resumes from, if any.
  static void BeginProgress(std::vector<std::unique_ptr<ProductFilm>>& films) {
    for (const std::unique_ptr<ProductFilm>& film : films) {
      film->phase = std::make_unique<core::ProgressPhase>(
          std::format("Rendering {}", film->product.file), "spp",
          film->product.samples_per_pixel, core::ProgressRate::kShown,
          core::ProgressLine::kLater);
      film->progress = ProductProgress(film->phase.get());
      if (film->resumed != nullptr) {
        film->progress.Folded(kCheckpointNode, film->resumed->ranges.passes());
      }
    }
  }

  // The announcement of frame `frame`, whose products are those of
  // `films`, by their prims' paths.
  [[nodiscard]] remote::FrameAnnouncement AnnouncementOf(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFilm>>& films) const {
    remote::FrameAnnouncement announced{
        .frame = frame,
        .time_code = request_->frames.at(frame),
        .products = {},
    };
    for (const std::unique_ptr<ProductFilm>& film : films) {
      announced.products.push_back(film->product.path);
    }
    return announced;
  }

  // Announces `announced` to every render node in the run, whose devices
  // that fit it are not known until it commits it. One the announcement
  // does not reach is lost, as the frame's run finds.
  void Announce(const remote::FrameAnnouncement& announced) const {
    for (Member* const member : members_->accepted()) {
      if (member->IsLive()) {
        member->fit.reset();
        members_->Send(*member, announced);
      }
    }
  }

  const RunRequest* request_;
  const ext::usd::Scene* stage_;
  const std::string* settings_;
  Members* members_;
  // The two films of each product, by its index, reserved for the run.
  std::vector<FilmFold> folds_;
  // What sizes the blocks, from frame to frame.
  Pace pace_;
  // Where the run starts, and what it resumes from.
  RunStartAt from_;
  // The run's checkpoints; null for none.
  std::unique_ptr<Checkpoints> checkpoints_;
  // Serves every frame's write, one at a time.
  RunDenoiser denoiser_;
  // The write of the frame rendered last, that frame's number, and that
  // write once joined.
  std::unique_ptr<FrameWrite> writing_;
  std::uint32_t written_ = 0;
  const FrameWrite* UMBRA_NULLABLE joined_ = nullptr;
  // The figures the render nodes sent, until their frames' reports take
  // them; the frame rendered last, until reported; the reports so far.
  FrameBook book_;
  std::optional<PendingReport> pending_;
  std::vector<FrameReport> reports_;
  // When the run started, which the frames' ends count from.
  std::chrono::steady_clock::time_point start_ =
      std::chrono::steady_clock::now();
  // What a frame's loop does between two rounds: Settled.
  Settle settle_;
  // Whether a cancel is pending, from frame to frame; its prompt goes as
  // the run ends.
  CancelConfirmation confirmation_;
};

}  // namespace

std::expected<render::StageIdentity, Error> StageIdentityOf(
    const std::string& scene) {
  const auto stage = ext::usd::Scene::Open(scene);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  return IdentityOfStage(*stage);
}

namespace {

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
      *stored, request.frames.size(),
      [&request](std::uint64_t index) { return request.frames.at(index); });
  if (!first.has_value()) {
    return std::unexpected(NotResumable(first.error().message()));
  }
  const render::CheckpointFrame& in_progress = stored->frame;
  UMBRA_LOG_INFO(kCluster,
                 "Resuming the run in '{}' from its checkpoint, at {}, which "
                 "holds {}",
                 request.directory,
                 in_progress.frame.has_value()
                     ? std::format("frame {}", *in_progress.frame)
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
  const auto stage = ext::usd::Scene::Open(request.scene);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  const auto settings = RunSettingsPath(*stage, request.settings);
  if (!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  auto folds = ReserveFilms(*stage, *settings, request);
  if (!folds.has_value()) {
    return std::unexpected(folds.error());
  }
  auto identity = IdentityOfStage(*stage);
  if (!identity.has_value()) {
    return std::unexpected(identity.error());
  }
  auto started = CheckpointsOf(request, *settings, *identity, clock);
  if (!started.has_value()) {
    return std::unexpected(started.error());
  }
  auto& [start, checkpoints] = *started;
  members.Begin(
      {
          .scene = request.scene,
          .settings = *settings,
          .time_codes = request.frames,
          .current_frame = start.frame,
      },
      *std::move(identity));
  return Run(request, *stage, *settings, members, *std::move(folds), clock,
             std::move(start), std::move(checkpoints))
      .Render();
}

}  // namespace umbra::coordinator
