// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a render node's service (include/umbra/remote/render_node.h)
// against a coordinator the test plays by hand, over a connection in
// memory, with a clock the test steps: when the render node asks for
// passes, and when it sends its partial films.
//
// The render node asks for passes while those at hand, received and not yet
// taken by a device, are fewer than its devices, with one request outstanding
// at most: so the test counts its requests as it hands out blocks and as the
// devices take passes. A partial film is due once T, that of the last block
// received, has passed since the last and a pass has finished since, and goes
// once the coordinator, here at once, lets it; the stage's devices here render
// each pass in a fixed time of the stepped clock, and wait for each film to go,
// as devices slower than the network would, so the passes of every film are
// known in advance, and a film holds whole passes only, made by swap and zero,
// when its means are exactly the mean of its passes' samples, which differ from
// pass to pass.

#include "umbra/remote/render_node.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "in_memory_transport.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/batch_size.h"
#include "umbra/device/device.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/device/product_passes.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/stage_identity.h"

namespace umbra::remote {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;

// How long the test waits for a message it expects.
constexpr std::chrono::seconds kPatience{20};
// How long it waits to see that no message comes.
constexpr std::chrono::milliseconds kQuiet{300};

// A clock that moves only when the test, or a device of its stage, moves
// it.
class ManualClock {
 public:
  // It, as a Clock; reads it, which outlives the Clock.
  [[nodiscard]] Clock AsClock() {
    return [this] {
      return std::chrono::steady_clock::time_point(
          std::chrono::milliseconds(now_.load()));
    };
  }

  // Moves it on by `step`.
  void Advance(std::chrono::milliseconds step) { now_ += step.count(); }

 private:
  // Milliseconds since its epoch.
  std::atomic<std::int64_t> now_{0};
};

// What the stage's devices wait on before they take a pass: open at once
// unless the test closes it.
class Gate {
 public:
  // A gate open from the start, or closed until Open, as `open` says.
  explicit Gate(bool open) : open_(open) {}

  // Lets every device that waits, or will, through.
  void Open() {
    {
      const std::scoped_lock lock(mutex_);
      open_ = true;
    }
    opened_.notify_all();
  }

  // Waits for the gate to open.
  void Wait() {
    std::unique_lock lock(mutex_);
    opened_.wait(lock, [this] { return open_; });
  }

 private:
  std::mutex mutex_;
  std::condition_variable opened_;
  bool open_;
};

// The sample of `pass` at `value`, one of a film's floats: distinct for
// every pass, so a mean tells which passes it averages.
float SampleOf(std::uint32_t pass, std::size_t value) {
  return static_cast<float>((pass * 7U) % 13U) + static_cast<float>(value);
}

// The partial film of the stage's one product: 2 pixels, their counts, then
// the means of
// a 2-channel color, 4 floats.
constexpr std::size_t kPixels = 2;
constexpr std::size_t kMeans = 4;
constexpr std::size_t kFloats = kPixels + kMeans;

// The layout of that film.
device::FilmLayout LayoutOfFilm() {
  device::FilmLayout layout;
  layout.storage.at(0) = {
      .offset = kPixels,
      .channels = 2,
      .source = device::VarSource::kColor,
  };
  layout.count = 1;
  layout.pixels = kPixels;
  layout.floats = kFloats;
  return layout;
}

// How the stage's one device renders its one product.
struct Rendering {
  // The product's samples per pixel.
  std::uint32_t samples = 10;
  // The passes of a batch.
  std::uint32_t batch = 1;
  // The time of the stepped clock each pass takes.
  std::chrono::milliseconds pass_time{400};
};

// What a frame of the stage's one product renders into: its device's host
// film, the render buffer the partial films merge into, and the requests
// that ask the device to hand its film over. Made as the frame syncs, as
// the render delegate prepares a product's render pass.
struct ProductRender {
  ProductRender()
      : vars{device::FilmVar{
            .source = device::VarSource::kColor,
            .pixels = buffer,
            .channels = 2,
        }},
        partial(hosts, layout, vars, requests) {}

  device::FilmLayout layout = LayoutOfFilm();
  std::vector<float> buffer = std::vector<float>(kMeans, 0.0F);
  std::array<device::FilmVar, 1> vars;
  device::CopyRequest requests;
  std::array<device::HostFilm, 1> hosts;
  device::PartialFilms partial;
};

// How the stage's device behaves beside what it renders, and what it
// counts.
struct DeviceWatch {
  // Whether it hands its film over before it waits for passes, as a real
  // device does, rather than only after a batch.
  std::atomic<bool> hands_over_waiting{false};
  // Whether it waits for each film to go after a batch, as a device slower
  // than the network does; one that does not renders on meanwhile.
  std::atomic<bool> waits_for_films{true};
  // The times it has been about to hand its film over before it waits,
  // the first before its first pass.
  std::atomic<std::uint32_t> waits{0};
  // Where the hand-over before its `held_wait`th wait waits, if set: it
  // has then said it waits for passes, but holds its film.
  Gate* UMBRA_NULLABLE hand_over = nullptr;
  std::uint32_t held_wait = 0;
  // The passes it has rendered so far.
  std::atomic<std::uint32_t> rendered{0};
  // Whether the stage is done with its product's partial films and render
  // buffer, which the render delegate then frees.
  std::atomic<bool> finished{false};
};

// A stage of one product, /Render/product, whose one device renders
// SampleOf into its film, each pass taking its time of `clock`, swap and
// zero, as a render node's devices do, and which fits every frame on each
// of `devices` devices.
class FakeStage final : public NodeStage {
 public:
  // Takes its product's passes from `passes`, renders as `rendering` says,
  // moving `clock` on, once `gate` opens, as `watch` says; all outlive it.
  // NOLINTNEXTLINE(readability-function-size): the stage's inputs.
  FakeStage(device::ProductPasses& passes, Rendering rendering,
            ManualClock& clock, Gate& gate, std::uint32_t devices,
            DeviceWatch& watch)
      : passes_(&passes),
        rendering_(rendering),
        clock_(&clock),
        gate_(&gate),
        devices_(devices),
        watch_(&watch) {}

