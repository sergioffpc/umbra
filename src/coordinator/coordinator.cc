// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator runs a distributed render. What it does, and why a
// fold of the partial films is the local render's image, is in
// include/umbra/coordinator/coordinator.h.
//
// 1. Open the stage, with every payload loaded as a render node loads it,
//    find the RenderSettings prim the render uses, and compute the stage's
//    identity: the digests of the layers it used, read as the render
//    delegate reads a render node's, and of the color configuration.
// 2. Read the settings at every frame's time code, and reserve each
//    product's two films (FilmFold) for its largest frame: the floats of
//    the planes of the vars a device renders, as the render delegate lays
//    them out (render::LayoutOf, device::PlanFilm).
// 3. Start accepting render nodes (Members, members.h): each that connects
//    is sent the run, with the frame in progress, and its join is accepted
//    when its identity is the coordinator's, refused otherwise.
// 4. For each frame: read the settings at its time code and convert their
//    products; give each a ledger of passes and a progress line. Announce
//    the frame with its products' paths to every render node, and to each
//    as it is accepted, then answer each block request, whichever render
//    node's, from the oldest product not yet folded whole, returned passes
//    first, a block sized by the render node's rate on the product and T,
//    or of one pass per device that fit the frame (kCommitted) without a
//    rate; a request that product has none left for waits. Let each film
//    due go once its product's films are free (kFilmReady, kFilmSend), and
//    fold it chunk by chunk as it arrives; once whole, its passes are no
//    more its render node's to hold, and the rate is measured from it.
//    Once a product holds every pass, send every render node an empty
//    block of it, and answer the requests that waited. Until every product
//    holds every pass. Rates carry from frame to frame. A product's films
//    start on the frame only once the frame before's write has freed them
//    (FilmRelease): until then its films due wait, and the loop looks again
//    at each round. Count each heartbeat's finished passes and each film
//    folded into the product frame's progress, and show the oldest product
//    frame not yet whole: its line and, on the display, its film, copied
//    after each fold.
// 4a. At each round, lose each render node that holds passes and has sent
//    no film for max(3·T, 3 passes at its rate), once it has a rate and no
//    film of its waits; Members loses the silent ones and those whose
//    connection closed. A render node lost, or that leaves (kLeave), is
//    removed: the passes it held return to their ledgers, its film arriving
//    is dropped and the next film let go, its unsent passes leave the
//    progress, and the requests that waited are answered again. Without a
//    render node left, wait for one with a cluster, fail without.
// 5. Once every product of the frame holds every pass, wait for the frame
//    before's write to end, then write this frame on a thread of its own
//    (FrameWrite) while the next frame is announced and renders: denoise
//    each product with a denoised var on the host, from the color, albedo
//    and normal planes of its film, write its file from its film's planes
//    where they lie, and free its films. The write's thread is the only
//    user of the denoiser, one write at a time.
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
//    kSilence, report it, log each finding of the run's hints once, and
//    close every connection.

#include "umbra/coordinator/coordinator.h"

#include <pxr/pxr.h>
#include <pxr/usd/usd/stage.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "film_display.h"
#include "members.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/film_fold.h"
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
#include "umbra/ext/usd/render_settings.h"
#include "umbra/ext/usd/stage.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/buffer_layout.h"
#include "umbra/render/denoiser.h"
#include "umbra/render/display.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/frame_summary.h"
#include "umbra/render/hints.h"
#include "umbra/render/product_file.h"
#include "umbra/render/render_product.h"
#include "umbra/render/render_vars.h"
#include "umbra/render/stage_identity.h"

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

// What sizes the render nodes' blocks: their rates, T, and the clock that
// times their films.
struct Pace {
  // Kept from frame to frame.
  Rates rates;
  // T.
  std::chrono::duration<double> film_interval{1.0};
  // Outlives the run.
  const remote::Clock* clock;
};

