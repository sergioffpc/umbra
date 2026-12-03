// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator runs a distributed render. What it does, and why a
// fold of the partial films is the local render's image, is in
// include/umbra/coordinator/coordinator.h.
//
// 1. Open the stage, with every payload loaded as a render node loads it,
//    and find the RenderSettings prim the render uses.
// 2. Wait for a render node, send it the run, read its join and accept it.
// 3. For each frame: read the settings at its time code and convert their
//    products; give each a pass counter, render buffers laid out as the
//    render delegate lays them out (render::LayoutOf), and the film planes
//    over the buffers of the vars a device renders, in the film's order.
//    Announce the frame, then answer each block request from the oldest
//    product with passes left, and fold each partial film as its last
//    chunk arrives, until every product holds every pass.
// 4. Denoise each product with a denoised var on the host, from its
//    color, albedo and normal buffers, and write its file.
// 5. End the run.

#include "umbra/coordinator/coordinator.h"

#include <pxr/pxr.h>
#include <pxr/usd/usd/stage.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/products.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/ext/usd/render_settings.h"
#include "umbra/ext/usd/stage.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/buffer_layout.h"
#include "umbra/render/denoiser.h"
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

// The T a render node on the coordinator's machine is given: how often it
// sends a partial film (see include/umbra/remote/protocol.h). This slice
// sends one per product frame, at its end, whatever T.
constexpr std::chrono::duration<double> kLoopbackFilmInterval{1.0};

// A failure of the run with the render node: kUnavailable with `message`.
Error Lost(std::string_view message) {
  return {ErrorCode::kUnavailable, std::string(message)};
}

// One product frame on the coordinator: its pass counter, its film, and
// the partial film arriving. It never moves: its planes view its buffers.
struct ProductFilm {
  // The product, as written.
  render::RenderProduct product;
  // One render buffer per slot of its layout (render::LayoutOf), float32
  // over its data window: its vars' first, then the denoise's inputs.
  std::vector<std::vector<float>> buffers;
  // The slots' sources, in the buffers' order.
  std::vector<render::RenderVarSource> sources;
  // The buffers a device renders, as the planes of its film, in order.
  std::vector<device::FilmVar> planes;
  // How a film of the product lays its planes out.
  device::FilmLayout layout;
  // The passes not yet handed out; made with the product.
  std::unique_ptr<device::PassCounter> counter;
  // What has been folded.
  ProductFrameFigures figures;
  // The partial film arriving, from its header to its last chunk: its
  // ranges, its floats, and the bytes arrived; none between two films.
  std::optional<device::PassRanges> arriving;
  std::vector<float> means;
  std::uint64_t arrived_bytes = 0;

  // Whether every pass of the product is folded.
  [[nodiscard]] bool IsDone() const {
    return figures.folded.passes() >= product.samples_per_pixel;
  }
};

// Gives `film` its product's render buffers, laid out as the render
// delegate lays them out, and the planes of its film over those a device
// renders.
void Allocate(ProductFilm& film) {
  const render::BufferLayout layout = render::LayoutOf(film.product);
  const auto pixels = static_cast<std::size_t>(layout.width) *
                      static_cast<std::size_t>(layout.height);
  // Reserved, so that no buffer moves once a plane views it.
  film.buffers.reserve(layout.slots.size());
  for (const render::BufferSlot& slot : layout.slots) {
    std::vector<float>& buffer =
        film.buffers.emplace_back(pixels * slot.channels, 0.0F);
    film.sources.push_back(slot.source);
    if (const auto rendered = render::RenderVarOf(slot.source).rendered) {
      film.planes.push_back({
          .source = *rendered,
          .pixels = buffer,
          .channels = slot.channels,
      });
    }
  }
}