  std::expected<render::StageIdentity, core::Error> Identity() const override {
    return render::StageIdentity{};
  }

  std::expected<std::vector<std::string>, core::Error> SyncFrame(
      std::uint32_t /*number*/, std::optional<double> /*time_code*/) override {
    synced_.feed = passes_->FeedOf(0);
    synced_.render = std::make_unique<ProductRender>();
    synced_.schedule = &passes_->Rendering(0, synced_.render->partial);
    ++syncs_;
    return std::vector<std::string>{"/Render/product"};
  }

  // Its product's view of the frame synced last: its file's pixel aspect
  // ratio counts the frames synced, so that each frame's view is its own.
  std::vector<ProductView> Views() const override {
    return {{.world_to_camera = {},
             .world_to_ndc = {},
             .file_pixel_aspect_ratio = static_cast<float>(syncs_)}};
  }

  std::expected<std::vector<DeviceCommit>, core::Error> CommitFrame() override {
    committed_ = std::move(synced_);
    synced_ = {};
    return std::vector<DeviceCommit>(devices_, DeviceCommit{});
  }

  std::expected<void, core::Error> FinishFrame() override {
    if (committed_.feed == nullptr || committed_.render == nullptr ||
        committed_.schedule == nullptr) {
      return std::unexpected(
          core::Error(core::ErrorCode::kInvalidArgument, "no product"));
    }
    ProductRender& render = *committed_.render;
    device::FrameParameters frame;
    frame.samples_per_pixel = rendering_.samples;
    frame.copies = &render.requests;
    frame.partial_films = committed_.schedule;
    gate_->Wait();
    device::PassCounter counter(rendering_.samples, *committed_.feed);
    device::FilmHandOff hand_off(frame, render.layout, render.hosts.front());
    std::vector<float> film(kFloats, -1.0F);
    const auto copy = [&film](std::span<float> into) {
      std::ranges::copy(film, into.begin());
      return std::expected<void, core::Error>();
    };
    device::BatchLog unrecorded;
    auto rendered = counter.ForEachBatch(
        device::BatchSize::Fixed(rendering_.batch), unrecorded,
        [&](device::PassBatch batch) -> std::expected<void, core::Error> {
          for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
            const device::PassCounts counts{
                .before = hand_off.passes() + (pass - batch.first),
                .batch = 1,
            };
            for (std::size_t value = 0; value < kMeans; ++value) {
              float& mean = film.at(kPixels + value);
              mean = device::UpdateMean(mean, SampleOf(pass, value), counts);
            }
          }
          std::ranges::fill(
              std::span(film).first(kPixels),
              static_cast<float>(hand_off.passes() + batch.size()));
          clock_->Advance(rendering_.pass_time * batch.size());
          watch_->rendered += batch.size();
          auto handed = hand_off.AfterBatch(batch, copy);
          if (watch_->waits_for_films) {
            AwaitSent(render.partial);
          }
          return handed;
        },
        [&]() -> std::expected<void, core::Error> {
          if (!watch_->hands_over_waiting) {
            return {};
          }
          if (++watch_->waits == watch_->held_wait &&
              watch_->hand_over != nullptr) {
            watch_->hand_over->Wait();
          }
          return hand_off.BeforeWait(copy);
        });
    if (rendered.has_value()) {
      rendered = hand_off.AtTheEnd(copy);
    }
    passes_->Finished(0);
    // Its partial films and render buffer are done with from here: the
    // render delegate frees them.
    watch_->finished = true;
    return rendered;
  }

 private:
  // Waits for the render node to send what the device handed over, if
  // anything, as a device that renders slower than the network does: so
  // the passes of each film are those handed over when it was due.
  static void AwaitSent(const device::PartialFilms& partial) {
    const auto start = std::chrono::steady_clock::now();
    while (partial.HandedOver() > 0 &&
           std::chrono::steady_clock::now() - start < kPatience) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  device::ProductPasses* passes_;
  Rendering rendering_;
  ManualClock* clock_;
  Gate* gate_;
  std::uint32_t devices_;
  DeviceWatch* watch_;
  // The frames synced so far.
  std::uint32_t syncs_ = 0;
  // A frame's product: its feed, what it renders into and its films'
  // schedule; null before its sync.
  struct Frame {
    device::PassFeed* UMBRA_NULLABLE feed = nullptr;
    std::unique_ptr<ProductRender> render;
    device::FilmSchedule* UMBRA_NULLABLE schedule = nullptr;
  };
  // The frame synced last and not committed yet, and the frame committed
  // last.
  Frame synced_;
  Frame committed_;
};

// What holds the render node's writes of a held connection: once armed,
// its next write waits until the test releases it, whatever happens to
// the connection meanwhile, as a send stalled in the kernel does.
class WriteHold {
 public:
  // Holds the render node's next write.
  void Arm() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    state_ = State::kArmed;
  }

