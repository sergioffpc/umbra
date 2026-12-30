// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of one partial film's way from a render node into the product
// film (include/umbra/contract/film/product_film.h). They measure what a film
// costs the coordinator node, and the film interval T that follows from it,
// for runs of several render nodes.
//
// The problem. The coordinator node folds one film of a product at a time, on
// the thread that serves every render node. So it chooses T, how often a
// render node sends a film, from what a film costs it: the time from the grant
// until the film is folded whole
// (include/umbra/coordinator/run/film_interval.h). With N render nodes and a
// cost C, T = N·C / f, with f a tenth, kept from 1 s to 60 s. The cost has two
// parts, and both grow with the bytes of the film:
//
// - the network carries the film's chunks;
// - the fold reads and writes the pixels that the film holds.
//
// What runs. Each case is one render node's film of a product of 3840 × 2160
// pixels, with a color, an albedo, a depth and a normal: 48 bytes per pixel
// (bench/fixtures/films.h). The run has N render nodes, and the film holds 16
// passes of one zone, the first of N equal zones of the image:
//
//   image tiles   0 ──────── 1/N ─────────────────────── all
//   the film      16 passes
//
// The film crosses a played link of 1 Gbit/s with a round trip of 0.2 ms
// (link_emulator.h), as FilmSender sends it, and a ProductFilm folds its chunks
// as they arrive, as the coordinator node does.
//
// What is measured. The time of an iteration is the film's cost C: from the
// first message that the render node sends until the film is folded whole.
// Each case also reports:
//
// - "film_mb": the bytes of the film's chunks, in megabytes of 10⁶ bytes;
// - "fold_ms": the part of the cost spent in the fold;
// - "interval_s": T, as FilmIntervalOf chooses it from C and N;
// - "wanted_s": N·C / f, which T is before it is kept within its bounds.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "fixtures/films.h"
#include "link_emulator.h"
#include "micro.h"
#include "played_link.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/byte_rate.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/coordinator/run/film_interval.h"
#include "umbra/network/protocol/film_sender.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"

