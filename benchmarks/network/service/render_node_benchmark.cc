// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of a render node's heartbeats while its partial films cross the
// connection (include/umbra/network/service/render_node.h). They measure how
// late a heartbeat arrives, and the longest time that the coordinator node
// goes without one, over links of several speeds.
//
// The problem. A render node and its coordinator node share one TCP
// connection. Each sends a heartbeat every second (kHeartbeatInterval), and
// holds the other lost after kSilence without a message
// (include/umbra/network/protocol/liveness.h). The render node's partial films
// cross the same connection, in chunks of 256 KiB, and its outbox puts the
// small messages between two chunks (src/network/service/outbox.h). But the
// outbox orders only what it has not yet written to the socket. Linux keeps
// what was written in the socket's send buffer, several megabytes
// (include/umbra/network/transport/tcp_transport.h), until the link has carried
// it. A heartbeat written behind a full buffer waits for all of it to cross:
//
//   socket's send buffer, full of film chunks          heartbeat
//   ├──────────────────────────────────────────────────┤ ▼
//   the heartbeat waits about  buffer / rate,  4 MiB at 100 Mbit/s ≈ 0.34 s
//
// So the delay grows as the link slows down, and nothing says how close it
// comes to kSilence. These cases measure it.
//
// What runs. Each case is one session of a render node and a coordinator node
// in this process, linked over TCP through a played link (link_emulator.h):
//
// - The render node is the real service, ServeRun, with its outbox, its feeds
//   and its heartbeats. Its stage stands for a render. It has one device and
//   one product of 1920 × 1080 pixels, a count and four channels each: a
//   partial film of 41 MB. The device renders nothing. It takes a batch of 4
//   passes, sleeps 5 ms per pass, and hands its film over when it is asked.
// - The coordinator node is played by the case, message by message: the run,
//   the acceptance, frame 0, a block of 64 passes for each request, and a
//   grant for each film, all at once. Every block brings T = 1 ms, the film
//   interval, so a film is due as soon as the one before has gone. The films
//   thus cross back to back, as fast as the link takes them. The coordinator
//   node also sends its own heartbeat every second.
//
// What is measured, from the first film's header on:
//
// - The delay of each heartbeat: from the moment the render node makes it to
//   the moment the coordinator node reads it. The stage gives the device's
//   live figures as the heartbeat is made, and its figure of the wait carries
//   that moment instead of a wait. The two ends are in one process, so they
//   read one steady clock.
// - The gap between two heartbeats that the coordinator node reads. It is a
//   second, plus how much later the second heartbeat was than the first.
// - The longest silence: the longest time between any two messages read. Any
//   message counts as a sign of life, so this is what kSilence is held
//   against.
//
// Each repetition reports the median, the 99th percentile and the largest of
// the delays and of the gaps, in milliseconds, with the longest silence, the
// films' rate in Mbit/s, and the largest send buffer that the machine allows.
// The links are 100 Mbit/s, 1 Gbit/s and 10 Gbit/s, each with a round trip of
// 0.2 ms, a machine room, and of 5 ms, a link between two sites.
//
// A session lasts 10 s of films, 20 s in the full suite. At 100 Mbit/s that is
// about 10 heartbeats, so each repetition's 99th percentile is near its
// largest. The medians over the repetitions say more. At 10 Gbit/s the render
// node merges and hands over each film more slowly than the link carries it,
// and the relay and the two ends share the machine's CPUs. So the films' rate
// falls below the link's there, and its counter says by how much.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "link_emulator.h"
#include "micro.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/byte_rate.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_hand_off.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/service/render_node.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/tcp_transport.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::service {
namespace {

using base::core::Error;
using base::core::ErrorCode;
using transport::MessageKind;
using transport::ReceiveStatus;
using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::duration<double, std::milli>;

// The film of the stage's one product: its pixels, and the channels of its
// one var. Each pixel also has a count, so it holds 5 floats.
constexpr std::size_t kPixels = std::size_t{1920} * 1080;
constexpr std::size_t kChannels = 4;
constexpr std::size_t kFloats = kPixels * (1 + kChannels);
// The stage's one product, and its path in the settings.
constexpr base::quantity::ProductIndex kProduct{0};
constexpr std::string_view kProductPath = "/Render/product";
// The passes of a block, of a step of its image tile, and the time the device
// sleeps per pass.
constexpr std::uint32_t kBlockPasses = 64;
constexpr base::quantity::PassCount kStep{4};
// The product's image: one image tile, that every block holds.
constexpr contract::product::Zone kImage{
    .first = base::quantity::ImageTileIndex(0),
    .end = base::quantity::ImageTileIndex(1),
};
constexpr std::chrono::milliseconds kPassTime{5};
// The samples per pixel of the product: more passes than a session renders.
constexpr base::quantity::SampleCount kSamples{std::uint32_t{1} << 30U};
// T, the film interval, in every block.
constexpr std::chrono::milliseconds kFilmInterval{1};
// How long the coordinator node waits for the handshake, and for a message
// it expects.
constexpr std::chrono::seconds kPatience{20};
// How long one Receive waits before the coordinator node looks at the time.
constexpr std::chrono::milliseconds kPoll{20};
// How long a session's films cross, in the quick and the full suite.
constexpr std::chrono::seconds kQuickSession{10};
constexpr std::chrono::seconds kFullSession{20};

// The layout of the product's film: the count plane, then the var's
// channels.
contract::film::FilmLayout LayoutOfFilm() {
  contract::film::FilmLayout layout;
  layout.storage.at(0) = {
      .offset = contract::film::FilmFloatIndex(kPixels),
      .channels = base::quantity::ChannelCount(kChannels),
      .source = contract::product::VarSource::kColor,
  };
  layout.count = contract::film::PlaneCount(1);
  layout.pixels = base::quantity::PixelCount(kPixels);
  layout.floats = contract::film::FilmFloatCount(kFloats);
  return layout;
}

// What a frame of the product renders into: the device's host film, the
// render buffer that the partial films merge into, and the requests that ask
// the device to hand its film over. The stage makes it as the frame syncs,
// as the render delegate prepares a product's render pass.
struct ProductRender {
  ProductRender()
      : vars{contract::product::FilmVar{
            .source = contract::product::VarSource::kColor,
            .pixels = buffer,
            .channels = base::quantity::ChannelCount(kChannels),
        }},
        partial(hosts, layout, vars, requests) {}