  // Whether a write is held within `timeout`, waiting for one so long.
  bool IsHeldWithin(std::chrono::milliseconds timeout) UMBRA_EXCLUDES(mutex_) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const std::scoped_lock lock(mutex_);
    while (state_ != State::kHolding &&
           std::chrono::steady_clock::now() < deadline) {
      changed_.wait_until(mutex_, deadline);
    }
    return state_ == State::kHolding;
  }

  // Lets the write held, and every later one, go.
  void Release() UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      state_ = State::kReleased;
    }
    changed_.notify_all();
  }

  // Called by each write: waits while it is the one held.
  void Pass() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    if (state_ != State::kArmed) {
      return;
    }
    state_ = State::kHolding;
    changed_.notify_all();
    while (state_ != State::kReleased) {
      changed_.wait(mutex_);
    }
  }

 private:
  // Where the hold is: writes go until it is armed, the next is held, and
  // all go once it is released.
  enum class State : std::uint8_t { kIdle, kArmed, kHolding, kReleased };

  // Guards state_.
  std::mutex mutex_;
  // Signalled as state_ changes.
  std::condition_variable_any changed_;
  State state_ UMBRA_GUARDED_BY(mutex_) = State::kIdle;
};

// Whether more bytes may come through a held pipe.
enum class PipeEnd : std::uint8_t { kOpen, kClosed };

// The bytes one end of a held connection has written, for the other.
struct HeldPipe {
  // Guards bytes and end, which both ends touch.
  std::mutex mutex;
  // The bytes written and not yet read.
  std::vector<std::byte> bytes UMBRA_GUARDED_BY(mutex);
  // Whether either end has closed it.
  PipeEnd end UMBRA_GUARDED_BY(mutex) = PipeEnd::kOpen;
};

// One end of a connection in memory, as cluster::MakeConnectionPair's,
// whose writes `hold`, if any, may hold.
class HeldConnection final : public cluster::Connection {
 public:
  // The end that writes to `outgoing` and reads from `incoming`, its
  // writes held by `hold`, if any, which outlives it.
  HeldConnection(std::shared_ptr<HeldPipe> outgoing,
                 std::shared_ptr<HeldPipe> incoming,
                 WriteHold* UMBRA_NULLABLE hold)
      : outgoing_(std::move(outgoing)),
        incoming_(std::move(incoming)),
        hold_(hold) {}
  HeldConnection(const HeldConnection&) = delete;
  HeldConnection& operator=(const HeldConnection&) = delete;
  HeldConnection(HeldConnection&&) = delete;
  HeldConnection& operator=(HeldConnection&&) = delete;
  ~HeldConnection() override { HeldConnection::Shut(); }

 private:
  std::expected<std::size_t, core::Error> WriteSome(
      std::span<const std::byte> bytes, Flush /*flush*/) override {
    if (hold_ != nullptr) {
      hold_->Pass();
    }
    const std::scoped_lock lock(outgoing_->mutex);
    if (outgoing_->end == PipeEnd::kClosed) {
      return std::unexpected(
          core::Error(core::ErrorCode::kUnavailable, "the connection closed"));
    }
    outgoing_->bytes.insert(outgoing_->bytes.end(), bytes.begin(), bytes.end());
    return bytes.size();
  }

  std::expected<Chunk, core::Error> ReadSome(
      std::span<std::byte> into, std::chrono::nanoseconds /*wait*/) override {
    const std::scoped_lock lock(incoming_->mutex);
    if (incoming_->bytes.empty()) {
      return Chunk{.stream = incoming_->end == PipeEnd::kClosed
                                 ? Stream::kEnded
                                 : Stream::kQuiet,
                   .bytes = 0};
    }
    const std::size_t count = std::min(incoming_->bytes.size(), into.size());
    std::ranges::copy(std::span(incoming_->bytes).first(count), into.begin());
    incoming_->bytes.erase(
        incoming_->bytes.begin(),
        incoming_->bytes.begin() + static_cast<std::ptrdiff_t>(count));
    return Chunk{.stream = Stream::kBytes, .bytes = count};
  }

  void Shut() override {
    {
      const std::scoped_lock lock(outgoing_->mutex);
      outgoing_->end = PipeEnd::kClosed;
    }
    const std::scoped_lock lock(incoming_->mutex);
    incoming_->end = PipeEnd::kClosed;
    incoming_->bytes.clear();
  }

  // The pipe to the peer, and the one from it, shared with it.
  std::shared_ptr<HeldPipe> outgoing_;
  std::shared_ptr<HeldPipe> incoming_;
  // What holds its writes; null for none.
  WriteHold* UMBRA_NULLABLE hold_;
};

// A connection in memory whose render node's writes `hold` may hold.
cluster::ConnectionPair HeldConnectionPair(WriteHold& hold) {
  auto up = std::make_shared<HeldPipe>();
  auto down = std::make_shared<HeldPipe>();
  return {
      .render_node = std::make_unique<HeldConnection>(up, down, &hold),
      .coordinator = std::make_unique<HeldConnection>(down, up, nullptr),
  };
}

// A partial film as the coordinator receives it: the passes its means
// average, and the means.
struct Film {
  device::PassRanges ranges;
  std::vector<float> means;
};

// A message the coordinator received: its kind, kNone for none, and its
// payload, copied.
struct Message {
  MessageKind kind = MessageKind::kNone;
  std::vector<std::byte> payload;
};

// The coordinator the test plays, and the render node it serves, of
// `devices` devices, on a thread of its own, whose stage renders as
// `rendering` says; T is `film_interval` in every block it is handed,
// unless the test says otherwise. They talk over `pair`, in memory.
class RenderNodeRun {
 public:
  RenderNodeRun(std::uint32_t devices, Rendering rendering,
                std::chrono::milliseconds film_interval, bool gated = false,
                std::uint32_t frames = 1,
                cluster::ConnectionPair pair = cluster::MakeConnectionPair())
      : gate_(!gated), film_interval_(film_interval), frames_(frames) {
    coordinator_ = std::move(pair.coordinator);
    link_.session = 1;
    link_.control = std::move(pair.render_node);
    RenderNode node{.host = "render-01", .devices = {}};
    for (std::uint32_t index = 0; index < devices; ++index) {
      node.devices.push_back(
          {.name = device::DeviceName(device::DeviceKind::kCpu,
                                      static_cast<int>(index)),
           .kind = device::DeviceKind::kCpu,
           .memory_bytes = 0});
    }
    thread_ = std::jthread([this, node = std::move(node), rendering, devices] {
      end_ = ServeRun(
          link_, node,
          [this, rendering, devices](std::string_view, std::string_view,
                                     device::ProductPasses& passes)
              -> std::expected<std::unique_ptr<NodeStage>, core::Error> {
            return std::make_unique<FakeStage>(passes, rendering, clock_, gate_,
                                               devices, watch_);
          },
          clock_.AsClock(), {}, clock_.AsClock());
    });
  }

