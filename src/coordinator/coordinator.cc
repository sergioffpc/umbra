// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator runs a distributed render. What it does, and why a
// fold of the partial films is the local render's image, is in
// include/umbra/coordinator/coordinator.h.
//
// 1. Open the stage, with every payload loaded as a render node loads it,
//    and find the RenderSettings prim the render uses.
// 2. Read the settings at every frame's time code, and reserve each
//    product's two films (FilmFold) for its largest frame: the floats of
//    the planes of the vars a device renders, as the render delegate lays
//    them out (render::LayoutOf, device::PlanFilm).
// 3. Wait for a render node, send it the run, read its join and accept it.
// 4. For each frame: read the settings at its time code and convert their
//    products; give each a pass counter, a progress line, and start its
//    films on the frame.
//    Announce the frame, then answer each block request from the oldest
//    product with passes left, a block sized by the render node's rate on
//    the product and T, let each film due go once its product's films are
//    free (kFilmReady, kFilmSend), and fold it chunk by chunk as it
//    arrives, measuring the rate from it once whole, until every product
//    holds every pass. Count each heartbeat's finished passes and each
//    film folded into the product frame's progress, and show the oldest
//    product frame not yet whole: its line and, on the display, its film,
//    copied after each fold.
// 5. Denoise each product with a denoised var on the host, from the color,
//    albedo and normal planes of its film, and write its file from its
//    film's planes where they lie.
// 6. End the run.

#include "umbra/coordinator/coordinator.h"

#include <pxr/pxr.h>
#include <pxr/usd/usd/stage.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "film_display.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/film_fold.h"
#include "umbra/coordinator/product_progress.h"
#include "umbra/coordinator/products.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/ext/usd/render_settings.h"
#include "umbra/ext/usd/stage.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/buffer_layout.h"
#include "umbra/render/denoiser.h"
#include "umbra/render/display.h"
#include "umbra/render/product_file.h"
#include "umbra/render/render_product.h"
#include "umbra/render/render_vars.h"

namespace umbra::coordinator {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;
using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// How long a Receive or an Accept waits before the coordinator looks again.
constexpr std::chrono::milliseconds kPoll{250};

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

// One product frame on the coordinator: its pass counter, and its films,
// into which the partial films fold.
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
  // The passes not yet handed out; made with the product.
  std::unique_ptr<device::PassCounter> counter;
  // Its two films, reserved for the run; null until the frame starts.
  FilmFold* UMBRA_NULLABLE fold = nullptr;
  // What has been folded, its file, frame and product.
  ProductFrameFigures figures;
  // The passes of the partial film arriving, from its header.
  std::uint64_t arriving = 0;
  // Where the render node's next rate on the product is measured from:
  // when its first block was handed, then when its last film arrived
  // whole; none before its first block.
  std::optional<std::chrono::steady_clock::time_point> since;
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
  film->counter =
      std::make_unique<device::PassCounter>(film->product.samples_per_pixel);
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

// The render node of the run, and its connection.
struct Member {
  // The connections the transport opened; the first is the one the run
  // uses.
  cluster::Link link;
  // As it joined.
  RenderNodeFigures figures;
};

// The next message on `member`'s connection, waiting as long as it takes;
// fails when the connection closes or fails, naming the render node.
std::expected<cluster::Received, Error> Await(Member& member) {
  while (true) {
    const auto received = member.link.control->Receive(kPoll);
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      return std::unexpected(Lost(std::format(
          "lost render node {} ({})", member.figures.number,
          member.figures.host.empty() ? "joining" : member.figures.host)));
    }
    if (received->status == ReceiveStatus::kMessage) {
      return *received;
    }
    std::this_thread::yield();
  }
}