  contract::film::FilmLayout layout = LayoutOfFilm();
  std::vector<float> buffer = std::vector<float>(kPixels * kChannels, 0.0F);
  std::array<contract::product::FilmVar, 1> vars;
  contract::product::CopyRequest requests;
  std::array<contract::film::HostFilm, 1> hosts;
  contract::pass::PartialFilms partial;
};

// What the device does before its feed makes it wait: it hands its film over
// with `hand_over`. A failure stays, and the device takes nothing more.
class HandOverIdle final : public contract::pass::FeedIdle {
 public:
  explicit HandOverIdle(std::function<std::expected<void, Error>()> hand_over)
      : hand_over_(std::move(hand_over)) {}

  void BeforeWait() override {
    if (handed_.has_value()) {
      handed_ = hand_over_();
    }
  }

  // The first failure of a hand-over, if any.
  [[nodiscard]] const std::expected<void, Error>& handed() const {
    return handed_;
  }

 private:
  std::function<std::expected<void, Error>()> hand_over_;
  std::expected<void, Error> handed_;
};

// Renders `zone` into `hand_off`'s film in steps of kStep passes, each pass a
// sleep of kPassTime, and tells `counter` each step rendered, as a device
// does.
template <typename Copier>
std::expected<void, Error> RenderZone(contract::pass::ImageTileCounter& counter,
                                      const contract::pass::TakenZone& zone,
                                      contract::film::FilmHandOff& hand_off,
                                      const Copier& copy) {
  for (base::quantity::PassIndex first = zone.passes.first;
       first < zone.passes.end;) {
    const contract::film::PassBatch step{
        .first = first, .end = std::min(zone.passes.end, first + kStep)};
    std::this_thread::sleep_for(kPassTime * step.size().Value());
    hand_off.Add(contract::film::ZonePasses(zone.zone, step.size()));
    hand_off.Schedule();
    if (hand_off.IsAsked()) {
      if (auto handed = hand_off.Answer(copy); !handed.has_value()) {
        return handed;
      }
    }
    counter.Rendered({.zone = zone.zone, .passes = step}, zone.zone.size());
    first = step.end;
  }
  return {};
}

// Has a device render the product of `frame` from `counter` into `render`,
// until the feed ends. Each pass sleeps kPassTime. When asked, the device
// hands over a film whose counts are its passes, and whose means are 0.
std::expected<void, Error> RenderOn(
    contract::pass::ImageTileCounter& counter,
    const contract::product::FrameParameters& frame, ProductRender& render) {
  contract::film::FilmHandOff hand_off(frame, render.layout,
                                       render.hosts.front());
  const auto copy = [&hand_off](std::span<float> into) {
    std::ranges::fill(into.first(kPixels),
                      static_cast<float>(hand_off.held().In(kImage).Value()));
    std::ranges::fill(into.subspan(kPixels), 0.0F);
    return std::expected<void, Error>();
  };
  HandOverIdle idle([&] { return hand_off.BeforeWait(copy); });
  std::expected<void, Error> rendered;
  while (rendered.has_value()) {
    const contract::pass::TakenZone zone = counter.TakeZone(kImage, {}, idle);
    if (!idle.handed().has_value()) {
      rendered = idle.handed();
    } else if (zone.IsEmpty()) {
      break;
    } else {
      hand_off.Taking(
          contract::film::ZonePasses(zone.zone, zone.passes.size()));
      rendered = RenderZone(counter, zone, hand_off, copy);
    }
  }
  if (rendered.has_value()) {
    rendered = hand_off.AtTheEnd(copy);
  }
  return rendered;
}

// The stage of the file's description: one device, one product, which
// renders until the feed ends.
class FilmStage final : public NodeStage {
 public:
  // A stage that takes its product's passes from `passes`, which outlives
  // it.
  explicit FilmStage(contract::pass::ProductPasses& passes)
      : passes_(&passes) {}