  // Ends the run at once when the test did not: the render node sees its
  // coordinator lost, and its devices are let through.
  ~RenderNodeRun() {
    coordinator_->Close();
    gate_.Open();
  }

  RenderNodeRun(const RenderNodeRun&) = delete;
  RenderNodeRun& operator=(const RenderNodeRun&) = delete;
  RenderNodeRun(RenderNodeRun&&) = delete;
  RenderNodeRun& operator=(RenderNodeRun&&) = delete;

  // Announces frame `frame`, of one product.
  void Announce(std::uint32_t frame) {
    ASSERT_TRUE(Send(*coordinator_,
                     FrameAnnouncement{
                         .frame = frame,
                         .time_code = std::nullopt,
                         .products = {"/Render/product"},
                     })
                    .has_value());
  }

  // Sends the run, accepts the render node, announces frame 0, of one
  // product, and waits for its commit.
  void Start() {
    ASSERT_TRUE(Send(*coordinator_,
                     RunMessage{
                         .scene = "/scene.usda",
                         .settings = "/Render/final",
                         .time_codes = std::vector<std::optional<double>>(
                             frames_, std::nullopt),
                         .current_frame = 0,
                     })
                    .has_value());
    ASSERT_EQ(Next(kPatience).kind, MessageKind::kJoin);
    ASSERT_TRUE(coordinator_->Send(MessageKind::kAccepted, {}).has_value());
    ASSERT_TRUE(Send(*coordinator_,
                     FrameAnnouncement{
                         .frame = 0,
                         .time_code = std::nullopt,
                         .products = {"/Render/product"},
                     })
                    .has_value());
    ASSERT_EQ(Next(kPatience).kind, MessageKind::kCommitted);
  }