// The film of `product`, the `index`th product of frame `frame`, ready to
// hand out and fold. Fails with kInvalidArgument when the product has more
// vars than a film holds.
std::expected<std::unique_ptr<ProductFilm>, Error> FilmOf(
    render::RenderProduct product, std::uint32_t frame, std::size_t index) {
  auto film = std::make_unique<ProductFilm>();
  film->product = std::move(product);
  Allocate(*film);
  device::FrameParameters parameters;
  parameters.image = render::ImageOf(film->product);
  parameters.samples_per_pixel = film->product.samples_per_pixel;
  parameters.vars = film->planes;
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
  // Frame `frame` of `films`, rendered by `member`, which outlive it.
  FrameRun(std::uint32_t frame, Member& member UMBRA_LIFETIME_CAPTURE_BY_THIS,
           std::vector<std::unique_ptr<ProductFilm>>& films
               UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(frame), member_(&member), films_(&films) {}

  // Hands out and folds the frame's passes until every product holds
  // every pass.
  [[nodiscard]] std::expected<void, Error> Run() {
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
      case MessageKind::kFilmHeader:
        return Begin(received.payload);
      case MessageKind::kFilmChunk:
        return Take(received.payload);
      default:
        UMBRA_LOG_DEBUG(kCluster, "a {} message ignored",
                        cluster::MessageKindName(received.kind));
        return {};
    }
  }

  // Answers a block request with passes of the oldest product that has
  // some left, one per device of the render node, then an empty block of
  // it once it has none; a request of another frame, or that the frame
  // has no pass left for, waits.
  [[nodiscard]] std::expected<void, Error> Answer(
      std::span<const std::byte> payload) {
    const auto request = remote::ReadPassRequest(payload);
    if (!request.has_value()) {
      return std::unexpected(Lost(request.error().message()));
    }
    if (request->frame != frame_) {
      return {};
    }
    const auto size = static_cast<std::uint32_t>(
        std::max<std::size_t>(member_->figures.devices.size(), 1));
    for (const std::unique_ptr<ProductFilm>& film : *films_) {
      const device::PassBatch passes = film->counter->Take(size);
      if (!passes.IsEmpty()) {
        return Hand(*film, passes);
      }
    }
    return {};
  }

  // Hands `passes` of `film`'s product frame to the render node, then an
  // empty block of it when its counter has no pass left.
  [[nodiscard]] std::expected<void, Error> Hand(const ProductFilm& film,
                                                device::PassBatch passes) {
    const remote::ProductFrame product{
        .frame = frame_,
        .product = film.figures.product,
    };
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

  // Begins a partial film, from its header: it must fit its product, and
  // hold no pass folded before.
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
    device::PassRanges all = into.figures.folded;
    all.Add(head->ranges);
    const bool overlaps =
        all.passes() != into.figures.folded.passes() + head->ranges.passes();
    const bool beyond =
        !head->ranges.ranges().empty() &&
        head->ranges.ranges().back().end > into.product.samples_per_pixel;
    if (into.arriving.has_value() || head->floats != into.layout.floats ||
        overlaps || beyond) {
      return std::unexpected(Lost(
          std::format("a film of {} that does not fold: {} floats for "
                      "{}, {} passes, some folded already or beyond {}",
                      into.product.file, head->floats, into.layout.floats,
                      head->ranges.passes(), into.product.samples_per_pixel)));
    }
    into.arriving = std::move(head->ranges);
    into.means.assign(static_cast<std::size_t>(into.layout.floats), 0.0F);
    into.arrived_bytes = 0;
    return FoldIfWhole(into);
  }

  // Takes the next chunk of a partial film, and folds the film once whole.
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
    const std::span<std::byte> bytes =
        std::as_writable_bytes(std::span(into.means));
    if (!into.arriving.has_value() ||
        chunk->bytes.size() > bytes.size() - into.arrived_bytes) {
      return std::unexpected(Lost(std::format(
          "a chunk of a film of {} beyond its floats", into.product.file)));
    }
    std::ranges::copy(
        chunk->bytes,
        bytes.subspan(static_cast<std::size_t>(into.arrived_bytes)).begin());
    into.arrived_bytes += chunk->bytes.size();
    return FoldIfWhole(into);
  }

  // Folds `film`'s arriving film into it once every byte has arrived.
  static std::expected<void, Error> FoldIfWhole(ProductFilm& film) {
    if (!film.arriving.has_value() ||
        film.arrived_bytes < film.means.size() * sizeof(float)) {
      return {};
    }
    const device::PassRanges ranges = *std::move(film.arriving);
    film.arriving.reset();
    const std::uint64_t folded = device::MergeFilm(
        {.means = film.means, .passes = ranges.passes(), .ranges = &ranges},
        film.figures.passes_folded, film.layout, film.planes);
    film.figures.folded.Add(ranges);
    film.figures.passes_folded += folded;
    ++film.figures.films;
    UMBRA_LOG_DEBUG(kCluster, "fold: {}, {} passes, {} of {}",
                    film.product.file, folded, film.figures.folded.passes(),
                    film.product.samples_per_pixel);
    return {};
  }

  std::uint32_t frame_;
  Member* member_;
  std::vector<std::unique_ptr<ProductFilm>>* films_;
};

// Whether `film`'s product has a denoised var.
bool HasDenoisedVar(const ProductFilm& film) {
  return std::ranges::contains(film.sources,
                               render::RenderVarSource::kDenoisedColor);
}

// The first of `film`'s buffers of `source`; null when it has none.
const std::vector<float>* UMBRA_NULLABLE
BufferOf(const ProductFilm& film, render::RenderVarSource source) {
  const auto found = std::ranges::find(film.sources, source);
  return found == film.sources.end()
             ? nullptr
             : &film.buffers.at(
                   static_cast<std::size_t>(found - film.sources.begin()));
}

// Copies `output`, one of `film`'s denoised buffers, into its others: one
// image, denoised once.
void CopyDenoised(ProductFilm& film, const std::vector<float>& output) {
  for (std::size_t index = 0; index < film.sources.size(); ++index) {
    if (film.sources.at(index) == render::RenderVarSource::kDenoisedColor &&
        &film.buffers.at(index) != &output) {
      film.buffers.at(index) = output;
    }
  }
}