  std::expected<contract::provenance::StageIdentity, Error> Identity()
      const override {
    return contract::provenance::StageIdentity{};
  }

  std::expected<std::vector<std::string>, Error> SyncFrame(
      base::quantity::FrameIndex /*number*/,
      std::optional<base::quantity::TimeCode> /*time_code*/) override {
    synced_.feed = passes_->FeedOf(kProduct);
    synced_.render = std::make_unique<ProductRender>();
    synced_.schedule = &passes_->Rendering(kProduct, synced_.render->partial);
    return std::vector<std::string>{std::string(kProductPath)};
  }

  std::expected<std::vector<protocol::DeviceCommit>, Error> CommitFrame()
      override {
    committed_ = std::move(synced_);
    synced_ = {};
    return std::vector<protocol::DeviceCommit>(1);
  }

  std::expected<void, Error> FinishFrame() override {
    if (committed_.feed == nullptr || committed_.render == nullptr ||
        committed_.schedule == nullptr) {
      return std::unexpected(Error(ErrorCode::kInvalidArgument, "no product"));
    }
    contract::product::FrameParameters frame;
    // A window of one image tile, the image of kImage.
    frame.image.window = {.first = {0, 0}, .end = {1, 1}};
    frame.samples_per_pixel = kSamples;
    frame.copies = &committed_.render->requests;
    frame.partial_films = committed_.schedule;
    contract::pass::ImageTileCounter counter(kSamples, *committed_.feed);
    auto rendered = RenderOn(counter, frame, *committed_.render);
    passes_->Finished(kProduct);
    return rendered;
  }