  // The next message within `timeout`; one of kind kNone when none came.
  Message Next(std::chrono::milliseconds timeout) {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < timeout) {
      const auto received =
          coordinator_->Receive(std::chrono::milliseconds(20));
      if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
        return {};
      }
      if (received->status == ReceiveStatus::kMessage) {
        return {
            .kind = received->kind,
            .payload = {received->payload.begin(), received->payload.end()},
        };
      }
    }
    return {};
  }

  // Hands passes [first, end) of the product frame to the render node, in
  // a block of T `film_interval`, the run's T by default.
  void Hand(std::uint32_t first, std::uint32_t end,
            std::optional<std::chrono::milliseconds> film_interval = {}) {
    ASSERT_TRUE(
        Send(*coordinator_,
             PassBlock{
                 .product = {.frame = 0, .product = 0},
                 .passes = {.first = first, .end = end},
                 .film_interval = film_interval.value_or(film_interval_),
             })
            .has_value());
  }

  // Receives the partial films until they hold `passes` passes, counting
  // the block requests that come meanwhile.
  std::vector<Film> FilmsOf(std::uint64_t passes) {
    std::vector<Film> films;
    std::uint64_t received = 0;
    std::optional<Film> arriving;
    while (received < passes) {
      const Message message = Next(kPatience);
      if (message.kind == MessageKind::kBlockRequest) {
        ++requests_;
      } else if (message.kind == MessageKind::kFilmReady) {
        // Lets every film go at once, as a coordinator whose films are
        // free does.
        const auto ready = ReadFilmReady(message.payload);
        EXPECT_TRUE(ready.has_value());
        EXPECT_TRUE(Send(*coordinator_, FilmGrant{.product = ready->product})
                        .has_value());
      } else if (message.kind == MessageKind::kFilmHeader) {
        auto head = ReadFilmHead(message.payload);
        EXPECT_TRUE(head.has_value());
        EXPECT_EQ(head->floats, kFloats);
        arriving = Film{.ranges = head->ranges, .means = {}};
      } else if (message.kind == MessageKind::kFilmChunk) {
        const auto chunk = ReadFilmChunk(message.payload);
        EXPECT_TRUE(chunk.has_value() && arriving.has_value());
        const std::size_t at = arriving->means.size();
        arriving->means.resize(at + (chunk->bytes.size() / sizeof(float)));
        std::ranges::copy(chunk->bytes,
                          std::as_writable_bytes(std::span(arriving->means))
                              .subspan(at * sizeof(float))
                              .begin());
        if (arriving->means.size() == kFloats) {
          received += arriving->ranges.passes();
          films.push_back(*std::move(arriving));
          arriving.reset();
        }
      } else {
        ADD_FAILURE() << "no film, or a "
                      << cluster::MessageKindName(message.kind);
        return films;
      }
    }
    return films;
  }

  // Ends the run, reads the render node's figures of its last frame,
  // closes the connection, as a coordinator does, and gives how the render
  // node saw the run end.
  RunEnd End() {
    EXPECT_TRUE(coordinator_->Send(MessageKind::kEnd, {}).has_value());
    for (Message message = Next(kPatience); message.kind != MessageKind::kNone;
         message = Next(kPatience)) {
      if (message.kind == MessageKind::kFigures) {
        break;
      }
    }
    coordinator_->Close();
    thread_.join();
    return end_;
  }

  // Closes the coordinator's end of the connection, as a coordinator does
  // once a render node has left.
  void Close() { coordinator_->Close(); }

  // Asks the render node to leave the run (kStop).
  void Stop() {
    EXPECT_TRUE(coordinator_->Send(MessageKind::kStop, {}).has_value());
  }

  // Waits for the render node's run to end by itself, and gives how.
  RunEnd Ended() {
    thread_.join();
    return end_;
  }

  // Waits until the stage's device has rendered `passes` passes.
  void AwaitRendered(std::uint32_t passes) {
    const auto start = std::chrono::steady_clock::now();
    while (watch_.rendered < passes &&
           std::chrono::steady_clock::now() - start < kPatience) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_GE(watch_.rendered, passes);
  }

  // Waits until the render node has received every message sent to it so
  // far. It acts on each message on the thread that receives, before it
  // receives the next, so by then it has acted on all but the last.
  void AwaitReceived() {
    const std::uint64_t sent = coordinator_->figures().sent_messages;
    const auto start = std::chrono::steady_clock::now();
    while (link_.control->figures().received_messages < sent &&
           std::chrono::steady_clock::now() - start < kPatience) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_GE(link_.control->figures().received_messages, sent);
  }

  // Waits until the stage's device has been about to hand its film over
  // before a wait `waits` times.
  void AwaitWaits(std::uint32_t waits) {
    const auto start = std::chrono::steady_clock::now();
    while (watch_.waits < waits &&
           std::chrono::steady_clock::now() - start < kPatience) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_GE(watch_.waits, waits);
  }

  // The next message of `kind` within `timeout`, the block requests and
  // heartbeats meanwhile aside; one of kind kNone when none came.
  Message NextOf(MessageKind kind, std::chrono::milliseconds timeout) {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < timeout) {
      Message message = Next(timeout);
      if (message.kind == kind || message.kind == MessageKind::kNone) {
        return message;
      }
      if (message.kind != MessageKind::kBlockRequest &&
          message.kind != MessageKind::kHeartbeat) {
        ADD_FAILURE() << "a " << cluster::MessageKindName(message.kind);
        return {};
      }
    }
    return {};
  }

  // Lets the film of the product frame go, and receives it whole; gives
  // its passes.
  device::PassRanges GrantAndReceive() {
    EXPECT_TRUE(
        Send(*coordinator_, FilmGrant{.product = {.frame = 0, .product = 0}})
            .has_value());
    const Message head = NextOf(MessageKind::kFilmHeader, kPatience);
    auto read = ReadFilmHead(head.payload);
    if (!read.has_value()) {
      ADD_FAILURE() << "no film";
      return {};
    }
    std::size_t floats = 0;
    while (floats < kFloats) {
      const Message chunk = NextOf(MessageKind::kFilmChunk, kPatience);
      const auto bytes = ReadFilmChunk(chunk.payload);
      if (!bytes.has_value()) {
        ADD_FAILURE() << "no chunk";
        return {};
      }
      floats += bytes->bytes.size() / sizeof(float);
    }
    return read->ranges;
  }

  // What the stage's device does and counts.
  [[nodiscard]] DeviceWatch& watch() { return watch_; }

  // The coordinator's end of the connection.
  [[nodiscard]] cluster::Connection* coordinator() {
    return coordinator_.get();
  }

  // The clock the render node and its stage read.
  [[nodiscard]] ManualClock& clock() { return clock_; }

  // Whether the render node closes the connection within kPatience,
  // whatever it sends meanwhile.
  bool AwaitClosed() {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < kPatience) {
      const auto received =
          coordinator_->Receive(std::chrono::milliseconds(20));
      if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
        return true;
      }
    }
    return false;
  }

  // The block requests FilmsOf received.
  [[nodiscard]] std::uint32_t requests() const { return requests_; }
  // What the stage's devices wait on.
  [[nodiscard]] Gate& gate() { return gate_; }

 private:
  ManualClock clock_;
  Gate gate_;
  DeviceWatch watch_;
  std::chrono::milliseconds film_interval_;
  std::uint32_t frames_;
  std::unique_ptr<cluster::Connection> coordinator_;
  cluster::Link link_;
  RunEnd end_ = RunEnd::kCoordinatorLost;
  std::uint32_t requests_ = 0;
  // Last, so that it stops before what it uses.
  std::jthread thread_;
};

// The ranges of `films`, in their order.
std::vector<device::PassRanges> RangesOf(const std::vector<Film>& films) {
  std::vector<device::PassRanges> ranges;
  for (const Film& film : films) {
    ranges.push_back(film.ranges);
  }
  return ranges;
}

// Expects each of `films` to hold the mean of SampleOf over exactly its
// passes, and each pixel's count to be those passes: whole passes, each in
// one film.
void ExpectMeansOfTheirPasses(const std::vector<Film>& films) {
  for (const Film& film : films) {
    for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
      EXPECT_EQ(film.means.at(pixel), static_cast<float>(film.ranges.passes()));
    }
    for (std::size_t value = 0; value < kMeans; ++value) {
      double sum = 0.0;
      for (const device::PassBatch& range : film.ranges.ranges()) {
        for (std::uint32_t pass = range.first; pass < range.end; ++pass) {
          sum += static_cast<double>(SampleOf(pass, value));
        }
      }
      EXPECT_NEAR(film.means.at(kPixels + value),
                  sum / static_cast<double>(film.ranges.passes()), 1e-4);
    }
  }
}