// Denoises `film`'s color into its denoised buffers, which it has, with
// `denoiser`, as a phase of its own, "Denoising <file>".
std::expected<void, Error> DenoiseFilm(ProductFilm& film,
                                       render::Denoiser& denoiser) {
  const auto* const color = BufferOf(film, render::RenderVarSource::kColor);
  const auto* const albedo = BufferOf(film, render::RenderVarSource::kAlbedo);
  const auto* const normal = BufferOf(film, render::RenderVarSource::kNormal);
  const auto first =
      std::ranges::find(film.sources, render::RenderVarSource::kDenoisedColor);
  if (color == nullptr || albedo == nullptr || normal == nullptr ||
      first == film.sources.end()) {
    return std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("{}: no buffer to denoise", film.product.file)));
  }
  std::vector<float>& output =
      film.buffers.at(static_cast<std::size_t>(first - film.sources.begin()));
  const render::RenderProduct& product = film.product;
  core::ProgressPhase phase(
      std::format("Denoising {}", product.file), "pixels",
      static_cast<std::uint64_t>(product.window.width()) *
          static_cast<std::uint64_t>(product.window.height()));
  if (auto denoised = denoiser.Denoise(
          {
              .width = product.window.width(),
              .height = product.window.height(),
              .color = *color,
              .albedo = *albedo,
              .normal = *normal,
              .output = output,
          },
          phase);
      !denoised.has_value()) {
    return std::unexpected(
        Error(denoised.error().code(),
              std::format("{}: {}", product.file, denoised.error().message())));
  }
  CopyDenoised(film, output);
  static_cast<void>(phase.Finish());
  return {};
}

// Writes `film`'s product, of frame `frame`, whose stage counts
// `time_codes_per_second`.
std::expected<void, Error> Write(const ProductFilm& film,
                                 std::optional<double> frame,
                                 double time_codes_per_second) {
  render::RenderedProduct rendered{.product = &film.product, .vars = {}};
  for (std::size_t index = 0; index < film.product.vars.size(); ++index) {
    rendered.vars.push_back({
        .var = &film.product.vars.at(index),
        .pixels = film.buffers.at(index),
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
  // `settings`, rendered by `member`; all outlive it.
  Run(const RunRequest& request UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const PXR_NS::UsdStage& stage UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const std::string& settings UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Member& member UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : request_(&request),
        stage_(&stage),
        settings_(&settings),
        member_(&member) {}

  // Renders every frame, then ends the run and closes the connection.
  [[nodiscard]] std::expected<RunFigures, Error> Render() {
    RunFigures figures;
    figures.render_nodes.push_back(member_->figures);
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
    auto films = ProductsOf(*settings,
                            {
                                .scene = request_->scene,
                                .directory = request_->directory,
                                .frame = time_code,
                            })
                     .and_then([&](std::vector<render::RenderProduct> made) {
                       return FilmsOf(std::move(made), frame);
                     });
    if (!films.has_value()) {
      return std::unexpected(films.error());
    }
    if (auto sent = remote::Send(*member_->link.control,
                                 Announcement(frame, *settings));
        !sent.has_value()) {
      return std::unexpected(Lost(sent.error().message()));
    }
    if (auto ran = FrameRun(frame, *member_, *films).Run(); !ran.has_value()) {
      return std::unexpected(ran.error());
    }
    std::vector<ProductFrameFigures> products;
    for (const std::unique_ptr<ProductFilm>& film : *films) {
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

  // Denoises `film`, folded whole, if it asks for it, and writes it, a
  // product of the frame at `time_code`.
  [[nodiscard]] std::expected<void, Error> Finish(
      ProductFilm& film, std::optional<double> time_code) {
    if (HasDenoisedVar(film)) {
      const auto denoiser = TheDenoiser();
      if (!denoiser.has_value()) {
        return std::unexpected(denoiser.error());
      }
      if (auto denoised = DenoiseFilm(film, **denoiser);
          !denoised.has_value()) {
        return denoised;
      }
    }
    return Write(film, time_code, stage_->GetTimeCodesPerSecond());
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
  // Null until a product with a denoised var is written.
  std::unique_ptr<render::Denoiser> denoiser_;
};

}  // namespace

std::expected<RunFigures, Error> Coordinate(cluster::Listener& listener,
                                            const RunRequest& request) {
  const auto stage = ext::usd::OpenStage(request.scene);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  const auto settings = ext::usd::SettingsPathOf(**stage, request.settings);
  if (!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  auto member = Admit(listener, {
                                    .scene = request.scene,
                                    .settings = *settings,
                                    .time_codes = request.frames,
                                    .film_interval = kLoopbackFilmInterval,
                                    .current_frame = 0,
                                });
  if (!member.has_value()) {
    return std::unexpected(member.error());
  }
  return Run(request, **stage, *settings, *member).Render();
}

}  // namespace umbra::coordinator