  // The device waits for nothing that the case measures. Its figure of the
  // wait carries the moment the heartbeat is made instead, as the time since
  // the steady clock's epoch. The coordinator node reads it back.
  std::vector<base::machine::LiveFigures> LiveFigures() const override {
    base::machine::LiveFigures figures;
    figures.waited = std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now().time_since_epoch());
    return {figures};
  }

 private:
  contract::pass::ProductPasses* passes_;
  // A frame's product: its feed, what it renders into, and its partial
  // films' schedule. Each is null before the frame's sync.
  struct Frame {
    contract::pass::PassFeed* UMBRA_NULLABLE feed = nullptr;
    std::unique_ptr<ProductRender> render;
    contract::product::FilmSchedule* UMBRA_NULLABLE schedule = nullptr;
  };
  // The frame synced last and not yet committed, and the frame committed
  // last.
  Frame synced_;
  Frame committed_;
};

// What the coordinator node measured of a session, from its first film's
// header on.
struct Measures {
  // The delay of each heartbeat, from the moment it was made to the moment
  // it was read.
  std::vector<Milliseconds> delays;
  // The time between each two heartbeats read.
  std::vector<Milliseconds> gaps;
  // The longest time between two messages read, of any kind.
  Milliseconds silence{0};
  // The bytes of the film chunks read, and the time over which they came.
  base::quantity::Bytes film_bytes{0};
  Milliseconds window{0};
};

// The coordinator node that the case plays, on its end `connection` of the
// render node's connection. The file's description says what it sends.
class CoordinatorNode {
 public:
  explicit CoordinatorNode(transport::Connection& connection)
      : connection_(&connection) {}

  // Sends the run, starts the heartbeats, accepts the render node once it is
  // ready, and announces frame 0.
  std::expected<void, Error> Start() {
    if (auto sent =
            protocol::Send(*connection_,
                           protocol::RunMessage{
                               .scene = "/bench.usda",
                               .settings = "/Render/bench",
                               .time_codes = {std::nullopt},
                               .current_frame = base::quantity::FrameIndex(0),
                           });
        !sent.has_value()) {
      return sent;
    }
    beating_ =
        std::jthread([this](const std::stop_token& stop) { Beat(stop); });
    if (auto ready = Await(MessageKind::kReady); !ready.has_value()) {
      return ready;
    }
    if (auto accepted = connection_->Send(MessageKind::kAccepted, {});
        !accepted.has_value()) {
      return accepted;
    }
    return protocol::Send(*connection_,
                          protocol::FrameAnnouncement{
                              .frame = base::quantity::FrameIndex(0),
                              .time_code = std::nullopt,
                              .products = {std::string(kProductPath)},
                          });
  }

  // Serves the render node until its films have crossed for `duration`, and
  // gives what it measured meanwhile.
  std::expected<Measures, Error> Serve(std::chrono::seconds duration) {
    const auto start = Clock::now();
    for (;;) {
      auto received = connection_->Receive(kPoll);
      if (!received.has_value()) {
        return std::unexpected(received.error());
      }
      if (received->status == ReceiveStatus::kClosed) {
        return std::unexpected(
            Error(ErrorCode::kUnavailable, "the render node left"));
      }
      const auto now = Clock::now();
      if (received->status == ReceiveStatus::kMessage) {
        if (auto handled = Handle(*received, now); !handled.has_value()) {
          return std::unexpected(handled.error());
        }
      }
      if (auto over = IsOver(now, start, duration); over != Progress::kGoing) {
        return Ended(over, now);
      }
    }
  }

  // Stops the heartbeats.
  void Stop() {
    beating_.request_stop();
    if (beating_.joinable()) {
      beating_.join();
    }
  }

 private:
  // How far a session has come.
  enum class Progress : std::uint8_t { kGoing, kDone, kNoFilm };