// A render node of 2 devices asks once its frame is committed, then waits
// for that request's block before it asks again; a block of 1 pass leaves
// it below its 2 devices, so it asks again, and one of 2 more does not.
// Once its devices take, it asks again as the passes at hand fall below 2,
// once, since nothing answers.
TEST(RenderNodeTest, AsksBelowItsDevicesWithOneRequestOutstanding) {
  RenderNodeRun run(2, {.samples = 4, .batch = 1, .pass_time = {}},
                    std::chrono::milliseconds(1000), /*gated=*/true);
  run.Start();

  EXPECT_EQ(run.Next(kPatience).kind, MessageKind::kBlockRequest);
  EXPECT_EQ(run.Next(kQuiet).kind, MessageKind::kNone);
  run.Hand(0, 1);
  EXPECT_EQ(run.Next(kPatience).kind, MessageKind::kBlockRequest);
  run.Hand(1, 3);
  EXPECT_EQ(run.Next(kQuiet).kind, MessageKind::kNone);

  // The product has 3 passes for this render node: an empty block ends
  // its feed once they are taken.
  run.Hand(0, 0);
  run.gate().Open();
  const std::vector<Film> films = run.FilmsOf(3);

  EXPECT_EQ(run.requests(), 1U);
  ExpectMeansOfTheirPasses(films);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// Passes of 0.4 s with T = 1 s: the device that finishes a pass at or
// after T hands its film over at once, so each film holds the 3 passes
// rendered since the last, and the last block's last pass goes at once,
// alone, as the product frame's last film, without waiting for T.
TEST(RenderNodeTest, SendsAFilmOfWholePassesEveryT) {
  RenderNodeRun run(
      1,
      {.samples = 10, .batch = 1, .pass_time = std::chrono::milliseconds(400)},
      std::chrono::milliseconds(1000));
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kBlockRequest);
  run.Hand(0, 10);
  run.Hand(0, 0);

  const std::vector<Film> films = run.FilmsOf(10);

  EXPECT_EQ(RangesOf(films),
            (std::vector<device::PassRanges>{{{.first = 0, .end = 3}},
                                             {{.first = 3, .end = 6}},
                                             {{.first = 6, .end = 9}},
                                             {{.first = 9, .end = 10}}}));
  ExpectMeansOfTheirPasses(films);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// Passes of 2.5 s with T = 1 s: each pass finishes after T, so each goes
// in a film of its own.
TEST(RenderNodeTest, SendsAFilmPerPassWhenAPassTakesLongerThanT) {
  RenderNodeRun run(
      1,
      {.samples = 3, .batch = 1, .pass_time = std::chrono::milliseconds(2500)},
      std::chrono::milliseconds(1000));
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kBlockRequest);
  run.Hand(0, 3);
  run.Hand(0, 0);

  const std::vector<Film> films = run.FilmsOf(3);

  EXPECT_EQ(RangesOf(films),
            (std::vector<device::PassRanges>{{{.first = 0, .end = 1}},
                                             {{.first = 1, .end = 2}},
                                             {{.first = 2, .end = 3}}}));
  ExpectMeansOfTheirPasses(films);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// Passes of 0.4 s, handed in a block of T = 1 s and then one of T = 2 s,
// before the device starts: the films follow the T of the last block, so
// each holds the 5 passes of 2 s, where T = 1 s would make films of 3. The
// device starts only once the render node has taken the block of T = 2 s,
// which it receives on a thread of its own.
TEST(RenderNodeTest, SendsItsFilmsEveryTOfTheLastBlock) {
  RenderNodeRun run(
      1,
      {.samples = 10, .batch = 1, .pass_time = std::chrono::milliseconds(400)},
      std::chrono::milliseconds(1000), /*gated=*/true);
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kBlockRequest);
  run.Hand(0, 4, std::chrono::milliseconds(1000));
  run.Hand(4, 10, std::chrono::milliseconds(2000));
  run.Hand(0, 0, std::chrono::milliseconds(2000));
  run.AwaitReceived();
  run.gate().Open();

  const std::vector<Film> films = run.FilmsOf(10);

  EXPECT_EQ(RangesOf(films),
            (std::vector<device::PassRanges>{{{.first = 0, .end = 5}},
                                             {{.first = 5, .end = 10}}}));
  ExpectMeansOfTheirPasses(films);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// Batches of 2 passes of 0.2 s with T = 1 s: no film before T, and none
// but of whole batches; the last block's passes go at once as the device
// leaves the product frame.
TEST(RenderNodeTest, SendsTheLastBlocksFilmAtOnce) {
  RenderNodeRun run(
      1,
      {.samples = 4, .batch = 2, .pass_time = std::chrono::milliseconds(200)},
      std::chrono::milliseconds(1000));
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kBlockRequest);
  run.Hand(0, 4);
  run.Hand(0, 0);

  const std::vector<Film> films = run.FilmsOf(4);

  EXPECT_EQ(RangesOf(films),
            (std::vector<device::PassRanges>{{{.first = 0, .end = 4}}}));
  ExpectMeansOfTheirPasses(films);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// A render node whose frame has no pass left for it, its request
// unanswered, gives the frame up once the next is announced: its device,
// waiting for passes of the frame before, leaves it, and it commits the
// frame announced, which the coordinator moved on to without it, with its
// product's view of that frame, synced while the frame before rendered.
TEST(RenderNodeTest, GivesAFrameUpOnceTheNextIsAnnounced) {
  RenderNodeRun run(1, {.samples = 4, .batch = 1, .pass_time = {}},
                    std::chrono::milliseconds(1000), /*gated=*/false,
                    /*frames=*/2);
  run.Start();
  EXPECT_EQ(run.Next(kPatience).kind, MessageKind::kBlockRequest);

  run.Announce(1);

  // The figures of the frame given up go first.
  Message committed = run.Next(kPatience);
  bool figures = false;
  while (committed.kind == MessageKind::kHeartbeat ||
         committed.kind == MessageKind::kFigures) {
    figures = figures || committed.kind == MessageKind::kFigures;
    committed = run.Next(kPatience);
  }
  EXPECT_TRUE(figures);
  ASSERT_EQ(committed.kind, MessageKind::kCommitted);
  const auto read = ReadCommitted(committed.payload);
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(read->frame, 1U);
  ASSERT_EQ(read->views.size(), 1U);
  EXPECT_EQ(read->views.front().file_pixel_aspect_ratio, 2.0F);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// The first message `connection` receives within kPatience, copied.
Message FirstOf(cluster::Connection& connection) {
  const auto start = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - start < kPatience) {
    const auto received = connection.Receive(std::chrono::milliseconds(20));
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      return {};
    }
    if (received->status == ReceiveStatus::kMessage) {
      return {
          .kind = received->kind,
          .payload = {received->payload.begin(), received->payload.end()},
      };
    }
  }
  return {};
}