// One frame of the run, as the coordinator hands it out and folds it.
class FrameRun {
 public:
  // Frame `frame` of `films`, rendered by `member`, whose blocks `pace`
  // sizes, and whose rates it measures into `pace`, shown on `display`, if
  // any; all outlive it.
  FrameRun(std::uint32_t frame, Member& member UMBRA_LIFETIME_CAPTURE_BY_THIS,
           std::vector<std::unique_ptr<ProductFilm>>& films
               UMBRA_LIFETIME_CAPTURE_BY_THIS,
           Pace& pace UMBRA_LIFETIME_CAPTURE_BY_THIS,
           render::Display* UMBRA_NULLABLE display
               UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(frame),
        member_(&member),
        films_(&films),
        pace_(&pace),
        display_(display) {}

  // Hands out and folds the frame's passes until every product holds
  // every pass, showing them meanwhile.
  [[nodiscard]] std::expected<void, Error> Run() {
    Advance();
    while (!std::ranges::all_of(
        *films_, [](const auto& film) { return film->IsDone(); })) {
      const auto received = Await(*member_);
      if (!received.has_value()) {
        return std::unexpected(received.error());
      }
      if (auto handled = Handle(*received); !handled.has_value()) {
        return handled;
      }
    }
    return {};
  }

 private:
  // Acts on one message of the render node.
  [[nodiscard]] std::expected<void, Error> Handle(
      const cluster::Received& received) {
    switch (received.kind) {
      case MessageKind::kCommitted:
        UMBRA_LOG_DEBUG(kCluster, "commit: render node {} committed frame {}",
                        member_->figures.number, frame_);
        return {};
      case MessageKind::kBlockRequest:
        return Answer(received.payload);
      case MessageKind::kFilmReady:
        return Authorize(received.payload);
      case MessageKind::kFilmHeader:
        return Begin(received.payload);
      case MessageKind::kFilmChunk:
        return Take(received.payload);
      case MessageKind::kHeartbeat:
        return Hear(received.payload);
      default:
        UMBRA_LOG_DEBUG(kCluster, "a {} message ignored",
                        cluster::MessageKindName(received.kind));
        return {};
    }
  }

  // Answers a block request with passes of the oldest product that has
  // some left, as many as BlockSize gives, then an empty block of it once
  // it has none; a request of another frame, or that the frame has no
  // pass left for, waits.
  [[nodiscard]] std::expected<void, Error> Answer(
      std::span<const std::byte> payload) {
    const auto request = remote::ReadPassRequest(payload);
    if (!request.has_value()) {
      return std::unexpected(Lost(request.error().message()));
    }
    if (request->frame != frame_) {
      return {};
    }
    for (const std::unique_ptr<ProductFilm>& film : *films_) {
      const device::PassBatch passes = film->counter->Take(BlockSize(*film));
      if (!passes.IsEmpty()) {
        return Hand(*film, passes);
      }
    }
    return {};
  }

  // The passes the render node renders in T at its rate on `film`'s
  // product, at least 1; one per device without a rate. The counter cuts
  // it to the passes left.
  [[nodiscard]] std::uint32_t BlockSize(const ProductFilm& film) const {
    const auto rate =
        pace_->rates.find({member_->figures.number, film.figures.product});
    if (rate == pace_->rates.end()) {
      return static_cast<std::uint32_t>(
          std::max<std::size_t>(member_->figures.devices.size(), 1));
    }
    const double passes =
        std::floor(rate->second * pace_->film_interval.count());
    constexpr auto kMost =
        static_cast<double>(std::numeric_limits<std::uint32_t>::max());
    return static_cast<std::uint32_t>(std::clamp(passes, 1.0, kMost));
  }

  // Hands `passes` of `film`'s product frame to the render node, then an
  // empty block of it when its counter has no pass left. The render node's
  // first block of it starts the measure of its rate.
  [[nodiscard]] std::expected<void, Error> Hand(ProductFilm& film,
                                                device::PassBatch passes) {
    const remote::ProductFrame product{
        .frame = frame_,
        .product = film.figures.product,
    };
    if (!film.since.has_value()) {
      film.since = (*pace_->clock)();
    }
    UMBRA_LOG_DEBUG(kCluster,
                    "assign: render node {}, frame {}, product {}, passes {} "
                    "to {}, {} left",
                    member_->figures.number, frame_, product.product,
                    passes.first, passes.end,
                    film.counter->count() -
                        std::min(film.counter->taken(), film.counter->count()));
    auto sent = remote::Send(*member_->link.control, remote::PassBlock{
                                                         .product = product,
                                                         .passes = passes,
                                                     });
    if (sent.has_value() && film.counter->taken() >= film.counter->count()) {
      sent = remote::Send(*member_->link.control,
                          remote::PassBlock{
                              .product = product,
                              .passes = {.first = 0, .end = 0},
                          });
    }
    if (!sent.has_value()) {
      return std::unexpected(Lost(sent.error().message()));
    }
    return {};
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

  // A film of a product frame is due on the render node: lets it go at
  // once when the product's films are free, else once those before it
  // have folded.
  [[nodiscard]] std::expected<void, Error> Authorize(
      std::span<const std::byte> payload) {
    const auto ready = remote::ReadFilmReady(payload);
    if (!ready.has_value()) {
      return std::unexpected(Lost(ready.error().message()));
    }
    const auto film = FilmOf(ready->product);
    if (!film.has_value()) {
      return std::unexpected(film.error());
    }
    FilmFold& fold = *(*film)->fold;
    if (fold.Ready(member_->figures.number) == FilmFold::Answer::kWait) {
      return {};
    }
    return Grant(ready->product);
  }

  // Lets the render node send its film of `product`.
  [[nodiscard]] std::expected<void, Error> Grant(
      remote::ProductFrame product) const {
    if (auto sent = remote::Send(*member_->link.control,
                                 remote::FilmGrant{.product = product});
        !sent.has_value()) {
      return std::unexpected(Lost(sent.error().message()));
    }
    return {};
  }

  // Begins a partial film, from its header: it must fit its product, hold
  // no pass folded before, and have been let go.
  [[nodiscard]] std::expected<void, Error> Begin(
      std::span<const std::byte> payload) {
    auto head = remote::ReadFilmHead(payload);
    if (!head.has_value()) {
      return std::unexpected(Lost(head.error().message()));
    }
    const auto film = FilmOf(head->product);
    if (!film.has_value()) {
      return std::unexpected(film.error());
    }
    ProductFilm& into = **film;
    const bool beyond =
        !head->ranges.ranges().empty() &&
        head->ranges.ranges().back().end > into.product.samples_per_pixel;
    auto begun = beyond ? std::expected<void, Error>(std::unexpected(Error(
                              ErrorCode::kInvalidArgument,
                              std::format("passes beyond {}",
                                          into.product.samples_per_pixel))))
                        : into.fold->Begin(member_->figures.number,
                                           head->ranges, head->floats);
    if (!begun.has_value()) {
      return std::unexpected(
          Lost(std::format("a film of {} that does not fold: {}",
                           into.product.file, begun.error().message())));
    }
    into.arriving = head->ranges.passes();
    return {};
  }

  // Folds the next chunk of a partial film; once the film is whole,
  // measures the render node's rate from it, and lets the next film of the
  // product go, if one waits.
  [[nodiscard]] std::expected<void, Error> Take(
      std::span<const std::byte> payload) {
    const auto chunk = remote::ReadFilmChunk(payload);
    if (!chunk.has_value()) {
      return std::unexpected(Lost(chunk.error().message()));
    }
    const auto film = FilmOf(chunk->product);
    if (!film.has_value()) {
      return std::unexpected(film.error());
    }
    ProductFilm& into = **film;
    const std::uint64_t before = into.fold->folded().passes();
    const auto whole = into.fold->Fold(member_->figures.number, chunk->bytes);
    if (!whole.has_value()) {
      return std::unexpected(
          Lost(std::format("a chunk of a film of {}: {}", into.product.file,
                           whole.error().message())));
    }
    if (!*whole) {
      return {};
    }
    UMBRA_LOG_DEBUG(kCluster, "fold: {}, {} of {} passes, {} films",
                    into.product.file, into.fold->folded().passes(),
                    into.product.samples_per_pixel, into.fold->films());
    Measure(into);
    into.progress.Folded(member_->figures.number,
                         into.fold->folded().passes() - before);
    if (chunk->product.product == shown_ && shown_film_.has_value()) {
      shown_film_.value().Show(into.fold->film());
    }
    Advance();
    if (into.fold->GrantNext().has_value()) {
      return Grant(chunk->product);
    }
    return {};
  }

  // Measures the render node's rate on `film`'s product from the film of
  // `film.arriving` passes that has just folded whole: its passes over the
  // time since the last film, or the first block. A film that took no
  // time measures nothing.
  void Measure(ProductFilm& film) {
    const auto now = (*pace_->clock)();
    const std::chrono::duration<double> elapsed =
        now - film.since.value_or(now);
    film.since = now;
    if (film.arriving == 0 || elapsed.count() <= 0.0) {
      return;
    }
    const double rate = static_cast<double>(film.arriving) / elapsed.count();
    pace_->rates[{member_->figures.number, film.figures.product}] = rate;
    UMBRA_LOG_DEBUG(kCluster,
                    "rate: render node {}, product {}, {:.3g} passes/s",
                    member_->figures.number, film.figures.product, rate);
  }

  // A heartbeat: counts the passes the render node says it has finished of
  // each product frame of this frame into their progress; one of another
  // frame counts nothing.
  [[nodiscard]] std::expected<void, Error> Hear(
      std::span<const std::byte> payload) {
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
      films_->at(index)->progress.Heard(member_->figures.number,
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
    FilmDisplay& shown =
        shown_film_.emplace(*display_, film.product, film.slots, film.layout);
    if (film.fold->folded().passes() > 0) {
      shown.Show(film.fold->film());
    }
  }

  std::uint32_t frame_;
  Member* member_;
  std::vector<std::unique_ptr<ProductFilm>>* films_;
  Pace* pace_;
  render::Display* UMBRA_NULLABLE display_;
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

// Denoises `film`'s color into its denoised buffers, which it has, with
// `denoiser`, as a phase of its own, "Denoising <file>".
std::expected<void, Error> DenoiseFilm(const ProductFilm& film,
                                       FrameBuffers& buffers,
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
  core::ProgressPhase phase(
      std::format("Denoising {}", product.file), "pixels",
      static_cast<std::uint64_t>(product.window.width()) *
          static_cast<std::uint64_t>(product.window.height()));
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
  // One image, denoised once, in every denoised var.
  for (std::vector<float>& other : std::span(buffers.denoised).subspan(1)) {
    std::ranges::copy(output, other.begin());
  }
  static_cast<void>(phase.Finish());
  return {};
}

// Writes `film`'s product, of frame `frame`, from `buffers`, whose stage
// counts `time_codes_per_second`.
std::expected<void, Error> Write(const ProductFilm& film,
                                 const FrameBuffers& buffers,
                                 std::optional<double> frame,
                                 double time_codes_per_second) {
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
  UMBRA_LOG_INFO(kCluster, "Wrote {}", film.product.file);
  return {};
}

// The connections of the first render node to connect to `listener`,
// waiting as long as it takes.
std::expected<cluster::Link, Error> AcceptLink(cluster::Listener& listener) {
  while (true) {
    auto accepted = listener.Accept(kPoll);
    if (!accepted.has_value()) {
      return std::unexpected(accepted.error());
    }
    if (accepted->has_value()) {
      return std::move(**accepted);
    }
    std::this_thread::yield();
  }
}

// Waits for a render node to connect to `listener`, then sends it `run`,
// reads its join and accepts it.
std::expected<Member, Error> Admit(cluster::Listener& listener,
                                   const remote::RunMessage& run) {
  auto link = AcceptLink(listener);
  if (!link.has_value()) {
    return std::unexpected(link.error());
  }
  Member member{.link = *std::move(link), .figures = {}};
  member.figures.number = member.link.session;
  if (auto sent = remote::Send(*member.link.control, run); !sent.has_value()) {
    return std::unexpected(Lost(sent.error().message()));
  }
  const auto received = Await(member);
  if (!received.has_value()) {
    return std::unexpected(received.error());
  }
  if (received->kind != MessageKind::kJoin) {
    return std::unexpected(Lost(std::format(
        "render node {} sent a {} message instead of joining",
        member.figures.number, cluster::MessageKindName(received->kind))));
  }
  auto join = remote::ReadJoin(received->payload);
  if (!join.has_value()) {
    return std::unexpected(Lost(join.error().message()));
  }
  member.figures.host = std::move(join->host);
  member.figures.devices = std::move(join->devices);
  member.figures.load_time = join->load_time;
  if (auto sent = member.link.control->Send(MessageKind::kAccepted, {});
      !sent.has_value()) {
    return std::unexpected(Lost(sent.error().message()));
  }
  UMBRA_LOG_INFO(kCluster, "Render node {} ({}) joined, with {} {}",
                 member.figures.number, member.figures.host,
                 member.figures.devices.size(),
                 member.figures.devices.size() == 1 ? "device" : "devices");
  return member;
}

// A run of `request`, once its render node is admitted: the frames one
// after another, each announced, handed out and folded, then denoised and
// written.
class Run {
 public:
  // The run of `request`, on `stage`, with the RenderSettings prim at
  // `settings`, rendered by `member`, its films' rates timed by `clock`;
  // all outlive it. The films of the products are `folds`, reserved for
  // the run.
  // NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
  Run(const RunRequest& request UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const PXR_NS::UsdStage& stage UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const std::string& settings UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Member& member UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<FilmFold> folds,
      const remote::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : request_(&request),
        stage_(&stage),
        settings_(&settings),
        member_(&member),
        folds_(std::move(folds)),
        pace_{
            .rates = {},
            .film_interval = request.film_interval,
            .clock = &clock,
        } {}

  // Renders every frame, then ends the run and closes the connection.
  [[nodiscard]] std::expected<RunFigures, Error> Render() {
    RunFigures figures;
    figures.render_nodes.push_back(member_->figures);
    for (const FilmFold& fold : folds_) {
      figures.film_bytes.push_back(fold.reserved_bytes());
    }
    for (std::size_t index = 0; index < request_->frames.size(); ++index) {
      auto rendered = RenderFrame(static_cast<std::uint32_t>(index));
      if (!rendered.has_value()) {
        return std::unexpected(rendered.error());
      }
      figures.products.insert(figures.products.end(), rendered->begin(),
                              rendered->end());
    }
    if (auto ended = member_->link.control->Send(MessageKind::kEnd, {});
        !ended.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "the end not sent: {}",
                      ended.error().message());
    }
    member_->link.control->Close();
    return figures;
  }

 private:
  // Renders frame `frame`, and gives the figures of its products.
  [[nodiscard]] std::expected<std::vector<ProductFrameFigures>, Error>
  RenderFrame(std::uint32_t frame) {
    const std::optional<double> time_code = request_->frames.at(frame);
    const auto settings =
        ext::usd::ReadRenderSettings(*stage_, *settings_, time_code);
    if (!settings.has_value()) {
      return std::unexpected(settings.error());
    }
    auto films = FrameFilmsOf(*stage_, *settings_, *request_, frame);
    if (!films.has_value()) {
      return std::unexpected(films.error());
    }
    if (auto started = Start(*films); !started.has_value()) {
      return std::unexpected(started.error());
    }
    if (auto sent = remote::Send(*member_->link.control,
                                 Announcement(frame, *settings));
        !sent.has_value()) {
      return std::unexpected(Lost(sent.error().message()));
    }
    if (auto ran =
            FrameRun(frame, *member_, *films, pace_, request_->display).Run();
        !ran.has_value()) {
      return std::unexpected(ran.error());
    }
    return FinishAll(*films, time_code);
  }

  // Finishes every film of `films`, a frame's at `time_code`, folded whole,
  // and gives their figures.
  [[nodiscard]] std::expected<std::vector<ProductFrameFigures>, Error>
  FinishAll(std::vector<std::unique_ptr<ProductFilm>>& films,
            std::optional<double> time_code) {
    std::vector<ProductFrameFigures> products;
    for (const std::unique_ptr<ProductFilm>& film : films) {
      if (auto finished = Finish(*film, time_code); !finished.has_value()) {
        return std::unexpected(finished.error());
      }
      products.push_back(film->figures);
    }
    return products;
  }

  // The announcement of frame `frame`, whose settings are `settings`: its
  // products by their paths, or the settings' own for their implicit one.
  [[nodiscard]] remote::FrameAnnouncement Announcement(
      std::uint32_t frame, const ext::usd::SettingsPrim& settings) const {
    remote::FrameAnnouncement announced{
        .frame = frame,
        .time_code = request_->frames.at(frame),
        .products = {},
    };
    for (const ext::usd::SettingsProduct& product : settings.products) {
      announced.products.push_back(product.path);
    }
    if (announced.products.empty()) {
      announced.products.push_back(settings.path);
    }
    return announced;
  }

  // Starts the films of `films`, a frame's products, each on its product's
  // two films. Fails with kInternal for a product the reservation did not
  // see, and as FilmFold::Start does for a frame larger than it reserved.
  [[nodiscard]] std::expected<void, Error> Start(
      std::vector<std::unique_ptr<ProductFilm>>& films) {
    if (films.size() > folds_.size()) {
      return std::unexpected(
          Error(ErrorCode::kInternal,
                std::format("{} products, films reserved for {}", films.size(),
                            folds_.size())));
    }
    for (std::size_t index = 0; index < films.size(); ++index) {
      ProductFilm& film = *films.at(index);
      film.phase = std::make_unique<core::ProgressPhase>(
          std::format("Rendering {}", film.product.file), "spp",
          film.product.samples_per_pixel, core::ProgressRate::kShown,
          core::ProgressLine::kLater);
      film.progress = ProductProgress(film.phase.get());
      film.fold = &folds_.at(index);
      if (auto started = film.fold->Start(film.layout.floats);
          !started.has_value()) {
        return std::unexpected(Error(ErrorCode::kInternal,
                                     std::format("{}: {}", film.product.file,
                                                 started.error().message())));
      }
    }
    return {};
  }

  // Denoises `film`, folded whole, if it asks for it, and writes it, a
  // product of the frame at `time_code`.
  [[nodiscard]] std::expected<void, Error> Finish(
      ProductFilm& film, std::optional<double> time_code) {
    FrameBuffers buffers = BuffersOf(film, film.fold->film());
    if (HasDenoisedVar(film)) {
      const auto denoiser = TheDenoiser();
      if (!denoiser.has_value()) {
        return std::unexpected(denoiser.error());
      }
      if (auto denoised = DenoiseFilm(film, buffers, **denoiser);
          !denoised.has_value()) {
        return denoised;
      }
    }
    film.figures.folded = film.fold->folded();
    film.figures.passes_folded = film.fold->folded().passes();
    film.figures.films = film.fold->films();
    return Write(film, buffers, time_code, stage_->GetTimeCodesPerSecond());
  }

  // The denoiser, created on the host's CPU the first time a product needs
  // it, and kept for the run.
  [[nodiscard]] std::expected<render::Denoiser*, Error> TheDenoiser() {
    if (denoiser_ == nullptr) {
      auto created = render::Denoiser::Create(render::DenoiseDeviceOf({}));
      if (!created.has_value()) {
        return std::unexpected(created.error());
      }
      denoiser_ = *std::move(created);
    }
    return denoiser_.get();
  }

  const RunRequest* request_;
  const PXR_NS::UsdStage* stage_;
  const std::string* settings_;
  Member* member_;
  // The two films of each product, by its index, reserved for the run.
  std::vector<FilmFold> folds_;
  // What sizes the blocks, from frame to frame.
  Pace pace_;
  // Null until a product with a denoised var is written.
  std::unique_ptr<render::Denoiser> denoiser_;
};

}  // namespace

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
  auto member = Admit(listener, {
                                    .scene = request.scene,
                                    .settings = *settings,
                                    .time_codes = request.frames,
                                    .film_interval = request.film_interval,
                                    .current_frame = 0,
                                });
  if (!member.has_value()) {
    return std::unexpected(member.error());
  }
  return Run(request, **stage, *settings, *member, *std::move(folds), clock)
      .Render();
}

}  // namespace umbra::coordinator