  // Sends a heartbeat every kHeartbeatInterval until `stop`.
  void Beat(const std::stop_token& stop) {
    std::mutex sleeping;
    std::condition_variable_any wake;
    std::unique_lock lock(sleeping);
    // The wait returns false both after the interval and once `stop` is
    // requested, so the loop asks `stop` itself.
    while (!wake.wait_for(lock, stop, protocol::kHeartbeatInterval, [] {
      return false;
    }) && !stop.stop_requested()) {
      if (!connection_->Send(MessageKind::kHeartbeat, {}).has_value()) {
        return;
      }
    }
  }

  // Waits for a message of `kind`, and answers what comes before it.
  std::expected<void, Error> Await(MessageKind kind) {
    const auto deadline = Clock::now() + kPatience;
    while (Clock::now() < deadline) {
      auto received = connection_->Receive(kPoll);
      if (!received.has_value()) {
        return std::unexpected(received.error());
      }
      if (received->status == ReceiveStatus::kClosed) {
        break;
      }
      if (received->status == ReceiveStatus::kMessage &&
          received->kind == kind) {
        return {};
      }
    }
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::string("no ") + std::string(MessageKindName(kind))));
  }

  // Answers `message`, read at `now`, and measures it.
  std::expected<void, Error> Handle(const transport::Received& message,
                                    Clock::time_point now) {
    Heard(now);
    switch (message.kind) {
      case MessageKind::kZoneRequest:
        return HandOut();
      case MessageKind::kFilmReady:
        return Grant(message.payload);
      case MessageKind::kFilmHeader:
        first_film_ = first_film_.value_or(now);
        return {};
      case MessageKind::kFilmChunk:
        if (first_film_.has_value()) {
          measures_.film_bytes += base::quantity::Bytes(message.payload.size());
        }
        return {};
      case MessageKind::kHeartbeat:
        return Beaten(message.payload, now);
      default:
        return {};
    }
  }

  // Counts the time since the last message, once the films have begun.
  void Heard(Clock::time_point now) {
    if (first_film_.has_value() && last_message_.has_value()) {
      measures_.silence =
          std::max(measures_.silence, Milliseconds(now - *last_message_));
    }
    last_message_ = now;
  }

  // Hands out the next block of passes.
  std::expected<void, Error> HandOut() {
    const protocol::HandedZone block{
        .product = {.frame = base::quantity::FrameIndex(0),
                    .product = kProduct},
        .zone = kImage,
        .passes = {.first = base::quantity::PassIndex(next_pass_),
                   .end = base::quantity::PassIndex(next_pass_ + kBlockPasses)},
        .film_interval = kFilmInterval,
    };
    next_pass_ += kBlockPasses;
    return protocol::Send(*connection_, block);
  }

  // Grants the film that `payload`, a kFilmReady, says is ready.
  std::expected<void, Error> Grant(std::span<const std::byte> payload) {
    auto ready = protocol::ReadFilmReady(payload);
    if (!ready.has_value()) {
      return std::unexpected(ready.error());
    }
    return protocol::Send(*connection_,
                          protocol::FilmGrant{.product = ready->product});
  }

  // Measures the heartbeat `payload`, read at `now`: its delay, and its gap
  // from the heartbeat before.
  std::expected<void, Error> Beaten(std::span<const std::byte> payload,
                                    Clock::time_point now) {
    auto heartbeat = protocol::ReadHeartbeat(payload);
    if (!heartbeat.has_value()) {
      return std::unexpected(heartbeat.error());
    }
    if (!first_film_.has_value()) {
      return {};
    }
    if (!heartbeat->devices.empty() &&
        heartbeat->devices.front().waited.has_value()) {
      const Clock::time_point made(*heartbeat->devices.front().waited);
      measures_.delays.emplace_back(now - made);
    }
    if (last_heartbeat_.has_value()) {
      measures_.gaps.emplace_back(now - *last_heartbeat_);
    }
    last_heartbeat_ = now;
    return {};
  }

  // Whether the session is over at `now`: once the films have crossed for
  // `duration`, or when none has begun kPatience after `start`.
  [[nodiscard]] Progress IsOver(Clock::time_point now, Clock::time_point start,
                                std::chrono::seconds duration) const {
    if (!first_film_.has_value()) {
      return now - start > kPatience ? Progress::kNoFilm : Progress::kGoing;
    }
    return now - *first_film_ >= duration ? Progress::kDone : Progress::kGoing;
  }

  // Ends the session at `now`, as `over` says.
  std::expected<Measures, Error> Ended(Progress over, Clock::time_point now) {
    if (over == Progress::kNoFilm) {
      return std::unexpected(Error(ErrorCode::kUnavailable, "no film came"));
    }
    measures_.window = Milliseconds(now - *first_film_);
    return std::move(measures_);
  }

  transport::Connection* connection_;
  // The first pass of the next block.
  std::uint32_t next_pass_ = 0;
  // When the first film's header, the last message and the last heartbeat
  // were read.
  std::optional<Clock::time_point> first_film_;
  std::optional<Clock::time_point> last_message_;
  std::optional<Clock::time_point> last_heartbeat_;
  Measures measures_;
  // The thread of the heartbeats.
  std::jthread beating_;
};