// A render node given a run on `link`, whose stage `open` opens, on a
// thread of its own; joined, and how its run ended given, by End.
class OpenedBy {
 public:
  OpenedBy(cluster::Link& link, StageOpener open)
      : thread_([this, &link, open = std::move(open)] {
          end_ = ServeRun(link,
                          {.host = "render-02",
                           .devices = {{.name = "cpu0",
                                        .kind = device::DeviceKind::kCpu,
                                        .memory_bytes = 0}}},
                          open);
        }) {}

  // Waits for the run to end, and gives how it did.
  RunEnd End() {
    thread_.join();
    return end_;
  }

 private:
  RunEnd end_ = RunEnd::kCoordinatorLost;
  std::thread thread_;
};

// A run of one frame, at the default time, of /scene.usda.
RunMessage OneFrameRun() {
  return {
      .scene = "/scene.usda",
      .settings = "/Render/final",
      .time_codes = {std::nullopt},
      .current_frame = 0,
  };
}

// A stage that opens and renders nothing, of `identity`.
class IdentifiedStage final : public NodeStage {
 public:
  explicit IdentifiedStage(render::StageIdentity identity)
      : identity_(std::move(identity)) {}

  std::expected<render::StageIdentity, core::Error> Identity() const override {
    return identity_;
  }
  std::expected<std::vector<std::string>, core::Error> SyncFrame(
      std::uint32_t /*number*/, std::optional<double> /*time_code*/) override {
    return std::vector<std::string>{};
  }
  std::expected<std::vector<DeviceCommit>, core::Error> CommitFrame() override {
    return std::vector<DeviceCommit>{};
  }
  std::expected<void, core::Error> FinishFrame() override { return {}; }

 private:
  render::StageIdentity identity_;
};

TEST(RenderNodeTest, JoinsWithTheIdentityOfTheStageItOpened) {
  cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  cluster::Link link{
      .session = 2, .peer = {}, .control = std::move(pair.render_node)};
  const render::StageIdentity identity{
      .layers = {{.identifier = "/scene.usda", .sha1 = "aaaa"}},
      .color_config = {.source = "ocio://cg-config-latest", .sha1 = "bbbb"},
  };
  OpenedBy node(
      link,
      [&identity](std::string_view, std::string_view, device::ProductPasses&)
          -> std::expected<std::unique_ptr<NodeStage>, core::Error> {
        return std::make_unique<IdentifiedStage>(identity);
      });
  ASSERT_TRUE(Send(*pair.coordinator, OneFrameRun()).has_value());

  const Message join = FirstOf(*pair.coordinator);
  ASSERT_EQ(join.kind, MessageKind::kJoin);
  const auto read = ReadJoin(join.payload);
  ASSERT_TRUE(read.has_value()) << read.error().message();
  EXPECT_EQ(read->identity, identity);

  ASSERT_TRUE(
      Send(*pair.coordinator, Refusal{.reason = "another $OCIO"}).has_value());
  EXPECT_EQ(node.End(), RunEnd::kRefused);
}

TEST(RenderNodeTest, LeavesSayingWhyWhenItCannotOpenTheStage) {
  cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  cluster::Link link{
      .session = 2, .peer = {}, .control = std::move(pair.render_node)};
  OpenedBy node(link,
                [](std::string_view, std::string_view, device::ProductPasses&)
                    -> std::expected<std::unique_ptr<NodeStage>, core::Error> {
                  return std::unexpected(
                      core::Error(core::ErrorCode::kNotFound, "no such file"));
                });
  ASSERT_TRUE(Send(*pair.coordinator, OneFrameRun()).has_value());

  const Message leave = FirstOf(*pair.coordinator);
  ASSERT_EQ(leave.kind, MessageKind::kLeave);
  const auto read = ReadLeave(leave.payload);
  ASSERT_TRUE(read.has_value()) << read.error().message();
  EXPECT_EQ(read->reason, "cannot open /scene.usda: no such file");
  EXPECT_EQ(node.End(), RunEnd::kFailed);
}

// A device that waits for passes, its feed open, hands its film over
// first, and the film goes at once, T or not: with T = 10 s, the 2 passes
// of its block go as soon as it has rendered them.
TEST(RenderNodeTest, SendsTheFilmOfADeviceThatWaitsForPassesAtOnce) {
  RenderNodeRun run(
      1,
      {.samples = 4, .batch = 1, .pass_time = std::chrono::milliseconds(400)},
      std::chrono::milliseconds(10000));
  run.watch().hands_over_waiting = true;
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kBlockRequest);
  run.Hand(0, 2);

  const std::vector<Film> films = run.FilmsOf(2);

  EXPECT_EQ(RangesOf(films),
            (std::vector<device::PassRanges>{{{.first = 0, .end = 2}}}));
  ExpectMeansOfTheirPasses(films);
  run.Hand(0, 0);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// A device that says it waits for passes while a film of its product frame