namespace umbra::network::service {
namespace {

using base::core::Error;
using base::core::ErrorCode;
using transport::MessageKind;
using transport::ReceiveStatus;
// The clock that times a film's cost.
using Clock = std::chrono::steady_clock;
// A time in seconds, as a counter reports it.
using Seconds = std::chrono::duration<double>;

// The product frame of the film.
constexpr protocol::ProductFrame kProductFrame{
    .frame = base::quantity::FrameIndex(0),
    .product = base::quantity::ProductIndex(0),
};
// The render node that sends the film.
constexpr base::identity::RenderNodeId kSender{1};
// The passes that the film holds in its zone.
constexpr base::quantity::PassCount kPasses(16);
// The played link: 1 Gbit/s, and the round trip of a machine room.
constexpr LinkShape kLink{
    .rate = base::quantity::BytesPerSecond(1'000'000'000U / 8U),
    .round_trip = std::chrono::microseconds(200),
};
// How long one Receive waits before the coordinator node looks at the time.
constexpr std::chrono::milliseconds kPoll{20};
// The 16:9 window of the product, 3840 × 2160 pixels.
constexpr contract::product::PixelWindow kWindow{
    .first = {0, 0},
    .end = {3840, fixtures::k4K},
};

// What one film cost the coordinator node.
struct Crossing {
  // The bytes of the film's chunks.
  base::quantity::Bytes bytes{0};
  // The part of the cost spent in the fold.
  Seconds folding{0.0};
};

// The coordinator node's end of a film: it reads the film's messages from
// `connection`, and folds them into `product_film`, until the film is whole.
std::expected<Crossing, Error> Fold(transport::Connection& connection,
                                    contract::film::ProductFilm& product_film) {
  Crossing crossing;
  const auto deadline = Clock::now() + kPatience;
  while (Clock::now() < deadline) {
    const auto received = connection.Receive(kPoll);
    if (!received.has_value()) {
      return std::unexpected(received.error());
    }
    if (received->status == ReceiveStatus::kClosed) {
      break;
    }
    if (received->status != ReceiveStatus::kMessage) {
      continue;
    }
    if (received->kind == MessageKind::kFilmHeader) {
      const auto head = protocol::ReadFilmHead(received->payload);
      if (!head.has_value()) {
        return std::unexpected(head.error());
      }
      if (auto begun = product_film.Begin(kSender, head->passes, head->floats);
          !begun.has_value()) {
        return std::unexpected(begun.error());
      }
    } else if (received->kind == MessageKind::kFilmChunk) {
      const auto chunk = protocol::ReadFilmChunk(received->payload);
      if (!chunk.has_value()) {
        return std::unexpected(chunk.error());
      }
      crossing.bytes += base::quantity::Bytes(chunk->bytes.size());
      const auto start = Clock::now();
      const auto whole = product_film.Fold(kSender, chunk->bytes);
      crossing.folding += Clock::now() - start;
      if (!whole.has_value()) {
        return std::unexpected(whole.error());
      }
      if (*whole) {
        return crossing;
      }
    }
  }
  return std::unexpected(
      Error(ErrorCode::kUnavailable, "the film did not come whole"));
}

// The render node's end of a film: it sends every message of `film` on
// `connection`, as an outbox with nothing else to send does.
void Send(transport::Connection& connection, protocol::FilmSender film) {
  for (;;) {
    const auto sent = film.SendNext(connection);
    if (!sent.has_value() || *sent) {
      return;
    }
  }
}

// Measures the cost of one render node's film in a run of state.range(0)
// render nodes. The file's description says how.
void BM_PartialFilm(benchmark::State& state) {
  const base::quantity::RenderNodeCount nodes(
      static_cast<std::uint32_t>(state.range(0)));
  const contract::film::FilmLayout layout =
      fixtures::FilmLayoutOf(fixtures::k4K, 4);
  if (!fixtures::Affordable(
          base::quantity::BytesOf<float>(3 * layout.floats.Value()))) {
    state.SkipWithMessage("its films do not fit in half the memory available");
    return;
  }
  // The render node's partial film: every count is the film's passes, as in
  // its zone.
  std::vector<float> buffer(layout.floats.Value(), 0.5F);
  std::ranges::fill(std::span(buffer).first(layout.pixels.Value()),
                    static_cast<float>(kPasses.Value()));
  const std::vector<contract::product::FilmVar> vars =
      fixtures::FilmVarsOver(layout, buffer);
  const contract::product::Zone image =
      contract::product::WholeImageOf(kWindow);
  const contract::film::ZonePasses passes(
      {.first = image.first,
       .end = image.first + base::quantity::ImageTileCount(
                                image.size().Value() / nodes.Value())},
      kPasses);

  const contract::film::FilmImageTiles tiles(
      kWindow, contract::product::ImageTileOrder::kHilbert);
  auto product_film = contract::film::ProductFilm::Reserve(layout.floats);
  auto ends = Open(kLink);
  if (!product_film.has_value() || !ends.has_value() ||
      !product_film->Start(layout, tiles).has_value()) {
    state.SkipWithError("the film or the link could not be made");
    return;
  }
  Crossing total;
  Seconds cost{0.0};
  for (auto _ : state) {
    if (product_film->Ready(kSender) !=
        contract::film::ProductFilm::Answer::kSend) {
      state.SkipWithError("the film was not granted");
      return;
    }
    const auto start = Clock::now();
    std::jthread sending([&] {
      Send(*ends->render_node.control,
           protocol::FilmSender(
               kProductFrame, passes, tiles,
               std::span<const float>(buffer).first(layout.pixels.Value()),
               vars));
    });
    const auto crossing = Fold(*ends->coordinator_node.control, *product_film);
    const Seconds taken = Clock::now() - start;
    sending.join();
    if (!crossing.has_value()) {
      state.SkipWithError(std::string(crossing.error().message()));
      return;
    }
    state.SetIterationTime(taken.count());
    cost += taken;
    total.bytes += crossing->bytes;
    total.folding += crossing->folding;
  }
  const auto films = static_cast<double>(
      std::max<std::int64_t>(static_cast<std::int64_t>(state.iterations()), 1));
  const coordinator::run::FilmInterval interval =
      coordinator::run::FilmIntervalOf(cost / films, nodes);
  state.counters["film_mb"] = benchmark::Counter(
      static_cast<double>(total.bytes.Value()) / films / 1e6);
  state.counters["fold_ms"] =
      benchmark::Counter(total.folding.count() / films * 1e3);
  state.counters["interval_s"] = benchmark::Counter(interval.interval.count());
  state.counters["wanted_s"] = benchmark::Counter(interval.wanted.count());
}

BENCHMARK(BM_PartialFilm)
    ->ArgName("nodes")
    ->Arg(2)
    ->Arg(8)
    ->Arg(16)
    ->Iterations(1)
    ->MinWarmUpTime(0.0)
    ->UseManualTime()
    ->Unit(benchmark::kMillisecond)
    ->Apply(bench::Micro);

}  // namespace
}  // namespace umbra::network::service