// The two ends of a session's connection, through a played link.
struct Ends {
  std::unique_ptr<transport::TcpListener> listener;
  std::unique_ptr<LinkEmulator> link;
  transport::Link render_node;
  transport::Link coordinator_node;
};

// Opens a connection between a render node and a coordinator node of this
// process, over a link of `shape`.
std::expected<Ends, Error> Open(LinkShape shape) {
  auto listener = transport::TcpListener::Open(
      {.address = transport::kLoopback, .port = transport::kAnyPort});
  if (!listener.has_value()) {
    return std::unexpected(listener.error());
  }
  auto link = LinkEmulator::Open((*listener)->port(), shape);
  if (!link.has_value()) {
    return std::unexpected(link.error());
  }
  auto dialed = std::async(std::launch::async, [port = (*link)->port()] {
    transport::TcpDialer dialer(base::identity::HostName("render-node"));
    return dialer.Connect({.address = transport::kLoopback, .port = port});
  });
  auto accepted = (*listener)->Accept(kPatience);
  auto render_node = dialed.get();
  if (!render_node.has_value()) {
    return std::unexpected(render_node.error());
  }
  if (!accepted.has_value() || !accepted->has_value()) {
    return std::unexpected(Error(ErrorCode::kUnavailable, "no handshake"));
  }
  return Ends{.listener = std::move(*listener),
              .link = std::move(*link),
              .render_node = std::move(*render_node),
              .coordinator_node = std::move(**accepted)};
}

// What a session gives: the measures, and what the machine allowed.
struct Session {
  Measures measures;
  // The largest send buffer the machine allows a connection.
  base::quantity::Bytes send_buffer{0};
  // Whether the render node held its coordinator node lost before the
  // session ended: 1 if so, 0 if not.
  std::uint32_t lost = 0;
};

// Runs a session of `duration` over a link of `shape`.
std::expected<Session, Error> RunSession(LinkShape shape,
                                         std::chrono::seconds duration) {
  auto ends = Open(shape);
  if (!ends.has_value()) {
    return std::unexpected(ends.error());
  }
  std::atomic<bool> ended{false};
  std::jthread render_node([&ends, &ended] {
    const RenderNode node{
        .devices = {{.name = "cpu0",
                     .kind = contract::metric::DeviceKind::kCpu,
                     .memory_bytes = {}}}};
    const StageOpener open = [](const protocol::RunMessage&,
                                contract::pass::ProductPasses& passes)
        -> std::expected<std::unique_ptr<NodeStage>, Error> {
      return std::make_unique<FilmStage>(passes);
    };
    (void)ServeRun(ends->render_node, node, open);
    ended.store(true, std::memory_order_release);
  });
  CoordinatorNode coordinator(*ends->coordinator_node.control);
  auto measures = coordinator.Start().and_then(
      [&coordinator, duration] { return coordinator.Serve(duration); });
  Session session;
  session.lost = ended.load(std::memory_order_acquire) ? 1U : 0U;
  if (const auto figures = ends->render_node.control->link();
      figures.has_value()) {
    session.send_buffer = figures->send_buffer_ceiling.value_or({});
  }
  coordinator.Stop();
  ends->coordinator_node.control->Close();
  render_node.join();
  if (!measures.has_value()) {
    return std::unexpected(measures.error());
  }
  session.measures = *std::move(measures);
  return session;
}