// is due, and hands its film over only once that film has gone, still has
// its film go: the film that went took nothing of it, so the next is due
// at once. Here the device says it waits, the film before is let go and
// sent, and only then does the device hand its pass over.
TEST(RenderNodeTest, AFilmHandedOverWaitingAfterTheFilmBeforeWentGoesToo) {
  // Before the run, which outlives it.
  Gate hand_over(false);
  RenderNodeRun run(
      1,
      {.samples = 2, .batch = 1, .pass_time = std::chrono::milliseconds(400)},
      std::chrono::milliseconds(10000));
  // Lets the device through before the run ends, the test failed or not.
  const struct Opener {
    Gate* gate;
    ~Opener() { gate->Open(); }
  } opener{&hand_over};
  run.watch().hands_over_waiting = true;
  run.watch().waits_for_films = false;
  // Its waits: before pass 0, after it, and after pass 1, held.
  run.watch().held_wait = 3;
  run.watch().hand_over = &hand_over;
  run.Start();
  ASSERT_EQ(run.NextOf(MessageKind::kBlockRequest, kPatience).kind,
            MessageKind::kBlockRequest);
  run.Hand(0, 1);
  // Pass 0, handed over as the device waits, is due.
  ASSERT_EQ(run.NextOf(MessageKind::kFilmReady, kPatience).kind,
            MessageKind::kFilmReady);
  run.Hand(1, 2);
  // The device has rendered pass 1 and says it waits, its film held.
  run.AwaitWaits(3);
  EXPECT_EQ(run.GrantAndReceive(),
            device::PassRanges({{.first = 0, .end = 1}}));
  hand_over.Open();
  // Pass 1, handed over now, is due at once, T or not.
  ASSERT_EQ(run.NextOf(MessageKind::kFilmReady, kPatience).kind,
            MessageKind::kFilmReady);
  EXPECT_EQ(run.GrantAndReceive(),
            device::PassRanges({{.first = 1, .end = 2}}));
  run.Hand(0, 0);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// Asked to stop, a render node hands out no more passes, sends the film of
// what its devices rendered, then leaves, saying why, with its figures of
// the frame, and ends its run.
TEST(RenderNodeTest, LeavesOnStopOnceItsFilmsAreSent) {
  RenderNodeRun run(
      1,
      {.samples = 10, .batch = 1, .pass_time = std::chrono::milliseconds(100)},
      std::chrono::milliseconds(10000));
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kBlockRequest);
  run.Hand(0, 3);
  run.AwaitRendered(3);
  run.Stop();

  const std::vector<Film> films = run.FilmsOf(3);
  EXPECT_EQ(RangesOf(films),
            (std::vector<device::PassRanges>{{{.first = 0, .end = 3}}}));
  Message leave = run.Next(kPatience);
  while (leave.kind == MessageKind::kHeartbeat ||
         leave.kind == MessageKind::kBlockRequest) {
    leave = run.Next(kPatience);
  }
  ASSERT_EQ(leave.kind, MessageKind::kLeave);
  const auto left = ReadLeave(leave.payload);
  ASSERT_TRUE(left.has_value());
  EXPECT_EQ(left->reason, "the coordinator asked it to stop");
  EXPECT_TRUE(left->message.empty());
  // A clean leave carries the figures of the frame it leaves.
  ASSERT_TRUE(left->figures.has_value());
  EXPECT_EQ(left->figures->frame, 0U);
  ASSERT_EQ(left->figures->devices.size(), 1U);
  EXPECT_EQ(left->figures->devices.front().name, "cpu0");
  run.Close();
  EXPECT_EQ(run.Ended(), RunEnd::kLeft);
}

// A run that ends while a partial film is being sent waits for the send
// to end before it frees what the film is sent from: the product's
// partial films and render buffers, which the films' thread reads in
// place. Here the coordinator closes the connection while the film's
// first write is held, as a send stalled in the kernel is, and the stage
// is not done with its product until that write is let go.
TEST(RenderNodeTest, ARunThatEndsWhileAFilmGoesWaitsForItsSend) {
  WriteHold hold;
  RenderNodeRun run(
      1,
      {.samples = 4, .batch = 1, .pass_time = std::chrono::milliseconds(400)},
      std::chrono::milliseconds(10000), false, 1, HeldConnectionPair(hold));
  run.watch().hands_over_waiting = true;
  run.Start();
  ASSERT_EQ(run.NextOf(MessageKind::kBlockRequest, kPatience).kind,
            MessageKind::kBlockRequest);
  run.Hand(0, 2);
  // The device waits for passes once it has rendered both, and hands its
  // film over: the film is due.
  ASSERT_EQ(run.NextOf(MessageKind::kFilmReady, kPatience).kind,
            MessageKind::kFilmReady);
  hold.Arm();
  ASSERT_TRUE(
      Send(*run.coordinator(), FilmGrant{.product = {.frame = 0, .product = 0}})
          .has_value());
  ASSERT_TRUE(hold.IsHeldWithin(kPatience)) << "the film was not sent";

  run.Close();
  std::this_thread::sleep_for(kQuiet);
  EXPECT_FALSE(run.watch().finished)
      << "the product's partial films were freed while one was being sent";
  hold.Release();
  EXPECT_EQ(run.Ended(), RunEnd::kCoordinatorLost);
  EXPECT_TRUE(run.watch().finished);
}

// A render node that hears nothing from its coordinator for kSilence of
// its clock, not even a heartbeat, holds it lost: it closes the
// connection, and its run ends.
TEST(RenderNodeTest, LosesACoordinatorSilentForFiveSeconds) {
  RenderNodeRun run(1, {.samples = 4, .batch = 1, .pass_time = {}},
                    std::chrono::milliseconds(1000), /*gated=*/true);
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kBlockRequest);
  run.clock().Advance(std::chrono::milliseconds(6000));

  EXPECT_TRUE(run.AwaitClosed());
  run.gate().Open();
  EXPECT_EQ(run.Ended(), RunEnd::kCoordinatorLost);
}

}  // namespace
}  // namespace umbra::remote