// A failure of the run with the render node: kUnavailable with `message`.
Error Lost(std::string_view message) {
  return {ErrorCode::kUnavailable, std::string(message)};
}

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
  // What has been folded, its file, frame and product.
  ProductFrameFigures figures;
  // The passes of the partial film arriving, from its header: one at a
  // time per product (FilmFold).
  device::PassRanges arriving;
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
// kInvalidArgument when the product has more vars than a film holds.
std::expected<std::unique_ptr<ProductFilm>, Error> FilmOf(
    render::RenderProduct product, std::uint32_t frame, std::size_t index) {
  auto film = std::make_unique<ProductFilm>();
  film->product = std::move(product);
  film->slots = render::LayoutOf(film->product).slots;
  std::vector<device::FilmVar> planes;
  for (const render::BufferSlot& slot : film->slots) {
    if (const auto rendered = render::RenderVarOf(slot.source).rendered) {
      planes.push_back(
          {.source = *rendered, .pixels = {}, .channels = slot.channels});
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
        std::format("{}: more vars than a film holds", film->product.file)));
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

// The films of the products of the frame at `time_code`, frame `frame` of
// `request`, whose RenderSettings prim on `stage` is at `settings`; fails
// as reading the settings, ProductsOf or FilmsOf does.
std::expected<std::vector<std::unique_ptr<ProductFilm>>, Error> FrameFilmsOf(
    const PXR_NS::UsdStage& stage, const std::string& settings,
    const RunRequest& request, std::uint32_t frame) {
  const std::optional<double> time_code = request.frames.at(frame);
  return ext::usd::ReadRenderSettings(stage, settings, time_code)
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
    const PXR_NS::UsdStage& stage, const std::string& settings,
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

// The layers `stage` used, as a digest reads them: each one's file, or its
// text when no regular file holds it, as the render delegate's
// Session::Layers reads a render node's (include/umbra/delegate/session.h),
// so that the same stage gives both the same identity.
std::vector<render::LayerSource> LayersOf(const PXR_NS::UsdStage& stage) {
  std::vector<render::LayerSource> sources;
  for (const PXR_NS::SdfLayerHandle& layer : stage.GetUsedLayers()) {
    render::LayerSource& source = sources.emplace_back();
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

// The identity of `stage`, which a render node's must match: see
// include/umbra/render/stage_identity.h.
std::expected<render::StageIdentity, Error> IdentityOfStage(
    const PXR_NS::UsdStage& stage) {
  return render::IdentityOf(LayersOf(stage));
}

// Which products' films a frame being written still holds: the films of
// a product are free for the next frame's folds once the write of its
// frame's film has ended. Thread-safe.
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

  // Frees the films of the `index`th product.
  void Free(std::size_t index) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    if (index < held_.size()) {
      held_.at(index) = Films::kFree;
    }
  }

  // Frees every product's films.
  void FreeAll() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    held_.assign(held_.size(), Films::kFree);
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
// before, once it is over. Fails as the report's hook may.
using Settle = std::function<std::expected<void, Error>()>;

// What a frame shares with its run: the two films of each product, by
// index, reserved for the run, which of them the frame before's write
// still holds, what sizes the blocks from frame to frame, whether
// render nodes may join from a cluster, which the run then waits for once
// it has none, where the render nodes' figures go, and what the run does
// between two rounds.
struct FrameShares {
  std::vector<FilmFold>* folds;
  const FilmRelease* previous;
  Pace* pace;
  Cluster cluster;
  FrameBook* book;
  const Settle* settle;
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
        book_(shares.book),
        settle_(shares.settle),
        display_(display) {}

  // Hands out and folds the frame's passes until every product holds
  // every pass, showing them meanwhile, and announcing the frame to each
  // render node that joins.
  [[nodiscard]] std::expected<void, Error> Run() {
    StartTakingLive();
    while (true) {
      if (auto settled = (*settle_)(); !settled.has_value()) {
        return settled;
      }
      Advance();
      if (auto started = StartFree(); !started.has_value()) {
        return started;
      }
      if (std::ranges::all_of(
              *films_, [](const auto& film) { return film->IsDone(); })) {
        return {};
      }
      if (auto watched = WatchFilms(); !watched.has_value()) {
        return watched;
      }
      const auto event = members_->Next();
      if (!event.has_value()) {
        return std::unexpected(event.error());
      }
      if (auto handled = Handle(*event); !handled.has_value()) {
        return handled;
      }
    }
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
  // on an accepted one's message, and returns the passes of one lost.
  [[nodiscard]] std::expected<void, Error> Handle(const MemberEvent& event) {
    switch (event.kind) {
      case MemberEvent::Kind::kNone:
        return {};
      case MemberEvent::Kind::kJoined:
        StartTaking(*event.member);
        Announce(*event.member);
        return {};
      case MemberEvent::Kind::kLost:
        UMBRA_LOG_WARNING(kCluster, "Lost {}: {}", event.member->Name(),
                          event.reason);
        return Gone(*event.member, event.reason, Loss::kLost);
      case MemberEvent::Kind::kMessage:
        return Handle(*event.member, event.received);
    }
    return {};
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
      if (auto started = film.fold->Start(film.layout.floats);
          !started.has_value()) {
        return std::unexpected(Error(ErrorCode::kInternal,
                                     std::format("{}: {}", film.product.file,
                                                 started.error().message())));
      }
    }
    AnswerWaiting();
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

  // Acts on one message of `member`.
  [[nodiscard]] std::expected<void, Error> Handle(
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

  // Keeps `member`'s commit of the frame, each device's fit, and logs it.
  [[nodiscard]] std::expected<void, Error> Committed(
      Member& member, std::span<const std::byte> payload) const {
    auto committed = remote::ReadCommitted(payload);
    if (!committed.has_value()) {
      return std::unexpected(Lost(committed.error().message()));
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
    }
    member.figures.commits.push_back(*std::move(committed));
    return {};
  }

  // Keeps `member`'s figures of a frame, for the frame's report.
  [[nodiscard]] std::expected<void, Error> Figures(
      const Member& member, std::span<const std::byte> payload) {
    auto figures = remote::ReadFigures(payload);
    if (!figures.has_value()) {
      return std::unexpected(Lost(figures.error().message()));
    }
    UMBRA_LOG_DEBUG(kCluster, "figures: {}, frame {}", member.Name(),
                    figures->frame);
    book_->Keep(member.figures.number, *std::move(figures));
    return {};
  }

  // `member` leaves the run, its films sent: a warning when a failure made
  // it leave, a line at info otherwise; the passes it held return. The
  // figures of a clean leave are kept for the frame's report.
  [[nodiscard]] std::expected<void, Error> Left(
      Member& member, std::span<const std::byte> payload) {
    auto left = remote::ReadLeave(payload);
    if (left.has_value() && left->figures.has_value()) {
      book_->Keep(member.figures.number, *std::move(left->figures));
    }
    std::string why = left.has_value() ? left->reason : "no reason";
    if (left.has_value() && !left->message.empty()) {
      why += ": " + left->message;
      UMBRA_LOG_WARNING(kCluster, "{} left the run: {}", member.Name(), why);
    } else {
      UMBRA_LOG_INFO(kCluster, "{} left the run: {}", member.Name(), why);
    }
    return Gone(member, "left: " + why, Loss::kLeft);
  }

  // `member` is gone, lost or left, as `why` says: it is removed from the
  // run, every pass it held of the frame returns, to be handed out again
  // first, its film arriving, if any, is discarded, the next film waiting
  // for its product's films is let go, and its unsent passes count no more
  // in the progress. Without a render node left, the run waits for one
  // with a cluster, and fails without.
  [[nodiscard]] std::expected<void, Error> Gone(Member& member,
                                                std::string_view why,
                                                Loss loss) {
    if (!member.IsLive()) {
      return {};
    }
    member.figures.gone = std::string(why);
    Taking& taking = TakingOf(member);
    StopTaking(member, taking);
    taking.loss = loss;
    taking.gone = std::string(why);
    Members::Remove(member);
    taking.measures.passes_returned += ReturnHeld(member);
    UMBRA_LOG_DEBUG(kCluster, "leave: {}, {}, {} passes returned",
                    member.Name(), why, taking.measures.passes_returned);
    AnswerWaitingRequests();
    if (members_->HasLive()) {
      return {};
    }
    if (cluster_ == Cluster::kNo) {
      return std::unexpected(Lost(std::format(
          "lost the last render node, {}: {}", member.Name(), why)));
    }
    UMBRA_LOG_INFO(kCluster, "Waiting for a render node to join");
    return {};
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
    ready_.erase(number);
    film_since_.erase(number);
    return passes;
  }

  // Answers `member`'s block request, unless it is of another frame, which
  // waits for its own: see Serve.
  [[nodiscard]] std::expected<void, Error> Answer(
      Member& member, std::span<const std::byte> payload) {
    const auto request = remote::ReadPassRequest(payload);
    if (!request.has_value()) {
      return std::unexpected(Lost(request.error().message()));
    }
    if (request->frame == frame_) {
      Serve(member);
    }
    return {};
  }

  // Answers a block request of `member` with passes of the oldest product
  // that some render node may still render, returned passes first, as many
  // as BlockSize gives. When that product has none left to hand out, the
  // request waits: until the product's passes are all folded, which ends
  // it, or until passes of it return. Once every product is folded, it
  // waits for the next frame.
  void Serve(Member& member) {
    for (const std::unique_ptr<ProductFilm>& film : *films_) {
      if (film->ended == ProductFilm::Told::kYes) {
        continue;
      }
      const device::PassBatch passes =
          film->ledger->Take(member.figures.number, BlockSize(member, *film));
      if (!passes.IsEmpty()) {
        Hand(member, *film, passes);
        return;
      }
      UMBRA_LOG_DEBUG(kCluster,
                      "assign: {}, frame {}, product {}, no pass left; the "
                      "request waits",
                      member.Name(), frame_, film->figures.product);
      break;
    }
    if (std::ranges::find(waiting_requests_, member.figures.number) ==
        waiting_requests_.end()) {
      waiting_requests_.push_back(member.figures.number);
    }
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

  // The passes `member` renders in T at its rate on `film`'s product, at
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
        std::floor(rate->second * pace_->film_interval.count());
    constexpr auto kMost =
        static_cast<double>(std::numeric_limits<std::uint32_t>::max());
    return static_cast<std::uint32_t>(std::clamp(passes, 1.0, kMost));
  }

  // Hands `passes` of `film`'s product frame to `member`. The render
  // node's first block of it starts the measure of its rate, and a block
  // to a render node that held nothing starts the time it may go without
  // sending a film.
  void Hand(Member& member, ProductFilm& film, device::PassBatch passes) {
    const std::uint32_t number = member.figures.number;
    const auto now = (*pace_->clock)();
    film.since.try_emplace(number, now);
    if (HeldBy(number) == passes.size()) {
      film_since_[number] = now;
    }
    const auto rate = pace_->rates.find({number, film.figures.product});
    UMBRA_LOG_DEBUG(
        kCluster,
        "assign: {}, frame {}, product {}, passes {} to {}, {}; {} left",
        member.Name(), frame_, film.figures.product, passes.first, passes.end,
        rate == pace_->rates.end()
            ? std::string("no rate yet")
            : std::format("at {:.3g} passes/s", rate->second),
        film.ledger->PassesLeft());
    members_->Send(member, remote::PassBlock{
                               .product =
                                   {
                                       .frame = frame_,
                                       .product = film.figures.product,
                                   },
                               .passes = passes,
                           });
  }

  // Every pass of `film`'s product frame is folded, so none can come back:
  // tells every render node that it has none left of it (an empty block),
  // which ends it, and those before it, there, and serves the requests
  // that waited for it.
  void End(ProductFilm& film) {
    film.ended = ProductFilm::Told::kYes;
    for (Member* const member : members_->accepted()) {
      if (member->IsLive()) {
        members_->Send(
            *member,
            remote::PassBlock{
                .product = {.frame = frame_, .product = film.figures.product},
                .passes = {.first = 0, .end = 0},
            });
      }
    }
    AnswerWaitingRequests();
  }

  // The passes render node `number` holds, of every product of the frame.
  [[nodiscard]] std::uint64_t HeldBy(std::uint32_t number) const {
    std::uint64_t held = 0;
    for (const std::unique_ptr<ProductFilm>& film : *films_) {
      held += film->ledger->Held(number).passes();
    }
    return held;
  }

  // Loses each render node that holds passes and has sent no film for
  // longer than max(3·T, 3 passes at its slowest rate on the products it
  // holds), though it may be heard: its devices hang, while its heartbeat
  // goes on. One with a film said ready and not yet folded is not judged:
  // the wait is the coordinator's, or the link's. One with no rate yet on
  // what it holds is not either: the time of a pass is not known.
  [[nodiscard]] std::expected<void, Error> WatchFilms() {
    const auto now = (*pace_->clock)();
    for (Member* const member : members_->accepted()) {
      const std::uint32_t number = member->figures.number;
      const auto since = film_since_.find(number);
      if (!member->IsLive() || since == film_since_.end() ||
          ready_[number] > 0 || HeldBy(number) == 0) {
        continue;
      }
      const std::optional<double> rate = SlowestRate(number);
      if (!rate.has_value()) {
        continue;
      }
      const std::chrono::duration<double> most =
          std::max(3.0 * pace_->film_interval,
                   std::chrono::duration<double>(3.0 / *rate));
      if (now - since->second <= most) {
        continue;
      }
      std::string why = std::format(
          "it held passes and sent no film for {:.3g} s",
          std::chrono::duration<double>(now - since->second).count());
      UMBRA_LOG_WARNING(kCluster, "Lost {}: {}", member->Name(), why);
      if (auto gone = Gone(*member, why, Loss::kLost); !gone.has_value()) {
        return gone;
      }
    }
    return {};
  }

  // The slowest rate of render node `number` on a product of the frame it
  // holds passes of; none when it has a rate on none.
  [[nodiscard]] std::optional<double> SlowestRate(std::uint32_t number) const {
    std::optional<double> slowest;
    for (const std::unique_ptr<ProductFilm>& film : *films_) {
      const auto rate = pace_->rates.find({number, film->figures.product});
      if (rate == pace_->rates.end() || rate->second <= 0.0 ||
          film->ledger->Held(number).passes() == 0) {
        continue;
      }
      slowest = std::min(slowest.value_or(rate->second), rate->second);
    }
    return slowest;
  }

  // The film of the product frame `product`, when it is of this frame.
  [[nodiscard]] std::expected<ProductFilm*, Error> FilmOf(
      remote::ProductFrame product) const {
    if (product.frame != frame_ || product.product >= films_->size()) {
      return std::unexpected(
          Lost(std::format("a film of frame {}, product {}, not rendering",
                           product.frame, product.product)));
    }
    return films_->at(product.product).get();
  }

  // A film of a product frame is due on `member`: lets it go at once when
  // the product's films are free, else once those before it have folded;
  // a film of a product whose films the frame before's write still holds
  // waits for them.
  [[nodiscard]] std::expected<void, Error> Authorize(
      Member& member, std::span<const std::byte> payload) {
    const auto ready = remote::ReadFilmReady(payload);
    if (!ready.has_value()) {
      return std::unexpected(Lost(ready.error().message()));
    }
    const auto film = FilmOf(ready->product);
    if (!film.has_value()) {
      return std::unexpected(film.error());
    }
    ++ready_[member.figures.number];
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

  // Lets `member` send its film of `product`.
  void Grant(Member& member, remote::ProductFrame product) {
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
  // product, hold no pass folded before, and have been let go.
  [[nodiscard]] std::expected<void, Error> Begin(
      const Member& member, std::span<const std::byte> payload) {
    auto head = remote::ReadFilmHead(payload);
    if (!head.has_value()) {
      return std::unexpected(Lost(head.error().message()));
    }
    const auto film = FilmOf(head->product);
    if (!film.has_value()) {
      return std::unexpected(film.error());
    }
    ProductFilm& into = **film;
    if (into.fold == nullptr) {
      return std::unexpected(Lost(
          std::format("a film of {} that was not let go", into.product.file)));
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
      return std::unexpected(
          Lost(std::format("a film of {} that does not fold: {}",
                           into.product.file, begun.error().message())));
    }
    into.arriving = std::move(head->ranges);
    return {};
  }

  // Folds the next chunk of a partial film of `member`; once the film is
  // whole, measures the render node's rate from it, and lets the next film
  // of the product go, if one waits.
  [[nodiscard]] std::expected<void, Error> Take(
      Member& member, std::span<const std::byte> payload) {
    const auto chunk = remote::ReadFilmChunk(payload);
    if (!chunk.has_value()) {
      return std::unexpected(Lost(chunk.error().message()));
    }
    const auto film = FilmOf(chunk->product);
    if (!film.has_value()) {
      return std::unexpected(film.error());
    }
    ProductFilm& into = **film;
    if (into.fold == nullptr) {
      return std::unexpected(Lost(
          std::format("a chunk of {} that was not let go", into.product.file)));
    }
    const std::uint64_t before = into.fold->folded().passes();
    const auto whole = into.fold->Fold(member.figures.number, chunk->bytes);
    if (!whole.has_value()) {
      return std::unexpected(
          Lost(std::format("a chunk of a film of {}: {}", into.product.file,
                           whole.error().message())));
    }
    if (*whole) {
      Folded(member, into, chunk->product, before);
    }
    return {};
  }

  // A film of `product` from `member`, `into`'s, has folded whole into it,
  // which held `before` passes: its passes are no more `member`'s to hold;
  // measures the render node's rate from it, counts it into the progress
  // and the display, lets the next film of the product go, if one waits,
  // and ends the product frame once every pass of it is folded.
  void Folded(const Member& member, ProductFilm& into,
              remote::ProductFrame product, std::uint64_t before) {
    const std::uint32_t number = member.figures.number;
    UMBRA_LOG_DEBUG(kCluster, "fold: {}, {} of {} passes, {} films, from {}",
                    into.product.file, into.fold->folded().passes(),
                    into.product.samples_per_pixel, into.fold->films(),
                    member.Name());
    into.ledger->Folded(number, into.arriving);
    NodeMeasures& measures = TakingOf(member).measures;
    measures.passes += into.arriving.passes();
    ++measures.films;
    if (auto& ready = ready_[number]; ready > 0) {
      --ready;
    }
    film_since_[number] = (*pace_->clock)();
    Measure(member, into);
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

  // A heartbeat of `member`: counts the passes it says it has finished of
  // each product frame of this frame into their progress; one of another
  // frame counts nothing.
  [[nodiscard]] std::expected<void, Error> Hear(
      const Member& member, std::span<const std::byte> payload) {
    const auto heartbeat = remote::ReadHeartbeat(payload);
    if (!heartbeat.has_value()) {
      return std::unexpected(Lost(heartbeat.error().message()));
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
  // Whether render nodes may join from a cluster.
  Cluster cluster_;
  FrameBook* book_;
  const Settle* settle_;
  render::Display* UMBRA_NULLABLE display_;
  // What it measures of each render node that takes part in the frame, by
  // its number.
  std::map<std::uint32_t, Taking> taking_;
  // The films ready of products whose films the frame before's write
  // still held, in the order they came.
  std::vector<WaitingFilm> waiting_;
  // The render nodes whose block request waits, by number, in the order
  // they asked.
  std::vector<std::uint32_t> waiting_requests_;
  // The films each render node has said ready and that have not folded
  // yet, by its number.
  std::map<std::uint32_t, std::uint32_t> ready_;
  // When each render node's last film folded, or it came to hold passes
  // holding none, by its number: what it may go without a film from.
  std::map<std::uint32_t, std::chrono::steady_clock::time_point> film_since_;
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
// current film, then frees the product's films for the next frame.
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
      release_.FreeAll();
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
  // freeing its films once written; stops at the first error, kept.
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
// and its figures are in.
class Run {
 public:
  // The run of `request`, on `stage`, with the RenderSettings prim at
  // `settings`, rendered by the render nodes of `members`, its films' rates
  // timed by `clock`; all outlive it. The films of the products are
  // `folds`, reserved for the run.
  // NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
  Run(const RunRequest& request UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const PXR_NS::UsdStage& stage UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const std::string& settings UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<FilmFold> folds,
      const remote::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : request_(&request),
        stage_(&stage),
        settings_(&settings),
        members_(&members),
        folds_(std::move(folds)),
        pace_{
            .rates = {},
            .film_interval = request.film_interval,
            .clock = &clock,
        },
        settle_([this] { return SettleReport(Force::kNo); }) {}

  // Renders every frame, then ends the run, waits for the last frame's
  // figures, reports it, and closes the connections.
  [[nodiscard]] std::expected<RunFigures, Error> Render() {
    RunFigures figures;
    for (const FilmFold& fold : folds_) {
      figures.film_bytes.push_back(fold.reserved_bytes());
    }
    auto rendered = RenderAll(figures);
    if (rendered.has_value()) {
      members_->End();
      rendered = AwaitLastFigures();
    }
    members_->Close();
    if (!rendered.has_value()) {
      return std::unexpected(rendered.error());
    }
    LogFindings();
    for (const Member* const member : members_->accepted()) {
      figures.render_nodes.push_back(member->figures);
    }
    figures.turned_away = members_->turned_away();
    figures.frames = std::move(reports_);
    return figures;
  }

 private:
  // Renders and writes every frame, each frame's products' figures into
  // `figures`, each frame reported but the last; the last write has ended
  // when it returns.
  [[nodiscard]] std::expected<void, Error> RenderAll(RunFigures& figures) {
    const FilmRelease none;
    for (std::size_t index = 0; index < request_->frames.size(); ++index) {
      const auto frame = static_cast<std::uint32_t>(index);
      auto films = FrameFilmsOf(*stage_, *settings_, *request_, frame);
      if (!films.has_value()) {
        // The frame's error comes first.
        [[maybe_unused]] const auto joined = Joined(figures);
        return std::unexpected(films.error());
      }
      auto ran = RunFrame(frame, *films,
                          writing_ != nullptr ? writing_->release() : none);
      // Every film of the frame before is free once the frame has
      // rendered: its write has ended, or ends now; it is reported then,
      // its figures in or not.
      if (auto joined = Joined(figures); !joined.has_value()) {
        return joined;
      }
      if (auto settled = SettleReport(Force::kYes); !settled.has_value()) {
        return settled;
      }
      if (!ran.has_value()) {
        return std::unexpected(ran.error());
      }
      pending_ = *std::move(ran);
      writing_ = WriteOf(frame, *std::move(films));
    }
    return Joined(figures);
  }

  // Waits for the render nodes' figures of the last frame, which they send
  // as the run ends, at most kSilence, then reports it.
  [[nodiscard]] std::expected<void, Error> AwaitLastFigures() {
    const auto until = std::chrono::steady_clock::now() + remote::kSilence;
    while (pending_.has_value() && members_->HasLive() &&
           std::chrono::steady_clock::now() < until) {
      if (auto settled = SettleReport(Force::kNo); !settled.has_value()) {
        return settled;
      }
      const auto event = members_->Next();
      if (!event.has_value()) {
        break;
      }
      if (event->kind == MemberEvent::Kind::kLost) {
        Members::Remove(*event->member);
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
      Members::Remove(member);
    }
  }

  // Reports the frame that rendered last, if it is not yet, once its write
  // has ended and every render node of it still in the run has sent its
  // figures; with kYes, its write joined, even though some are missing.
  // Fails as the request's frame_ended may not: never.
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

  // Announces frame `frame`, of `films`, and hands it out and folds it
  // until every product holds every pass, its products' films started as
  // `previous`, the frame before's write, frees them; gives its report so
  // far, to be finished once it is written.
  [[nodiscard]] std::expected<PendingReport, Error> RunFrame(
      std::uint32_t frame, std::vector<std::unique_ptr<ProductFilm>>& films,
      const FilmRelease& previous) {
    PendingReport pending{
        .report = {},
        .meter = {},
        .announced = std::chrono::steady_clock::now(),
    };
    pending.report.frame = frame;
    pending.report.time_code = request_->frames.at(frame);
    for (const std::unique_ptr<ProductFilm>& film : films) {
      pending.report.product_file_systems.emplace_back(
          core::NetworkFileSystemOf(film->product.file));
    }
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
                     .book = &book_,
                     .settle = &settle_,
                 },
                 request_->display);
    if (auto ran = run.Run(); !ran.has_value()) {
      return std::unexpected(ran.error());
    }
    pending.report.render =
        std::chrono::steady_clock::now() - pending.announced;
    pending.report.render_nodes = run.Result();
    return pending;
  }

  // The write of `films`, frame `frame`'s, folded whole, started.
  [[nodiscard]] std::unique_ptr<FrameWrite> WriteOf(
      std::uint32_t frame, std::vector<std::unique_ptr<ProductFilm>> films) {
    return std::make_unique<FrameWrite>(
        WrittenFrame{
            .frame = frame,
            .time_code = request_->frames.at(frame),
            .time_codes_per_second = stage_->GetTimeCodesPerSecond(),
        },
        std::move(films), denoiser_, request_->writing);
  }

  // Waits for the write under way, if any, to end, and adds its products'
  // figures to `figures`; it stays, done, for the frame's report.
  [[nodiscard]] std::expected<void, Error> Joined(RunFigures& figures) {
    if (writing_ == nullptr || joined_ == writing_.get()) {
      return {};
    }
    joined_ = writing_.get();
    auto written = writing_->Join();
    if (!written.has_value()) {
      return std::unexpected(written.error());
    }
    figures.products.insert(figures.products.end(), written->begin(),
                            written->end());
    return {};
  }

  // Gives each of `films`, a frame's products, its "Rendering <file>"
  // line, shown in its turn, and the progress that counts into it.
  static void BeginProgress(std::vector<std::unique_ptr<ProductFilm>>& films) {
    for (const std::unique_ptr<ProductFilm>& film : films) {
      film->phase = std::make_unique<core::ProgressPhase>(
          std::format("Rendering {}", film->product.file), "spp",
          film->product.samples_per_pixel, core::ProgressRate::kShown,
          core::ProgressLine::kLater);
      film->progress = ProductProgress(film->phase.get());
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
  const PXR_NS::UsdStage* stage_;
  const std::string* settings_;
  Members* members_;
  // The two films of each product, by its index, reserved for the run.
  std::vector<FilmFold> folds_;
  // What sizes the blocks, from frame to frame.
  Pace pace_;
  // Serves every frame's write, one at a time.
  RunDenoiser denoiser_;
  // The write of the frame rendered last, and that write once joined.
  std::unique_ptr<FrameWrite> writing_;
  const FrameWrite* UMBRA_NULLABLE joined_ = nullptr;
  // The figures the render nodes sent, until their frames' reports take
  // them; the frame rendered last, until reported; the reports so far.
  FrameBook book_;
  std::optional<PendingReport> pending_;
  std::vector<FrameReport> reports_;
  // When the run started, which the frames' ends count from.
  std::chrono::steady_clock::time_point start_ =
      std::chrono::steady_clock::now();
  // What a frame's loop does between two rounds: SettleReport.
  Settle settle_;
};

}  // namespace

std::expected<render::StageIdentity, Error> StageIdentityOf(
    const std::string& scene) {
  const auto stage = ext::usd::OpenStage(scene);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  return IdentityOfStage(**stage);
}

std::expected<RunFigures, Error> Coordinate(cluster::Listener& listener,
                                            const RunRequest& request,
                                            const remote::Clock& clock) {
  const auto stage = ext::usd::OpenStage(request.scene);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  const auto settings = ext::usd::SettingsPathOf(**stage, request.settings);
  if (!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  auto folds = ReserveFilms(**stage, *settings, request);
  if (!folds.has_value()) {
    return std::unexpected(folds.error());
  }
  auto identity = IdentityOfStage(**stage);
  if (!identity.has_value()) {
    return std::unexpected(identity.error());
  }
  Members members(listener,
                  {
                      .scene = request.scene,
                      .settings = *settings,
                      .time_codes = request.frames,
                      .film_interval = request.film_interval,
                      .current_frame = 0,
                  },
                  *std::move(identity), clock);
  return Run(request, **stage, *settings, members, *std::move(folds), clock)
      .Render();
}

}  // namespace umbra::coordinator