// The quantile `p` of `values`, in milliseconds.
double QuantileOf(const std::vector<Milliseconds>& values, double p) {
  std::vector<double> numbers;
  numbers.reserve(values.size());
  for (const Milliseconds value : values) {
    numbers.push_back(value.count());
  }
  return bench::Quantile(std::move(numbers), p);
}

// Reports `session` as the counters of `state`.
void Report(benchmark::State& state, const Session& session) {
  const Measures& measures = session.measures;
  const auto counter = [&state](const char* name, double value) {
    state.counters[name] = benchmark::Counter(value);
  };
  counter("delay_p50_ms", QuantileOf(measures.delays, 0.5));
  counter("delay_p99_ms", QuantileOf(measures.delays, 0.99));
  counter("delay_max_ms", QuantileOf(measures.delays, 1.0));
  counter("gap_p50_ms", QuantileOf(measures.gaps, 0.5));
  counter("gap_p99_ms", QuantileOf(measures.gaps, 0.99));
  counter("gap_max_ms", QuantileOf(measures.gaps, 1.0));
  counter("silence_max_ms", measures.silence.count());
  counter("heartbeats", static_cast<double>(measures.delays.size()));
  const double seconds = measures.window.count() / 1000.0;
  counter("films_mbit_s",
          seconds > 0.0 ? static_cast<double>(measures.film_bytes.Value()) *
                              8.0 / seconds / 1e6
                        : 0.0);
  counter("send_buffer_mib",
          static_cast<double>(session.send_buffer.Value()) /
              static_cast<double>(base::quantity::kMiB.Value()));
  counter("lost", static_cast<double>(session.lost));
}

// Measures the heartbeats of a render node whose films cross back to back,
// over a link of state.range(0) Mbit/s and a round trip of state.range(1) µs,
// for `duration`. The file's description says how.
void BM_HeartbeatDelay(benchmark::State& state, std::chrono::seconds duration) {
  const LinkShape shape{
      .rate = base::quantity::BytesPerSecond(
          static_cast<std::uint64_t>(state.range(0)) * 1'000'000U / 8U),
      .round_trip = std::chrono::microseconds(state.range(1)),
  };
  std::optional<Session> session;
  for (auto _ : state) {
    auto ran = RunSession(shape, duration);
    if (!ran.has_value()) {
      state.SkipWithError(std::string(ran.error().message()));
      return;
    }
    session = *std::move(ran);
  }
  if (session.has_value()) {
    Report(state, *session);
  }
}

// Applies the links: 100 Mbit/s, 1 Gbit/s and 10 Gbit/s, each with a round
// trip of 0.2 ms and of 5 ms. Each repetition is one session.
void Links(benchmark::Benchmark* benchmark) {
  benchmark->ArgNames({"mbit", "rtt_us"});
  for (const std::int64_t rate : {100, 1'000, 10'000}) {
    for (const std::int64_t round_trip : {200, 5'000}) {
      benchmark->Args({rate, round_trip});
    }
  }
  benchmark->Iterations(1)
      ->MinWarmUpTime(0.0)
      ->UseRealTime()
      ->Unit(benchmark::kSecond)
      ->Apply(bench::Micro);
}

BENCHMARK_CAPTURE(BM_HeartbeatDelay, films,
                  bench::FullSuite() ? kFullSession : kQuickSession)
    ->Apply(Links);

}  // namespace
}  // namespace umbra::network::service
